/*
 * ol_boot.c -- hand control from the host to the engine's own CRT entry.
 *
 *   host main() -> WinMainCRTStartup (RVA 0x8427DB)
 *               -> __security_init_cookie (0x8527BB)
 *               -> __tmainCRTStartup (0x84266E)
 *               -> WinMain (0x37EE40)
 *               -> Com_Init_Try_Block (0xFD9B0) -> Com_Init (0xFCEE0)
 *               -> Com_Frame (0xFEA20)
 *
 * All addresses were verified byte-for-byte (entry_wiring_design.md, PASS).
 * Route A is used: the engine runs its own CRT, including the 2318 C++
 * static constructors that initialise engine globals.
 *
 * --bootcheck exercises only the static checks and never executes engine code.
 * --boot is the experimental handover; it currently binds only the 9 CRT
 * startup slots, so the static constructors will hit unbound slots and crash.
 * Do not treat --boot as a working server yet.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define ENGINE_BASE 0x00400000u

#define RVA_WINMAIN_CRT_STARTUP  0x008427DBu
#define RVA_SECURITY_INIT_COOKIE 0x008527BBu
#define RVA_TMAIN_CRT_STARTUP    0x0084266Eu
#define RVA_WINMAIN              0x0037EE40u
#define RVA_COM_INIT_TRY_BLOCK   0x000FD9B0u
#define RVA_COM_INIT             0x000FCEE0u
#define RVA_COM_FRAME            0x000FEA20u

#define VA_TLS_INDEX             0x0196930Cu
#define VA_SECURITY_COOKIE       0x00E3F240u
#define RVA_TLS_DIR              0x009E8EB8u
#define VA_LAUNCHER_SRC_TGP      0x0849413Bu   /* set to 1 when argv has -src=tgp */
#define VA_SEC2_BEGIN            0x00E16000u   /* image VA (0x400000 + RVA 0xA16000) */
#define SEC2_SIZE                0x0DBB1CC0u

int ol_iat_bind_all(void);
int ol_iat_static_check(void);

static int tls_runtime_check(void);

typedef void (__stdcall *fn_void_t)(void);

static uint32_t rd32(uint32_t va) { return *(volatile uint32_t *)(uintptr_t)va; }

static int tls_dir_ok(void)
{
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)(uintptr_t)ENGINE_BASE;
    const IMAGE_NT_HEADERS32 *nt;
    const IMAGE_DATA_DIRECTORY *tls;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    nt = (const IMAGE_NT_HEADERS32 *)((const uint8_t *)dos + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
    tls = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS];
    printf("[boot] TLS dir = RVA %#x size %#x (want %#x / 0x18)\n",
           (unsigned)tls->VirtualAddress, (unsigned)tls->Size, (unsigned)RVA_TLS_DIR);
    return tls->VirtualAddress == RVA_TLS_DIR && tls->Size == 0x18;
}

int ol_boot_static_check(void)
{
    const uint8_t *b = (const uint8_t *)(uintptr_t)ENGINE_BASE;
    int ok = 1;

    if (*(const uint16_t *)b != 0x5A4D) { printf("[boot] no MZ\n"); ok = 0; }
    if (b[RVA_WINMAIN_CRT_STARTUP] != 0xE8) { printf("[boot] 0x8427DB is not E8\n"); ok = 0; }
    if (b[RVA_WINMAIN_CRT_STARTUP + 5] != 0xE9) { printf("[boot] 0x8427E0 is not E9\n"); ok = 0; }
    if (b[RVA_SECURITY_INIT_COOKIE] != 0x8B) { printf("[boot] 0x8527BB unexpected\n"); ok = 0; }
    if (!(b[RVA_TMAIN_CRT_STARTUP] == 0x6A && b[RVA_TMAIN_CRT_STARTUP + 1] == 0x58)) {
        printf("[boot] 0x84266E unexpected (want 6A 58 = push 0x58)\n"); ok = 0;
    }
    if (b[RVA_WINMAIN] != 0x55) { printf("[boot] WinMain unexpected\n"); ok = 0; }
    if (b[RVA_COM_INIT_TRY_BLOCK] != 0x55) { printf("[boot] Com_Init_Try_Block unexpected\n"); ok = 0; }
    if (b[RVA_COM_INIT] != 0x55) { printf("[boot] Com_Init unexpected\n"); ok = 0; }
    if (!(b[RVA_COM_FRAME] == 0x55 && b[RVA_COM_FRAME + 1] == 0x8B)) {
        printf("[boot] Com_Frame unexpected\n"); ok = 0;
    }
    if (rd32(VA_SECURITY_COOKIE) == 0) { printf("[boot] security cookie is zero\n"); ok = 0; }
    if (!tls_dir_ok()) ok = 0;
    if (!tls_runtime_check()) ok = 0;

    printf("[boot] static entry-chain check: %s\n", ok ? "OK" : "FAIL");
    return ok ? 0 : 1;
}

static int tls_runtime_check(void)
{
    uint32_t idx = rd32(VA_TLS_INDEX);
    uintptr_t *array;
    void *blk;
    printf("[boot] _tls_index=%lu\n", (unsigned long)idx);
    if (idx != 0) {
        printf("[boot] FATAL: _tls_index != 0 (Com_Init_Try_Block hard-codes slot 0)\n");
        return 0;
    }
    array = (uintptr_t *)(uintptr_t)__readfsdword(0x2C);
    blk = (array ? (void *)array[idx] : (void *)0);
    printf("[boot] tls_block=%p\n", blk);
    if (!blk) { printf("[boot] FATAL: engine TLS block not allocated\n"); return 0; }
    return 1;
}

/* Reproduce the environment TCLS gives the game.  The launcher runs the game
 * with the argument "-src=tgp"; WinMain scans argv for it and, when absent,
 * shows the fatal WIN_NO_TCLS box and returns.  A dedicated server is not
 * started by TCLS, so we set the flag the scan would have set.
 * (WinMain: 0x77F5F7 `mov byte [0x849413B],1` when argv[i] == "-src=tgp".) */
/* One-time-init flags baked into the runtime-dumped image.  In a live process
 * they are set after the first use; a fresh load has them zero.  The dump we
 * build from has them set, so the engine skips re-initialisation and reuses
 * handles/pointers that belonged to the dumping process (e.g. a CRYPTSP
 * provider object at 0xEB82C50).  Clear them so the engine initialises them
 * itself. */
/* Runtime-only state that the dump captured mid-flight.  A fresh load must see
 * the same thing a fresh process would: zeroed, or the object uninitialised.
 * Each entry is a byte range (VA, length) that is cleared at startup. */
typedef struct ZeroRange { uint32_t va; uint32_t len; const char *why; } ZeroRange;
static const ZeroRange kZeroRanges[] = {
    { 0x0827F72Cu, 4,  "crypt provider acquired flag (0x4B8084)" },
    { 0x08269774u, 4,  "network/session object pointer (Com_Init 0x37C2C6)" },
    /* CRITICAL_SECTION guarding the frame loop.  In the dump LockCount=-1 and
     * OwningThread is another process's tid; LeaveCriticalSection (0x4FE9F0)
     * dereferences its DebugInfo pointer and faults.  A fresh process has this
     * zeroed until InitializeCriticalSection runs.  ol_iat.c's enter/leave
     * hooks initialise it lazily on first use. */
    { 0x081A52A0u, 0x18, "frame-loop CRITICAL_SECTION (0x4FE9F0)" },
    /* The main lock, referenced from 13 sites (Com_Init, Com_Init_Try_Block,
     * Com_Frame).  Same dump-residue problem: LockCount=-1 and a foreign
     * OwningThread, so the first EnterCriticalSection after Com_Init returns
     * blocks forever. */
    { 0x081A55A0u, 0x18, "main engine CRITICAL_SECTION (0x4FDA9D)" },
    /* CRT invalid-parameter handler chain.  0xC3F4A4 decodes this pointer and,
     * if non-null, jumps to it; the dump left a value from the dumping process
     * there, so the engine jumped to garbage.  Empty means "no custom handler",
     * which is what a fresh process has. */
    { 0x019692CCu, 4, "CRT invalid-parameter handler (0xC3F4A4)" },
    /* Render-device object.  0x4F69E6 dereferences it and, when non-zero,
     * waits forever on the render thread's event (0x4F6A0C).  A dedicated
     * server has no device; leaving the pointer set deadlocks Com_Init. */
    { 0x081A9774u, 4, "render device object (0x4F69E6)" },
    /* The same object's "renderer running" flag at +0xC.  In the dump it is 1,
     * so Com_Init enters an unbounded WaitForSingleObject for a render thread
     * that a dedicated server never runs. */
    { 0x080F9E88u, 4, "renderer running flag (0x4F69EB)" },
    /* dvar registry cursor.  The dump holds -1, so the first registration in
     * Com_Init indexes 0x3306994 with 0xFFFFFFFF and walks off the table. */
    { 0x03306910u, 4, "dvar registry cursor (0x4F39E0)" },
    /* fileSysCheck.cfg entry list head.  The dump holds 0x377DBC0, a heap
     * pointer from the dumping process; 0x4F59F0 walks it and faults. */
    { 0x082C9B84u, 4, "fileSysCheck list head (0x4F59F0)" },
    /* TP3-XOR-encoded subsystem pointer.  0x60C5E3 reads it, 0x60C5F3 decodes
     * with 0xD362501F; the dump value decodes to 0x1CC330B0, outside the image,
     * and 0x60C5FA dereferences it at +0x100260.  Zero means "not present",
     * which is what 0x60C5F1 tests for.  NOTE: the localisation lookup
     * (0x5BF306) also tests this, so OL_EXP=keeptp3 leaves it alone. */
    { 0x0331C0C8u, 4, "TP3-encoded subsystem pointer (0x60C5FA)" },
    /* File-I/O completion event.  0x66A8BC waits on this handle with a zero
     * timeout; the dump left 0x2ADC, a handle that does not exist here, so
     * every read times out and 0x66A8D4 reports "1161".  NULL is the
     * "no event yet" state the wait path expects. */
    { 0x07795818u, 4, "file I/O completion event (0x66A8BC)" },
    /* Filesystem interface object.  0x65AB80 loads it and 0x65AB86 does
     * `mov edx,[ecx]` on the vtable; the dump value 0x2D6B6DF0 is a heap
     * pointer from the dumping process, so the call faults.  NULL means "no
     * filesystem yet", which the caller's later checks handle. */
    { 0x0779570Cu, 4, "filesystem interface (0x65AB86)" },
    /* Singleton interface slot and its state word.  The state word's bit 6 is
     * what gates the vtable calls at 0xFE6E1/0xFE8D1; in the dump it is set,
     * so the engine walks a vtable that belonged to the dumping process and
     * 0xCA6207 ends up reading through a garbage pointer.  A fresh process
     * starts with the slot empty and the state word zero, which makes those
     * sites take their "not initialised" branch. */
    { 0x00E69740u, 4, "singleton interface pointer (0xFE8CB)" },
    { 0x00E69744u, 4, "singleton interface state (bit 6 gates 0xFE8D1)" },
    { 0x00E69748u, 4, "singleton interface argument (0xFE8C5)" },
    /* Renderer-up flag.  The dump captured it as 1 (the only writer is
     * 0xBE6951, inside the real renderer bring-up, which a dedicated server
     * never reaches).  Both render barriers -- 0x7EC980 and 0x7EC9B0 -- test
     * this byte first and, when set, spin on a "wait renderer" tag with
     * Sleep(1) until a render thread advances a counter that will never move.
     * The path is reached from ordinary file reads (0x49D3B0 -> ... ->
     * 0x7EC9B0), so the first cfg load deadlocks the main thread.  Zero means
     * "no renderer", which is the truth here and makes both barriers return. */
    { 0x10BA350u, 4, "renderer-up flag (0x7EC980 / 0x7EC9B0 wait renderer)" },
    /* D3D9 device global + backend copy.  The live-process snapshot left the
     * real IDirect3DDevice9 pointer 0x13D992C0 (outside the image) baked into
     * section 2 at 0x11C0E8C, and 0xBF8D10 copies it into backend object
     * 0x1941DE0+0x90 = 0x1941E70.  Because 0xBE68F2 `cmp [0x11C0E8C],0; sete bl`
     * sees a NON-zero device it SKIPS creating a fresh one (0xBE6905), so the
     * default-material bind ($white -> texture stage 0 at 0xBF8CEF -> 0xC1B1C0
     * device->SetTexture) dereferences the stale pointer and faults at 0xC1B1E4.
     * Zero both so 0xBE68E0 takes the device-creation branch. */
    { 0x011C0E8Cu, 4, "D3D9 device global (baked snapshot ptr 0x13D992C0)" },
    { 0x01941E70u, 4, "D3D backend+0x90 device copy (0xBF8D38)" },
    /* Direct3D9Ex factory global, also a baked snapshot pointer (0x14FAEFE0).
     * 0xBE4964 loads it and, if nonzero, SKIPS allocating a fresh wrapper and
     * dereferences the stale factory vtable -> fault at 0xBE498D.  Zero it (and
     * the adjacent factory-state byte) so 0xBE6370 creates a real factory. */
    { 0x011C0E88u, 4, "Direct3D9Ex factory global (baked ptr 0x14FAEFE0)" },
    { 0x011C0E84u, 4, "Direct3D factory/device state flag (0xBE6910 / 0xBE6791)" },
    /* Renderer teardown globals that the snapshot froze onto the dumping
     * process's heap objects: 0xBEF860 releases [0x11C3BA4] (baked 0x13D63420)
     * via vtable+4 and 0x756693 releases [0x11C3BB8] via vtable+8.  Both fault
     * because the baked pointers are unmapped in this process. */
    { 0x011C3BA4u, 4, "renderer teardown object A (baked ptr 0x13D63420)" },
    { 0x011C3BB8u, 4, "renderer teardown object B (baked snapshot ptr)" },
    /* 0xBDFF50: `eax=[0x11C3BC4]; if (eax) { ecx=[eax]; ... call [ecx+0x18] }`.
     * The frame path stored a small non-pointer value (0x90040) here at runtime;
     * zeroing selects the designed "no renderer object" early return. */
    { 0x011C3BC4u, 4, "renderer object C (0xBDFF50; runtime writes non-pointer)" },
    /* Texture/surface object used by 0xBF5170, frozen as a dumping-process heap
     * pointer 0x14F111A0 (that VA occurs exactly once in the image, here). */
    { 0x011D4014u, 4, "renderer texture/surface object (baked ptr 0x14F111A0)" },
    /* Window/message manager singleton; the snapshot baked 0x2ACEF000 whose
     * first dword is not a vtable.  0x5F15D2 has an explicit NULL branch, so
     * zeroing it lets the WndProc return the designed "no manager" result. */
    { 0x0C77BB98u, 4, "window/message manager singleton (baked ptr 0x2ACEF000)" },
    /* Render-context singleton used by the 0xC070C0 draw entry; the snapshot
     * baked 0x150379A0 whose first dword is a null vtable.  The entry has an
     * explicit `test esi,esi; je return 0` path, so NULL is the designed
     * "no render context" result. */
    { 0x019689C4u, 4, "render-context singleton (baked ptr 0x150379A0)" },
    /* Zone-load mode.  The dump captured it as 1.  0x49ED86 and 0x4A0359
     * switch on it: 1 selects the async loader (0x776FA0), which builds
     * "client_shipRetail\<language>\" + name + ".ff"; 0 selects the plain
     * loader (0x776F00), which builds base + "\" + name + ".ff".  The retail
     * install keeps every zone directly in main\ with no language subdirectory
     * (main\code_pre_gfx_mp.ff), so mode 1 asks for a file that does not
     * exist and Sys_Error reports 无法找到'code_pre_gfx_mp'文件.  A dedicated
     * server has no reason to take the language-split path. */
    { 0x0E56FE0u, 4, "zone-load mode (0x49ED86: 1 = async/localized)" },
    /* IFS work-request table bookkeeping.  0x827F738 is the highest used index
     * into the request-pointer array at 0x1988B50.  The dump froze it at 0x46F
     * and left the table full of the dumping process's heap pointers
     * (table[2]=0x029D47E4, table[3]=0x029D5800).  The completion pass 0x42F240
     * walks 1..count and 0x42ED80 faults on a stale entry reading [esi+0x800]
     * (eax=0x029D47E4, ecx=0x6CD7B55E) while loading the first renderer shader.
     * A fresh process starts at 0 and fills table[1..] as requests arrive
     * (0x42F1E9: ++count; table[count] = request). */
    { 0x0827F738u, 4, "IFS work-request count (0x42F1E9 / 0x42F240 dump residue 0x46F)" },
    /* Cached "session/party manager" object pointer.  0x643300 returns it
     * without rebuilding when non-zero:
     *   mov eax,[0xE85C68] / test eax,eax / jne done
     * so a dumped value short-circuits the whole construction path.  The dump
     * holds 0x3A79C038, a heap pointer from the dumping process; 0x621363 does
     * `mov ecx,eax / call 0xBAE830`, and 0xBAE983 -> 0xC74510 does
     * `mov eax,[ecx]` on it -> access violation at 0xC74510 with
     * eax == ecx == 0x3A79C038.  Zero makes 0x643300 allocate and construct a
     * fresh object (0xB74220 / 0xBAD1A0), which is what a fresh process does. */
    { 0x0E85C68u, 4, "cached session/party manager (0x643300 -> 0xC74510)" },
    /* The arena/allocator bookkeeping this same subsystem uses.  All of it is
     * dump-residue:
     *   0xE85C2C = 0x3AB10C10  object cache for 0x655020 (see below)
     *   0xE85C30 = 0x38BDEFB0  previous-item pointer
     *   0xE85C34 = 0x3B008EBC  list head; 0xB78761 does `mov [eax+0xC],esi`
     *                          on it and faults
     *   0xE85C38 = 0x26F6A8 / 0xE85C3C = 0x3CAC   live tallies
     * A fresh process has this whole region zeroed until the allocator
     * initialises itself, so clear 0xE85C2C..0xE85C3F in one go. */
    { 0x0E85C2Cu, 0x14, "arena object cache + list head + counters (0x655020 / 0xB78761)" },
    { 0x0E85C50u, 0x10, "arena counters (0xE85C5C tally)" },
    { 0x0E85C70u, 0x10, "arena counters (0xE85C78 tally)" },
    /* Cached HMODULE for TenProxy.dll.  0x63E750 is
     *   mov eax,[0x82E157C] / test eax,eax / jne skip_load
     *   ... LoadLibraryA("TenProxy.dll") ...
     *   mov [0x82E157C],eax
     *   GetProcAddress(h,"Invoke") -> [0x82E1580]
     * The dump holds 0x128E0000, a module handle from the dumping process, so
     * the loader is skipped and GetProcAddress runs against a dead handle,
     * leaving 0x82E1580 NULL.  0x641600 then does `mov ecx,[0x82E1580]` and
     * `mov eax,[ecx]` -> access violation at 0x64163D with eax=ecx=0.
     * Zeroing makes the engine actually load the DLL (it is present in the
     * game root) and obtain the real Invoke export. */
    { 0x082E157Cu, 4, "cached HMODULE TenProxy.dll (0x63E750 -> 0x64163D)" },
    { 0x082E1580u, 4, "TenProxy Invoke interface pointer (0x64163D)" },
    /* Second intrusive list, same dump-residue class as 0xE85C2C above.
     * 0x4AA0A0(entry, node) links `node` into the list rooted at 0x8536F64:
     *   mov esi,[0x8536F64] / test esi,esi / je append_to_tail
     *   mov [eax+4],esi / mov ecx,[esi+8] / mov [eax+8],ecx
     * The dump holds 0x3AAD52C0 there (with 0x3AAD4FF0 at +4 and 0x3 at +8),
     * heap pointers from the dumping process, so `mov ecx,[esi+8]` faults at
     * 0x4AA0C3 with esi == 0x3AAD52C0.  Zeroing 0x8536F60..0x8536F6F makes the
     * list start empty, exactly as in a fresh process. */
    { 0x08536F60u, 0x10, "second intrusive list head/tail/count (0x4AA0A0 -> 0x4AA0C3)" },
    /* Resource-system state.  0x5BEB50(index) only touches the obfuscated table
     * pointer when `0 < [0x3381398]`:
     *   mov eax,[0x3381398] / cmp [ebp+8],eax / jge skip
     *   mov esi,[0x76638F4] / xor esi,0x6891D1C7 / mov eax,[esi+0xA8F8]
     * The dump holds 0x3381398 = 1 with 0x76638F4 = 0x74BED867, which decodes
     * (xor 0x6891D1C7) to 0x1C2F09A0, a heap address from the dumping process
     * that is unmapped here, so the load faults at 0x5BEB84.  A fresh process
     * has the count at 0 and the table pointer NULL; the loader only fills both
     * together (0x5C8AB6 / 0x5C8ABB). */
    { 0x03381398u, 4, "resource table count (0x5BEB60 gate)" },
    { 0x076638F4u, 4, "resource table pointer, XOR 0x6891D1C7 (0x5BEB84)" },
    /* Dvar-registry object pointer.
     *   Com_Init 0x4FD0C3:  mov edx,[0x33E69D0]
     *                        cmp [edx+0xC],0
     *                        je  skip
     *                        call 0x4FC0E0        ; acts on the object
     * The object is only *created* later, at 0x4FC7FA (inside 0x4FC330, which
     * Com_Init calls at 0x4FD806).  The dumped image already holds
     * 0x80FA9C4 -- a pointer into the dumping process's registry whose
     * [+0xC] is non-zero, so the check passes and the engine calls into a
     * record that is really a dvar_t: [0x80FA9C4] == 0x00DBD668 == "2939"
     * (a dvar name string), and the indirect call leaves the image entirely
     * (observed eip 0xEB8E53C, outside SizeOfImage).  Zero makes Com_Init
     * take the "not created yet" branch, which is what a fresh process does. */
    { 0x033E69D0u, 4, "dvar registry object (Com_Init 0x4FD0C5, set at 0x4FC7FA)" },
    /* Config-file object used by 0x4FB1D0 (called from Com_Init -> 0x4FB600 ->
     * 0x4FB2E0 -> 0x4FB1D0) to look up "r_displayMode":
     *   mov ecx,[0x33E9998] / mov edx,[ecx+0xC] / call 0x4F4630 ...
     * The image already holds 0x80FB804, a record from the dumping process
     * whose [0] is 0x00DBD0DC ("1749") and whose fields are stale pointers.
     * The object is really created later, at 0x4F6546.  Same dump-residue
     * class as the registry pointer above. */
    { 0x033E9998u, 4, "config-file object (0x4FB1D0, set at 0x4F6546)" },
    /* Sys_InitWorker / fiber-sync arrays (16 thread slots * 4 bytes).  The dump
     * froze stale fiber pointers (0x7887000/0x7886FC0), bitmasks (0x7886DE0),
     * worker targets (0x7886BC8/0x7886E20), and event handles (0x7886EF0 e.g.
     * slot 1 = 0x910).  Because the render thread (slot 1, 0xBE23F0) is idled
     * headless, leaving slot 1 non-zero causes Sys_SwitchToWorker(1) (0x67C170
     * at 0xBE68EA) to switch to fiber 0 and spin forever on WaitForSingleObject
     * (0x67C34D) with dead handle 0x910.  Zeroing lets 0x67C1C5 return cleanly
     * while active threads (slot 0 main, slot 2 IFS) re-init their own slots. */
    { 0x07886BC8u, 0x40, "fiber switch-target table (0x67C1FB)" },
    { 0x07886DE0u, 0x40, "fiber wake-bitmask table (0x67C0E1 / 0x67C320)" },
    { 0x07886E20u, 0x40, "fiber idle-callback table (0x67C495 / 0x67C5A9)" },
    { 0x07886EF0u, 0x40, "fiber wait-event handle table (0x67C4CF / 0x67C5E6)" },
    { 0x07886FC0u, 0x40, "fiber worker-fiber handle table (0x67C4AA / 0x67C5C2)" },
    { 0x07887000u, 0x40, "fiber thread-fiber handle table (0x67C4BD / 0x67C5D7)" },
    /* Static 21-entry render-target GfxImage array (0x011C4218..0x011C465C,
     * 0x15 * 0x34 = 0x444 bytes).  The snapshot baked stale IDirect3DTexture9*
     * pointers (e.g. 0x13D22B00 at 0x011C43B8), which fault in Image_GetSurface
     * (0xBE7A16) if not overwritten before use. */
    { 0x011C4218u, 0x444, "static render-target GfxImage table (0xBE6DC0 / 0xBE7A16)" },
    /* Active sound-channel asset pointers inside 0x08278978..0x0827AC40
     * (stride 0xA8, [0]/[4] walked by 0x81AA60 / 0x81AAD0 during DB sync).
     * Channels 0, 1, 2, and 45 held stale dump heap pointers (0x84CB4170,
     * 0x84CB5664, 0x84CB56D0, 0x6CDADD9C) that fault at 0x81AA99. */
    { 0x08278978u, 8, "sound channel [0] asset ptrs (0x81AA99)" },
    { 0x08278A20u, 8, "sound channel [1] asset ptrs (0x81AA99)" },
    { 0x08278AC8u, 8, "sound channel [2] asset ptrs (0x81AA99)" },
    { 0x0827A700u, 8, "sound channel [45] asset ptrs (0x81AA99)" },
    /* Com_InitDObj tables: the dump captured one active DObj (index 3 at
     * 0x07855720[0] -> 0x077E99A8 holding stale heap ptr 0x1C14A540) and
     * initialized flag 0x077E7F18=3.  Com_StartHunkUsers -> 0x49FD80 ->
     * 0x66BFF0 walks 0x07855720 and faults at 0x781C27 on slot 3. */
    { 0x077E7F18u, 4, "DObj init flag (0x66BFE5)" },
    { 0x077E7F20u, 0x1000u, "client DObj index table (0x66BFD3 / 0x66C01F)" },
    { 0x077E8F20u, 0x800u, "DObj used bitmap (0x66BFA7)" },
    { 0x07855720u, 0x1004u, "DObj entity map (0x66BFB8 / 0x66BFF1)" },
    { 0x077E99A8u, 0xD8u, "baked DObj slot 3 (0x781C27)" },
    /* Active FX queue from the live dump (12 items: 0x03000C74=0xC,
     * 0x03001524=0xC, 0x0300149C=1) pointing to stale FXDefs like
     * 0x1DEB4340 at 0x02978A8C+0x1C that fault at 0x4DD249 during
     * Com_StartHunkUsers -> 0x49FD80 -> 0x4E1730. */
    { 0x03000C70u, 8, "FX queue head/tail cursors (0x4E1796)" },
    { 0x0300149Cu, 4, "FX update pending flag (0x4E1875)" },
    { 0x03001524u, 4, "active FX slot count (0x4E174A / 0x4E185E)" },
};

/* Optional overrides for experiments (see OL_EXP env var). */
static int exp_enabled(const char *name)
{
    const char *v = getenv("OL_EXP");
    if (!v) return 0;
    while (*v) {
        const char *a = v, *b = name;
        while (*a && *a != ',' && *b && *a == *b) { ++a; ++b; }
        if (!*b && (!*a || *a == ',')) return 1;
        while (*a && *a != ',') ++a;
        if (*a && *a != ',') ++a;
        if (*a == ',') v = a + 1;
        else break;
    }
    return 0;
}

/* Globals that must hold *this* process's values rather than the dump's. */
typedef struct SeedDword { uint32_t va; uint32_t value; const char *why; } SeedDword;

int ol_engine_env_prepare(void)
{
    DWORD old = 0;
    size_t i;
    volatile uint8_t *flag = (volatile uint8_t *)(uintptr_t)VA_LAUNCHER_SRC_TGP;
    {
        char cwd[MAX_PATH];
        wchar_t wcwd[MAX_PATH];
        GetCurrentDirectoryA(MAX_PATH, cwd);
        GetCurrentDirectoryW(MAX_PATH, wcwd);
        printf("[boot] cwdA = %s\n", cwd);
        wprintf(L"[boot] cwdW = %s\n", wcwd);
        printf("[boot] localization.txt attrs = %#lx\n",
               GetFileAttributesA("localization.txt"));
    }
    /* Experiment: leave the IFS tables as the dump left them. */
    if (exp_enabled("keepifs")) {
        printf("[boot] OL_EXP=keepifs: IFS tables left untouched\n");
        goto ifs_done;
    }
    {
        /* IFS bucket/entry tables carry slot numbers from the dumping process;
         * the lookup then walks past the entry table and faults.  A fresh
         * process has them empty, so empty them here. */
        static const struct { uint32_t va; uint32_t len; const char *why; } ifs[] = {
            { 0x01E2D338u, 0x1D4C0u * 4u,  "IFS bucket table" },
            { 0x0239B120u, 0x1D4C0u * 28u, "IFS entry table"  },
        };
        size_t k;
        for (k = 0; k < sizeof(ifs) / sizeof(ifs[0]); ++k) {
            DWORD o2 = 0;
            if (VirtualProtect((LPVOID)(uintptr_t)ifs[k].va, ifs[k].len, PAGE_READWRITE, &o2)) {
                memset((void *)(uintptr_t)ifs[k].va, 0, ifs[k].len);
                VirtualProtect((LPVOID)(uintptr_t)ifs[k].va, ifs[k].len, o2, &o2);
                printf("[boot] zeroed %s (%#x bytes @ %#x)\n",
                       ifs[k].why, (unsigned)ifs[k].len, (unsigned)ifs[k].va);
            } else {
                printf("[boot] WARN: cannot zero %s @ %#x: %lu\n",
                       ifs[k].why, (unsigned)ifs[k].va, GetLastError());
            }
        }
        /* The baked asset DB is a LIVE-PROCESS SNAPSHOT: the 28-byte entry's
         * +0x08 asset-header pointer is an in-image VA, but the type-0x0A
         * material NAME fields (header +0x30) point into the dumping process,
         * e.g. $white header 0x28978D0 +0x30 = 0x7C6CFBC8 (outside the image).
         * After zeroing the table we bootstrap ONE synthetic record for
         * "$white": the engine's own fallback (0x49CC70) clones any missing
         * type-0x0A asset from this "$white" entry, so repairing just this one
         * lets all 10 default materials materialise.  hash("$white",0x0A)=75759. */
        {
            uint32_t *bucket = (uint32_t *)(uintptr_t)0x01E2D338u;
            uint8_t  *ent    = (uint8_t  *)(uintptr_t)(0x0239B120u + 53412u * 28u);
            uint32_t *hdr    = (uint32_t *)(uintptr_t)0x028978D0u;
            volatile uint32_t hash = 0xFFFFFFFFu;
            DWORD o3 = 0;
            /* Ask the engine's own hash (0x49C870) for ("$white", type 0x0A) so
             * the bucket index is exact (hand-replicating the tolower/backslash
             * rules is error-prone).  The function takes eax=type, ecx=name and
             * is a pure leaf; force its locale table flag to 0 for the ASCII path. */
            *(volatile uint32_t *)(uintptr_t)0x01969310u = 0;
            __asm {
                mov eax, 0x0A
                mov ecx, 0x00DB62FC
                mov edx, 0x0049C870
                call edx
                mov hash, eax
            }
            if (hash >= 0x1D4C0u) hash = 75759u;   /* fallback: earlier estimate */
            if (VirtualProtect(bucket, 0x75300u, PAGE_READWRITE, &o3) &&
                VirtualProtect((void *)(uintptr_t)0x0239B120u, 0x1D4C0u * 28u, PAGE_READWRITE, &o3) &&
                VirtualProtect(hdr, 0x40, PAGE_READWRITE, &o3)) {
                bucket[hash] = 53412u;                  /* bucket head -> our entry */
                memset(ent, 0, 28);
                *(uint32_t *)(ent + 0x00) = 0x0Au;       /* type = material */
                *(uint32_t *)(ent + 0x08) = 0x028978D0u; /* in-image asset header */
                *(uint32_t *)(ent + 0x14) = 0u;          /* bucket chain end */
                *(uint32_t *)(ent + 0x18) = 0u;          /* alias chain end */
                hdr[0x2c / 4] = 0u;                      /* was out-of-image */
                hdr[0x30 / 4] = 0x00DB62FCu;             /* name -> baked "$white" */
                printf("[boot] assetDB: bootstrapped $white (engine bucket %u -> entry 53412)\n",
                       (unsigned)hash);
            } else {
                printf("[boot] WARN: assetDB bootstrap could not write (err=%lu)\n",
                       GetLastError());
            }
        }
    }
ifs_done:
    for (i = 0; i < sizeof(kZeroRanges) / sizeof(kZeroRanges[0]); ++i) {
        uint32_t va = kZeroRanges[i].va;
        uint32_t len = kZeroRanges[i].len;
        if (va == 0x0331C0C8u && exp_enabled("keeptp3")) {
            printf("[boot] OL_EXP=keeptp3: leaving %#x alone\n", (unsigned)va);
            continue;
        }
        if (va == 0x082C9B84u && exp_enabled("keepfsc")) {
            printf("[boot] OL_EXP=keepfsc: leaving %#x alone\n", (unsigned)va);
            continue;
        }
        if (VirtualProtect((LPVOID)(uintptr_t)va, len, PAGE_READWRITE, &old)) {
            memset((void *)(uintptr_t)va, 0, len);
            VirtualProtect((LPVOID)(uintptr_t)va, len, old, &old);
            printf("[boot] zeroed %#x (%u bytes): %s\n",
                   (unsigned)va, (unsigned)len, kZeroRanges[i].why);
        } else {
            printf("[boot] WARN cannot zero %#x: %lu\n", (unsigned)va, GetLastError());
        }
    }
    if (VirtualProtect((LPVOID)(uintptr_t)VA_LAUNCHER_SRC_TGP, 4, PAGE_READWRITE, &old)) {
        *flag = 1;
        VirtualProtect((LPVOID)(uintptr_t)VA_LAUNCHER_SRC_TGP, 4, old, &old);
        printf("[boot] launcher flag 0x849413B = 1 (emulating -src=tgp)\n");
    } else {
        printf("[boot] FATAL: cannot write launcher flag 0x849413B: %lu\n", GetLastError());
        return 1;
    }
    /* Main-thread identity.  Several engine entry points compare
     * GetCurrentThreadId() against these globals and take an early-return or
     * wrong-buffer path when they differ (0x437A91, 0x4F319F, and the
     * localisation picker at 0x77B104).  The dump holds the dumping process's
     * tids, so seed the whole slot array with ours; slots the engine fills in
     * later simply overwrite them. */
    {
        uint32_t tid = GetCurrentThreadId();
        uint32_t k;
        static const uint32_t slots[] = {
            0x07886E68u, 0x07886E6Cu, 0x07886E94u, 0x07886E9Cu,
        };
        if (exp_enabled("nothreadseed")) {
            printf("[boot] OL_EXP=nothreadseed: thread slots left alone\n");
            return 0;
        }
        for (k = 0; k < sizeof(slots) / sizeof(slots[0]); ++k) {
            uint32_t va = slots[k];
            uint32_t was = *(volatile uint32_t *)(uintptr_t)va;
            if (VirtualProtect((LPVOID)(uintptr_t)va, 4, PAGE_READWRITE, &old)) {
                *(volatile uint32_t *)(uintptr_t)va = tid;
                VirtualProtect((LPVOID)(uintptr_t)va, 4, old, &old);
                printf("[boot] thread slot %#x: %#x -> %#x\n",
                       (unsigned)va, (unsigned)was, (unsigned)tid);
            } else {
                printf("[boot] WARN: cannot write thread slot %#x: %lu\n",
                       (unsigned)va, GetLastError());
            }
        }
    }
    return 0;
}

/* Section 2 is RW in the PE header but the TP3 runtime executes code from it
 * (JIT/VM pages).  The Windows image loader maps RW image pages non-executable,
 * so make the whole section executable ourselves. */
int ol_engine_make_executable(void)
{
    DWORD old = 0;
    if (!VirtualProtect((LPVOID)(uintptr_t)VA_SEC2_BEGIN, SEC2_SIZE,
                        PAGE_EXECUTE_READWRITE, &old)) {
        printf("[boot] FATAL: cannot make sec2 executable: %lu\n", GetLastError());
        return 1;
    }
    printf("[boot] sec2 (%#x bytes @ %#x) -> PAGE_EXECUTE_READWRITE\n",
           (unsigned)SEC2_SIZE, (unsigned)VA_SEC2_BEGIN);
    return 0;
}

/* Asset base path.
 *
 * Every zone load builds its filename from the buffer at 0xE609930:
 *   0x49ED40  snprintf(name, "%s.ff")            -> "code_pre_gfx_mp.ff"
 *   0x4A02F0  snprintf(path, "%s%c%s%s.ff",
 *                      base, '\\', prefix, name)  -> "main\code_pre_gfx_mp.ff"
 * and 0x776F00 / 0x4A02F0 fill the buffer with "." when it is empty.  The
 * dumped image has it empty, so the engine looks for the zone in the current
 * directory; the retail layout keeps all 33 .ff packages in main\.  Point the
 * buffer at "main" so every zone resolves to the file that actually exists.
 * (Set OL_EXP=keepbasepath to leave it alone.) */
#define VA_ASSET_BASE_PATH 0x0E609930u
int ol_engine_set_asset_path(void)
{
    DWORD old = 0;
    const char *want = getenv("OL_ASSET_DIR");
    size_t n;
    if (!want || !*want) want = "main";
    if (exp_enabled("keepbasepath")) {
        printf("[boot] OL_EXP=keepbasepath: asset base path left alone\n");
        return 0;
    }
    n = strlen(want);
    if (n == 0 || n > 250) {
        printf("[boot] FATAL: asset dir name too long\n");
        return 1;
    }
    if (!VirtualProtect((LPVOID)(uintptr_t)VA_ASSET_BASE_PATH, 256, PAGE_READWRITE, &old)) {
        printf("[boot] FATAL: cannot write asset base path: %lu\n", GetLastError());
        return 1;
    }
    memcpy((void *)(uintptr_t)VA_ASSET_BASE_PATH, want, n + 1);
    VirtualProtect((LPVOID)(uintptr_t)VA_ASSET_BASE_PATH, 256, old, &old);
    printf("[boot] asset base path %#x = \"%s\"\n", (unsigned)VA_ASSET_BASE_PATH, want);
    return 0;
}

/* Zone path prefix.
 *
 * 0x77B3B0(zone_name) returns the directory prefix every zone path is built
 * from:
 *   0x776F00  sprintf(buf, "%s\\%s%s",   base, prefix, name_and_ext)
 *   0x4A02F0  sprintf(buf, "%s%c%s%s.ff", base, '\\', prefix, name)
 * It formats "client_shipRetail\<language>\" (0xDDB3F0 "%s\\%s\\", filled
 * with "client_shipRetail" and language_table[0x7ACE410->+0xC]; this build
 * selects index 11 = "chinese").
 *
 * This install is flattened: all 33 .ff packages sit directly in main\, and
 * there is no client_shipRetail or language directory anywhere under the game
 * root.  With the prefix in place every zone resolves to
 * main\client_shipRetail\chinese\<name>.ff, which does not exist, and the
 * engine dies with 错误：无法找到'code_pre_gfx_mp'文件.
 *
 * Returning an empty prefix makes the path exactly main\<name>.ff, which is
 * where the files are.  (OL_EXP=keepprefix leaves the engine's own prefix.) */
#define VA_ZONE_PREFIX_FN 0x0037B3B0u
static const char kEmptyZonePrefix[] = "";
/* OL_IIPS_CACHE: if the zone is not present in main\ but was extracted to the
 * "zcache" directory (junction -> build\iips_cache), return "zcache\" so the
 * engine opens zcache\<name>.ff.  main\ always wins. */
static const char kIipsZonePrefix[] = "zcache\\";
static int g_boot_iips_cache = 0;
static const char *ol_boot_zone_prefix_for(const char *name)
{
    char path[260];
    if (!g_boot_iips_cache || !name || !*name) return kEmptyZonePrefix;
    snprintf(path, sizeof(path), "main\\%s.ff", name);
    if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) return kEmptyZonePrefix;
    snprintf(path, sizeof(path), "main\\zcache\\%s.ff", name);
    if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) return kIipsZonePrefix;
    return kEmptyZonePrefix;
}
static void __declspec(naked) ol_boot_zone_prefix_shim(void)
{
    __asm {
        push esi
        call ol_boot_zone_prefix_for
        add  esp, 4
        ret
    }
}
int ol_engine_flatten_zone_prefix(void)
{
    uint8_t *p = (uint8_t *)(uintptr_t)(ENGINE_BASE + VA_ZONE_PREFIX_FN);
    DWORD old = 0;
    if (exp_enabled("keepprefix")) {
        printf("[boot] OL_EXP=keepprefix: zone prefix left alone\n");
        return 0;
    }
    if (!(p[0] == 0x55 && p[1] == 0x8B && p[2] == 0xEC)) {
        printf("[boot] FATAL: zone prefix site unexpected (%02x %02x %02x)\n",
               p[0], p[1], p[2]);
        return 1;
    }
    if (!VirtualProtect(p, 8, PAGE_EXECUTE_READWRITE, &old)) {
        printf("[boot] FATAL: cannot patch zone prefix: %lu\n", GetLastError());
        return 1;
    }
    if (getenv("OL_IIPS_CACHE")) g_boot_iips_cache = 1;
    p[0] = 0xE9;                                      /* jmp shim */
    *(int32_t *)(p + 1) = (int32_t)((uintptr_t)&ol_boot_zone_prefix_shim -
                                    (uintptr_t)(p + 5));
    VirtualProtect(p, 8, old, &old);
    printf("[boot] zone prefix 0x%X -> shim (iips_cache=%d)\n",
           (unsigned)(ENGINE_BASE + VA_ZONE_PREFIX_FN), g_boot_iips_cache);
    return 0;
}

int ol_engine_boot(void)
{
    printf("[boot] engine base %#x -> WinMainCRTStartup RVA %#x\n",
           ENGINE_BASE, (unsigned)RVA_WINMAIN_CRT_STARTUP);
    if (ol_boot_static_check() != 0) return 10;
    ol_iat_static_check();
    if (ol_iat_bind_all() != 0) { printf("[boot] FATAL: IAT bind failed\n"); return 12; }
    if (ol_engine_env_prepare() != 0) return 14;
    if (ol_engine_make_executable() != 0) return 15;
    if (ol_engine_set_asset_path() != 0) return 16;
    if (ol_engine_flatten_zone_prefix() != 0) return 17;

    printf("[boot] handing control to engine CRT (this will run engine code)\n");
    ((fn_void_t)(uintptr_t)(ENGINE_BASE + RVA_WINMAIN_CRT_STARTUP))();
    return 13; /* unreachable: WinMain/exit owns the process */
}
