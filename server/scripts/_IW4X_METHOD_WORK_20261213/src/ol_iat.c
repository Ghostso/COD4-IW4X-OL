/*
 * ol_iat.c -- bind the engine's IAT block to real system exports.
 *
 * The engine image's IAT lives at VA 0xCA8000..0xCA8764.  In the original
 * process Base.dll/TP3 filled it with per-session trampolines; a standalone
 * image must do that itself.
 *
 * Two sources:
 *   1. kEngineIat (generated from analysis/offline_resolve/offline_identity.csv):
 *      178 E9_JMP slots resolved from the same-session dump
 *      E:\codol_dumps\MEMDUMP_20261027_v4.  Every entry was cross-checked
 *      against the on-disk SysWOW64 export table.
 *   2. kExtras: direct system-pointer slots that are not part of the 178
 *      (the CRT's critical-section/pointer APIs).
 *
 * WARNING: only write slots < 0xCA8764.  The engine's C++ initializer table
 * __xc_a starts at 0xCA8768.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ol_iat_table.h"

#define OL_IAT_BEGIN 0x00CA8000u
#define OL_IAT_END   0x00CA8800u
/* Writable slots end here: __xc_a (the engine's C++ initializer table) starts
 * at 0xCA8768, so nothing at/after 0xCA8764 may be overwritten.  The protect
 * range above stays 0x800 because the page is shared. */
#define OL_IAT_WRITE_END 0x00CA8764u

typedef struct OlIatSlot {
    uint32_t    va;
    const char *name;
    const char *dll;
} OlIatSlot;

static const OlIatSlot kExtras[] = {
    { 0x00CA819Cu, "EnterCriticalSection",      "kernel32.dll" },
    { 0x00CA8190u, "LeaveCriticalSection",      "kernel32.dll" },
    { 0x00CA81ACu, "DeleteCriticalSection",     "kernel32.dll" },
    { 0x00CA82F0u, "DecodePointer",             "kernel32.dll" },
    { 0x00CA82F4u, "EncodePointer",             "kernel32.dll" },
    { 0x00CA8368u, "GetTickCount",              "kernel32.dll" },
    { 0x00CA8100u, "HeapSetInformation",        "kernel32.dll" },
    { 0x00CA8104u, "GetCommandLineA",           "kernel32.dll" },
    { 0x00CA81F4u, "GetSystemTimeAsFileTime",   "kernel32.dll" },
    { 0x00CA81F0u, "GetCurrentProcessId",       "kernel32.dll" },
    { 0x00CA8164u, "GetCurrentThreadId",        "kernel32.dll" },
    { 0x00CA812Cu, "QueryPerformanceCounter",   "kernel32.dll" },
    { 0x00CA8348u, "HeapCreate",                "kernel32.dll" },
    /* 0xCA82E4 is GetModuleHandleW in the engine's own import table (V4
     * identity, relay 0x109810F0).  Binding LoadLibraryW here changed the
     * semantics and added a module reference; LoadLibraryW is 0xCA8358. */
    { 0x00CA8150u, "GetProcAddress",            "kernel32.dll" },
    { 0x00CA82E8u, "HeapAlloc",                 "kernel32.dll" },
    { 0x00CA8184u, "InitializeCriticalSection", "kernel32.dll" },
    /* FF25 thunks resolved from the V4 session: KERNELBASE!GetLastError /
     * ntdll!RtlRestoreLastWin32Error (SetLastError). */
    { 0x00CA811Cu, "GetLastError",              "kernel32.dll" },
    { 0x00CA821Cu, "SetLastError",              "kernel32.dll" },
    /* E9 -> 0x753CE200 in the V4 session -> HeapFree */
    { 0x00CA82ECu, "HeapFree",                  "kernel32.dll" },
    /* ntdll!RtlSizeHeap */
    { 0x00CA835Cu, "HeapSize",                  "kernel32.dll" },
    /* Miles import slots the offline resolver could not name (V4 trampolines
     * 0x1151E4B6 / 0x1151DA5B were in an undumped region).  Their call-site
     * shapes define the ABI: f(handle) at 0x819A33, f(handle) at 0x820B03 /
     * 0x821458 / 0x82186B, and f(6 args + float*) at 0x820473.  Stubbed as
     * client-only audio; the @N names below encode the stack bytes. */
    { 0x00CA86DCu, "_AIL_close_stream@4", "mss32.dll" },
    { 0x00CA872Cu, "_AIL_release_sample_handle@4", "mss32.dll" },
    { 0x00CA8730u, "_AIL_open_stream@28", "mss32.dll" },
    /* COM global interface table: call site RVA 0x379F18
     * CoCreateInstance(CLSID_StdGlobalInterfaceTable, NULL, 5, IID_IGlobalInterfaceTable, &p) */
    { 0x00CA875Cu, "CoCreateInstance",          "ole32.dll" },
};

/* The engine registers exit callbacks through slot 0xCA8210 (call site RVA
 * 0x852241: push <fn>; call [0xCA8210]).  Its original implementation lives in
 * a session module with no exports, so we implement the contract ourselves.
 * Callbacks are recorded but deliberately NOT executed by ol_exit(): that path
 * is only reached on a fatal exit where engine destructors may touch state the
 * dump left invalid, and ExitProcess is the safer termination. */
static void (__cdecl *g_exit_fns[64])(void);
static int g_exit_count;

static int __stdcall ol_atexit(void (__cdecl *fn)(void))
{
    if (fn && g_exit_count < 64) g_exit_fns[g_exit_count++] = fn;
    return 0;
}

static void __stdcall ol_exit(int code)
{
    void *ra = _ReturnAddress();
    printf("[engine] exit(%d) called_from=%p\n", code, ra);
    {
        /* Walk the raw stack for engine/host return addresses so the true
         * fatal caller (exit is reached through a CRT pointer, not a direct
         * call) is visible. */
        uint32_t *sp = (uint32_t *)_AddressOfReturnAddress();
        int i;
        {
            /* Sys_Error (0x77C930) formats its message into a 4KB stack
             * buffer before reaching exit(-1) with no msgbox hook firing;
             * dump printable runs (ASCII or GBK) found on the stack. */
            const unsigned char *b = (const unsigned char *)sp;
            int off = 0, shown = 0, lim = 0x1400;
            MEMORY_BASIC_INFORMATION mb;
            fflush(stdout);
            if (VirtualQuery(b, &mb, sizeof(mb)) && mb.State == MEM_COMMIT) {
                int room = (int)((const unsigned char *)mb.BaseAddress + mb.RegionSize - b);
                if (room < lim) lim = room;
            } else {
                lim = 0;
            }
            while (off < lim && shown < 6) {
                int n = 0;
                while (off + n < lim &&
                       (b[off + n] >= 0x20 || b[off + n] == '\n' || b[off + n] == '\t') &&
                       b[off + n] != 0x7F)
                    ++n;
                if (n >= 12) {
                    printf("[engine] exit text +%04x: %.*s\n", off, n > 200 ? 200 : n,
                           (const char *)b + off);
                    ++shown;
                }
                off += n + 1;
            }
        }
        printf("[engine] exit stack:");
        for (i = 0; i < 128; ++i) {
            uint32_t v = sp[i];
            if ((v >= 0x00400000u && v < 0x0EA59000u) ||
                (v >= 0x0EA00000u && v < 0x0EA20000u)) {
                printf(" +%03x=%p", (unsigned)(i * 4), (void *)(uintptr_t)v);
            }
        }
        printf("\n");
    }
    fflush(stdout);
    ExitProcess((UINT)code);
}

/* Log the Com_Init outcome: 0x4FDA03 calls it, 0x4FDA08 continues on success. */


/* The engine has many static CRITICAL_SECTIONs.  In the shipped client they are
 * initialised by static constructors that live in the client-only glue; a
 * dedicated boot can reach a lock before its initialiser ran, and the kernel
 * then dereferences LockSemaphore/DebugInfo (a null +0x18 read).
 *
 * The lazy-init path must be strictly one-shot per object: once a section has
 * been initialised it is passed straight through to the kernel on every later
 * call.  Deciding "is it initialised?" by inspecting LockCount is wrong -- a
 * section that has been entered and left again also has LockCount == 0, and
 * skipping LeaveCriticalSection there deadlocks the very next Enter. */
#define CS_TRACK_MAX 256
/* Heap (VirtualAlloc): 1 KB of .bss saved on the merged tail section. */
static CRITICAL_SECTION **g_cs_seen = NULL;
static volatile LONG g_cs_seen_n = 0;
/* Serialises first-sighting across host-visible threads: two threads that both
 * miss cs_already_seen() must not both memset/InitializeCriticalSection. */
static volatile LONG g_cs_guard = 0;

static CRITICAL_SECTION **cs_seen_table(void)
{
    if (!g_cs_seen || (uintptr_t)g_cs_seen == (uintptr_t)-1)
        g_cs_seen = (CRITICAL_SECTION **)VirtualAlloc(NULL,
            (SIZE_T)CS_TRACK_MAX * sizeof(CRITICAL_SECTION *),
            MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    return (g_cs_seen && (uintptr_t)g_cs_seen != (uintptr_t)-1) ? g_cs_seen : NULL;
}

static int cs_already_seen(CRITICAL_SECTION *cs)
{
    LONG n = g_cs_seen_n, i;
    CRITICAL_SECTION **t = cs_seen_table();
    if (!t) return 0;
    for (i = 0; i < n && i < CS_TRACK_MAX; ++i) {
        if (t[i] == cs) return 1;
    }
    return 0;
}

static int cs_mark_seen(CRITICAL_SECTION *cs)
{
    LONG slot = InterlockedIncrement(&g_cs_seen_n) - 1;
    CRITICAL_SECTION **t = cs_seen_table();
    if (slot < CS_TRACK_MAX && t) { t[slot] = cs; return 1; }
    return 0;
}

/* An initialised-but-idle CRITICAL_SECTION has DebugInfo == (void*)-1 and
 * LockCount == -1.  A zeroed image slot (the dedicated boot's usual case) is
 * all zero.  Anything with a live field is either initialised by an engine
 * constructor in THIS process or currently held -- resetting it would corrupt
 * a lock another thread owns, so it must be left alone.
 *
 * DebugInfo is the discriminator: the image bakes dump-time state into some
 * slots (e.g. 0x081A5648 has DebugInfo=0x4F42B1B8, LockSemaphore=0xFFFFFFFF).
 * Such a section was NOT initialised in this process; forwarding it to
 * EnterCriticalSection can fault in RtlpWaitForCriticalSection on the stale
 * DebugInfo under contention.  Only DebugInfo == -1 marks a real in-process
 * initialisation. */
static int cs_is_initialised(const CRITICAL_SECTION *cs)
{
    if (cs->DebugInfo != (void *)(uintptr_t)-1) return 0;
    return cs->LockCount != 0 || cs->RecursionCount != 0 ||
           cs->OwningThread != NULL || cs->LockSemaphore != NULL ||
           cs->SpinCount != 0;
}

static void __stdcall ol_enter_cs(CRITICAL_SECTION *cs)
{
    if (!cs) return;
    if (!cs_already_seen(cs)) {
        /* First sighting: log the raw state so a race with an engine-owned
         * section (already initialised / currently held) is visible. */
        printf("[iat] cs first sight %p debug=%p lock=%ld rec=%ld owner=%p sem=%p tid=%lu\n",
               (void *)cs, (void *)cs->DebugInfo, (long)cs->LockCount,
               (long)cs->RecursionCount, (void *)cs->OwningThread,
               (void *)cs->LockSemaphore, (unsigned long)GetCurrentThreadId());
        fflush(stdout);
        while (InterlockedCompareExchange(&g_cs_guard, 1, 0) != 0) Sleep(0);
        __try {
            if (!cs_already_seen(cs)) {
                if (cs_is_initialised(cs)) {
                    /* Initialised in this process (engine constructor) or a
                     * live lock: never memset -- that would destroy a lock in
                     * use. */
                    cs_mark_seen(cs);
                    printf("[iat] CRITICAL_SECTION %p already initialised\n", (void *)cs);
                } else {
                    memset(cs, 0, sizeof(*cs));
                    InitializeCriticalSection(cs);
                    if (cs_mark_seen(cs))
                        printf("[iat] initialised CRITICAL_SECTION %p\n", (void *)cs);
                }
            }
        } __finally {
            InterlockedExchange(&g_cs_guard, 0);
        }
        EnterCriticalSection(cs);
        return;
    }
    {
        /* If this call blocks, the log should say which lock and who owns it. */
        static volatile LONG entered = 0;
        LONG n = InterlockedIncrement(&entered);
        if (n <= 40) {
            printf("[iat] enter_cs(%p) from %p lock=%ld owner=%p\n",
                   (void *)cs, _ReturnAddress(),
                   (long)cs->LockCount, (void *)cs->OwningThread);
            fflush(stdout);
        }
    }
    EnterCriticalSection(cs);
}

static void __stdcall ol_leave_cs(CRITICAL_SECTION *cs)
{
    if (!cs) return;
    /* Always forward: if we skipped Leave for a section we did not initialise,
     * the matching Enter (which the engine performs unconditionally) blocks
     * forever.  The kernel's LeaveCriticalSection is safe on a section that was
     * never entered by this thread only if LockCount says so; guard on that. */
    if (*(volatile LONG *)&cs->LockCount < 0) LeaveCriticalSection(cs);
}

static HMODULE load_sys(const char *dll){
    wchar_t w[128];
    int i;
    for (i = 0; i < 127 && dll[i]; ++i) w[i] = (wchar_t)(unsigned char)dll[i];
    w[i] = 0;
    return GetModuleHandleW(w) ? GetModuleHandleW(w) : LoadLibraryW(w);
}

static int is_client_only(const char *dll)
{
    static const char *skip[] = {
        "GCloudVoice.dll", "AudioHook.dll", "libcef.dll",
        "d3d9.dll", "mss32.dll", "dsound.dll",
    };
    size_t i;
    for (i = 0; i < sizeof(skip) / sizeof(skip[0]); ++i) {
        const char *a = dll, *b = skip[i];
        while (*a && *b) {
            char ca = *a, cb = *b;
            if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
            if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
            if (ca != cb) break;
            ++a; ++b;
        }
        if (!*a && !*b) return 1;
    }
    return 0;
}

/* Client-only DLLs (Miles audio, voice, CEF) have no role in a dedicated
 * server.  Their slots must still be *valid call targets*: an unbound slot in
 * this image holds a dump-session trampoline address (0xA135xx, mid-code), and
 * the probe's trace wrapper happily jumps to it.  Frame-path cleanup calls
 * _AIL_close_stream/_AIL_release_sample_handle style functions, so generate
 * stdcall no-ops that pop exactly the argument bytes encoded in the import
 * name suffix ("_AIL_open_digital_driver@16" -> ret 16).
 *
 * A slot whose name has no @N suffix is left alone (thiscall C++ voice
 * handlers would need `this` in ECX; they are not on the boot path). */
static uint8_t *g_noop_page;
static unsigned g_noop_used;
#define OL_NOOP_MAX 64
static uint32_t ol_noop_stub(unsigned args_bytes)
{
    uint8_t *p;
    if (!g_noop_page) {
        g_noop_page = (uint8_t *)VirtualAlloc(NULL, OL_NOOP_MAX * 8,
                                              MEM_COMMIT | MEM_RESERVE,
                                              PAGE_EXECUTE_READWRITE);
        if (!g_noop_page) return 0;
    }
    if (g_noop_used >= OL_NOOP_MAX) return 0;
    p = g_noop_page + g_noop_used * 8;
    p[0] = 0xB8;                          /* mov eax, 0 */
    *(uint32_t *)(p + 1) = 0;
    p[5] = 0xC2;                          /* ret imm16 */
    *(uint16_t *)(p + 6) = (uint16_t)(args_bytes > 0xFFFFu ? 0 : args_bytes);
    ++g_noop_used;
    return (uint32_t)(uintptr_t)p;
}

/* Stack bytes from a Win32-style decorated name.  "_AIL_shutdown@0" -> 0. */
static int name_args_bytes(const char *name)
{
    const char *at = NULL, *s;
    int n = 0;
    if (!name) return -1;
    for (s = name; *s; ++s) if (*s == '@') at = s;
    if (!at || !at[1]) return -1;
    for (s = at + 1; *s >= '0' && *s <= '9'; ++s)
        n = n * 10 + (*s - '0');
    if (*s) return -1;                    /* trailing junk (C++ mangled name) */
    return n;
}

static int __stdcall fb_0(void) { return 0; }
static int __stdcall fb_1_one(int a) { (void)a; return 1; }
static int __stdcall fb_0_one(void) { return 1; }
static int __stdcall fb_1_zero(int a) { (void)a; return 0; }
static int __stdcall fb_2_zero(int a, int b) { (void)a;(void)b; return 0; }
static int __stdcall fb_2_one(int a, int b) { (void)a;(void)b; return 1; }
static int __stdcall fb_3_zero(int a, int b, int c) { (void)a;(void)b;(void)c; return 0; }
static int __stdcall fb_3_one(int a, int b, int c) { (void)a;(void)b;(void)c; return 1; }
static int __stdcall fb_4_zero(int a, int b, int c, int d) { (void)a;(void)b;(void)c;(void)d; return 0; }
static int __stdcall fb_4_one(int a, int b, int c, int d) { (void)a;(void)b;(void)c;(void)d; return 1; }
static int __stdcall fb_5_zero(int a, int b, int c, int d, int e) { (void)a;(void)b;(void)c;(void)d;(void)e; return 0; }
static int __stdcall fb_5_efail(int a, int b, int c, int d, int e) { (void)a;(void)b;(void)c;(void)d;(void)e; return (int)0x80004005u; }
static int __stdcall fb_6_zero(int a, int b, int c, int d, int e, int f) { (void)a;(void)b;(void)c;(void)d;(void)e;(void)f; return 0; }
static int __stdcall fb_12_hwnd(int a1,int a2,int a3,int a4,int a5,int a6,int a7,int a8,int a9,int a10,int a11,int a12) {
    (void)a1;(void)a2;(void)a3;(void)a4;(void)a5;(void)a6;(void)a7;(void)a8;(void)a9;(void)a10;(void)a11;(void)a12;
    return 0x00010001;
}
static int __stdcall fb_get_metrics(int idx) {
    if (idx == 0) return 1920;
    if (idx == 1) return 1080;
    return 0;
}
static int __stdcall fb_get_rect(int hw, RECT *r) {
    (void)hw;
    if (r) { r->left = 0; r->top = 0; r->right = 1920; r->bottom = 1080; }
    return 1;
}
static int __stdcall fb_get_moninfo(int hm, uint32_t *mi) {
    (void)hm;
    if (mi && mi[0] >= 40) {
        mi[1] = 0; mi[2] = 0; mi[3] = 1920; mi[4] = 1080;
        mi[5] = 0; mi[6] = 0; mi[7] = 1920; mi[8] = 1080;
        mi[9] = 1;
    }
    return 1;
}
static int __stdcall fb_get_cursor(POINT *pt) { if (pt) { pt->x = 0; pt->y = 0; } return 1; }
static int __stdcall fb_get_kblname(char *buf) { if (buf) strcpy(buf, "00000409"); return 1; }
static int __stdcall fb_get_desktop(void) { return 0x00010000; }
static int __stdcall fb_reg_atom(int p) { (void)p; return 0xC001; }
static int __stdcall fb_load_res(int a, int b) { (void)a;(void)b; return 0x00030001; }
static int __stdcall fb_load_img(int a,int b,int c,int d,int e,int f) { (void)a;(void)b;(void)c;(void)d;(void)e;(void)f; return 0x00030003; }
static int __stdcall fb_get_kbl(int tid) { (void)tid; return 0x04090409; }

static FARPROC headless_win32_fallback(const char *dll, const char *name)
{
    static const struct { const char *name; FARPROC fn; } tbl[] = {
        { "CreateSolidBrush",       (FARPROC)&fb_1_one },
        { "CoCreateInstance",       (FARPROC)&fb_5_efail },
        { "GetDesktopWindow",       (FARPROC)&fb_get_desktop },
        { "GetActiveWindow",        (FARPROC)&fb_get_desktop },
        { "CloseClipboard",         (FARPROC)&fb_0_one },
        { "RegisterClassA",         (FARPROC)&fb_reg_atom },
        { "RegisterClassExA",       (FARPROC)&fb_reg_atom },
        { "IsWindow",               (FARPROC)&fb_1_one },
        { "CloseWindow",            (FARPROC)&fb_1_one },
        { "UpdateWindow",           (FARPROC)&fb_1_one },
        { "SetForegroundWindow",    (FARPROC)&fb_1_one },
        { "OpenClipboard",          (FARPROC)&fb_1_zero },
        { "GetClipboardData",       (FARPROC)&fb_1_zero },
        { "GetKeyboardLayout",      (FARPROC)&fb_get_kbl },
        { "GetKeyboardLayoutNameA", (FARPROC)&fb_get_kblname },
        { "RegisterClipboardFormatA",(FARPROC)&fb_reg_atom },
        { "TranslateMessage",       (FARPROC)&fb_1_zero },
        { "DispatchMessageA",       (FARPROC)&fb_1_zero },
        { "PostQuitMessage",        (FARPROC)&fb_1_zero },
        { "GetSystemMetrics",       (FARPROC)&fb_get_metrics },
        { "ActivateKeyboardLayout", (FARPROC)&fb_2_zero },
        { "GetMonitorInfoA",        (FARPROC)&fb_get_moninfo },
        { "MapVirtualKeyA",         (FARPROC)&fb_2_zero },
        { "MapVirtualKeyW",         (FARPROC)&fb_2_zero },
        { "MonitorFromWindow",      (FARPROC)&fb_2_one },
        { "ShowOwnedPopups",        (FARPROC)&fb_2_one },
        { "GetWindowInfo",          (FARPROC)&fb_2_zero },
        { "GetCursorPos",           (FARPROC)&fb_get_cursor },
        { "GetWindowRect",          (FARPROC)&fb_get_rect },
        { "GetClientRect",          (FARPROC)&fb_get_rect },
        { "ScreenToClient",         (FARPROC)&fb_2_one },
        { "ClientToScreen",         (FARPROC)&fb_2_one },
        { "LoadCursorA",            (FARPROC)&fb_load_res },
        { "LoadIconA",              (FARPROC)&fb_load_res },
        { "FindWindowA",            (FARPROC)&fb_2_zero },
        { "ChangeDisplaySettingsA", (FARPROC)&fb_2_zero },
        { "GetWindowLongA",         (FARPROC)&fb_2_zero },
        { "MonitorFromPoint",       (FARPROC)&fb_3_one },
        { "EnumThreadWindows",      (FARPROC)&fb_3_one },
        { "SetWindowLongA",         (FARPROC)&fb_3_zero },
        { "GetWindowTextA",         (FARPROC)&fb_3_zero },
        { "AdjustWindowRect",       (FARPROC)&fb_3_one },
        { "keybd_event",            (FARPROC)&fb_4_zero },
        { "SystemParametersInfoA",  (FARPROC)&fb_4_zero },
        { "AdjustWindowRectEx",     (FARPROC)&fb_4_one },
        { "DefWindowProcA",         (FARPROC)&fb_4_zero },
        { "MessageBoxA",            (FARPROC)&fb_4_one },
        { "MessageBoxW",            (FARPROC)&fb_4_one },
        { "GetMessageA",            (FARPROC)&fb_4_zero },
        { "SendMessageA",           (FARPROC)&fb_4_zero },
        { "PostMessageA",           (FARPROC)&fb_4_one },
        { "SetTimer",               (FARPROC)&fb_4_one },
        { "PeekMessageA",           (FARPROC)&fb_5_zero },
        { "LoadImageA",             (FARPROC)&fb_load_img },
        { "ToUnicodeEx",            (FARPROC)&fb_6_zero },
        { "CreateWindowExA",        (FARPROC)&fb_12_hwnd },
    };
    size_t i;
    if (_stricmp(dll, "USER32.dll") != 0 &&
        _stricmp(dll, "GDI32.dll") != 0 &&
        _stricmp(dll, "ole32.dll") != 0) return NULL;
    (void)fb_0;
    for (i = 0; i < sizeof(tbl) / sizeof(tbl[0]); ++i) {
        if (strcmp(tbl[i].name, name) == 0) return tbl[i].fn;
    }
    return NULL;
}

static int bind_one(uint32_t va, const char *dll, const char *name)
{
    HMODULE mod;
    FARPROC fn;
    if (va < OL_IAT_BEGIN || va >= OL_IAT_WRITE_END) return 0;
    if (is_client_only(dll)) {
        uint32_t stub;
        int args;
        /* Only the plain C audio API gets a stub: its @N suffix is the exact
         * number of stack bytes the callee must pop. */
        if (_stricmp(dll, "mss32.dll") != 0) return 1;
        args = name_args_bytes(name);
        if (args < 0 || args > 0xFFFF) return 1;
        stub = ol_noop_stub((unsigned)args);
        if (!stub) return 0;
        *(volatile uint32_t *)(uintptr_t)va = stub;
        return 1;
    }
    mod = load_sys(dll);
    if (!mod) {
        fn = headless_win32_fallback(dll, name);
        if (fn) {
            *(volatile uint32_t *)(uintptr_t)va = (uint32_t)(uintptr_t)fn;
            return 1;
        }
        printf("[iat] cannot load %s\n", dll);
        return 0;
    }
    fn = GetProcAddress(mod, name);
    if (!fn) { printf("[iat] missing %s!%s\n", dll, name); return 0; }
    *(volatile uint32_t *)(uintptr_t)va = (uint32_t)(uintptr_t)fn;
    return 1;
}

/* Install only the slots this file implements itself.  Callers that layer hooks
 * over the bound table (the probe) re-run this after wrapping so the host
 * implementations are not shadowed, without undoing their own hooks. */
/* VerQueryValueA stand-in.
 *
 * The engine's startup code asks version.dll about *its own module*:
 *   0x7771B0  GetModuleFileNameA -> full path of the running EXE
 *   0x642543  GetFileVersionInfoSizeA(path, &handle)
 *   0x642579  GetFileVersionInfoA(path, 0, size, buf)
 *   0x642593  VerQueryValueA(buf, "\\", &fixed, &len)
 *   0x642599  mov ecx,[fixed] / 0x64259F mov eax,[ecx+8]
 * and checks none of the return values.
 *
 * The merged dedicated-server EXE carries no .rsrc at all: tools/merge_host.py
 * deliberately drops the host's resource section (adding an eighth section
 * breaks CreateProcess, see the merge notes), so GetFileVersionInfoSizeA
 * returns 0, the buffer stays empty, VerQueryValueA fails, `fixed` stays NULL
 * and the engine dereferences NULL at 0x64259F.
 *
 * Supply the fixed file info directly instead.  The values are the ones the
 * retail client EXE reports (VS_FIXEDFILEINFO: signature 0xFEEF04BD,
 * strucVersion 0x00010000, FileVersion 3.19.26.22 = MS 0x00030013 /
 * LS 0x001A0016, flags 0x17, FileOS 4, type 0) -- verified with
 * GetFileVersionInfoW against codoMP_client_shipRetail.exe.
 *
 * Any other query string is answered the way Windows answers it for a module
 * without that information: return FALSE with a NULL value and zero length. */
static const uint32_t kFixedFileInfo[13] = {
    0xFEEF04BDu, 0x00010000u,   /* dwSignature, dwStrucVersion            */
    0x00030013u, 0x001A0016u,   /* dwFileVersionMS, dwFileVersionLS       */
    0x00000000u, 0x00000000u,   /* dwProductVersionMS, dwProductVersionLS */
    0x00000017u, 0x00000000u,   /* dwFileFlagsMask, dwFileFlags           */
    0x00000004u, 0x00000000u,   /* dwFileOS, dwFileType                   */
    0x00000000u, 0x00000000u,   /* dwFileSubtype, dwFileDateMS            */
    0x00000000u                /* dwFileDateLS                           */
};

static BOOL WINAPI ol_verqueryvalue(LPCVOID block, LPCSTR sub,
                                    LPVOID *out, PUINT len)
{
    (void)block;
    if (!sub || !out || !len) return FALSE;
    if (sub[0] == '\\' && sub[1] == '\0') {
        *out = (LPVOID)(uintptr_t)kFixedFileInfo;
        *len = sizeof(kFixedFileInfo);
        return TRUE;
    }
    *out = NULL;
    *len = 0;
    return FALSE;
}

void ol_iat_install_host_slots(void)
{
    DWORD old = 0;
    if (!VirtualProtect((LPVOID)(uintptr_t)OL_IAT_BEGIN,
                        OL_IAT_END - OL_IAT_BEGIN, PAGE_READWRITE, &old)) return;
    *(volatile uint32_t *)(uintptr_t)0x00CA8210u = (uint32_t)(uintptr_t)&ol_atexit;
    *(volatile uint32_t *)(uintptr_t)0x00CA8318u = (uint32_t)(uintptr_t)&ol_exit;
    *(volatile uint32_t *)(uintptr_t)0x00CA819Cu = (uint32_t)(uintptr_t)&ol_enter_cs;
    *(volatile uint32_t *)(uintptr_t)0x00CA8190u = (uint32_t)(uintptr_t)&ol_leave_cs;
    *(volatile uint32_t *)(uintptr_t)0x00CA84BCu = (uint32_t)(uintptr_t)&ol_verqueryvalue;
    VirtualProtect((LPVOID)(uintptr_t)OL_IAT_BEGIN,
                   OL_IAT_END - OL_IAT_BEGIN, old, &old);
}

int ol_iat_bind_all(void)
{
    DWORD old_prot = 0;
    int bound = 0, failed = 0;
    size_t i;

    if (!VirtualProtect((LPVOID)(uintptr_t)OL_IAT_BEGIN,
                        OL_IAT_END - OL_IAT_BEGIN, PAGE_READWRITE, &old_prot)) {
        printf("[iat] VirtualProtect failed: %lu\n", GetLastError());
        return 1;
    }

    for (i = 0; i < OL_ENGINE_IAT_COUNT; ++i) {
        if (bind_one(kEngineIat[i].va, kEngineIat[i].dll, kEngineIat[i].api)) ++bound;
        else ++failed;
    }
    for (i = 0; i < sizeof(kExtras) / sizeof(kExtras[0]); ++i) {
        if (bind_one(kExtras[i].va, kExtras[i].dll, kExtras[i].name)) ++bound;
        else ++failed;
    }
    *(volatile uint32_t *)(uintptr_t)0x00CA8210u = (uint32_t)(uintptr_t)&ol_atexit;
    *(volatile uint32_t *)(uintptr_t)0x00CA8318u = (uint32_t)(uintptr_t)&ol_exit;
    *(volatile uint32_t *)(uintptr_t)0x00CA819Cu = (uint32_t)(uintptr_t)&ol_enter_cs;
    *(volatile uint32_t *)(uintptr_t)0x00CA8190u = (uint32_t)(uintptr_t)&ol_leave_cs;
    *(volatile uint32_t *)(uintptr_t)0x00CA84BCu = (uint32_t)(uintptr_t)&ol_verqueryvalue;
    bound += 5;

    VirtualProtect((LPVOID)(uintptr_t)OL_IAT_BEGIN,
                   OL_IAT_END - OL_IAT_BEGIN, old_prot, &old_prot);
    printf("[iat] bound %d, failed %d\n", bound, failed);
    return failed ? 2 : 0;
}

int ol_iat_bind_extra(const char *path)
{
    FILE *f = fopen(path, "r");
    char line[256];
    int n = 0;
    DWORD old_prot = 0;
    if (!f) return 0;
    if (!VirtualProtect((LPVOID)(uintptr_t)OL_IAT_BEGIN,
                        OL_IAT_END - OL_IAT_BEGIN, PAGE_READWRITE, &old_prot)) {
        fclose(f);
        return -1;
    }
    while (fgets(line, sizeof(line), f)) {
        unsigned va = 0;
        char name[128];
        HMODULE mod;
        FARPROC fn;
        if (sscanf(line, "%x %127s", &va, name) != 2) continue;
        if (va < OL_IAT_BEGIN || va >= OL_IAT_WRITE_END) continue;
        mod = load_sys("kernel32.dll");
        fn = mod ? GetProcAddress(mod, name) : NULL;
        if (!fn) { printf("[iat] extra: unknown export %s\n", name); continue; }
        *(volatile uint32_t *)(uintptr_t)va = (uint32_t)(uintptr_t)fn;
        ++n;
    }
    VirtualProtect((LPVOID)(uintptr_t)OL_IAT_BEGIN,
                   OL_IAT_END - OL_IAT_BEGIN, old_prot, &old_prot);
    fclose(f);
    return n;
}

/* Read-only report: how many boot-relevant slots still look unbound. */
int ol_iat_static_check(void)
{
    size_t i;
    int retail = 0, total = 0;
    for (i = 0; i < OL_ENGINE_IAT_COUNT; ++i) {
        uint32_t v = *(volatile uint32_t *)(uintptr_t)kEngineIat[i].va;
        ++total;
        if (v == 0 || (v >= 0x00A00000u && v < 0x00B00000u)) ++retail;
    }
    for (i = 0; i < sizeof(kExtras) / sizeof(kExtras[0]); ++i) {
        uint32_t v = *(volatile uint32_t *)(uintptr_t)kExtras[i].va;
        ++total;
        if (v == 0 || (v >= 0x00A00000u && v < 0x00B00000u)) ++retail;
    }
    printf("[iat] static: %d/%d slots unbound\n", retail, total);
    return retail;
}
