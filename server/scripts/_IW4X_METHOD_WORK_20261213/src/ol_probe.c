/*
 * ol_probe.c -- IAT null-stub probe.
 *
 * Binds every non-zero slot in the engine IAT block (VA 0xCA8000..0xCA8764)
 * to a generated stub:
 *
 *      push <slot_index>
 *      call ol_probe_log
 *      add  esp, 4
 *      xor  eax, eax
 *      ret
 *
 * Each call is logged (slot VA, engine return address) with WriteFile so the
 * data survives an expected crash.  Running the probe therefore produces the
 * real cold-start IAT dependency list: which slots the engine CRT / static
 * constructors actually call, and from where.
 *
 * This executes engine code.  It is a diagnostic, not a working server.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "ol_usercmd.h"
#include "ol_game.h"
#include "ol_equip.h"
#include "ol_weapondefs.h"
#include "ol_combat.h"
#include "ol_fire.h"
#include "ol_server.h"
#include "ol_snapshot.h"
#include "ol_nav.h"
#include "ol_gsc.h"
#include "ol_iw4x_addr.h"
#include "ol_net_host.h"
/* ol_bridge.h 已随桥移除（2026-12-12）。 */
/* 4 KB file-read scratch buffers live on the heap (one cached block per
 * slot): as .bss they pushed the merged tail past its 0x98000 ceiling. */
#define OL_SCRATCH_LEN 4096
static uint8_t *ol_scratch(int slot)
{
    static uint8_t *s_blk[4];
    if (!s_blk[slot])
        s_blk[slot] = (uint8_t *)VirtualAlloc(NULL, OL_SCRATCH_LEN,
                                              MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    return s_blk[slot];
}
#define ENGINE_BASE       0x00400000u
#define IAT_BEGIN         0x00CA8000u
#define IAT_END           0x00CA8764u   /* __xc_a starts at 0xCA8768 */
#define RVA_WINMAIN_CRT   0x008427DBu
#define STUB_STRIDE       32

int ol_boot_static_check(void);
int ol_iat_bind_all(void);
int ol_iat_bind_extra(const char *path);
int ol_engine_env_prepare(void);
int ol_engine_make_executable(void);

static HANDLE  g_log = INVALID_HANDLE_VALUE;
static unsigned g_calls = 0;
static unsigned g_distinct = 0;
/* Dependency tracking lives on the heap (6.5 KB) so the merged image keeps
 * its SizeOfImage headroom.  Initialized lazily from ol_probe_log. */
static uint32_t *g_seen_va = NULL, *g_seen_site = NULL, *g_seen_count = NULL;
static int g_diag_ready = 0;
static void ol_diag_init(void)
{
    uint8_t *p;
    if (g_diag_ready) return;
    p = (uint8_t *)VirtualAlloc(NULL, 1664u * 4u,
                                MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!p) return;
    g_seen_va = (uint32_t *)(void *)p;
    g_seen_site = g_seen_va + 512;
    g_seen_count = g_seen_va + 1024;
    g_diag_ready = 1;
}

/* ring of the most recent slot calls, dumped on fault */
static uint32_t g_ring_va[64];
static uint32_t g_ring_site[64];
static unsigned g_ring_n = 0;
static const unsigned kLogLimit = 400000;
static EXCEPTION_POINTERS *g_fault_ep = 0;
/* Deep copy of the first severe exception (record + context) for the main
 * thread's __except handler; the original EXCEPTION_POINTERS is only valid
 * inside the VEH call. */
static EXCEPTION_POINTERS g_fault_copy = { 0, 0 };
void *ol_null_upload_object(void);   /* ol_null_d3d9.c */
static volatile uint32_t g_first_fault_va = 0;
/* Per-frame entity pointer codec slot.  Site 0x61FAD0 calls
 *   fn = lea(gentity+0x18) ^ *(u32*)(gentity+0x1C) ^ [0xE60B38]
 * with (arg1=&gentity+0x20, arg2=local[3]).  The engine's default codec
 * (0x4016C0/0x401670) decodes the obfuscated client_t pointer triple stored at
 * gentity+0x20 into the local buffer; the caller then reads local[0] as a
 * client_t* ([eax+6] = entity number, [eax+0x9C] = float).  The host stub
 * writes its own client_t pointer so that path always has a valid object. */
static volatile unsigned g_think_calls = 0;
static volatile uint32_t g_think_cli = 0;
static volatile HANDLE g_zone_worker = 0;   /* IFS async-I/O worker (body 0x49F2E0) */

/* Optional watchdog: re-signal the engine's IFS events while SV_Map runs, to
 * test whether the post-zone hang is "requests queued but no wakeup". */
static DWORD WINAPI ol_poke_body(LPVOID p)
{
    (void)p;
    for (;;) {
        HANDLE e1 = (HANDLE)(uintptr_t)*(volatile uint32_t *)(uintptr_t)0x07886B9Cu;
        HANDLE e2 = (HANDLE)(uintptr_t)*(volatile uint32_t *)(uintptr_t)0x07887040u;
        if (e1) SetEvent(e1);
        if (e2) SetEvent(e2);
        Sleep(50);
    }
    return 0;
}
static void __cdecl ol_think_stub(uint32_t *in, uint32_t *out)
{
    (void)in;
    ++g_think_calls;
    if (out) {
        out[0] = g_think_cli;
        out[1] = 0;
        out[2] = 0;
    }
}
/* Force the BSP path handed to CM_LoadMap.  The 0x456510 map loader builds
 * "maps/mp/%s.d3dbsp" into world+0xAC from a local buffer that stays at the
 * UI default "mp_ui_viewer" in the headless host (the dvar read at
 * 0x456636/0x456674 does not overwrite it on this path).  The call site
 * 0x45680F is replaced with an E8 to this wrapper, which rewrites arg1 and
 * tail-calls the real CM_LoadMap 0x662D90 with ecx/args/return preserved. */
static int ol_ptr_readable(uint32_t p, uint32_t n);
static char g_cm_name[96] = "maps/mp/mp_firingrange.d3dbsp";
static void __cdecl ol_force_cm_name(char *buf)
{
    int i;
    for (i = 0; i < 0x3F && g_cm_name[i]; ++i) buf[i] = g_cm_name[i];
    buf[i] = 0;
}
/* OL_CMLOAD_DIAG: print the two CM_LoadMap path arguments as received.
 * CM_LoadMap(0x662D90) uses arg1 (level+0x1c) for the primary lookup and arg0
 * (level+0xac) for the fallback. */
static void __cdecl ol_cm_diag(const char *arg0, const char *arg1)
{
    char a0[64], a1[64];
    int i;
    for (i = 0; i < 63 && arg0 && arg0[i]; ++i) a0[i] = arg0[i];
    a0[i] = 0;
    for (i = 0; i < 63 && arg1 && arg1[i]; ++i) a1[i] = arg1[i];
    a1[i] = 0;
    printf("[cmdiag] arg0(level+0xac)='%s' arg1(level+0x1c)='%s'\n", a0, a1);
    /* Pre-copy view of the col_map_mp asset that CM_LoadMap's rep movsd
     * (0x662E1C main / 0x662E41-0x662E58 fallback) will copy into the
     * 0x77E1C00 block.  HANDOFF §12.70: on an A->B->A reload the asset's
     * +0x98 is already 0, so [0x77E1C98] ends up NULL.  Log both sides so a
     * later per-map +0x98 backfill can be verified against this line. */
    {
        typedef uint32_t (__cdecl *db_find_fn)(int, const char *, int);
        uint32_t cm = 0;
        if (arg1 && arg1[0])
            cm = ((db_find_fn)(uintptr_t)0x0049D3B0u)(0x0F, arg1, 0);
        if (!cm && arg0 && arg0[0])
            cm = ((db_find_fn)(uintptr_t)0x0049D3B0u)(0x0F, arg0, 0);
        printf("[cmdiag] col_map asset=%08X +0x98=%08X | blk[0x77E1C98]=%08X blk[0x77E1C58]=%08X\n",
               cm,
               (cm && ol_ptr_readable(cm, 0xA0)) ? *(volatile uint32_t *)(uintptr_t)(cm + 0x98) : 0xFFFFFFFFu,
               *(volatile uint32_t *)(uintptr_t)0x077E1C98u,
               *(volatile uint32_t *)(uintptr_t)0x077E1C58u);
        if (cm && ol_ptr_readable(cm, 4)) {
            uint32_t np = *(volatile uint32_t *)(uintptr_t)cm;
            char nm[64];
            int j = 0;
            if (np && ol_ptr_readable(np, 1))
                for (; j < 63 && ol_ptr_readable(np + j, 1) && ((const char *)(uintptr_t)np)[j]; ++j)
                    nm[j] = ((const char *)(uintptr_t)np)[j];
            nm[j] = 0;
            printf("[cmdiag] col_map asset+0 name_ptr=%08X name='%s'\n", np, nm);
        }
    }
    fflush(stdout);
}
static void __cdecl ol_cm_diag_if(const char *arg0, const char *arg1)
{
    if (getenv("OL_CMLOAD_DIAG")) ol_cm_diag(arg0, arg1);
}
/* The call site at 0x45680F pushes arg0 = level+0xac, then arg1 = level+0x1c.
 * After pushad (32 bytes) they are at [esp+36] and [esp+40]; the wrapper below
 * rewrites ARG0 (the fallback path) and leaves arg1 untouched. */
static void __declspec(naked) ol_cm_wrap(void)
{
    __asm {
        pushad
        mov  eax, dword ptr [esp + 36]   /* arg0 = level+0xac (fallback) */
        push eax
        call ol_force_cm_name
        add  esp, 4
        popad
        /* CM_LoadMap also receives `this` in ECX; a cdecl helper would clobber
         * it, so the diagnostic call is wrapped in pushad/popad as well. */
        pushad
        push dword ptr [esp + 40]        /* arg1 = level+0x1c (primary) */
        push dword ptr [esp + 40]        /* after the push: [esp+40] = arg0 */
        call ol_cm_diag_if
        add  esp, 8
        popad
        mov  eax, 0x00662D90
        jmp  eax
    }
}
/* CM_PointLeafnum 0x665980 takes the point pointer in EDI (not on the stack)
 * and returns the leaf index in EAX.  Naked shim for the host probes; the
 * point is passed through a file-scope cell because naked functions cannot
 * take parameters on this toolchain. */
static uint32_t g_cm_pt = 0;
#define OL_WORLD_VEC_LEN 0x400
static uint8_t *g_world_vec_p = NULL;
static uint8_t *ol_world_vec(void)
{
    if (!g_world_vec_p)
        g_world_vec_p = (uint8_t *)VirtualAlloc(NULL, OL_WORLD_VEC_LEN,
            MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    return g_world_vec_p;
}
#define g_world_vec (ol_world_vec())

/* Spawn points extracted from the real map entity lump at level+4.  The host
 * gametype uses these to (re)spawn players. */
typedef struct {
    float origin[3];
    float yaw;
    int   is_start;
} ol_spawn_t;
#define OL_SPAWNS_MAX 64
static ol_spawn_t *g_spawns_p = NULL;
#define g_spawns (g_spawns_p)
static int g_spawn_count = 0;
static ol_spawn_t *ol_spawns_ptr(int need)
{
    if (!g_spawns_p)
        g_spawns_p = (ol_spawn_t *)VirtualAlloc(NULL, OL_SPAWNS_MAX * sizeof(ol_spawn_t),
            MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    (void)need;
    return g_spawns_p;
}

/* Diagnostic: count "classname" values that look like spawn points, to find
 * maps whose spawn classes are not info_player*.  Enabled by OL_SPAWN_CENSUS. */
static void ol_classname_census(const char *s, int len)
{
    struct { char name[48]; int count; } tbl[48];
    int n = 0, i = 0;
    static const char tag[] = "\"classname\"";
    while (i + (int)sizeof(tag) - 1 < len) {
        if (s[i] == '"' && !strncmp(s + i, tag, sizeof(tag) - 1)) {
            int j = i + (int)sizeof(tag) - 1;
            while (j < len && (s[j] == ' ' || s[j] == '\t' ||
                               s[j] == '\r' || s[j] == '\n')) j++;
            if (j < len && s[j] == '"') {
                char v[48];
                int k = 0, f = -1, t;
                j++;
                while (j < len && s[j] != '"' && k < 47) v[k++] = s[j++];
                v[k] = 0;
                for (t = 0; t < n; ++t)
                    if (!strcmp(tbl[t].name, v)) { f = t; break; }
                if (f < 0 && n < 48) {
                    strncpy(tbl[n].name, v, 47);
                    tbl[n].name[47] = 0;
                    tbl[n].count = 0;
                    f = n++;
                }
                if (f >= 0) tbl[f].count++;
                i = j;
                continue;
            }
        }
        i++;
    }
    for (i = 0; i < n; ++i) {
        if (strstr(tbl[i].name, "player") || strstr(tbl[i].name, "spawn") ||
            strstr(tbl[i].name, "dm_"))
            printf("[census] classname '%s' x%d\n", tbl[i].name, tbl[i].count);
    }
}

static int ol_is_spawn_class(const char *cls)
{
    if (!cls || !cls[0]) return 0;
    if (!strncmp(cls, "info_player", 11)) return 1;
    /* Multiplayer mode spawns: mp_dm_spawn, mp_tdm_spawn,
     * mp_tdm_spawn_axis_start, mp_dom_spawn_allies_start, ... */
    if (!strncmp(cls, "mp_", 3) && strstr(cls, "spawn")) return 1;
    return 0;
}

static int ol_entity_lump_spawns(const char *s, int len)
{
    int i = 0;
    char cls[64] = "";
    float org[3] = { 0, 0, 0 };
    float yaw = 0.0f;
    int have_org = 0, have_yaw = 0;
    g_spawn_count = 0;
    if (!ol_spawns_ptr(0)) return 0;
    while (i < len && g_spawn_count < OL_SPAWNS_MAX) {
        int c = (unsigned char)s[i];
        if (c == '{') {
            cls[0] = 0; have_org = 0; have_yaw = 0; i++;
            continue;
        }
        if (c == '}') {
            if (ol_is_spawn_class(cls) && have_org) {
                ol_spawn_t *sp = &g_spawns[g_spawn_count++];
                sp->origin[0] = org[0];
                sp->origin[1] = org[1];
                sp->origin[2] = org[2];
                sp->yaw = have_yaw ? yaw : 0.0f;
                sp->is_start = !strcmp(cls, "info_player_start");
            }
            cls[0] = 0; have_org = 0; have_yaw = 0; i++;
            continue;
        }
        if (c == '"') {
            char key[64];
            int kn = 0;
            i++;
            while (i < len && s[i] != '"' && kn < (int)sizeof(key) - 1) key[kn++] = s[i++];
            key[kn] = 0;
            if (i < len && s[i] == '"') i++;
            while (i < len && (s[i] == ' ' || s[i] == '\t')) i++;
            if (i < len && s[i] == '"') {
                char val[128];
                int vn = 0;
                i++;
                while (i < len && s[i] != '"' && vn < (int)sizeof(val) - 1) val[vn++] = s[i++];
                val[vn] = 0;
                if (i < len && s[i] == '"') i++;
                if (!strcmp(key, "classname")) {
                    strncpy(cls, val, sizeof(cls) - 1);
                    cls[sizeof(cls) - 1] = 0;
                } else if (!strcmp(key, "origin")) {
                    float x, y, z;
                    if (sscanf(val, "%f %f %f", &x, &y, &z) == 3) {
                        org[0] = x; org[1] = y; org[2] = z;
                        have_org = 1;
                    }
                } else if (!strcmp(key, "angles")) {
                    float a, b, c2;
                    if (sscanf(val, "%f %f %f", &a, &b, &c2) >= 2) {
                        yaw = b; have_yaw = 1;
                    }
                }
            }
            continue;
        }
        i++;
    }
    return g_spawn_count;
}

/* CM trace orchestration.  0x6690A0 dereferences the engine's per-thread TLS
 * object (fs:[0x2c] -> slot0 -> +0x10); the substituted idle thread has no
 * TLS there, so the trace must run on the main thread.  The idle thread posts
 * a request and the WinMain-loop copy mark (VA 0x77FA04 -> mark_probe_id)
 * executes it. */
static volatile int g_trace_req = 0;      /* 0 idle, 1 pending, 2 done */
static volatile int g_trace_hit[4];
static volatile float g_trace_frac = -1.0f;
static volatile float g_trace_n[3];
static volatile int g_trace_solid[3];
/* Public trace entry 0x46E780 is __usercall:
 *   6 stack args (trace*, start, clipHandle, brushmask, 0, 0)
 *   + ECX = const vec3* end, EDX = const float* minsmaxs[6].
 * Call through this naked thunk with 8 cdecl args; the thunk re-pushes the
 * first six and loads ECX/EDX from args 7/8 ([ebp+0x20]/[ebp+0x24]). */
static void __declspec(naked) ol_boxtrace8(void)
{
    __asm {
        push ebp
        mov  ebp, esp
        push dword ptr [ebp + 0x1C]
        push dword ptr [ebp + 0x18]
        push dword ptr [ebp + 0x14]
        push dword ptr [ebp + 0x10]
        push dword ptr [ebp + 0x0C]
        push dword ptr [ebp + 0x08]
        mov  ecx, dword ptr [ebp + 0x20]
        mov  edx, dword ptr [ebp + 0x24]
        mov  eax, 0x0046E780
        call eax
        add  esp, 0x18
        pop  ebp
        ret
    }
}
static void ol_run_trace(void)
{
    float st[3] = { 355.0f, 1371.0f, 32.0f };
    float en[3] = { 355.0f, 1371.0f, -64.0f };
    float sm0[6] = { 0, 0, 0, 0, 0, 0 };
    float smb[6] = { -15.0f, -15.0f, 0.0f, 15.0f, 15.0f, 72.0f };
    typedef int (__cdecl *bt_bool_fn)(int, void *, void *, void *, int, int);
    g_trace_hit[0] = ((bt_bool_fn)(uintptr_t)0x0046E740u)(
        0, st, en, sm0, 0, 0x02814011);
    g_trace_hit[1] = ((bt_bool_fn)(uintptr_t)0x0046E740u)(
        0, st, en, smb, 0, 0x02814011);
    {
        typedef void (__cdecl *bt_fn)(void *, void *, int, int, int, int,
                                      void *, void *);
        uint8_t tr[0x40];
        int i;
        for (i = 0; i < 0x40; ++i) tr[i] = 0;
        ((bt_fn)(uintptr_t)ol_boxtrace8)(tr, st, 0, 0x02814011, 0, 0, en, smb);
        g_trace_frac = *(float *)(void *)(tr + 0);
        g_trace_n[0] = *(float *)(void *)(tr + 4);
        g_trace_n[1] = *(float *)(void *)(tr + 8);
        g_trace_n[2] = *(float *)(void *)(tr + 0xC);
        g_trace_solid[0] = tr[0x24];
        g_trace_solid[1] = tr[0x25];
        g_trace_solid[2] = tr[0x26];
    }
}
static volatile int g_pmove_req = 0;
static volatile float g_pmove_from[3], g_pmove_to[3], g_pmove_vel[3];

/* Empirical probe: PMoveSingle builds the 3x3 movement basis at ebp-0x108 and
 * calls PM_WalkMove(pm, basis) at VA 0x41D0A7.  Replacing that call with a
 * logging wrapper shows exactly which basis the engine uses for a given
 * playerState/usercmd, i.e. which angle field actually steers wishdir. */
static volatile int g_basis_lines = 0;
static void __cdecl ol_log_basis(uint32_t pm, uint32_t basis)
{
    if (g_basis_lines >= 10) return;
    g_basis_lines++;
    {
        const float *b = (const float *)(uintptr_t)basis;
        uint32_t ps = *(volatile uint32_t *)(uintptr_t)pm;
        printf("[basis] f=(%.3f %.3f %.3f) r=(%.3f %.3f %.3f) u=(%.3f %.3f %.3f) "
               "mv=(%d %d) ps10=(%.2f %.2f %.2f) ps160=(%d %d %d) psABC=(%.2f %.2f %.2f)\n",
               b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8],
               (int)*(volatile int8_t *)(uintptr_t)(pm + 0x1E),
               (int)*(volatile int8_t *)(uintptr_t)(pm + 0x1F),
               ps ? (double)*(volatile float *)(uintptr_t)(ps + 0x10) : 0.0,
               ps ? (double)*(volatile float *)(uintptr_t)(ps + 0x14) : 0.0,
               ps ? (double)*(volatile float *)(uintptr_t)(ps + 0x18) : 0.0,
               ps ? *(volatile int32_t *)(uintptr_t)(ps + 0x160) : 0,
               ps ? *(volatile int32_t *)(uintptr_t)(ps + 0x164) : 0,
               ps ? *(volatile int32_t *)(uintptr_t)(ps + 0x168) : 0,
               ps ? (double)*(volatile float *)(uintptr_t)(ps + 0x30) : 0.0,
               ps ? (double)*(volatile float *)(uintptr_t)(ps + 0x34) : 0.0,
               ps ? (double)*(volatile float *)(uintptr_t)(ps + 0x38) : 0.0);
        if (ps) {
            printf("[basis2] ps15C=(%.2f %.2f %.2f %.2f) psB4=(%.2f %.2f %.2f) "
                   "pm8=(%d %d %d %d) t=%d\n",
                   (double)*(volatile float *)(uintptr_t)(ps + 0x15C),
                   (double)*(volatile float *)(uintptr_t)(ps + 0x160),
                   (double)*(volatile float *)(uintptr_t)(ps + 0x164),
                   (double)*(volatile float *)(uintptr_t)(ps + 0x168),
                   (double)*(volatile float *)(uintptr_t)(ps + 0xB4),
                   (double)*(volatile float *)(uintptr_t)(ps + 0xB8),
                   (double)*(volatile float *)(uintptr_t)(ps + 0xBC),
                   *(volatile int32_t *)(uintptr_t)(pm + 0x08),
                   *(volatile int32_t *)(uintptr_t)(pm + 0x0C),
                   *(volatile int32_t *)(uintptr_t)(pm + 0x10),
                   *(volatile int32_t *)(uintptr_t)(pm + 0x14),
                   *(volatile int32_t *)(uintptr_t)(pm + 0x04));
            fflush(stdout);
        }
    }
}
static void __declspec(naked) ol_walkmove_wrap(void)
{
    __asm {
        pushad
        push dword ptr [esp + 40]   /* arg2 = basis (esp+36 arg1, +40 arg2) */
        push dword ptr [esp + 40]   /* after first push arg1 is now at +40 */
        call ol_log_basis
        add  esp, 8
        popad
        mov  eax, 0x00415690
        jmp  eax
    }
}
static void ol_install_walkmove_probe(void)
{
    uint8_t *p = (uint8_t *)(uintptr_t)0x0041D0A7u;
    DWORD o = 0;
    if (p[0] == 0xE8 && p[1] == 0xE4 && p[2] == 0x85 && p[3] == 0xFF && p[4] == 0xFF &&
        VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &o)) {
        int32_t rel = (int32_t)((uintptr_t)&ol_walkmove_wrap - (uintptr_t)(p + 5));
        p[0] = 0xE8;
        *(int32_t *)(p + 1) = rel;
        VirtualProtect(p, 5, o, &o);
        printf("[basis] PM_WalkMove call 0x41D0A7 -> probe wrapper\n");
        fflush(stdout);
    }
}
static void __cdecl ol_av_stub(float *angles, float *out)
{
    static volatile int logged = 0;
    (void)angles;
    if (angles && logged < 6) {
        logged++;
        printf("[avstub] angles=(%.5f %.5f %.5f)\n",
               (double)angles[0], (double)angles[1], (double)angles[2]);
        fflush(stdout);
    }
    if (!out) return;
    /* Every decode site we inspected (PMoveSingle 0x41CBBC, PM_Friction
     * 0x414853, ...) only consumes individual bits of out[1] (shr 0x1c/1e/16
     * then &1) - the obfuscated pointer is NOT AngleVectors.  One of those
     * bits (bit 28) means "jump": when set PMoveSingle does
     * ps->velocity[2] = 81.413 and PM_Friction subtracts it.  The movement
     * basis is built separately by the real AngleVectors 0x767890 from the
     * float viewangles at ps+0x160.  Return a zero flag struct: not jumping.
     * (cmd jump/buttton handling can set bit 28 later.) */
    out[0] = 0.0f; out[1] = 0.0f; out[2] = 0.0f;
    if (getenv("OL_AV_FORWARD")) {
        double p = angles ? angles[0] * (3.14159265358979 / 180.0) : 0.0;
        double y = angles ? angles[1] * (3.14159265358979 / 180.0) : 0.0;
        out[0] = (float)(cos(p) * cos(y));
        out[1] = (float)(cos(p) * sin(y));
        out[2] = (float)(-sin(p));
    }
}
static float ol_wall_distance(uint32_t ps)
{
    typedef void (__cdecl *bt_fn)(void *, void *, int, int, int, int,
                                  void *, void *);
    float eye[3], dir[3], end[3], zero[6] = { 0, 0, 0, 0, 0, 0 };
    uint8_t tr[0x40];
    float pitch, yaw, vh;
    int k;
    for (k = 0; k < 0x40; ++k) tr[k] = 0;
    pitch = *(volatile float *)(uintptr_t)(ps + 0x160);
    yaw   = *(volatile float *)(uintptr_t)(ps + 0x164);
    vh    = *(volatile float *)(uintptr_t)(ps + 0x170);
    if (!(vh > 10.0f)) vh = 60.0f;
    eye[0] = *(volatile float *)(uintptr_t)(ps + 0x30);
    eye[1] = *(volatile float *)(uintptr_t)(ps + 0x34);
    eye[2] = *(volatile float *)(uintptr_t)(ps + 0x38) + vh;
    {
        double p = pitch * (3.14159265358979 / 180.0);
        double y = yaw * (3.14159265358979 / 180.0);
        dir[0] = (float)(cos(p) * cos(y));
        dir[1] = (float)(cos(p) * sin(y));
        dir[2] = (float)(-sin(p));
    }
    end[0] = eye[0] + dir[0] * 8192.0f;
    end[1] = eye[1] + dir[1] * 8192.0f;
    end[2] = eye[2] + dir[2] * 8192.0f;
    ((bt_fn)(uintptr_t)ol_boxtrace8)(tr, eye, 0, 0x02814011, 0, 0, end, zero);
    return *(float *)(void *)(tr + 0) * 8192.0f;
}
/* Floor height under (x,y,z) via a CM box sweep straight down (player AABB).
 * Returns the floor z, or z-4096 when nothing is hit. */
static int g_ground_hit = 1;   /* ol_ground_z 是否真正命中地面(0=该点下方无地板) */
static float ol_ground_z(float x, float y, float z)
{
    typedef void (__cdecl *bt_fn)(void *, void *, int, int, int, int,
                                  void *, void *);
    float start[3] = { x, y, z };
    float end[3] = { x, y, z - 4096.0f };
    float aabb[6] = { -15.0f, -15.0f, 0.0f, 15.0f, 15.0f, 72.0f };
    uint8_t tr[0x40];
    float frac;
    int k;
    for (k = 0; k < 0x40; ++k) tr[k] = 0;
    ((bt_fn)(uintptr_t)ol_boxtrace8)(tr, start, 0, 0x02814011, 0, 0, end, aabb);
    frac = *(float *)(void *)(tr + 0);
    if (!(frac < 1.0f)) { g_ground_hit = 0; return z - 4096.0f; }
    g_ground_hit = 1;
    return z - frac * 4096.0f;
}
static void ol_fire_shot(uint32_t ps, int weapon_base)
{
    typedef void (__cdecl *bt_fn)(void *, void *, int, int, int, int,
                                  void *, void *);
    float eye[3], dir[3], end[3], zero[6] = { 0, 0, 0, 0, 0, 0 };
    uint8_t tr[0x40];
    float pitch, yaw, vh;
    float frac, dist;
    int dmg = 0;
    const ol_weapondef_t *wd;
    int k;
    for (k = 0; k < 0x40; ++k) tr[k] = 0;
    pitch = *(volatile float *)(uintptr_t)(ps + 0x160);
    yaw   = *(volatile float *)(uintptr_t)(ps + 0x164);
    vh    = *(volatile float *)(uintptr_t)(ps + 0x170);
    if (!(vh > 10.0f)) vh = 60.0f;
    eye[0] = *(volatile float *)(uintptr_t)(ps + 0x30);
    eye[1] = *(volatile float *)(uintptr_t)(ps + 0x34);
    eye[2] = *(volatile float *)(uintptr_t)(ps + 0x38) + vh;
    {
        double p = pitch * (3.14159265358979 / 180.0);
        double y = yaw * (3.14159265358979 / 180.0);
        dir[0] = (float)(cos(p) * cos(y));
        dir[1] = (float)(cos(p) * sin(y));
        dir[2] = (float)(-sin(p));
    }
    end[0] = eye[0] + dir[0] * 8192.0f;
    end[1] = eye[1] + dir[1] * 8192.0f;
    end[2] = eye[2] + dir[2] * 8192.0f;
    ((bt_fn)(uintptr_t)ol_boxtrace8)(tr, eye, 0, 0x02814011, 0, 0, end, zero);
    frac = *(float *)(void *)(tr + 0);
    dist = frac * 8192.0f;
    wd = ol_weapondef_for_base(weapon_base);
    dmg = ol_weapondef_damage_for_hit(wd, dist, 1, OL_HITLOC_TORSO_UPPER);
    printf("[fire] eye=(%.0f %.0f %.0f) dir=(%.2f %.2f %.2f) frac=%.4f "
           "n=(%.2f %.2f %.2f) surf=%08X cont=%08X hit=(%.0f %.0f %.0f) "
           "dist=%.0f dmg=%d\n",
           eye[0], eye[1], eye[2], dir[0], dir[1], dir[2],
           *(float *)(void *)(tr + 0),
           *(float *)(void *)(tr + 4), *(float *)(void *)(tr + 8),
           *(float *)(void *)(tr + 0xC),
           *(uint32_t *)(void *)(tr + 0x10), *(uint32_t *)(void *)(tr + 0x14),
           *(float *)(void *)(tr + 0) * (end[0] - eye[0]) + eye[0],
           *(float *)(void *)(tr + 0) * (end[1] - eye[1]) + eye[1],
           *(float *)(void *)(tr + 0) * (end[2] - eye[2]) + eye[2],
           dist, dmg);
    fflush(stdout);
}
/* Persistent live server loop (OL_LIVE): server state advanced one decoded
 * usercmd per main-thread service slot, requested by the idle SV tick.
 * Both structs live on the host heap (VirtualAlloc): ~5.3 KB of .bss saved,
 * see the tail section ceiling in CHANGELOG. */
static ol_server_t *g_live_p = NULL;
#define g_live (*g_live_p)
static ol_ucmd_list_t *g_live_cmds_p = NULL;
#define g_live_cmds (*g_live_cmds_p)
static int ol_live_alloc(void)
{
    if (!g_live_p)
        g_live_p = (ol_server_t *)VirtualAlloc(NULL, sizeof(ol_server_t),
                                               MEM_COMMIT | MEM_RESERVE,
                                               PAGE_READWRITE);
    if (!g_live_cmds_p)
        g_live_cmds_p = (ol_ucmd_list_t *)VirtualAlloc(NULL, sizeof(ol_ucmd_list_t),
                                                       MEM_COMMIT | MEM_RESERVE,
                                                       PAGE_READWRITE);
    return (g_live_p && g_live_cmds_p) ? 1 : 0;
}
static volatile int g_live_on = 0;
static volatile int g_live_req = 0;
static int g_live_halted = 0;   /* chained-remap guard, see 0x77FA04 */
static int g_live_n = 0;
static uint32_t g_live_idx = 0;
static uint32_t g_live_time = 0;
static int g_live_prev_alive = 1;
static int g_live_shots = 0, g_live_hits = 0, g_live_kills = 0, g_live_respawns = 0;
/* Network host (OL_NET=1): real client UDP 28960 -> decoded usercmd queue. */
static int g_net_on = 0;
static ol_ucmd_t g_net_cmd;
static int g_net_have = 0;
static void ol_net_cmd_cb(int client, const ol_ucmd_t *cmd, void *ctx)
{
    (void)ctx;
    if (client != 0 || !cmd) return;
    g_net_cmd = *cmd;
    g_net_have = 1;
}
static int ol_net_start_host(void)
{
    const char *np = getenv("OL_NET_PORT");
    int port = (np && *np) ? atoi(np) : 28960;
    if (ol_net_init((uint16_t)port) != 0) {
        printf("[net] init failed port=%d\n", port);
        fflush(stdout);
        return 0;
    }
    ol_net_set_usercmd_cb(ol_net_cmd_cb, NULL);
    /* gamestate：OL_NET_GAMESTATE 指定；缺省依次找 cwd / kit 目录 */
    {
        const char *gs = getenv("OL_NET_GAMESTATE");
        const char *cands[4];
        int ci, loaded = 0;
        cands[0] = (gs && *gs) ? gs : "firingrange-gamestate.bin";
        cands[1] = "firingrange-gamestate.bin";
        cands[2] = "..\\_KIT_SNAPFIX_20261211\\firingrange-gamestate.bin";
        cands[3] = "..\\..\\_KIT_SNAPFIX_20261211\\firingrange-gamestate.bin";
        for (ci = 0; ci < 4 && !loaded; ++ci) {
            FILE *gf = fopen(cands[ci], "rb");
            if (gf) {
                uint8_t gbuf[1200];
                int gn = (int)fread(gbuf, 1, sizeof(gbuf), gf);
                fclose(gf);
                if (gn >= 16 && gn <= 1100 && ol_net_set_gamestate(gbuf, gn) == 0) {
                    printf("[net] gamestate loaded: %s (%d B)\n", cands[ci], gn);
                    loaded = 1;
                }
            }
        }
        if (!loaded) printf("[net] WARN: gamestate file not found (OOB connect will not send state)\n");
    }
    g_net_on = 1;
    printf("[net] online UDP port=%d (battle handshake NAT/DTLS/KX + OOB + netchan)\n", port);
    fflush(stdout);
    return 1;
}
/* PlayerState buffers are 0x4000, not the 0x420 actually filled by the host:
 * the engine's PMove path reads ps+0x3888/ps+0x3918 (0x407FD1/0x407FA7) and
 * uses the value at +0x3918 as a bit-array index, so a short buffer makes it
 * read -- and potentially index with -- whatever follows in .bss.  Heap
 * allocation keeps the merged tail section under its 0x98000 ceiling. */
static uint8_t *g_live_ps = NULL;
static uint8_t *g_live_pm_p = NULL;
#define g_live_pm (g_live_pm_p)
/* second simulated player (OL_LIVE_2P): own stream + playerState */
static ol_ucmd_list_t *g_live_cmds2_p = NULL;
#define g_live_cmds2 (*g_live_cmds2_p)
static int g_live_n2 = 0;
static uint32_t g_live_idx2 = 0;
static int g_live_2p = 0;
static int g_live_c1 = 0;                    /* client 1 online (2P or -Clients) */
static uint8_t *g_live_ps2 = NULL;
static uint8_t *g_live_pm2_p = NULL;
#define g_live_pm2 (g_live_pm2_p)
/* host-owned vertical state for OL_JUMPHOST (client 0); reset on respawn */
static float g_live_jz = 0.0f, g_live_jvz = 0.0f;
static int g_live_jinit = 0;
/* OL_LIVE_CLIENTS > 2: extra simulated clients (indices 2..7).  Their state
 * lives on the heap so the merged image stays under the SizeOfImage ceiling. */
static int g_live_ncli = 1;                  /* total clients incl. 0 and 1 */
static ol_ucmd_list_t *g_live_xcmds = NULL;  /* [6] */
static uint8_t *g_live_xps = NULL;           /* [6][0x4000] */
static uint8_t *g_live_xpm = NULL;           /* [6][0x130] */
static int g_live_xn[6];
static uint32_t g_live_xidx[6];
static float g_live_xjz[6], g_live_xjvz[6];
static int g_live_xjinit[6];
#define OL_XPS(e) (g_live_xps + (size_t)(e) * 0x4000u)
#define OL_XPM(e) (g_live_xpm + (size_t)(e) * 0x130u)

/* Bring client 1 online with its own command stream and playerState.  Used by
 * -TwoP and by -Clients N (N>=2): before this, -Clients joined client1 but
 * never simulated it, so its entity froze at the join pose. */
/* Defined after ol_sv_map_main; used by the opt-in shutdown/remap probes. */
static void ol_sv_shutdown_main(void);
/* OL_SV_REMAP experiment: reload the engine with further maps in the same
 * process.  OL_SV_REMAP is a comma-separated list; OL_SV_REMAP_AFTER_MS
 * delays the first switch (0 = chain immediately after the first map, which
 * is what the regression uses).  Sequence per switch: set the host map
 * identity, load the new zones, shut the server down (safe headless), clear
 * the state SV_Map would otherwise reuse, then run SV_Map again. */
static uint32_t g_physmem_mark = 0;   /* physmem cursor before map zones */
/* PMem low-side push stack: 500 x {name, cursor} at 0x8167ED8, count at 0x8167ED0.
 * Entry 500 lands on the hi cursor 0x8168E78, so rewinds must pop it too. */
static uint32_t g_physmem_cnt_mark = 0xFFFFFFFFu;
static void install_copy_mark(uint32_t rva, int len);

/* PMem high-cursor corruption watch (2026-12-08): [0x8168E78] read 0x029CAA1C at
 * the switch-166 fatal, which no legit writer (0x773583 / 0x773355) can produce.
 * Hardware write breakpoint on the main thread; legit writes are only counted. */
static volatile LONG g_pw_legit = 0, g_pw_hits = 0;
static volatile uint32_t g_pw_last = 0x10000000u;
static LONG CALLBACK ol_pw_veh(EXCEPTION_POINTERS *e)
{
    CONTEXT *c = e->ContextRecord;
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP || !(c->Dr6 & 1u))
        return EXCEPTION_CONTINUE_SEARCH;
    {
        uint32_t v = *(volatile uint32_t *)(uintptr_t)0x08168E78u;
        uint32_t ip = (uint32_t)c->Eip;
        if (ip == 0x00773588u || ip == 0x0077335Fu) {
            InterlockedIncrement(&g_pw_legit);
        } else if (g_pw_hits < 32) {
            uint32_t sp = (uint32_t)c->Esp;
            InterlockedIncrement(&g_pw_hits);
            printf("[pmem-watch] limit %08X -> %08X eip=%08X esp=%08X eax=%08X ecx=%08X edx=%08X esi=%08X edi=%08X legit=%ld\n",
                   g_pw_last, v, ip, sp, (uint32_t)c->Eax, (uint32_t)c->Ecx, (uint32_t)c->Edx,
                   (uint32_t)c->Esi, (uint32_t)c->Edi, (long)g_pw_legit);
            if (sp && !IsBadReadPtr((void *)(uintptr_t)sp, 32)) {
                int k;
                printf("[pmem-watch] stk:");
                for (k = 0; k < 8; ++k) printf(" %08X", ((uint32_t *)(uintptr_t)sp)[k]);
                printf("\n");
            }
            fflush(stdout);
        }
        g_pw_last = v;
    }
    c->Dr6 = 0;
    return EXCEPTION_CONTINUE_EXECUTION;
}
static DWORD WINAPI ol_pw_arm(LPVOID h)
{
    HANDLE t = (HANDLE)h;
    CONTEXT c;
    BOOL ok;
    SuspendThread(t);
    memset(&c, 0, sizeof(c));
    c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    ok = GetThreadContext(t, &c);
    if (ok) {
        c.Dr0 = 0x08168E78u;
        c.Dr7 = (c.Dr7 & ~0x000F0003u) | 0x1u | (0x1u << 16) | (0x3u << 18); /* L0, write, 4 bytes */
        ok = SetThreadContext(t, &c);
    }
    ResumeThread(t);
    printf("[pmem-watch] armed ok=%d dr7=%08lX\n", (int)ok, (unsigned long)c.Dr7);
    fflush(stdout);
    return 0;
}
static void ol_pmem_watch_install(void)
{
    HANDLE me = NULL, th;
    if (getenv("OL_PMEM_NOWATCH")) return;
    AddVectoredExceptionHandler(1, ol_pw_veh);
    g_pw_last = *(volatile uint32_t *)(uintptr_t)0x08168E78u;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(),
                    &me, 0, FALSE, DUPLICATE_SAME_ACCESS);
    th = CreateThread(NULL, 0, ol_pw_arm, me, 0, NULL);
    if (th) { WaitForSingleObject(th, 3000); CloseHandle(th); }
}

/* lightdef (asset type 0x16, limit 32) loses one pool node per map load:
 * the map zone carries a duplicate of a common-zone lightdef, the engine
 * allocates a node for it and keeps the existing entry, and the node is never
 * pushed back.  Snapshot the free list before the map zones go in and relink
 * it after every full release (all map lightdefs are gone by then). */
#define OL_POOL_SNAP_MAX 64
static uint32_t g_ld_free[OL_POOL_SNAP_MAX];
static int g_ld_free_n = -1;

static void ol_pool_snapshot_lightdef(void)
{
    uint32_t p = *(volatile uint32_t *)(uintptr_t)(0x00E5C3F0u + 0x16u * 4u);
    int n = 0;
    while (p && n < OL_POOL_SNAP_MAX && ol_ptr_readable(p, 4)) {
        g_ld_free[n++] = p;
        p = *(volatile uint32_t *)(uintptr_t)p;
    }
    g_ld_free_n = p ? -1 : n;   /* refuse if the list was longer than expected */
    printf("[svdrive] lightdef pool snapshot: %d free node(s)\n", g_ld_free_n);
}

static void ol_pool_restore_lightdef(void)
{
    volatile uint32_t *head = (volatile uint32_t *)(uintptr_t)(0x00E5C3F0u + 0x16u * 4u);
    int i, before = 0;
    uint32_t p = *head;
    if (g_ld_free_n <= 0 || getenv("OL_POOL_NORESTORE")) return;
    while (p && before < 1000 && ol_ptr_readable(p, 4)) {
        p = *(volatile uint32_t *)(uintptr_t)p;
        ++before;
    }
    if (before >= g_ld_free_n) return;
    for (i = 0; i < g_ld_free_n; ++i)
        *(volatile uint32_t *)(uintptr_t)g_ld_free[i] =
            (i + 1 < g_ld_free_n) ? g_ld_free[i + 1] : 0;
    *head = g_ld_free[0];
    printf("[remap] lightdef pool relinked: free %d -> %d\n", before, g_ld_free_n);
}
static char g_remap_list[4][64];
static int  g_remap_base = 1;   /* entries parsed into g_remap_list */
static int  g_remap_n = 0;      /* total switches (>= base when OL_SV_REMAP_REPEAT) */
#define OL_REMAP_AT(i) g_remap_list[(i) % g_remap_base]
static int  g_remap_next = 0;
static uint32_t g_remap_due_ms = 0;
static uint32_t g_remap_delay_ms = 0;

static void ol_remap_parse(void)
{
    const char *s = getenv("OL_SV_REMAP");
    const char *d = getenv("OL_SV_REMAP_AFTER_MS");
    int i = 0, start = 0, n = 0;
    g_remap_n = 0;
    g_remap_next = 0;
    g_remap_delay_ms = (d && *d) ? (uint32_t)strtoul(d, NULL, 0) : 0;
    if (!s || !*s) return;
    for (;;) {
        char c = s[i];
        if (c == ',' || c == 0) {
            int len = i - start;
            while (len > 0 && (s[start] == ' ' || s[start] == '\t')) { ++start; --len; }
            while (len > 0 && (s[start + len - 1] == ' ' || s[start + len - 1] == '\t')) --len;
            if (len > 0 && n < 4) {
                int k;
                for (k = 0; k < len && k < 63; ++k) g_remap_list[n][k] = s[start + k];
                g_remap_list[n][k] = 0;
                ++n;
            }
            if (c == 0) break;
            start = i + 1;
        }
        ++i;
    }
    g_remap_n = n;
    g_remap_base = n > 0 ? n : 1;
    {
        /* OL_SV_REMAP_REPEAT=N: cycle the list for N switches in total
         * (long-rotation soak, phase 4).  Unset = one pass, unchanged. */
        const char *r = getenv("OL_SV_REMAP_REPEAT");
        int rep = (r && *r) ? atoi(r) : 0;
        if (n > 0 && rep > n) g_remap_n = rep;
    }
}

static void ol_sv_remap(const char *map2);

static int ol_live_init_client1(const char *cmdfile, uint32_t key)
{
    const char *cf2 = getenv("OL_PM_CMDFILE2");
    uint8_t *buf2 = ol_scratch(1);
    int b2 = 0, i;
    FILE *f;
    if (!g_live_cmds2_p)
        g_live_cmds2_p = (ol_ucmd_list_t *)VirtualAlloc(NULL, sizeof(ol_ucmd_list_t),
            MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!g_live_cmds2_p) return 0;
    if (!cf2 || !*cf2) cf2 = cmdfile;
    f = fopen(cf2, "rb");
    if (f) { b2 = (int)fread(buf2, 1, OL_SCRATCH_LEN, f); fclose(f); }
    if (b2 > 0 && ol_usercmd_parse(buf2, b2, key, NULL, &g_live_cmds2))
        g_live_n2 = g_live_cmds2.count;
    {
        float d2[3];
        if (g_live.game.players[1].connected) {
            /* -Clients joined client1 already: keep that pose. */
            d2[0] = g_live.game.players[1].origin[0];
            d2[1] = g_live.game.players[1].origin[1];
            d2[2] = g_live.game.players[1].origin[2];
        } else {
            d2[0] = 600.0f; d2[1] = 1371.0f; d2[2] = 0.0f;
        }
        ol_server_join(&g_live, 1, 1, d2, 0.0f);
        for (i = 0; i < g_live_cmds2.reliable_count; ++i)
            ol_equip_select_backpack(&g_live.clients[1].equip,
                                     g_live_cmds2.reliable[i]);
        if (!g_live_ps2) {
            g_live_ps2 = (uint8_t *)VirtualAlloc(NULL, 0x4000u,
                                                 MEM_COMMIT | MEM_RESERVE,
                                                 PAGE_READWRITE);
            if (!g_live_ps2) {
                printf("[live] second client playerState alloc failed\n");
                return 0;
            }
        }
        if (!g_live_pm2_p)
            g_live_pm2_p = (uint8_t *)VirtualAlloc(NULL, 0x140u,
                MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!g_live_pm2_p) return 0;
        for (i = 0; i < 0x4000; ++i) g_live_ps2[i] = 0;
        for (i = 0; i < 0x130; ++i) g_live_pm2[i] = 0;
        *(volatile uint32_t *)(void *)(g_live_ps2 + 0x04) = 5;
        *(volatile float *)(void *)(g_live_ps2 + 0x30) = d2[0];
        *(volatile float *)(void *)(g_live_ps2 + 0x34) = d2[1];
        *(volatile float *)(void *)(g_live_ps2 + 0x38) = d2[2];
        *(volatile uint32_t *)(void *)(g_live_ps2 + 0xA4) = 800;
        *(volatile uint32_t *)(void *)(g_live_ps2 + 0xB0) = 190;
        *(volatile float *)(void *)(g_live_ps2 + 0xAC) = 1.0f;
        *(volatile uint32_t *)(void *)(g_live_pm2 + 0x00) =
            (uint32_t)(uintptr_t)g_live_ps2;
        *(volatile uint32_t *)(void *)(g_live_pm2 + 0x5C) = 0x02814011u;
        *(volatile uint8_t *)(void *)(g_live_pm2 + 0x128) = 0;
    }
    printf("[live] second client enabled: n2=%d from '%s'\n", g_live_n2, cf2);
    return 1;
}

static int ol_live_start(void)
{
    const char *cmdfile = getenv("OL_PM_CMDFILE");
    uint8_t *buf = ol_scratch(0);
    FILE *f;
    int blen;
    uint32_t key = 0;
    const char *kh;
    int i;
    float sp0[3];
    float dummy[3] = { 600.0f, 1371.0f, 32.0f };

    if (!cmdfile || !*cmdfile) return 0;
    if (!ol_live_alloc()) { printf("[live] heap alloc failed\n"); return 0; }
    if (!g_live_pm_p)
        g_live_pm_p = (uint8_t *)VirtualAlloc(NULL, 0x140u,
            MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!g_live_pm_p) { printf("[live] pm alloc failed\n"); return 0; }
    f = fopen(cmdfile, "rb");
    if (!f) return 0;
    blen = (int)fread(buf, 1, OL_SCRATCH_LEN, f);
    fclose(f);
    kh = getenv("OL_PM_KEY");
    if (kh && *kh) key = (uint32_t)strtoul(kh, NULL, 16);
    if (blen <= 0 || !ol_usercmd_parse(buf, blen, key, NULL, &g_live_cmds)) {
        printf("[live] command stream decode failed\n");
        return 0;
    }
    g_live_n = g_live_cmds.count;
    g_live_idx = 0;
    g_live_time = 0;

    ol_server_init(&g_live, 0);
    ol_server_join(&g_live, 0, 0, NULL, 0.0f);
    /* Optional live match rules (0 = unlimited; default keeps the old loop). */
    {
        const char *tl = getenv("OL_LIVE_TIMELIMIT");
        const char *sl = getenv("OL_LIVE_SCORELIMIT");
        const char *rs = getenv("OL_LIVE_RESTART");
        if (tl && *tl)
            g_live.game.time_limit_ms = (uint32_t)strtoul(tl, NULL, 0);
        if (sl && *sl)
            g_live.game.score_limit = atoi(sl);
        if (rs && *rs)
            g_live.game.restart_ms = (uint32_t)strtoul(rs, NULL, 0);
    }
    /* Reliable usercmd text selects the loadout ("mr 1 1 customN"); the
     * reference replays these per packet (battle_service.c). */
    for (i = 0; i < g_live_cmds.reliable_count; ++i)
        ol_equip_select_backpack(&g_live.clients[0].equip,
                                 g_live_cmds.reliable[i]);
    /* ★ 2026-12-12：客户端只发 's' 等非 loadout 可靠命令时，equip 用 ol_equip_init 的默认(weapon=309)
     *   且实体的 raw+0x88(weapon) 字段其实不被编码 —— 真正到客户端的武器是 playerState idx39 =
     *   equip.slots[selected_slot].weapon。这里**强制**为 REF 实机正样本值 1156，保证手里有枪。 */
    {
        g_live.clients[0].equip.selected_slot = 0;
        g_live.clients[0].equip.slots[0].weapon = 1156;
        printf("[equip] 强制武器=1156 (REF 正样本值)\n");
        fflush(stdout);
    }
    if (getenv("OL_LIVE_DUMMY"))
        ol_server_join(&g_live, 1, 1, dummy, 0.0f);

    if (!g_live_ps) {
        g_live_ps = (uint8_t *)VirtualAlloc(NULL, 0x4000u,
                                            MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!g_live_ps) { printf("[live] playerState alloc failed\n"); return 0; }
    }
    for (i = 0; i < 0x4000; ++i) g_live_ps[i] = 0;
    for (i = 0; i < 0x130; ++i) g_live_pm[i] = 0;
    sp0[0] = g_live.game.players[0].origin[0];
    sp0[1] = g_live.game.players[0].origin[1];
    sp0[2] = g_live.game.players[0].origin[2];
    *(volatile uint32_t *)(void *)(g_live_ps + 0x04) = 5;
    *(volatile float *)(void *)(g_live_ps + 0x30) = sp0[0];
    *(volatile float *)(void *)(g_live_ps + 0x34) = sp0[1];
    *(volatile float *)(void *)(g_live_ps + 0x38) = sp0[2];
    *(volatile uint32_t *)(void *)(g_live_ps + 0xA4) = 800;
    *(volatile uint32_t *)(void *)(g_live_ps + 0xB0) = 190;
    *(volatile float *)(void *)(g_live_ps + 0xAC) = 1.0f;  /* viewHeight scale */
    *(volatile uint32_t *)(void *)(g_live_pm + 0x00) = (uint32_t)(uintptr_t)g_live_ps;
    *(volatile uint32_t *)(void *)(g_live_pm + 0x5C) = 0x02814011u;
    *(volatile uint8_t *)(void *)(g_live_pm + 0x128) = 0;
    g_live_prev_alive = 1;
    g_live_shots = g_live_hits = g_live_kills = g_live_respawns = 0;
    g_live_2p = getenv("OL_LIVE_2P") != NULL;
    g_live_c1 = 0;
    if (g_live_2p && ol_live_init_client1(cmdfile, key))
        g_live_c1 = 1;
    /* Extra simulated clients 2..N-1 (OL_LIVE_CLIENTS, 1..8).  Their state is
     * heap-allocated so the merged image stays small. */
    {
        const char *nc = getenv("OL_LIVE_CLIENTS");
        int want = (nc && *nc) ? atoi(nc) : (g_live_2p ? 2 : 1);
        if (want < 1) want = 1;
        if (want > 8) want = 8;
        g_live_ncli = want;
        /* OL_LIVE_CLIENTS=N means N clients total (0..N-1).  Client 1 is only
         * joined by the 2P/DUMMY paths above; without this, -Clients 4/8 ran
         * with 3/7 connected clients and the entity segment silently lost
         * one. */
        if (want >= 2 && !g_live.game.players[1].connected)
            ol_server_join(&g_live, 1, 1, dummy, 0.0f);
        if (want >= 2 && !g_live_c1 && ol_live_init_client1(cmdfile, key))
            g_live_c1 = 1;
        if (want > 2) {
            int e, need = want - 2;
            g_live_xcmds = (ol_ucmd_list_t *)VirtualAlloc(NULL,
                (SIZE_T)need * sizeof(ol_ucmd_list_t),
                MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            /* PMoveSingle's 0x407EA0 reads ps+0x3918 (weapon/anim bookkeeping),
             * so each extra playerState needs a mapped zero tail. */
            g_live_xps = (uint8_t *)VirtualAlloc(NULL, (SIZE_T)need * 0x4000u,
                MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            g_live_xpm = (uint8_t *)VirtualAlloc(NULL, (SIZE_T)need * 0x130u,
                MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            if (!g_live_xcmds || !g_live_xps || !g_live_xpm) {
                printf("[live] extra clients alloc failed\n");
                g_live_ncli = g_live_c1 ? 2 : 1;
            } else {
                uint8_t *xbuf = ol_scratch(2);
                int xi;
                for (e = 0; e < need; ++e) {
                    char envn[32];
                    const char *cfx;
                    uint8_t *ps = OL_XPS(e), *pm = OL_XPM(e);
                    float org[3];
                    int blen = 0, ci = e + 2;
                    sprintf(envn, "OL_PM_CMDFILE%d", ci + 1);
                    cfx = getenv(envn);
                    if (!cfx || !*cfx) cfx = cmdfile;
                    f = fopen(cfx, "rb");
                    if (f) {
                        blen = (int)fread(xbuf, 1, OL_SCRATCH_LEN, f);
                        fclose(f);
                    }
                    if (blen > 0 &&
                        ol_usercmd_parse(xbuf, blen, key, NULL,
                                         &g_live_xcmds[e]))
                        g_live_xn[e] = g_live_xcmds[e].count;
                    g_live_xidx[e] = 0;
                    org[0] = 600.0f + (float)(ci - 1) * 40.0f;
                    org[1] = 1371.0f;
                    org[2] = 0.0f;
                    ol_server_join(&g_live, ci, ci & 1, org, 0.0f);
                    for (xi = 0; xi < 0x4000; ++xi) ps[xi] = 0;
                    for (xi = 0; xi < 0x130; ++xi) pm[xi] = 0;
                    *(volatile uint32_t *)(void *)(ps + 0x04) = 5;
                    *(volatile float *)(void *)(ps + 0x30) = org[0];
                    *(volatile float *)(void *)(ps + 0x34) = org[1];
                    *(volatile float *)(void *)(ps + 0x38) = org[2];
                    *(volatile uint32_t *)(void *)(ps + 0xA4) = 800;
                    *(volatile uint32_t *)(void *)(ps + 0xB0) = 190;
                    *(volatile float *)(void *)(ps + 0xAC) = 1.0f;
                    *(volatile uint32_t *)(void *)(pm + 0x00) =
                        (uint32_t)(uintptr_t)ps;
                    *(volatile uint32_t *)(void *)(pm + 0x5C) = 0x02814011u;
                    *(volatile uint8_t *)(void *)(pm + 0x128) = 0;
                }
                printf("[live] extra clients: total=%d\n", g_live_ncli);
            }
        }
    }
    if (getenv("OL_NET")) ol_net_start_host();
    g_live_on = 1;
    printf("[live] online: %d cmds, client0 at (%.0f %.0f %.0f), dummy=%d, clients=%d\n",
           g_live_n, sp0[0], sp0[1], sp0[2],
           getenv("OL_LIVE_DUMMY") != NULL, g_live_ncli);
    fflush(stdout);
    return 1;
}

/* Engine maxspeed for this command, scaled by the host stance
 * (statically confirmed multipliers: crouch 0.65, prone 0.2). */
static uint32_t ol_live_maxspeed(int ci, uint32_t buttons, int fwd)
{
    double base = ((buttons & OL_BTN_SPRINT) && fwd > 0) ? 320.0 : 190.0;
    int st = g_live.clients[ci].stance;
    if (st == 2) base *= 0.65;
    else if (st == 3) base *= 0.2;
    return (uint32_t)base;
}
/* OL_BOTS=1: drive the extra clients (2..N-1) from the navigation graph
 * instead of a recorded usercmd stream.  Each bot picks a navigation node,
 * steers toward it (yaw + forward), and fires when another player is in its
 * view cone and within range.  The movement itself still goes through the
 * engine's PMoveSingle, so collision is the engine's. */
static float g_bot_target[8][3];
static int   g_bot_have_target[8];
static uint32_t g_bot_next_ms[8];
static uint32_t g_bot_shots = 0, g_bot_hits = 0;

static int ol_bot_cmd(int slot, int ci, ol_ucmd_t *out, uint32_t now_ms)
{
    ol_game_player_t *me = &g_live.game.players[ci];
    float eye[3], wp[3], dx, dy, d;
    double yaw_rad;
    int tgt = -1, i;
    float bestd = 1.0e30f;

    /* `slot` indexes the per-bot state arrays.  It must be the CLIENT index,
     * not the extra-client loop counter: client 0 is driven with slot 0 and
     * the first extra client is client 2, which used to share slot 0 and
     * inherit client 0's target/timer (HANDOFF §12.71). */
    if (slot < 0 || slot >= 8) slot = ci & 7;

    /* Pick a target: nearest living enemy.  Without a team filter bots shoot
     * their own teammates (the damage path has no filter either). */
    for (i = 0; i < g_live_ncli && i < OL_SERVER_MAX_CLIENTS; ++i) {
        ol_game_player_t *o = &g_live.game.players[i];
        float ox, oy, od;
        if (i == ci || !o->connected || !o->alive) continue;
        if (o->team == me->team) continue;
        ox = o->origin[0] - me->origin[0];
        oy = o->origin[1] - me->origin[1];
        od = sqrtf(ox * ox + oy * oy);
        if (od < bestd) { bestd = od; tgt = i; }
    }

    /* Choose a navigation waypoint (re-picked every 2 s or when reached). */
    if (!g_bot_have_target[slot] || now_ms >= g_bot_next_ms[slot] ||
        (g_bot_have_target[slot] &&
         (fabsf(me->origin[0] - g_bot_target[slot][0]) < 64.0f &&
          fabsf(me->origin[1] - g_bot_target[slot][1]) < 64.0f))) {
        if (tgt >= 0 && bestd < 1200.0f) {
            /* Close range: head straight for the enemy. */
            g_bot_target[slot][0] = g_live.game.players[tgt].origin[0];
            g_bot_target[slot][1] = g_live.game.players[tgt].origin[1];
            g_bot_target[slot][2] = g_live.game.players[tgt].origin[2];
            g_bot_have_target[slot] = 1;
        } else if (ol_nav_count() > 0) {
            int nn = ol_nav_count();
            int pick = (int)((now_ms / 7u + (uint32_t)slot * 37u) % (uint32_t)nn);
            const ol_nav_node_t *nd = ol_nav_node(pick);
            g_bot_target[slot][0] = nd->origin[0];
            g_bot_target[slot][1] = nd->origin[1];
            g_bot_target[slot][2] = nd->origin[2];
            g_bot_have_target[slot] = 1;
        }
        g_bot_next_ms[slot] = now_ms + 2000u;
    }

    /* Steer: use the nav waypoint (or the target directly). */
    eye[0] = me->origin[0]; eye[1] = me->origin[1]; eye[2] = me->origin[2];
    if (!ol_nav_waypoint(eye, g_bot_target[slot], 64.0f, wp)) {
        wp[0] = g_bot_target[slot][0]; wp[1] = g_bot_target[slot][1];
        wp[2] = g_bot_target[slot][2];
    }
    dx = wp[0] - eye[0];
    dy = wp[1] - eye[1];
    d = sqrtf(dx * dx + dy * dy);
    yaw_rad = atan2((double)dy, (double)dx);

    memset(out, 0, sizeof(*out));
    out->time = now_ms;
    out->yaw = (uint16_t)(int16_t)(int)(yaw_rad * (65536.0 / 6.283185307179586));
    out->forwardmove = (d > 32.0f) ? 127 : 0;
    out->buttons = (d > 32.0f) ? OL_BTN_SPRINT : 0;

    /* Fire when an enemy is roughly in front and within 1500 units. */
    if (tgt >= 0 && bestd < 1500.0f) {
        float tx = g_live.game.players[tgt].origin[0] - eye[0];
        float ty = g_live.game.players[tgt].origin[1] - eye[1];
        float want = atan2f(ty, tx);
        float have = (float)yaw_rad;
        float diff = want - have;
        while (diff > 3.14159265f) diff -= 6.2831853f;
        while (diff < -3.14159265f) diff += 6.2831853f;
        if (fabsf(diff) < 0.25f && ((now_ms / 100u) & 1u) == 0) {
            out->buttons |= OL_BTN_FIRE;
        }
    }
    return 1;
}

static void ol_live_step(void)
{
    const ol_ucmd_t *c;
    ol_ucmd_t cc;
    uint32_t t;
    if (!g_live_on || g_live_n <= 0) return;
    if (g_net_on && g_net_have) {
        /* Real client usercmd (decoded by ol_net_host from netchan). */
        cc = g_net_cmd;
        c = &cc;
        t = cc.time;
        g_net_have = 0;
        g_live_idx++;
    } else if (g_net_on && ol_net_peer_count() > 0) {
        /* A real client owns client 0: hold its last command (neutral zero
         * command) and never fall back to the replay stream while connected. */
        static uint32_t hold_t = 0;
        static int hold_have = 0;
        if (!hold_have) { hold_t = 1000; hold_have = 1; }
        hold_t += 16;
        memset(&cc, 0, sizeof(cc));
        cc.time = hold_t;
        c = &cc;
        t = cc.time;
        g_live_idx++;
    } else {
        c = &g_live_cmds.cmds[g_live_idx % (uint32_t)g_live_n];
        t = c->time + (g_live_idx / (uint32_t)g_live_n) * 512u;
        g_live_idx++;
        /* The server dedups by command time; hand it the loop-adjusted time so
         * replayed packets keep advancing (otherwise everything after the first
         * packet is dropped). */
        cc = *c;
        cc.time = t;
    }

    /* This command's view angles must reach the playerState BEFORE the wall
     * occlusion trace: ol_wall_distance reads ps+0x160/0x164 while
     * ol_server_fire aims along c->viewangles (same command). */
    *(volatile float *)(void *)(g_live_ps + 0x160) =
        (float)((int16_t)c->pitch * (360.0 / 65536.0));
    *(volatile float *)(void *)(g_live_ps + 0x164) =
        (float)((int16_t)c->yaw * (360.0 / 65536.0));
    *(volatile float *)(void *)(g_live_ps + 0x168) =
        (float)((int16_t)c->roll * (360.0 / 65536.0));
    *(volatile float *)(void *)(g_live_ps + 0x10) =
        (float)((int16_t)c->pitch * (360.0 / 65536.0));
    *(volatile float *)(void *)(g_live_ps + 0x14) =
        (float)((int16_t)c->yaw * (360.0 / 65536.0));
    *(volatile float *)(void *)(g_live_ps + 0x18) =
        (float)((int16_t)c->roll * (360.0 / 65536.0));

    /* Dead clients neither move nor fire while they wait for respawn; the
     * whole simulation freezes during intermission / game over. */
    /* OL_BOTS: drive client 0 from the navigation graph as well, so a
     * headless run has a fully self-moving match (no recorded stream). */
    if (getenv("OL_BOTS") && g_live.game.state == 1) {
        ol_ucmd_t b0;
        if (ol_bot_cmd(0, 0, &b0, g_live.game.now_ms)) {
            cc = b0;
            c = &cc;
        }
    }
    if (g_live.game.state == 1 && g_live.game.players[0].alive &&
        ol_server_step_cmd(&g_live, 0, &cc)) {
        float wd = ol_wall_distance((uint32_t)(uintptr_t)g_live_ps);
        ol_fire_hit_t fh;
        int was_alive = g_live.game.players[1].alive;
        int hitp = ol_server_fire(&g_live, 0, wd, &fh);
        g_live_shots++;        if (hitp) {
            g_live_hits++;
            if (was_alive && !g_live.game.players[1].alive) g_live_kills++;
        }
        printf("[live] fire t=%u hit=%d dist=%.0f loc=%d vhp=%d wall=%.0f\n",
               t, hitp, hitp ? fh.distance : 0.0f, fh.hitloc,
               g_live.game.players[1].health, wd);
        fflush(stdout);
    }

    if (g_live.game.state == 1 && g_live.game.players[0].alive) {
    *(volatile uint32_t *)(void *)(g_live_pm + 0x04) = t;
    /* Sprint (buttons 0x2) raises the engine maxspeed to the reference
     * sprint speed; the engine PMove itself has no sprint concept. */
    *(volatile uint32_t *)(void *)(g_live_ps + 0xB0) =
        ol_live_maxspeed(0, c->buttons, c->forwardmove);
    {
        uint32_t btns = c->buttons;
        {
            const char *xb = getenv("OL_EXTRA_BTNS");
            if (xb && *xb) btns |= (uint32_t)strtoul(xb, NULL, 0);
        }
        if (getenv("OL_JUMP2")) {
            /* Proper jump input path: PM_CheckJump 0x40C810 gates on
             * pm+8 & 0x400 and on StanceClass 0x414120, which reads
             * ps+0x16c (viewHeightTarget).  0 reads as crouched because
             * trunc(scale*40)==0; 60 is standing.  Press for 8 of every
             * 64 steps so PMF_JUMP_HELD can clear between jumps. */
            if ((g_live_idx % 64u) < 8u) btns |= OL_BTN_JUMP;
            *(volatile uint32_t *)(void *)(g_live_ps + 0x16C) = 60;
        }
        *(volatile uint32_t *)(void *)(g_live_pm + 0x08) = btns;
    }
    /* Engine jump input on the legacy up-move path (0x41B84C tests the byte
     * at pm+0x24; that path requires pm_type==0, which is NOT the walking
     * pm_type=5 path and crashes at 0x414332). */
    *(volatile uint8_t *)(void *)(g_live_pm + 0x24) =
        getenv("OL_JUMP") ? 1 : 0;
    if (getenv("OL_JUMP_PMTYPE0"))
        *(volatile uint32_t *)(void *)(g_live_ps + 0x04) = 0;
    *(volatile uint32_t *)(void *)(g_live_pm + 0x0C) = c->pitch;
    *(volatile uint32_t *)(void *)(g_live_pm + 0x10) = c->yaw;
    *(volatile uint32_t *)(void *)(g_live_pm + 0x14) = c->roll;
    *(volatile int8_t *)(void *)(g_live_pm + 0x1E) =
        (int8_t)(c->forwardmove > 0 ? 127 : (c->forwardmove < 0 ? -127 : 0));
    *(volatile int8_t *)(void *)(g_live_pm + 0x1F) =
        (int8_t)(c->rightmove > 0 ? 127 : (c->rightmove < 0 ? -127 : 0));
    *(volatile float *)(void *)(g_live_ps + 0x160) =
        (float)((int16_t)c->pitch * (360.0 / 65536.0));
    *(volatile float *)(void *)(g_live_ps + 0x164) =
        (float)((int16_t)c->yaw * (360.0 / 65536.0));
    *(volatile float *)(void *)(g_live_ps + 0x168) =
        (float)((int16_t)c->roll * (360.0 / 65536.0));
    *(volatile float *)(void *)(g_live_ps + 0x10) =
        (float)((int16_t)c->pitch * (360.0 / 65536.0));
    *(volatile float *)(void *)(g_live_ps + 0x14) =
        (float)((int16_t)c->yaw * (360.0 / 65536.0));
    *(volatile float *)(void *)(g_live_ps + 0x18) =
        (float)((int16_t)c->roll * (360.0 / 65536.0));
    *(volatile uint32_t *)(void *)(g_live_ps + 0x24) =
        ((uint32_t)(uintptr_t)&ol_av_stub) ^
        ((uint32_t)(uintptr_t)(g_live_ps + 0x20)) ^
        *(volatile uint32_t *)(uintptr_t)0x00E60B78u;

    if (getenv("OL_JUMPTEST")) {
        /* Direct PM_CheckJump 0x40C810 call: the engine only reaches it from
         * PMoveSingle branches guarded on ps+0xC bits, so call it explicitly
         * with our own pml_t (0x40C500 zeroes pml+0x2c/0x30/0x34).  Gates:
         * ps+0xC & (0x40000|0x400|0x4) clear, pm_type<8, StanceClass==0
         * (ps+0x16c=60), pm+8 & 0x400, pm+0x34 & 0x400 clear,
         * pm+4 - ps+0xD0 >= 500. */
        static uint8_t s_pml[0x100];
        int jr;
        *(volatile uint32_t *)(void *)(g_live_ps + 0x16C) = 60;
        *(volatile uint32_t *)(void *)(g_live_ps + 0x0C) &=
            ~(0x40000u | 0x400u | 0x4u);
        memset(s_pml, 0, sizeof(s_pml));
        jr = ((int (__cdecl *)(void *, void *))(uintptr_t)0x0040C810u)
                 (g_live_pm, s_pml);
        printf("[jumptest] i=%u r=%d z=%.2f vz=%.2f jt=%u flags=%08X\n",
               g_live_idx,
               jr,
               *(volatile float *)(void *)(g_live_ps + 0x38),
               *(volatile float *)(void *)(g_live_ps + 0x44),
               *(volatile uint32_t *)(void *)(g_live_ps + 0xD0),
               *(volatile uint32_t *)(void *)(g_live_ps + 0x0C));
        fflush(stdout);
    }
    if (getenv("OL_JUMPHOST"))
        *(volatile float *)(void *)(g_live_ps + 0x44) = 0.0f; /* host owns z */
    {
        const char *fs = getenv("OL_FORCE_STANCE");
        if (fs && *fs) {
            uint32_t th = (fs[0] == 'p') ? 11u :
                          ((fs[0] == 'c') ? 40u : 60u);
            *(volatile uint32_t *)(void *)(g_live_ps + 0x16C) = th;
            *(volatile float *)(void *)(g_live_ps + 0x170) = (float)th;
        }
    }
    ((void (__cdecl *)(void *, int))(uintptr_t)0x0041CB40u)(g_live_pm, 0);

    {
        /* Host stance height (engine's pm_type=5 path zeroes the target). */
        int st = g_live.clients[0].stance;
        uint32_t th = (st == 2) ? 40u : ((st == 3) ? 11u : 60u);
        *(volatile uint32_t *)(void *)(g_live_ps + 0x16C) = th;
        *(volatile float *)(void *)(g_live_ps + 0x170) = (float)th;
    }

    if (getenv("OL_JUMPHOST")) {
        /* Host-owned vertical motion: the engine's pm_type=5 path never
         * applies downward gravity or landing (vz only decays toward 0), so
         * integrate Z here with the reference constants (gravity 800,
         * jump 270 from CODOL_SERVER_319 movement.c) and snap to the CM floor
         * traced under the player AABB. */
        const float dt = 0.016f;
        float x = *(volatile float *)(void *)(g_live_ps + 0x30);
        float y = *(volatile float *)(void *)(g_live_ps + 0x34);
        uint32_t hb = *(volatile uint32_t *)(void *)(g_live_pm + 0x08);
        float fz;
        if (!g_live_jinit) {
            g_live_jz = *(volatile float *)(void *)(g_live_ps + 0x38);
            g_live_jinit = 1;
        }
        fz = ol_ground_z(x, y, g_live_jz);
        if (!g_ground_hit) {
            /* ★ 2026-12-11(2)：当前 z 下方探不到地板。这几乎只发生在**战役图**——
               它们的流式几何 headless 引擎加载不到，info_player 出生点下方在 CM 里是空的。
               以前从 z+4096 向下扫"抬上去"，扫到的往往是出生点上方的**天花板/屋檐**，
               于是把人钉在空中 = 悬空 + 动不了。现在改为：**信任地图 info_player 的出生 z，
               原地站立、清零竖直速度**，既不掉进虚空(-264000)，也不被抬到天花板。 */
            if (g_live_jvz < 0.0f) g_live_jvz = 0.0f;
        } else {
        if (g_live_jz <= fz + 0.5f) {
            if (g_live_jvz < 0.0f) g_live_jvz = 0.0f;
            g_live_jz = fz;
            if (hb & OL_BTN_JUMP) {
                g_live_jvz = 270.0f;
                printf("[jumphost] launch i=%u z=%.2f floor=%.2f\n",
                       g_live_idx, g_live_jz, fz);
                fflush(stdout);
            }
        }
        if (g_live_jz > fz + 0.5f || g_live_jvz > 0.0f) {
            g_live_jvz -= 800.0f * dt;
            g_live_jz += g_live_jvz * dt;
            fz = ol_ground_z(x, y, g_live_jz);
            if (g_ground_hit && g_live_jz <= fz) {
                g_live_jz = fz;
                g_live_jvz = 0.0f;
                printf("[jumphost] land i=%u z=%.2f\n", g_live_idx, g_live_jz);
                fflush(stdout);
            }
        }
        }
        *(volatile float *)(void *)(g_live_ps + 0x38) = g_live_jz;
        *(volatile float *)(void *)(g_live_ps + 0x44) = g_live_jvz;
    }
    {
        float o[3], v[3], a[3];
        int j;
        for (j = 0; j < 3; ++j) {
            o[j] = *(volatile float *)(void *)(g_live_ps + 0x30 + j * 4);
            v[j] = *(volatile float *)(void *)(g_live_ps + 0x3C + j * 4);
            a[j] = *(volatile float *)(void *)(g_live_ps + 0x160 + j * 4);
        }
        ol_server_update_ps(&g_live, 0, o, v, a);
        if (getenv("OL_EXTRA_BTNS"))
            printf("[stance] i=%u btns=%08X tgt=%u cur=%.1f flags=%08X "
                   "z=%.2f vz=%.2f vxy=%.1f\n",
                   g_live_idx,
                   *(volatile uint32_t *)(void *)(g_live_pm + 0x08),
                   *(volatile uint32_t *)(void *)(g_live_ps + 0x16C),
                   *(volatile float *)(void *)(g_live_ps + 0x170),
                   *(volatile uint32_t *)(void *)(g_live_ps + 0x0C),
                   o[2], v[2], (float)sqrt((double)(v[0] * v[0] + v[1] * v[1])));
        if (getenv("OL_JUMP") || getenv("OL_JUMP2"))
            printf("[jump] i=%u z=%.2f vz=%.2f flags=%08X pmtype=%u "
                   "btns=%08X jt=%u\n",
                   g_live_idx, o[2], v[2],
                   *(volatile uint32_t *)(void *)(g_live_ps + 0x0C),
                   *(volatile uint32_t *)(void *)(g_live_ps + 0x04),
                   *(volatile uint32_t *)(void *)(g_live_pm + 0x08),
                   *(volatile uint32_t *)(void *)(g_live_ps + 0xD0));
    }
    }   /* alive: client 0 */
    ol_server_set_now(&g_live, t);
    if ((g_live_idx % 8u) == 1u) {
        /* P6: build this tick's type-0 snapshot from the authoritative host
         * state.  Networking stays frozen; the payload is logged for now. */
        static uint8_t *rawv = NULL;              /* heap: 8 * 280 */
        static codol_snap_entity_t *entsv = NULL; /* heap: 8 */
        static codol_snap_state_t *snap_cur_p = NULL;   /* heap: 8 */
        static codol_snap_equip_t *snap_eq_p = NULL;    /* heap: 8 */
        static int *snap_first_p = NULL;                /* heap: 8 */
#define snap_cur (snap_cur_p)
#define snap_eq (snap_eq_p)
#define snap_first (snap_first_p)
        static int snap_init_done = 0;
        static int snap_ents_used = 0;
        uint8_t sbuf[512];
        int si, sn, ent_count = 0, use_ents;
        /* 桥已移除：实体段只由 OL_SNAP_ENTS 显式打开（宿主自建快照仅供诊断）。 */
        use_ents = (getenv("OL_SNAP_ENTS") != NULL);
        int ci, maxc = g_live_ncli > 8 ? 8 : g_live_ncli;
        if (!snap_init_done) {
            if (!snap_cur_p) snap_cur_p = (codol_snap_state_t *)VirtualAlloc(NULL, 8u * sizeof(codol_snap_state_t), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            if (!snap_eq_p) snap_eq_p = (codol_snap_equip_t *)VirtualAlloc(NULL, 8u * sizeof(codol_snap_equip_t), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            if (!snap_first_p) snap_first_p = (int *)VirtualAlloc(NULL, 8u * sizeof(int), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            if (snap_cur_p && snap_eq_p && snap_first_p) {
                for (ci = 0; ci < 8; ++ci) snap_first[ci] = 1;
                snap_init_done = 1;
            }
        }
        if (!snap_init_done) goto snap_done;   /* allocation failed: skip */
        if (use_ents && (!rawv || !entsv)) {
            rawv = (uint8_t *)VirtualAlloc(NULL, 8u * 280u,
                MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            entsv = (codol_snap_entity_t *)VirtualAlloc(NULL,
                8u * sizeof(codol_snap_entity_t),
                MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            if (!rawv || !entsv) use_ents = 0;
        }
        if (use_ents) {
            /* Entity segment: every connected client, entity number = client+1
             * (ascending), clientNum at raw+0x94.  Built once and shared by all
             * per-client frames in this tick. */
            int ne = 0;
            for (ci = 0; ci < maxc; ++ci) {
                ol_game_player_t *pp = &g_live.game.players[ci];
                ol_equip_t *ee = &g_live.clients[ci].equip;
                uint8_t *rr = rawv + (size_t)ne * 280u;
                int sel = ee->selected_slot < 0 ? 0 : ee->selected_slot;
                if (!pp->connected) continue;
                memset(rr, 0, 280);
                rr[0x04] = 1;                     /* eType = ET_PLAYER */
                *(float *)(void *)(rr + 0x18) = pp->origin[0];
                *(float *)(void *)(rr + 0x1C) = pp->origin[1];
                *(float *)(void *)(rr + 0x20) = pp->origin[2];
                *(float *)(void *)(rr + 0x24) = pp->velocity[0];
                *(float *)(void *)(rr + 0x28) = pp->velocity[1];
                *(float *)(void *)(rr + 0x2C) = 0.0f;
                *(float *)(void *)(rr + 0x3C) = pp->viewangles[0];
                *(float *)(void *)(rr + 0x40) = pp->viewangles[1];
                *(float *)(void *)(rr + 0x44) = pp->viewangles[2];
                *(uint16_t *)(void *)(rr + 0x84) = 2046;   /* ground on */
                *(uint16_t *)(void *)(rr + 0x88) =
                    (uint16_t)ee->slots[sel].weapon;
                rr[0x94] = (uint8_t)ci;           /* clientNum */
                entsv[ne].number = ci + 1;
                entsv[ne].type = 1;
                entsv[ne].x = pp->origin[0];
                entsv[ne].y = pp->origin[1];
                entsv[ne].z = pp->origin[2];
                entsv[ne].raw = rr;
                entsv[ne].raw_len = 280;
                ne++;
            }
            ent_count = ne;
        }
        /* One playerState frame per connected client (idx59 = receiver slot).
         * Each frame reflects that client's own state/equipment. */
        for (ci = 0; ci < maxc; ++ci) {
            ol_game_player_t *p;
            ol_equip_t *eq;
            codol_snap_equip_t *seq = &snap_eq[ci];
            if (!g_live.game.players[ci].connected) continue;
            p = &g_live.game.players[ci];
            eq = &g_live.clients[ci].equip;
            memset(seq, 0, sizeof(*seq));
            seq->weapon_time = eq->weapon_time;
            seq->weapon_delay = eq->weapon_delay;
            seq->weapon_state = eq->weapon_state;
            seq->event_sequence = eq->event_sequence;
            for (si = 0; si < 4; ++si) {
                seq->events[si] = eq->events[si];
                seq->event_weapons[si] = eq->event_weapons[si];
            }
            seq->slot_count = eq->slot_count;
            seq->selected_slot = eq->selected_slot;
            seq->client_num = ci;
            {
                /* Snapshot ViewHeight follows the host stance (60/40/11). */
                int st = g_live.clients[ci].stance;
                seq->view_height = (st == 2) ? 40.0f : ((st == 3) ? 11.0f : 60.0f);
            }
            for (si = 0; si < eq->slot_count && si < 4; ++si) {
                seq->slots[si].weapon = eq->slots[si].weapon;
                seq->slots[si].ammo_key = eq->slots[si].ammo_key;
                seq->slots[si].clip = eq->slots[si].clip;
                seq->slots[si].reserve = eq->slots[si].reserve;
                seq->slots[si].capacity = eq->slots[si].capacity;
            }
            if (ci != 0) codol_snapshot_set_no_prime(1);
            codol_snapshot_set_baseline_slot(ci);
            sn = codol_snapshot_build(sbuf, (int)sizeof(sbuf), 0, t, t,
                                      snap_first[ci],
                                      p->origin[0], p->origin[1], p->origin[2],
                                      (int16_t)(p->viewangles[0] * 65536.0 / 360.0),
                                      (int16_t)(p->viewangles[1] * 65536.0 / 360.0),
                                      (int16_t)(p->viewangles[2] * 65536.0 / 360.0),
                                      p->velocity[0], p->velocity[1],
                                      g_live.clients[ci].aim_fraction,
                                      g_live.clients[ci].aiming != 0,
                                      0, true, 0, NULL, &snap_cur[ci], seq,
                                      use_ents ? entsv : NULL,
                                      ent_count);
            if (ci != 0) codol_snapshot_set_no_prime(0);
            if (sn > 0) snap_first[ci] = 0;
            if (sn > 0 && g_net_on && ol_net_client_can_snap(ci))
                ol_net_send_snapshot(ci, sbuf, sn);
            if (ci == 0) {
                printf("[snap] step=%u len=%d hdr=%02X%02X%02X%02X%02X%02X "
                       "free=%d/%d\n",
                       g_live_idx, sn,
                       sn > 0 ? sbuf[0] : 0, sn > 1 ? sbuf[1] : 0,
                       sn > 2 ? sbuf[2] : 0, sn > 3 ? sbuf[3] : 0,
                       sn > 4 ? sbuf[4] : 0, sn > 5 ? sbuf[5] : 0,
                       eq->slots[eq->selected_slot].clip,
                       eq->slots[eq->selected_slot].reserve);
            } else {
                printf("[snap] c=%d step=%u len=%d\n", ci, g_live_idx, sn);
            }
        }
        fflush(stdout);
snap_done: ;
    }
    {
        int was_alive[OL_SERVER_MAX_CLIENTS];
        int j, n, prev_round = g_live.game.round;
        int prev_state = g_live.game.state;
        for (j = 0; j < OL_SERVER_MAX_CLIENTS; ++j)
            was_alive[j] = g_live.game.players[j].alive;
        n = ol_game_tick(&g_live.game, t, NULL);
        (void)n;
        /* A new round respawns everyone while they were still alive, so the
         * was_alive edge below cannot see it: resync both engine states.
         * A game-over restart also resets round to 1 (equal to the old value),
         * so detect the 3 -> 1 transition explicitly. */
        if (g_live.game.round != prev_round ||
            (prev_state == 3 && g_live.game.state == 1)) {
            printf("[live] round %d started: resync\n", g_live.game.round);
            for (j = 0; j < OL_SERVER_MAX_CLIENTS; ++j) {
                ol_game_player_t *p;
                if (!g_live.game.players[j].connected) continue;
                ol_server_respawn(&g_live, j);
                p = &g_live.game.players[j];
                if (j == 0) {
                    *(volatile float *)(void *)(g_live_ps + 0x30) = p->origin[0];
                    *(volatile float *)(void *)(g_live_ps + 0x34) = p->origin[1];
                    *(volatile float *)(void *)(g_live_ps + 0x38) = p->origin[2];
                    *(volatile float *)(void *)(g_live_ps + 0x3C) = 0.0f;
                    *(volatile float *)(void *)(g_live_ps + 0x40) = 0.0f;
                    *(volatile float *)(void *)(g_live_ps + 0x44) = 0.0f;
                    g_live_jz = p->origin[2];
                    g_live_jvz = 0.0f;
                    g_live_jinit = 1;
                } else if (j == 1 && g_live_c1) {
                    *(volatile float *)(void *)(g_live_ps2 + 0x30) = p->origin[0];
                    *(volatile float *)(void *)(g_live_ps2 + 0x34) = p->origin[1];
                    *(volatile float *)(void *)(g_live_ps2 + 0x38) = p->origin[2];
                    *(volatile float *)(void *)(g_live_ps2 + 0x3C) = 0.0f;
                    *(volatile float *)(void *)(g_live_ps2 + 0x40) = 0.0f;
                    *(volatile float *)(void *)(g_live_ps2 + 0x44) = 0.0f;
                } else if (j >= 2 && j < g_live_ncli && g_live_xps) {
                    int e = j - 2;
                    uint8_t *xp = OL_XPS(e);
                    *(volatile float *)(void *)(xp + 0x30) = p->origin[0];
                    *(volatile float *)(void *)(xp + 0x34) = p->origin[1];
                    *(volatile float *)(void *)(xp + 0x38) = p->origin[2];
                    *(volatile float *)(void *)(xp + 0x3C) = 0.0f;
                    *(volatile float *)(void *)(xp + 0x40) = 0.0f;
                    *(volatile float *)(void *)(xp + 0x44) = 0.0f;
                    g_live_xjz[e] = p->origin[2];
                    g_live_xjvz[e] = 0.0f;
                    g_live_xjinit[e] = 1;
                }
            }
            fflush(stdout);
        }
        for (j = 0; j < OL_SERVER_MAX_CLIENTS; ++j) {
            if (was_alive[j] || !g_live.game.players[j].alive) continue;
            printf("[live] respawn client%d at (%.0f %.0f %.0f)\n", j,
                   g_live.game.players[j].origin[0],
                   g_live.game.players[j].origin[1],
                   g_live.game.players[j].origin[2]);
            g_live_respawns++;
            fflush(stdout);
            /* Respawn side effects: refill the loadout, clear ADS state. */
            ol_server_respawn(&g_live, j);
            if (j == 0) {
                /* engine playerState follows the client 0 respawn */
                ol_game_player_t *p = &g_live.game.players[0];
                *(volatile float *)(void *)(g_live_ps + 0x30) = p->origin[0];
                *(volatile float *)(void *)(g_live_ps + 0x34) = p->origin[1];
                *(volatile float *)(void *)(g_live_ps + 0x38) = p->origin[2];
                *(volatile float *)(void *)(g_live_ps + 0x3C) = 0.0f;
                *(volatile float *)(void *)(g_live_ps + 0x40) = 0.0f;
                *(volatile float *)(void *)(g_live_ps + 0x44) = 0.0f;
                /* The host-owned vertical state must follow too, otherwise
                 * the jump block overwrites the spawn with the death z. */
                g_live_jz = p->origin[2];
                g_live_jvz = 0.0f;
                g_live_jinit = 1;
            } else if (j == 1 && g_live_c1) {
                /* Mirror the client-0 sync for the second engine playerState;
                 * without it the 2P block below copies the death position back
                 * into game.players[1] and undoes the respawn. */
                ol_game_player_t *p = &g_live.game.players[1];
                *(volatile float *)(void *)(g_live_ps2 + 0x30) = p->origin[0];
                *(volatile float *)(void *)(g_live_ps2 + 0x34) = p->origin[1];
                *(volatile float *)(void *)(g_live_ps2 + 0x38) = p->origin[2];
                *(volatile float *)(void *)(g_live_ps2 + 0x3C) = 0.0f;
                *(volatile float *)(void *)(g_live_ps2 + 0x40) = 0.0f;
                *(volatile float *)(void *)(g_live_ps2 + 0x44) = 0.0f;
                printf("[live] ps2 synced to (%.0f %.0f %.0f)\n",
                       p->origin[0], p->origin[1], p->origin[2]);
                fflush(stdout);
            } else if (j >= 2 && j < g_live_ncli && g_live_xps) {
                int e = j - 2;
                uint8_t *xp = OL_XPS(e);
                ol_game_player_t *p = &g_live.game.players[j];
                *(volatile float *)(void *)(xp + 0x30) = p->origin[0];
                *(volatile float *)(void *)(xp + 0x34) = p->origin[1];
                *(volatile float *)(void *)(xp + 0x38) = p->origin[2];
                *(volatile float *)(void *)(xp + 0x3C) = 0.0f;
                *(volatile float *)(void *)(xp + 0x40) = 0.0f;
                *(volatile float *)(void *)(xp + 0x44) = 0.0f;
                g_live_xjz[e] = p->origin[2];
                g_live_xjvz[e] = 0.0f;
                g_live_xjinit[e] = 1;
            }
        }
    }
    if (!g_live_prev_alive && g_live.game.players[0].alive)
        g_live_prev_alive = 1;
    if (g_live_prev_alive && !g_live.game.players[0].alive)
        g_live_prev_alive = 0;

    if (g_live_c1 && g_live_n2 > 0 && g_live.game.state == 1 &&
        g_live.game.players[1].alive) {
        const ol_ucmd_t *c2 = &g_live_cmds2.cmds[g_live_idx2 % (uint32_t)g_live_n2];
        uint32_t t2 = c2->time + (g_live_idx2 / (uint32_t)g_live_n2) * 512u;
        ol_ucmd_t cc2 = *c2;
        cc2.time = t2;
        g_live_idx2++;
        /* Same ordering as client 0: ps angles before the wall trace. */
        *(volatile float *)(void *)(g_live_ps2 + 0x160) =
            (float)((int16_t)cc2.pitch * (360.0 / 65536.0));
        *(volatile float *)(void *)(g_live_ps2 + 0x164) =
            (float)((int16_t)cc2.yaw * (360.0 / 65536.0));
        *(volatile float *)(void *)(g_live_ps2 + 0x168) =
            (float)((int16_t)cc2.roll * (360.0 / 65536.0));
        *(volatile float *)(void *)(g_live_ps2 + 0x10) =
            (float)((int16_t)cc2.pitch * (360.0 / 65536.0));
        *(volatile float *)(void *)(g_live_ps2 + 0x14) =
            (float)((int16_t)cc2.yaw * (360.0 / 65536.0));
        *(volatile float *)(void *)(g_live_ps2 + 0x18) =
            (float)((int16_t)cc2.roll * (360.0 / 65536.0));
        if (ol_server_step_cmd(&g_live, 1, &cc2)) {
            float wd2 = ol_wall_distance((uint32_t)(uintptr_t)g_live_ps2);
            ol_fire_hit_t fh2;
            int hitp = ol_server_fire(&g_live, 1, wd2, &fh2);
            printf("[live2] fire t=%u hit=%d target=%d dist=%.0f loc=%d "
                   "vhp=%d wall=%.0f\n",
                   t2, hitp, hitp ? fh2.target : -1,
                   hitp ? fh2.distance : 0.0f, fh2.hitloc,
                   g_live.game.players[0].health, wd2);
            fflush(stdout);
        }
        *(volatile uint32_t *)(void *)(g_live_pm2 + 0x04) = t2;
        *(volatile uint32_t *)(void *)(g_live_pm2 + 0x08) = cc2.buttons;
        *(volatile uint32_t *)(void *)(g_live_pm2 + 0x0C) = cc2.pitch;
        *(volatile uint32_t *)(void *)(g_live_pm2 + 0x10) = cc2.yaw;
        *(volatile uint32_t *)(void *)(g_live_pm2 + 0x14) = cc2.roll;
        *(volatile int8_t *)(void *)(g_live_pm2 + 0x1E) =
            (int8_t)(cc2.forwardmove > 0 ? 127 : (cc2.forwardmove < 0 ? -127 : 0));
        *(volatile int8_t *)(void *)(g_live_pm2 + 0x1F) =
            (int8_t)(cc2.rightmove > 0 ? 127 : (cc2.rightmove < 0 ? -127 : 0));
        *(volatile uint8_t *)(void *)(g_live_pm2 + 0x24) = 0;
        *(volatile uint32_t *)(void *)(g_live_ps2 + 0xB0) =
            ol_live_maxspeed(1, cc2.buttons, cc2.forwardmove);
        *(volatile float *)(void *)(g_live_ps2 + 0x160) =
            (float)((int16_t)cc2.pitch * (360.0 / 65536.0));
        *(volatile float *)(void *)(g_live_ps2 + 0x164) =
            (float)((int16_t)cc2.yaw * (360.0 / 65536.0));
        *(volatile float *)(void *)(g_live_ps2 + 0x168) =
            (float)((int16_t)cc2.roll * (360.0 / 65536.0));
        *(volatile float *)(void *)(g_live_ps2 + 0x10) =
            (float)((int16_t)cc2.pitch * (360.0 / 65536.0));
        *(volatile float *)(void *)(g_live_ps2 + 0x14) =
            (float)((int16_t)cc2.yaw * (360.0 / 65536.0));
        *(volatile float *)(void *)(g_live_ps2 + 0x18) =
            (float)((int16_t)cc2.roll * (360.0 / 65536.0));
        *(volatile uint32_t *)(void *)(g_live_ps2 + 0x24) =
            ((uint32_t)(uintptr_t)&ol_av_stub) ^
            ((uint32_t)(uintptr_t)(g_live_ps2 + 0x20)) ^
            *(volatile uint32_t *)(uintptr_t)0x00E60B78u;
        ((void (__cdecl *)(void *, int))(uintptr_t)0x0041CB40u)(g_live_pm2, 0);
        {
            float o2[3], v2[3], a2[3];
            int j;
            for (j = 0; j < 3; ++j) {
                o2[j] = *(volatile float *)(void *)(g_live_ps2 + 0x30 + j * 4);
                v2[j] = *(volatile float *)(void *)(g_live_ps2 + 0x3C + j * 4);
                a2[j] = *(volatile float *)(void *)(g_live_ps2 + 0x160 + j * 4);
            }
            ol_server_update_ps(&g_live, 1, o2, v2, a2);
        }
    }

    /* Extra clients 2..N-1: same command -> equip -> fire -> PMove pipeline
     * (host jump physics is client-0 only). */
    if (g_live_ncli > 2 && g_live.game.state == 1) {
        int e;
        for (e = 0; e + 3 <= g_live_ncli; ++e) {
            int ci = e + 2;
            const ol_ucmd_t *cx;
            ol_ucmd_t ccc;
            uint32_t tx;
            uint8_t *psx = OL_XPS(e), *pmx = OL_XPM(e);
            if (getenv("OL_BOTS")) {
                ol_ucmd_t bc;
                /* slot = client index: client 2 must not share client 0's
                 * bot state (HANDOFF §12.71). */
                if (!ol_bot_cmd(ci, ci, &bc, g_live.game.now_ms)) continue;
                tx = bc.time;
                ccc = bc;
            } else {                if (g_live_xn[e] <= 0 || !g_live.game.players[ci].alive) continue;
                cx = &g_live_xcmds[e].cmds[g_live_xidx[e] % (uint32_t)g_live_xn[e]];
                tx = cx->time + (g_live_xidx[e] / (uint32_t)g_live_xn[e]) * 512u;
                g_live_xidx[e]++;
                ccc = *cx;
                ccc.time = tx;
            }
            if (!g_live.game.players[ci].alive) continue;
            /* Angles before the wall trace (same ordering as client 0). */
            *(volatile float *)(void *)(psx + 0x160) =
                (float)((int16_t)ccc.pitch * (360.0 / 65536.0));
            *(volatile float *)(void *)(psx + 0x164) =
                (float)((int16_t)ccc.yaw * (360.0 / 65536.0));
            *(volatile float *)(void *)(psx + 0x168) =
                (float)((int16_t)ccc.roll * (360.0 / 65536.0));
            *(volatile float *)(void *)(psx + 0x10) =
                (float)((int16_t)ccc.pitch * (360.0 / 65536.0));
            *(volatile float *)(void *)(psx + 0x14) =
                (float)((int16_t)ccc.yaw * (360.0 / 65536.0));
            *(volatile float *)(void *)(psx + 0x18) =
                (float)((int16_t)ccc.roll * (360.0 / 65536.0));
            if (ol_server_step_cmd(&g_live, ci, &ccc)) {
                float wdx = ol_wall_distance((uint32_t)(uintptr_t)psx);
                ol_fire_hit_t fhx;
                ol_server_fire(&g_live, ci, wdx, &fhx);
            }
            *(volatile uint32_t *)(void *)(pmx + 0x04) = tx;
            *(volatile uint32_t *)(void *)(pmx + 0x08) = ccc.buttons;
            *(volatile uint32_t *)(void *)(pmx + 0x0C) = ccc.pitch;
            *(volatile uint32_t *)(void *)(pmx + 0x10) = ccc.yaw;
            *(volatile uint32_t *)(void *)(pmx + 0x14) = ccc.roll;
            *(volatile int8_t *)(void *)(pmx + 0x1E) =
                (int8_t)(ccc.forwardmove > 0 ? 127 :
                         (ccc.forwardmove < 0 ? -127 : 0));
            *(volatile int8_t *)(void *)(pmx + 0x1F) =
                (int8_t)(ccc.rightmove > 0 ? 127 :
                         (ccc.rightmove < 0 ? -127 : 0));
            *(volatile uint8_t *)(void *)(pmx + 0x24) = 0;
            *(volatile uint32_t *)(void *)(psx + 0xB0) =
                ol_live_maxspeed(ci, ccc.buttons, ccc.forwardmove);
            *(volatile uint32_t *)(void *)(psx + 0x24) =
                ((uint32_t)(uintptr_t)&ol_av_stub) ^
                ((uint32_t)(uintptr_t)(psx + 0x20)) ^
                *(volatile uint32_t *)(uintptr_t)0x00E60B78u;
            ((void (__cdecl *)(void *, int))(uintptr_t)0x0041CB40u)(pmx, 0);
            {
                float ox[3], vx[3], ax[3];
                int k;
                for (k = 0; k < 3; ++k) {
                    ox[k] = *(volatile float *)(void *)(psx + 0x30 + k * 4);
                    vx[k] = *(volatile float *)(void *)(psx + 0x3C + k * 4);
                    ax[k] = *(volatile float *)(void *)(psx + 0x160 + k * 4);
                }
                ol_server_update_ps(&g_live, ci, ox, vx, ax);
            }
        }
    }

    if ((g_live_idx % 64u) == 0u) {
        printf("[live] step=%u t=%u origin=(%.1f %.1f %.1f) hp=%d alive=%d "
               "kills=%d deaths=%d shots=%d hits=%d k=%d resp=%d "
               "state=%d round=%d score=%d/%d\n",
               g_live_idx, t,
               g_live.game.players[0].origin[0],
               g_live.game.players[0].origin[1],
               g_live.game.players[0].origin[2],
               g_live.game.players[0].health, g_live.game.players[0].alive,
               g_live.game.players[0].kills, g_live.game.players[0].deaths,
               g_live_shots, g_live_hits, g_live_kills, g_live_respawns,
               g_live.game.state, g_live.game.round,
               g_live.game.team_score[0], g_live.game.team_score[1]);
        fflush(stdout);
        if (g_live_c1 && (g_live_idx % 64u) == 0u) {
            printf("[live] p1 origin=(%.1f %.1f %.1f) hp=%d alive=%d\n",
                   g_live.game.players[1].origin[0],
                   g_live.game.players[1].origin[1],
                   g_live.game.players[1].origin[2],
                   g_live.game.players[1].health,
                   g_live.game.players[1].alive);
            fflush(stdout);
        }
    }
}
static void ol_run_pmove(void)
{
    /* 0x4000, see the g_live_ps comment: PMove reads ps+0x3888/0x3918. */
    static uint8_t *ps = NULL;
    __declspec(align(16)) static uint8_t pm[0x130];
    uint8_t *ucbuf = ol_scratch(3);
    static ol_ucmd_list_t ucl;
    int i;
    int uc_n = 0;                 /* decoded commands available, 0 = synthetic */
    const char *cmdfile = getenv("OL_PM_CMDFILE");
    int uc_turn0 = 0;
    if (!ps) {
        ps = (uint8_t *)VirtualAlloc(NULL, 0x4000u,
                                     MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!ps) { printf("[pmcmd] playerState alloc failed\n"); return; }
    }
    if (cmdfile && *cmdfile) {
        FILE *f = fopen(cmdfile, "rb");
        if (f) {
            int blen = (int)fread(ucbuf, 1, OL_SCRATCH_LEN, f);
            uint32_t key = 0;
            const char *kh = getenv("OL_PM_KEY");
            fclose(f);
            if (kh && *kh) key = (uint32_t)strtoul(kh, NULL, 16);
            if (blen > 0 && ol_usercmd_parse(ucbuf, blen, key, NULL, &ucl)) {
                uc_n = ucl.count;
                printf("[pmcmd] %d commands from '%s' key=%08X reliable=%d",
                       uc_n, cmdfile, key, ucl.reliable_count);
                if (ucl.reliable_count > 0)
                    printf(" first='%s'", ucl.reliable[0]);
                printf("\n");
                fflush(stdout);
            } else {
                printf("[pmcmd] decode FAILED (%d bytes, key=%08X)\n", blen, key);
                fflush(stdout);
            }
        }
    }
    for (i = 0; i < 0x4000; ++i) ps[i] = 0;
    for (i = 0; i < 0x130; ++i) pm[i] = 0;
    *(volatile uint32_t *)(void *)(ps + 0x04) = 5;      /* pm_type */
    *(volatile float *)(void *)(ps + 0x30) = 355.0f;    /* origin */
    *(volatile float *)(void *)(ps + 0x34) = 1371.0f;
    *(volatile float *)(void *)(ps + 0x38) = 32.0f;
    *(volatile uint32_t *)(void *)(ps + 0xA4) = 800;    /* gravity (int) */
    *(volatile uint32_t *)(void *)(ps + 0xB0) = 190;    /* maxspeed (int) */
    *(volatile float *)(void *)(ps + 0xAC) = 1.0f;      /* viewHeight scale */
    /* The AngleVectors pointer stored at ps+0x24 is XOR-obfuscated with a
     * per-session key that the engine rotates (writers at 0x401101..0x401107
     * store into 0xE60B74/0xE60B78).  Decode site (e.g. PM_Friction 0x414853):
     *   target = (ps+0x20) ^ [ps+0x24] ^ [0xE60B78]
     * so encode with the LIVE key and re-encode before every step; a stale
     * 0xFFFFFFFF key makes the engine call a random address (the
     * 0xC000001D / section-2 wild jumps). */
    *(volatile uint32_t *)(void *)(ps + 0x24) =
        ((uint32_t)(uintptr_t)&ol_av_stub) ^
        ((uint32_t)(uintptr_t)(ps + 0x20)) ^
        *(volatile uint32_t *)(uintptr_t)0x00E60B78u;
    printf("[pmkey] av key [0xE60B78]=%08X\n",
           *(volatile uint32_t *)(uintptr_t)0x00E60B78u);
    fflush(stdout);
    *(volatile uint32_t *)(void *)(pm + 0x00) = (uint32_t)(uintptr_t)ps;
    *(volatile uint32_t *)(void *)(pm + 0x04) = 16;     /* cmd serverTime */
    *(volatile uint8_t *)(void *)(pm + 0x1E) = 127;     /* forwardmove */
    *(volatile uint32_t *)(void *)(pm + 0x5C) = 0x02814011u;
    *(volatile uint8_t *)(void *)(pm + 0x128) = 0;
    if (getenv("OL_PM_BASIS")) ol_install_walkmove_probe();
    for (i = 0; i < 3; ++i) {
        g_pmove_from[i] = *(volatile float *)(void *)(ps + 0x30 + i * 4);
        g_pmove_vel[i] = 0.0f;
        g_pmove_to[i] = 0.0f;
    }
    /* 64 x 16 ms forward-move steps through the engine's PMoveSingle. */
    {
        const char *st = getenv("OL_PM_STEPS");
        int steps = st && *st ? atoi(st) : 64;
        if (steps < 1) steps = 1;
        if (steps > 640) steps = 640;
        /* Where is the first wall along +X (the synthesized forward vector)?
         * Sweep the player AABB 4096 units and remember the obstruction. */
        {
            typedef void (__cdecl *bt_fn)(void *, void *, int, int, int, int,
                                          void *, void *);
            float stp[3] = { 355.0f, 1371.0f, 48.0f };
            float enp[3] = { 355.0f + 4096.0f, 1371.0f, 48.0f };
            float smb[6] = { -15.0f, -15.0f, 0.0f, 15.0f, 15.0f, 72.0f };
            uint8_t tr[0x40];
            int k;
            for (k = 0; k < 0x40; ++k) tr[k] = 0;
            ((bt_fn)(uintptr_t)ol_boxtrace8)(tr, stp, 0, 0x02814011, 0, 0, enp, smb);
            printf("[pmwall] +X sweep frac=%.4f hitx=%.1f surf=%08X\n",
                   *(float *)(void *)(tr + 0),
                   355.0f + 4096.0f * *(float *)(void *)(tr + 0),
                   *(uint32_t *)(void *)(tr + 0x10));
            fflush(stdout);
        }
        if (uc_n > 0 && uc_n < steps) steps = uc_n;
        {
            static ol_server_t sv;
            int loop_test = getenv("OL_LOOP_TEST") != NULL;
            if (loop_test) {
                float o1[3] = { 600.0f, 1371.0f, 32.0f };
                ol_server_init(&sv, 0);
                ol_server_join(&sv, 0, 0, NULL, 0.0f);
                ol_server_join(&sv, 1, 1, o1, 0.0f);
                printf("[loop] server online: client0 at spawn, dummy client1 at (600,1371,32)\n");
            }
        for (i = 0; i < steps; ++i) {
            uint32_t yaw_shown = 0;
            /* Refresh the obfuscated AngleVectors pointer with the live key:
             * the engine may rotate it between steps. */
            *(volatile uint32_t *)(void *)(ps + 0x24) =
                ((uint32_t)(uintptr_t)&ol_av_stub) ^
                ((uint32_t)(uintptr_t)(ps + 0x20)) ^
                *(volatile uint32_t *)(uintptr_t)0x00E60B78u;
            if (uc_n > 0) {
                /* A usercmd packet holds at most 32 commands; for longer
                 * runs the same packet is replayed with a rolling time base. */
                const ol_ucmd_t *c = &ucl.cmds[i % uc_n];
                uint32_t tbase = (uint32_t)(i / uc_n) * 512u;
                *(volatile uint32_t *)(void *)(pm + 0x04) = c->time + tbase;
                *(volatile int8_t *)(void *)(pm + 0x1E) =
                    (int8_t)(c->forwardmove > 0 ? 127 : (c->forwardmove < 0 ? -127 : 0));
                *(volatile int8_t *)(void *)(pm + 0x1F) =
                    (int8_t)(c->rightmove > 0 ? 127 : (c->rightmove < 0 ? -127 : 0));
                /* Engine usercmd layout (verified via the basis probe):
                 * +4 serverTime, +8 buttons, +0xC/+0x10/+0x14 = angles[3]
                 * (ints in short-angle units), +0x1E/+0x1F moves.
                 * pm+0x0C.. is what PM_UpdateViewAngles converts into the
                 * float viewangles at ps+0x160/164/168, which in turn feed
                 * the movement basis (real AngleVectors 0x767890 at
                 * PMoveSingle 0x41CFE7). */
                *(volatile uint32_t *)(void *)(pm + 0x08) = c->buttons;
                *(volatile uint32_t *)(void *)(pm + 0x0C) = c->pitch;
                *(volatile uint32_t *)(void *)(pm + 0x10) = c->yaw;
                *(volatile uint32_t *)(void *)(pm + 0x14) = c->roll;
                *(volatile float *)(void *)(ps + 0x160) =
                    (float)((int16_t)c->pitch * (360.0 / 65536.0));
                *(volatile float *)(void *)(ps + 0x164) =
                    (float)((int16_t)c->yaw * (360.0 / 65536.0));
                *(volatile float *)(void *)(ps + 0x168) =
                    (float)((int16_t)c->roll * (360.0 / 65536.0));
                /* float viewangles consumed by the AngleVectors hook live at
                 * ps+0x10; cmd angles are 16-bit full turns. */
                *(volatile float *)(void *)(ps + 0x10) =
                    (float)((int16_t)c->pitch * (360.0 / 65536.0));
                *(volatile float *)(void *)(ps + 0x14) =
                    (float)((int16_t)c->yaw * (360.0 / 65536.0));
                *(volatile float *)(void *)(ps + 0x18) =
                    (float)((int16_t)c->roll * (360.0 / 65536.0));
                /* Equipment state machine: decoded buttons -> fire/reload
                 * events.  Elapsed = cmd delta clamped to 200 ms (reference
                 * battle_service rule). */
                if (getenv("OL_LOOP_TEST")) {
                    if (ol_server_step_cmd(&sv, 0, c)) {
                        float wd = ol_wall_distance((uint32_t)(uintptr_t)ps);
                        ol_fire_hit_t fh;
                        int hitp = ol_server_fire(&sv, 0, wd, &fh);
                        printf("[loop] fire t=%u hit=%d dist=%.0f loc=%d "
                               "vhp=%d wall=%.0f\n",
                               c->time, hitp, hitp ? fh.distance : 0.0f,
                               fh.hitloc, sv.game.players[1].health, wd);
                        fflush(stdout);
                    }
                } else {
                    static ol_equip_t eq;
                    static int eq_ready = 0;
                    static uint32_t eq_prev_t = 0;
                    ol_equip_cmd_t ec;
                    int el;
                    if (!eq_ready) { ol_equip_init(&eq); eq_ready = 1; }
                    ec.time = c->time + tbase;
                    ec.buttons = c->buttons;
                    ec.weapon = c->weapon;
                    el = (int)(ec.time - eq_prev_t);
                    if (el < 0 || el > 200) el = 200;
                    eq_prev_t = ec.time;
                    if (ol_equip_step(&eq, &ec, el)) {
                        printf("[equip] fire t=%u clip=%d state=%d slot=%d\n",
                               ec.time, eq.slots[eq.selected_slot].clip,
                               eq.weapon_state, eq.selected_slot);
                        fflush(stdout);
                        ol_fire_shot((uint32_t)(uintptr_t)ps,
                                     eq.slots[eq.selected_slot].base_index);
                    }
                }
                yaw_shown = c->yaw;
            } else {
                *(volatile uint32_t *)(void *)(pm + 0x04) = 16u * (uint32_t)(i + 1);
            }
            if (i < 3 || (i % 8) == 7) {
                printf("[pmstep] i=%d t=%u yaw=%u o=(%.2f %.2f %.2f) v=(%.2f %.2f %.2f)\n",
                       i, *(volatile uint32_t *)(void *)(pm + 0x04), yaw_shown,
                       *(volatile float *)(void *)(ps + 0x30),
                       *(volatile float *)(void *)(ps + 0x34),
                       *(volatile float *)(void *)(ps + 0x38),
                       *(volatile float *)(void *)(ps + 0x3C),
                       *(volatile float *)(void *)(ps + 0x40),
                       *(volatile float *)(void *)(ps + 0x44));
                fflush(stdout);
            }
            ((void (__cdecl *)(void *, int))(uintptr_t)0x0041CB40u)(pm, 0);
            if (loop_test) {
                float o[3], v[3], a[3];
                int j;
                for (j = 0; j < 3; ++j) {
                    o[j] = *(volatile float *)(void *)(ps + 0x30 + j * 4);
                    v[j] = *(volatile float *)(void *)(ps + 0x3C + j * 4);
                    a[j] = *(volatile float *)(void *)(ps + 0x160 + j * 4);
                }
                ol_server_update_ps(&sv, 0, o, v, a);
                if (i < 3 || (i % 8) == 7) {
                    printf("[loop] i=%d origin=(%.2f %.2f %.2f) hp=%d alive=%d "
                           "kills=%d deaths=%d\n",
                           i, sv.game.players[0].origin[0],
                           sv.game.players[0].origin[1],
                           sv.game.players[0].origin[2],
                           sv.game.players[0].health, sv.game.players[0].alive,
                           sv.game.players[0].kills, sv.game.players[0].deaths);
                    fflush(stdout);
                }
            }
        }
        }
    }
    for (i = 0; i < 3; ++i) {
        g_pmove_to[i] = *(volatile float *)(void *)(ps + 0x30 + i * 4);
        g_pmove_vel[i] = *(volatile float *)(void *)(ps + 0x3C + i * 4);
    }
}
static int __declspec(naked) ol_cm_leafnum(void)
{
    __asm {
        mov edi, dword ptr [g_cm_pt]
        mov eax, 0x00665980
        call eax
        ret
    }
}
static uint8_t *g_stub_page = 0;
static uint32_t g_stub_count = 0;
static uint8_t *g_wrap_page = 0;
static void dump_fault_live(EXCEPTION_POINTERS *ep);

static void __cdecl invalid_param_noop(const wchar_t *expr, const wchar_t *func,
                                       const wchar_t *file, unsigned int line,
                                       uintptr_t pReserved)
{
    (void)expr; (void)func; (void)file; (void)line; (void)pReserved;
}

static void wfile(const char *s, int n)
{
    DWORD wrote = 0;
    if (g_log != INVALID_HANDLE_VALUE && n > 0) WriteFile(g_log, s, (DWORD)n, &wrote, NULL);
}

static void whex(uint32_t v, char *out)
{
    static const char *hex = "0123456789ABCDEF";
    int i;
    out[0] = '0'; out[1] = 'x';
    for (i = 0; i < 8; ++i) out[2 + i] = hex[(v >> (28 - i * 4)) & 0xF];
    out[10] = 0;
}

static void wdec(uint32_t v, char *out)
{
    char tmp[12];
    int n = 0, i;
    if (!v) { out[0] = '0'; out[1] = 0; return; }
    while (v) { tmp[n++] = (char)('0' + v % 10); v /= 10; }
    for (i = 0; i < n; ++i) out[i] = tmp[n - 1 - i];
    out[n] = 0;
}

/* Called by the null-D3D9 vtable thunks to record each method call (vt: 0 =
 * IDirect3D9Ex factory, 1 = IDirect3DDevice9Ex).  Capped so a hot loop cannot
 * flood the log; the target crash happens early in renderer init. */
void ol_d3dlog(int vt, int idx)
{
    static int n = 0;
    char line[48], d[12];
    int k = 0, i;
    const char *p;
    if (n++ > 20000) return;
    p = "[d3d9] vt="; while (*p) line[k++] = *p++;
    wdec((uint32_t)vt, d); for (i = 0; d[i]; ++i) line[k++] = d[i];
    p = " idx="; while (*p) line[k++] = *p++;
    wdec((uint32_t)idx, d); for (i = 0; d[i]; ++i) line[k++] = d[i];
    line[k++] = '\r'; line[k++] = '\n';
    wfile(line, k);
}

static volatile uint32_t g_main_tid = 0;

/* Probe for the error/print routine at 0x77C930: log each call's caller and the
 * first four stack args, to catch the "%s" == 0x8 that crashes sprintf inside. */
static void __cdecl mark_esp(uint32_t va, uint32_t esp)
{
    static int cnt = 0;
    char line[200], h[12], d[12];
    int n = 0, i;
    uint32_t *s = (uint32_t *)(uintptr_t)esp;
    const char *p;
    (void)va;
    if (cnt++ > 4000) return;
    p = "[p77] ra="; while (*p) line[n++] = *p++;
    whex(s[0], h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    p = " a0="; while (*p) line[n++] = *p++;
    whex(s[1], h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    p = " a1="; while (*p) line[n++] = *p++;
    whex(s[2], h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    p = " a2="; while (*p) line[n++] = *p++;
    whex(s[3], h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    p = " a3="; while (*p) line[n++] = *p++;
    whex(s[4], h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    p = " tid="; while (*p) line[n++] = *p++;
    wdec((uint32_t)(uintptr_t)GetCurrentThreadId(), d); for (i = 0; d[i]; ++i) line[n++] = d[i];
    p = " mtid="; while (*p) line[n++] = *p++;
    wdec((uint32_t)g_main_tid, d); for (i = 0; d[i]; ++i) line[n++] = d[i];
    p = " stack:"; while (*p) line[n++] = *p++;
    {
        int shown = 0, j;
        for (j = 0; j < 96 && shown < 6 && n < 180; ++j) {
            uint32_t v = s[j];
            if (v >= 0x00400000u && v < 0x0EA59000u) {
                line[n++] = ' ';
                whex(v, h); for (i = 0; h[i]; ++i) line[n++] = h[i];
                ++shown;
            }
        }
    }
    line[n++] = '\r'; line[n++] = '\n';
    wfile(line, n);
}

static void install_77c930_probe(void)
{
    uint8_t *p = (uint8_t *)(uintptr_t)(ENGINE_BASE + 0x0037C930u);
    uint8_t orig[6];
    uint8_t *stub;
    DWORD old = 0;
    int32_t rel;
    int k = 0, i;
    if (!(p[0] == 0x55 && p[1] == 0x8B && p[2] == 0xEC && p[3] == 0x83 && p[4] == 0xE4 && p[5] == 0xF8)) return;
    memcpy(orig, p, 6);
    stub = (uint8_t *)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!stub) return;
    stub[k++] = 0x60;                                              /* pushad */
    stub[k++] = 0xFF; stub[k++] = 0x74; stub[k++] = 0x24; stub[k++] = 0x0C; /* push [esp+0xc] = orig esp */
    stub[k++] = 0x68; *(uint32_t *)(stub + k) = (uint32_t)(ENGINE_BASE + 0x0037C930u); k += 4; /* push va */
    stub[k++] = 0xE8; rel = (int32_t)((uintptr_t)&mark_esp - (uintptr_t)(stub + k + 4)); *(int32_t *)(stub + k) = rel; k += 4;
    stub[k++] = 0x83; stub[k++] = 0xC4; stub[k++] = 0x08;          /* add esp,8 */
    stub[k++] = 0x61;                                              /* popad */
    memcpy(stub + k, orig, 6); k += 6;                             /* replay prologue */
    stub[k++] = 0xE9; rel = (int32_t)((uintptr_t)(p + 6) - (uintptr_t)(stub + k + 4)); *(int32_t *)(stub + k) = rel; k += 4;
    if (!VirtualProtect(p, 16, PAGE_EXECUTE_READWRITE, &old)) return;
    p[0] = 0xE9;
    rel = (int32_t)((uintptr_t)stub - (uintptr_t)(p + 5));
    *(int32_t *)(p + 1) = rel;
    for (i = 5; i < 6; ++i) p[i] = 0x90;
    VirtualProtect(p, 16, old, &old);
    printf("[probe] 0x77C930 call probe installed\n");
}

/* Probe for the engine's printf-style routine at 0x4F82E0: record the caller,
 * the format-string pointer and its contents (up to 96 chars).  This names the
 * message printed just before the fatal longjmp during renderer init. */
static void __cdecl mark_pf(uint32_t esp)
{
    static int cnt = 0;
    uint32_t *s = (uint32_t *)(uintptr_t)esp;
    char line[320], h[12];
    int n = 0, i;
    const char *p;
    if (cnt++ > 20000) return;
    p = "[pf] ra="; while (*p) line[n++] = *p++;
    whex(s[0], h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    p = " a0="; while (*p) line[n++] = *p++;
    whex(s[1], h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    p = " fmt="; while (*p) line[n++] = *p++;
    whex(s[2], h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    p = " a2="; while (*p) line[n++] = *p++;
    whex(s[3], h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    p = " a3="; while (*p) line[n++] = *p++;
    whex(s[4], h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    p = " :"; while (*p) line[n++] = *p++;
    {
        uint32_t fv = s[2];
        const char *f = (const char *)(uintptr_t)fv;
        if (fv >= 0x00400000u && fv < 0x0EA59000u) {
            int k;
            for (k = 0; k < 96 && n < 290; ++k) {
                char c = f[k];
                if (!c) break;
                if (c == '\r' || c == '\n' || c == '\t') c = ' ';
                if ((unsigned char)c < 0x20) c = '.';
                line[n++] = c;
            }
        }
    }
    {
        MEMORY_BASIC_INFORMATION mb;
        if (s[3] >= 0x00010000u && s[3] < 0x7FFE0000u &&
            VirtualQuery((LPCVOID)(uintptr_t)s[3], &mb, sizeof(mb)) &&
            mb.State == MEM_COMMIT && n < 280) {
            const char *a = (const char *)(uintptr_t)s[3];
            int k;
            line[n++] = ' '; line[n++] = '[';
            for (k = 0; k < 40 && n < 300; ++k) {
                char c = a[k];
                if (!c) break;
                line[n++] = (c >= 32 && c < 127) ? c : '.';
            }
            line[n++] = ']';
        }
    }
    line[n++] = '\r'; line[n++] = '\n';
    wfile(line, n);
}

/* Probe the engine WndProc at 0x780860: log (hwnd, msg, wparam, lparam). */
static void install_wndproc_probe(void)
{
    uint8_t *p = (uint8_t *)(uintptr_t)(ENGINE_BASE + 0x00380860u);
    uint8_t orig[6];
    uint8_t *stub;
    DWORD old = 0;
    int32_t rel;
    int k = 0, i;
    if (!(p[0] == 0x55 && p[1] == 0x8B && p[2] == 0xEC && p[3] == 0x83 && p[4] == 0xE4 && p[5] == 0xF8)) return;
    memcpy(orig, p, 6);
    stub = (uint8_t *)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!stub) return;
    stub[k++] = 0x60;                                              /* pushad */
    stub[k++] = 0xFF; stub[k++] = 0x74; stub[k++] = 0x24; stub[k++] = 0x0C; /* push orig esp */
    stub[k++] = 0x68; *(uint32_t *)(stub + k) = (uint32_t)(ENGINE_BASE + 0x00380860u); k += 4;
    stub[k++] = 0xE8; rel = (int32_t)((uintptr_t)&mark_esp - (uintptr_t)(stub + k + 4)); *(int32_t *)(stub + k) = rel; k += 4;
    stub[k++] = 0x83; stub[k++] = 0xC4; stub[k++] = 0x08;          /* add esp,8 */
    stub[k++] = 0x61;                                              /* popad */
    memcpy(stub + k, orig, 6); k += 6;
    stub[k++] = 0xE9; rel = (int32_t)((uintptr_t)(p + 6) - (uintptr_t)(stub + k + 4)); *(int32_t *)(stub + k) = rel; k += 4;
    if (!VirtualProtect(p, 16, PAGE_EXECUTE_READWRITE, &old)) return;
    p[0] = 0xE9;
    rel = (int32_t)((uintptr_t)stub - (uintptr_t)(p + 5));
    *(int32_t *)(p + 1) = rel;
    p[5] = 0x90;
    VirtualProtect(p, 16, old, &old);
    printf("[probe] WndProc probe installed\n");
}

/* Log every DB_LoadAssetInternal (0x49CF30) request: type + name string. */
static void __cdecl mark_db(uint32_t esp)
{
    static int cnt = 0;
    uint32_t *s = (uint32_t *)(uintptr_t)esp;
    char line[220], h[12];
    int n = 0, i;
    const char *q;
    uint32_t type = s[1], name = s[2];
    if (cnt++ > 4000) return;
    q = "[dbq] ra="; while (*q) line[n++] = *q++;
    whex(s[0], h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    q = " type="; while (*q) line[n++] = *q++;
    whex(type, h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    q = " name="; while (*q) line[n++] = *q++;
    whex(name, h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    q = " :"; while (*q) line[n++] = *q++;
    if (name >= 0x00400000u && name < 0x0EA59000u) {
        const char *f = (const char *)(uintptr_t)name;
        int k;
        for (k = 0; k < 64 && n < 200; ++k) {
            char c = f[k];
            if (!c) break;
            if ((unsigned char)c < 0x20) c = '.';
            line[n++] = c;
        }
    }
    line[n++] = '\r'; line[n++] = '\n';
    wfile(line, n);
}

static void install_db_probe(void)
{
    uint8_t *p = (uint8_t *)(uintptr_t)(ENGINE_BASE + 0x0009CF30u);
    uint8_t orig[6];
    uint8_t *stub;
    DWORD old = 0;
    int32_t rel;
    int k = 0, i;
    if (!(p[0] == 0x55 && p[1] == 0x8B && p[2] == 0xEC && p[3] == 0x83 && p[4] == 0xE4 && p[5] == 0xF8)) return;
    memcpy(orig, p, 6);
    stub = (uint8_t *)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!stub) return;
    stub[k++] = 0x60;
    stub[k++] = 0xFF; stub[k++] = 0x74; stub[k++] = 0x24; stub[k++] = 0x0C;
    stub[k++] = 0xE8; rel = (int32_t)((uintptr_t)&mark_db - (uintptr_t)(stub + k + 4)); *(int32_t *)(stub + k) = rel; k += 4;
    stub[k++] = 0x83; stub[k++] = 0xC4; stub[k++] = 0x04;
    stub[k++] = 0x61;
    memcpy(stub + k, orig, 6); k += 6;
    stub[k++] = 0xE9; rel = (int32_t)((uintptr_t)(p + 6) - (uintptr_t)(stub + k + 4)); *(int32_t *)(stub + k) = rel; k += 4;
    if (!VirtualProtect(p, 16, PAGE_EXECUTE_READWRITE, &old)) return;
    p[0] = 0xE9;
    rel = (int32_t)((uintptr_t)stub - (uintptr_t)(p + 5));
    *(int32_t *)(p + 1) = rel;
    p[5] = 0x90;
    VirtualProtect(p, 16, old, &old);
    printf("[probe] DB query probe installed\n");
}

/* DB_LoadAssetInternal 0x49CF30, miss path: after the finder returns NULL the
 * code either (a) enters the create branch when the caller is the async IFS
 * worker thread, or (b) polls two completion events forever.  For any other
 * thread a missing asset must be a plain NULL result (what the engine returns
 * for arg3==0), never a hang.  Rewrite the 6-byte `jne 0x49D0BA` at 0x49CFDB
 * into `jmp 0x49D355` (xor eax,eax; pop regs; ret).  The lock taken at
 * 0x49A82E has already been released at 0x49CFCB, and the frame is intact. */
/* 0xBD9C50 loads ~93 type-5 technique sets and Com_Errors on any NULL.  The
 * zone that should register them is not loaded at this point (DB holds only a
 * handful of assets), so tolerate missing technique sets for headless init:
 * turn the `jne skip-error` at 0xBD9C7E into an unconditional jump. */
static void install_technique_null_tolerance(void)
{
    uint8_t *p = (uint8_t *)(uintptr_t)(ENGINE_BASE + 0x007D9C7Eu);
    DWORD old = 0;
    if (getenv("OL_TECHSTRICT")) return;
    if (!(p[0] == 0x75 && p[1] == 0x11)) {
        printf("[probe] technique tolerance: unexpected bytes %02X %02X\n", p[0], p[1]);
        return;
    }
    if (!VirtualProtect(p, 2, PAGE_EXECUTE_READWRITE, &old)) return;
    p[0] = 0xEB;   /* jmp +0x11: skip the NULL Com_Error */
    VirtualProtect(p, 2, old, &old);
    printf("[probe] missing technique set -> tolerated (0xBD9C7E)\n");
}

static void install_db_miss_null_patch(void)
{
    uint8_t *p = (uint8_t *)(uintptr_t)(ENGINE_BASE + 0x0009CFDBu);
    DWORD old = 0;
    if (getenv("OL_DBNULL_OFF")) return;
    if (!(p[0] == 0x0F && p[1] == 0x85)) {
        printf("[probe] db miss patch: unexpected bytes %02X %02X\n", p[0], p[1]);
        return;
    }
    if (!VirtualProtect(p, 6, PAGE_EXECUTE_READWRITE, &old)) return;
    p[0] = 0xE9;
    *(int32_t *)(p + 1) = (int32_t)(0x0049D355u - (0x0049CFDBu + 5));
    p[5] = 0x90;
    VirtualProtect(p, 6, old, &old);
    printf("[probe] DB miss now returns NULL (0x49CFDB -> 0x49D355)\n");
}

static void install_printf_probe(void)
{
    uint8_t *p = (uint8_t *)(uintptr_t)(ENGINE_BASE + 0x000F82E0u);
    uint8_t orig[6];
    uint8_t *stub;
    DWORD old = 0;
    int32_t rel;
    int k = 0, i;
    if (!(p[0] == 0x55 && p[1] == 0x8B && p[2] == 0xEC && p[3] == 0x83 && p[4] == 0xE4 && p[5] == 0xF8)) return;
    memcpy(orig, p, 6);
    stub = (uint8_t *)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!stub) return;
    stub[k++] = 0x60;                                              /* pushad */
    stub[k++] = 0xFF; stub[k++] = 0x74; stub[k++] = 0x24; stub[k++] = 0x0C; /* push orig esp */
    stub[k++] = 0xE8; rel = (int32_t)((uintptr_t)&mark_pf - (uintptr_t)(stub + k + 4)); *(int32_t *)(stub + k) = rel; k += 4;
    stub[k++] = 0x83; stub[k++] = 0xC4; stub[k++] = 0x04;          /* add esp,4 */
    stub[k++] = 0x61;                                              /* popad */
    memcpy(stub + k, orig, 6); k += 6;
    stub[k++] = 0xE9; rel = (int32_t)((uintptr_t)(p + 6) - (uintptr_t)(stub + k + 4)); *(int32_t *)(stub + k) = rel; k += 4;
    if (!VirtualProtect(p, 16, PAGE_EXECUTE_READWRITE, &old)) return;
    p[0] = 0xE9;
    rel = (int32_t)((uintptr_t)stub - (uintptr_t)(p + 5));
    *(int32_t *)(p + 1) = rel;
    for (i = 5; i < 6; ++i) p[i] = 0x90;
    VirtualProtect(p, 16, old, &old);
    printf("[probe] 0x4F82E0 printf probe installed\n");
}

/* --- "impossible" value capture -------------------------------------------
 * Several crashes come from the engine reading a vtable/object pointer out of
 * a memory image that was dumped from a live process: the pointer field still
 * holds the *dump's* heap value.  Rather than patch each site, record every
 * suspect pointer the engine actually loads, then rewrite those image fields
 * to zero at startup.  The field is a pointer that is either unmapped, or
 * points at data whose first dword is not a code address. */
#define IMP_MAX 128
static uint32_t g_imp_va[IMP_MAX];       /* image address of the field */
static uint32_t g_imp_val[IMP_MAX];      /* value that was read */
static unsigned g_imp_n = 0;

static void note_impossible(uint32_t field_va, uint32_t val)
{
    unsigned i;
    char line[128], h1[12], h2[12];
    int n = 0;
    const char *p;
    for (i = 0; i < g_imp_n; ++i) if (g_imp_va[i] == field_va) return;
    if (g_imp_n >= IMP_MAX) return;
    g_imp_va[g_imp_n] = field_va;
    g_imp_val[g_imp_n] = val;
    ++g_imp_n;
    whex(field_va, h1); whex(val, h2);
    p = "[impossible] field="; while (*p) line[n++] = *p++;
    for (i = 0; h1[i]; ++i) line[n++] = h1[i];
    p = " value="; while (*p) line[n++] = *p++;
    for (i = 0; h2[i]; ++i) line[n++] = h2[i];
    line[n++] = '\r'; line[n++] = '\n';
    wfile(line, n);
}

/* Dump every recorded field to a file the boot path can consume. */
static void write_impossible_list(const char *path)
{
    HANDLE h;
    char buf[64];
    unsigned i;
    DWORD wrote;
    h = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    for (i = 0; i < g_imp_n; ++i) {
        char *p = buf;
        const char *q = "0x";
        while (*q) *p++ = *q++;
        whex(g_imp_va[i], p); p += 10;
        *p++ = '\n';
        WriteFile(h, buf, (DWORD)(p - buf), &wrote, NULL);
    }
    CloseHandle(h);
}

/* Slots whose return value is itself called by the engine (e.g. RVA 0x849356:
 * `call edi` then `call eax`).  Returning an index/NULL crashes; hand back a
 * harmless function instead so the boot can proceed and reveal the next slot. */
static int __cdecl ol_dummy_fn(void) { return 0; }

static int is_dummy_slot(uint32_t va)
{
    return va == 0x00CA82F0u;
}

/* cdecl: called from the generated stub with one pushed argument. */
void __cdecl ol_probe_log(uint32_t idx){
    void **ra = (void **)_AddressOfReturnAddress();
    uint32_t va = IAT_BEGIN + idx * 4;
    uint32_t site = (uint32_t)(uintptr_t)ra[2]; /* engine's return address */
    char line[160], h1[12], h2[12], d1[12];
    int n = 0, i;
    int slot = -1;

    ol_diag_init();
    if (!g_diag_ready) return;
    for (i = 0; i < (int)g_distinct; ++i) {
        if (g_seen_va[i] == va) { slot = i; break; }
    }
    if (slot < 0 && g_distinct < 512) {
        slot = (int)g_distinct++;
        g_seen_va[slot] = va;
        g_seen_site[slot] = site;
        g_seen_count[slot] = 0;
    }
    if (slot >= 0) ++g_seen_count[slot];
    ++g_calls;
    g_ring_va[g_ring_n & 63] = va;
    g_ring_site[g_ring_n & 63] = site;
    ++g_ring_n;
    if (g_calls > kLogLimit) return;

    whex(va, h1); whex(site, h2); wdec(g_calls, d1);
    {
        const char *p = "[slot "; while (*p) line[n++] = *p++;
        for (i = 0; h1[i]; ++i) line[n++] = h1[i];
        p = "] call#"; while (*p) line[n++] = *p++;
        for (i = 0; d1[i]; ++i) line[n++] = d1[i];
        p = " site="; while (*p) line[n++] = *p++;
        for (i = 0; h2[i]; ++i) line[n++] = h2[i];
        line[n++] = '\r'; line[n++] = '\n';
    }
    wfile(line, n);
}

/* Client-only subsystem initialisers that must not run in a dedicated server.
 * Patch entry to `xor eax,eax; ret` (return success, do nothing). */
/* Com_Frame counter: proves the authoritative frame loop is running. */
static volatile unsigned g_frames = 0;
static volatile uint32_t g_frame_t0 = 0;
static void __cdecl frame_probe(void)
{
    unsigned f = ++g_frames;
    if (f == 1) g_frame_t0 = GetTickCount();
    if (f == 1 || f == 128 || f == 1024 || (f % 4096u) == 0) {
        char line[128], h[12];
        int n = 0;
        const char *q = "[frame] Com_Frame entered, count=";
        whex(f, h);
        while (*q) line[n++] = *q++;
        for (int i = 0; h[i]; ++i) line[n++] = h[i];
        q = " t_ms="; while (*q) line[n++] = *q++;
        whex(GetTickCount() - g_frame_t0, h);
        for (int i = 0; h[i]; ++i) line[n++] = h[i];
        line[n++] = '\r'; line[n++] = '\n';
        wfile(line, n);
        printf("[probe] Com_Frame #%u\n", f);
    }
}

static void install_frame_probe(void)
{
    uint8_t *p = (uint8_t *)(uintptr_t)(ENGINE_BASE + 0x000FEA20u);
    uint8_t *stub;
    DWORD old = 0;
    int32_t rel;
    /* The E9 we install overwrites the first FIVE bytes (push ebp; mov ebp,esp;
     * push esi; push edi).  The stub must replay them verbatim and then resume
     * at p+5 -- jumping to p+1 would land in the middle of our own rel32. */
    if (p[0] != 0x55 || p[1] != 0x8B || p[2] != 0xEC) {
        printf("[probe] Com_Frame prologue unexpected\n");
        return;
    }
    stub = (uint8_t *)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!stub) return;
    stub[0] = 0x60;                       /* pushad */
    stub[1] = 0xE8;                       /* call frame_probe */
    rel = (int32_t)((uintptr_t)&frame_probe - (uintptr_t)(stub + 6));
    *(int32_t *)(stub + 2) = rel;
    stub[6] = 0x61;                       /* popad */
    stub[7] = p[0];                       /* replay: push ebp */
    stub[8] = p[1];                       /*         mov ebp,esp */
    stub[9] = p[2];
    stub[10] = p[3];                      /*         push esi */
    stub[11] = p[4];                      /*         push edi */
    stub[12] = 0xE9;
    rel = (int32_t)((uintptr_t)(p + 5) - (uintptr_t)(stub + 17));
    *(int32_t *)(stub + 13) = rel;
    if (!VirtualProtect(p, 8, PAGE_EXECUTE_READWRITE, &old)) return;
    p[0] = 0xE9;
    rel = (int32_t)((uintptr_t)stub - (uintptr_t)(p + 5));
    *(int32_t *)(p + 1) = rel;
    VirtualProtect(p, 8, old, &old);
    printf("[probe] Com_Frame probe installed\n");
}

/* --- engine thread sampler -------------------------------------------------
 * Every engine thread enters through 0x67C690, which is a C function, so we can
 * wrap it and have each thread record its identity in a slot table.  A separate
 * sampling thread then walks the table, opens each thread and reads its EIP from
 * the thread context -- that is what tells us where the main thread is stuck. */
#define MAX_TRACKED 32
static volatile uint32_t g_tid[MAX_TRACKED];
static volatile uint32_t g_body[MAX_TRACKED];
static volatile int g_tid_count = 0;

static int safe_rd32(uint32_t va, uint32_t *out);   /* defined below; used by the sampler */
static LONG CALLBACK veh_first_chance(EXCEPTION_POINTERS *ep);  /* re-registered by the idle thread */

static DWORD WINAPI sampler_thread(LPVOID param)
{
    uint32_t prev_frames = 0;
    uint32_t prev_tick = GetTickCount();
    (void)param;
    for (;;) {
        int i;
        Sleep(3000);
        wfile("---- sample ----\r\n", 17);
        {
            uint32_t now = GetTickCount();
            uint32_t cur = g_frames;
            uint32_t df = cur - prev_frames;
            uint32_t dt = now - prev_tick;
            char sline[256], h1[12];
            int sn = 0;
            const char *sq;
            HANDLE ev60 = (HANDLE)(uintptr_t)*(volatile uint32_t *)(uintptr_t)0x07886E60u;
            HANDLE ev64 = (HANDLE)(uintptr_t)*(volatile uint32_t *)(uintptr_t)0x07886E64u;
            HANDLE ev9c = (HANDLE)(uintptr_t)*(volatile uint32_t *)(uintptr_t)0x07886B9Cu;
            uint32_t w60 = ev60 ? (uint32_t)WaitForSingleObject(ev60, 0) : 0xFFFFFFFFu;
            uint32_t w64 = ev64 ? (uint32_t)WaitForSingleObject(ev64, 0) : 0xFFFFFFFFu;
            uint32_t w9c = ev9c ? (uint32_t)WaitForSingleObject(ev9c, 0) : 0xFFFFFFFFu;
            prev_frames = cur; prev_tick = now;
            sq = "[frame_rate] frames="; while (*sq) sline[sn++] = *sq++;
            wdec(cur, h1); for (int t = 0; h1[t]; ++t) sline[sn++] = h1[t];
            sq = " delta="; while (*sq) sline[sn++] = *sq++;
            wdec(df, h1); for (int t = 0; h1[t]; ++t) sline[sn++] = h1[t];
            sq = " dt_ms="; while (*sq) sline[sn++] = *sq++;
            wdec(dt, h1); for (int t = 0; h1[t]; ++t) sline[sn++] = h1[t];
            sline[sn++] = '\r'; sline[sn++] = '\n';
            wfile(sline, sn);
            sn = 0;
            sq = "[syncstate] 10BA354="; while (*sq) sline[sn++] = *sq++;
            whex(*(volatile uint32_t *)(uintptr_t)0x010BA354u, h1); for (int t = 0; h1[t]; ++t) sline[sn++] = h1[t];
            sq = " 10BA358="; while (*sq) sline[sn++] = *sq++;
            whex(*(volatile uint32_t *)(uintptr_t)0x010BA358u, h1); for (int t = 0; h1[t]; ++t) sline[sn++] = h1[t];
            sq = " 239B11C="; while (*sq) sline[sn++] = *sq++;
            whex(*(volatile uint32_t *)(uintptr_t)0x0239B11Cu, h1); for (int t = 0; h1[t]; ++t) sline[sn++] = h1[t];
            sq = " 1CDAF1C="; while (*sq) sline[sn++] = *sq++;
            whex(*(volatile uint32_t *)(uintptr_t)0x01CDAF1Cu, h1); for (int t = 0; h1[t]; ++t) sline[sn++] = h1[t];
            sq = " evE60="; while (*sq) sline[sn++] = *sq++;
            whex(w60, h1); for (int t = 0; h1[t]; ++t) sline[sn++] = h1[t];
            sq = " evE64="; while (*sq) sline[sn++] = *sq++;
            whex(w64, h1); for (int t = 0; h1[t]; ++t) sline[sn++] = h1[t];
            sq = " evB9C="; while (*sq) sline[sn++] = *sq++;
            whex(w9c, h1); for (int t = 0; h1[t]; ++t) sline[sn++] = h1[t];
            sline[sn++] = '\r'; sline[sn++] = '\n';
            wfile(sline, sn);
        }
        /* main thread first: it is the one that must reach Com_Frame */
        {
            uint32_t tid = g_main_tid;
            HANDLE h;
            CONTEXT ctx;
            char line[384], h1[12], h2[12];
            int n = 0;
            const char *q;
            if (tid) {
                h = OpenThread(THREAD_GET_CONTEXT | THREAD_SUSPEND_RESUME | THREAD_QUERY_INFORMATION,
                               FALSE, tid);
                if (h) {
                    SuspendThread(h);
                    ctx.ContextFlags = CONTEXT_CONTROL;
                    if (GetThreadContext(h, &ctx)) {
                        q = "[mainthread] tid="; while (*q) line[n++] = *q++;
                        whex(tid, h1);
                        for (int t = 0; h1[t]; ++t) line[n++] = h1[t];
                        q = " eip="; while (*q) line[n++] = *q++;
                        whex((uint32_t)ctx.Eip, h2);
                        for (int t = 0; h2[t]; ++t) line[n++] = h2[t];
                        q = " rva="; while (*q) line[n++] = *q++;
                        whex((uint32_t)ctx.Eip - 0x400000u, h2);
                        for (int t = 0; h2[t]; ++t) line[n++] = h2[t];
                        q = " ebp="; while (*q) line[n++] = *q++;
                        whex((uint32_t)ctx.Ebp, h2);
                        for (int t = 0; h2[t]; ++t) line[n++] = h2[t];
                        {
                            MEMORY_BASIC_INFORMATION mbi;
                            if (VirtualQuery((LPCVOID)(uintptr_t)ctx.Eip, &mbi, sizeof(mbi)))
                            {
                                q = " mod="; while (*q) line[n++] = *q++;
                                whex((uint32_t)(uintptr_t)mbi.AllocationBase, h2);
                                for (int t = 0; h2[t]; ++t) line[n++] = h2[t];
                                {
                                    char mp[MAX_PATH];
                                    DWORD ml = GetModuleFileNameA((HMODULE)(uintptr_t)mbi.AllocationBase, mp, MAX_PATH);
                                    if (ml) {
                                        const char *bn = mp;
                                        for (DWORD z2 = 0; z2 < ml; ++z2) if (mp[z2] == '\\' || mp[z2] == '/') bn = mp + z2 + 1;
                                        q = " name="; while (*q) line[n++] = *q++;
                                        for (const char *z2 = bn; *z2 && n < 300; ++z2) line[n++] = *z2;
                                    }
                                }
                            }
                        }
                        line[n++] = '\r'; line[n++] = '\n';
                        wfile(line, n);
                        /* walk the frame chain from the sampled EBP */
                        {
                            uint32_t ebp = (uint32_t)ctx.Ebp;
                            int k;
                            for (k = 0; k < 16 && ebp > 0x10000u && !(ebp & 3u) &&
                                        ebp < 0x7FFE0000u; ++k) {
                                uint32_t ra, nx;
                                int z = 0;
                                const char *p5 = "[mainframe] #";
                                if (!safe_rd32(ebp + 4u, &ra) || !safe_rd32(ebp, &nx)) break;
                                if (!ra) break;
                                while (*p5) line[z++] = *p5++;
                                line[z++] = (char)('0' + (k / 10) % 10);
                                line[z++] = (char)('0' + k % 10);
                                p5 = " ra="; while (*p5) line[z++] = *p5++;
                                whex(ra, h2);
                                for (int t = 0; h2[t]; ++t) line[z++] = h2[t];
                                p5 = " rva="; while (*p5) line[z++] = *p5++;
                                whex(ra - 0x400000u, h2);
                                for (int t = 0; h2[t]; ++t) line[z++] = h2[t];
                                line[z++] = '\r'; line[z++] = '\n';
                                wfile(line, z);
                                ebp = nx;
                            }
                        }
                        /* Raw stack scan: EBP chains are unreliable once host
                         * stubs/win32u frames are in between.  Log every dword
                         * on the main stack that looks like an image address. */
                        {
                            uint32_t sp = (uint32_t)ctx.Esp;
                            int d, hits = 0;
                            for (d = 0; d < 0x400 && hits < 48; ++d) {
                                uint32_t v;
                                if (!safe_rd32(sp + (uint32_t)d * 4u, &v)) break;
                                if (v >= 0x00400000u && v < 0x012659000u) {
                                    char sl[96], h3[12];
                                    int z = 0;
                                    const char *p6 = "[stackscan] +";
                                    while (*p6) sl[z++] = *p6++;
                                    whex((uint32_t)d * 4u, h3);
                                    for (int t = 0; h3[t]; ++t) sl[z++] = h3[t];
                                    p6 = " va="; while (*p6) sl[z++] = *p6++;
                                    whex(v, h3);
                                    for (int t = 0; h3[t]; ++t) sl[z++] = h3[t];
                                    sl[z++] = '\r'; sl[z++] = '\n';
                                    wfile(sl, z);
                                    ++hits;
                                }
                            }
                        }
                    }
                    ResumeThread(h);
                    CloseHandle(h);
                }
            }
        }
        for (i = 0; i < g_tid_count && i < MAX_TRACKED; ++i) {
            uint32_t tid = g_tid[i];
            HANDLE h;
            CONTEXT ctx;
            char line[192], h1[12], h2[12], h3[12];
            int n = 0;
            const char *q;
            if (!tid) continue;
            h = OpenThread(THREAD_GET_CONTEXT | THREAD_SUSPEND_RESUME | THREAD_QUERY_INFORMATION,
                           FALSE, tid);
            if (!h) continue;
            SuspendThread(h);
            ctx.ContextFlags = CONTEXT_CONTROL;
            if (GetThreadContext(h, &ctx)) {
                q = "[thread] tid="; while (*q) line[n++] = *q++;
                whex(tid, h1);
                for (int t = 0; h1[t]; ++t) line[n++] = h1[t];
                q = " body="; while (*q) line[n++] = *q++;
                whex(g_body[i], h2);
                for (int t = 0; h2[t]; ++t) line[n++] = h2[t];
                q = " eip="; while (*q) line[n++] = *q++;
                whex((uint32_t)ctx.Eip, h3);
                for (int t = 0; h3[t]; ++t) line[n++] = h3[t];
                q = " rva="; while (*q) line[n++] = *q++;
                whex((uint32_t)ctx.Eip - 0x400000u, h3);
                for (int t = 0; h3[t]; ++t) line[n++] = h3[t];
                line[n++] = '\r'; line[n++] = '\n';
                wfile(line, n);
                if (g_body[i] == 0x0049F2E0u) {
                    uint32_t ebp = (uint32_t)ctx.Ebp;
                    int k;
                    for (k = 0; k < 12 && ebp > 0x10000u && !(ebp & 3u) && ebp < 0x7FFE0000u; ++k) {
                        uint32_t ra, nx;
                        int z = 0;
                        const char *p5 = "[ifsframe] #";
                        if (!safe_rd32(ebp + 4u, &ra) || !safe_rd32(ebp, &nx)) break;
                        if (!ra) break;
                        while (*p5) line[z++] = *p5++;
                        line[z++] = (char)('0' + (k / 10) % 10);
                        line[z++] = (char)('0' + k % 10);
                        p5 = " ra="; while (*p5) line[z++] = *p5++;
                        whex(ra, h3); for (int t = 0; h3[t]; ++t) line[z++] = h3[t];
                        p5 = " rva="; while (*p5) line[z++] = *p5++;
                        whex(ra - 0x400000u, h3); for (int t = 0; h3[t]; ++t) line[z++] = h3[t];
                        line[z++] = '\r'; line[z++] = '\n';
                        wfile(line, z);
                        ebp = nx;
                    }
                    /* Raw stack scan for the IFS worker: the EBP chain breaks in
                     * renderer/APC stacks, so log image-looking dwords instead. */
                    {
                        uint32_t sp = (uint32_t)ctx.Esp;
                        int d, hits = 0;
                        for (d = 0; d < 0x200 && hits < 24; ++d) {
                            uint32_t v;
                            if (!safe_rd32(sp + (uint32_t)d * 4u, &v)) break;
                            if (v >= 0x00400000u && v < 0x012659000u) {
                                char sl[96], h4[12];
                                int z2 = 0;
                                const char *p7 = "[ifsstack] +";
                                while (*p7) sl[z2++] = *p7++;
                                whex((uint32_t)d * 4u, h4);
                                for (int t = 0; h4[t]; ++t) sl[z2++] = h4[t];
                                p7 = " va="; while (*p7) sl[z2++] = *p7++;
                                whex(v, h4);
                                for (int t = 0; h4[t]; ++t) sl[z2++] = h4[t];
                                sl[z2++] = '\r'; sl[z2++] = '\n';
                                wfile(sl, z2);
                                ++hits;
                            }
                        }
                    }
                }
            }
            ResumeThread(h);
            CloseHandle(h);
        }
    }
    return 0;
}

static void install_thread_sampler(void)
{
    g_main_tid = GetCurrentThreadId();
    CreateThread(NULL, 0, sampler_thread, NULL, 0, NULL);
    printf("[probe] thread sampler started (main tid=%#x)\n", (unsigned)g_main_tid);
}

/* IFS open tracer: 0x49D3B0(path, type) is the single entry point every asset
 * load goes through.  Logging the paths shows whether the engine ever asks for
 * a .ff package (it must, to populate the IFS tables a fresh process starts
 * with empty).  The original prologue is copied into a trampoline so the probe
 * can forward without re-entering the patched address. */
/* Argument order is (type, path), NOT (path, type).  The engine's only caller
 * shape is `push [path]; push 0x24; call 0x49D3B0` (0x4F31E5..0x4F31E7), and
 * 0x49D3B0 itself does `mov ecx,[ebp+8]` / `mov eax,[ebp+0xc]` before pushing
 * them in that order.  Declaring (path, type) made `path` receive 0x24 and the
 * very first trace faulted at `cmp byte ptr [ebx], cl` with ebx=0x24. */
typedef int (__cdecl *fn_ifs_open)(int type, const char *path);
static fn_ifs_open g_real_ifs_open = 0;
static uint8_t *g_ifs_tramp = 0;

static int __cdecl ifs_open_probe(int type, const char *path)
{
    char line[256], h[12];
    int n = 0;
    const char *q = "[ifsopen] type=";
    whex((uint32_t)type, h);
    while (*q) line[n++] = *q++;
    for (int i = 0; h[i]; ++i) line[n++] = h[i];
    q = " path="; while (*q) line[n++] = *q++;
    if (path) {
        for (int i = 0; path[i] && i < 180; ++i) {
            unsigned char c = (unsigned char)path[i];
            line[n++] = (c >= 32 && c < 127) ? (char)c : '.';
        }
    } else {
        static const char nul[] = "(null)";
        for (int i = 0; nul[i]; ++i) line[n++] = nul[i];
    }
    line[n++] = '\r'; line[n++] = '\n';
    wfile(line, n);
    return g_real_ifs_open ? g_real_ifs_open(type, path) : 0;
}

static void install_ifs_open_probe(void)
{
    uint8_t *p = (uint8_t *)(uintptr_t)(ENGINE_BASE + 0x0009D3B0u);
    uint8_t *stub;
    DWORD old = 0;
    int32_t rel;
    uint8_t orig[6];
    /* Prologue is 55 8B EC 83 E4 F8 = push ebp; mov ebp,esp;
     * and esp,0xfffffff8 -- SIX bytes.  A 5-byte patch would cut the `and` in
     * half, and a trampoline that jumps to p+3 lands inside our own E9 rel32
     * (that is what faulted at 0x49D3B3 with garbage ecx).  Cover all six,
     * pad the patch with a nop, and replay the six bytes verbatim. */
    if (p[0] != 0x55 || p[1] != 0x8B || p[2] != 0xEC) {
        printf("[probe] ifs open site unexpected\n");
        return;
    }
    memcpy(orig, p, 6);
    g_ifs_tramp = (uint8_t *)VirtualAlloc(NULL, 32, MEM_COMMIT | MEM_RESERVE,
                                          PAGE_EXECUTE_READWRITE);
    if (!g_ifs_tramp) return;
    memcpy(g_ifs_tramp, orig, 6);          /* replay the six overwritten bytes */
    g_ifs_tramp[6] = 0xE9;
    rel = (int32_t)((uintptr_t)(p + 6) - (uintptr_t)(g_ifs_tramp + 11));
    *(int32_t *)(g_ifs_tramp + 7) = rel;
    g_real_ifs_open = (fn_ifs_open)(uintptr_t)g_ifs_tramp;
    stub = (uint8_t *)VirtualAlloc(NULL, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!stub) return;
    stub[0] = 0xE9;
    rel = (int32_t)((uintptr_t)&ifs_open_probe - (uintptr_t)(stub + 5));
    *(int32_t *)(stub + 1) = rel;
    if (!VirtualProtect(p, 8, PAGE_EXECUTE_READWRITE, &old)) return;
    p[0] = 0xE9;
    rel = (int32_t)((uintptr_t)stub - (uintptr_t)(p + 5));
    *(int32_t *)(p + 1) = rel;
    p[5] = 0x90;                           /* nop over the 6th byte */
    VirtualProtect(p, 8, old, &old);
    printf("[probe] IFS open tracer installed (trampoline %p)\n", (void *)g_ifs_tramp);
}

/* Minimal always-on trace of the Com_Init boundary.  Independent of the stage
 * probe array so it stays active when OL_NOSTAGE is set. */
static volatile unsigned g_ci_enter = 0, g_ci_exit = 0;
static void __cdecl ci_enter_probe(void)
{
    if (g_ci_enter++ == 0) { printf("[trace] Com_Init entered\n"); wfile("[trace] Com_Init entered\r\n", 26); }
}
static void __cdecl ci_exit_probe(void)
{
    if (g_ci_exit++ == 0) { printf("[trace] Com_Init returned\n"); wfile("[trace] Com_Init returned\r\n", 27); }
}

static void install_boundary_trace(void)
{
    /* 0x4FCEE0 = Com_Init entry (push ebp; mov ebp,esp; sub esp,..), 5 bytes.
     * 0x4FDA08 = first instruction after `call Com_Init` (mov ebx,[0xca819c]). */
    static const struct { uint32_t rva; void *fn; uint32_t replay; } sites[] = {
        { 0x000FCEE0u, (void *)&ci_enter_probe, 0 },
        { 0x000FDA08u, (void *)&ci_exit_probe,  0 },
    };
    size_t j;
    for (j = 0; j < sizeof(sites) / sizeof(sites[0]); ++j) {
        uint8_t *p = (uint8_t *)(uintptr_t)(ENGINE_BASE + sites[j].rva);
        uint8_t *stub;
        DWORD old = 0;
        int32_t rel;
        uint32_t n;
        if (p[0] != 0x55 && p[0] != 0x8B) continue;
        stub = (uint8_t *)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE,
                                       PAGE_EXECUTE_READWRITE);
        if (!stub) continue;
        stub[0] = 0x60;                                  /* pushad */
        stub[1] = 0xE8;                                  /* call probe */
        rel = (int32_t)((uintptr_t)sites[j].fn - (uintptr_t)(stub + 6));
        *(int32_t *)(stub + 2) = rel;
        stub[6] = 0x61;                                  /* popad */
        /* replay the 5 bytes our E9 replaces, then resume at p+5 */
        for (n = 0; n < 5; ++n) stub[7 + n] = p[n];
        stub[12] = 0xE9;
        rel = (int32_t)((uintptr_t)(p + 5) - (uintptr_t)(stub + 17));
        *(int32_t *)(stub + 13) = rel;
        if (!VirtualProtect(p, 8, PAGE_EXECUTE_READWRITE, &old)) continue;
        p[0] = 0xE9;
        rel = (int32_t)((uintptr_t)stub - (uintptr_t)(p + 5));
        *(int32_t *)(p + 1) = rel;
        VirtualProtect(p, 8, old, &old);
    }
    printf("[probe] Com_Init boundary trace installed\n");
}

static const uint32_t kSkipRvas[] = {
    0x0037D460u,   /* GCloudVoice init (calls [0xCA8750]/[0xCA875C]) */
    0x0037B850u,   /* render-system init: COM GIT + Direct3DCreate9 (client only) */
    0x0025A6A0u,   /* IIPS anti-cheat window/thread bring-up (client only) */
    /* CRT _invalid_parameter.  The TP3 shell's telemetry path closes a stream
     * it never opened; the default handler (whose callback pointer came from
     * the dumping process) then jumps to garbage.  Reporting and returning is
     * the documented "ignore" behaviour. */
    0x0083F49Fu,
    /* Renderer wait (VA 0x4F69E0, called from Com_Init at 0x4FD023).  Its first
     * half spins in WaitForSingleObject(-1) on a render thread that a dedicated
     * server never starts.  The second half (from 0x4F6A12) does real work --
     * fileSysCheck.cfg loading and command registration -- so skip ONLY the
     * wait: patch 0x4F69E0 to jump straight to 0x4F6A12.  NOTE: kSkipRvas holds
     * RVAs, so this is 0x4F69E0 - 0x400000. */
    0x000F69E0u,
    /* Command executor (VA 0x4F2FF0).  Com_Init_Try_Block calls it at 0x4FDAA1
     * to drain the command queue that fileSysCheck.cfg would have populated.
     * That file is absent, so the queue entries still carry the dumping
     * process's handler pointers; 0x4F3056 does `call ebx` on a null entry and
     * lands on address 0x8.  A dedicated server has no commands to drain. */
    0x000F2FF0u,
    /* TenProxy / TerSafe client anti-cheat/QoS init (VA 0x641600 / 0x642620):
     * loads TenProxy.dll / TerSafe.dll and Sys_Error's if absent or headless. */
    0x00241600u,
    0x00242620u,
};

/* Frame-time calibration loop in Com_Init (VA 0x4FE312..0x4FE385).  It pumps
 * messages and sleeps 1 ms per iteration until 1000/fps ms have elapsed.  In a
 * dedicated process the pump never yields a message, so the deadline is only
 * checked against wall time -- but if the elapsed-time base is wrong the loop
 * never terminates.  Count iterations so the log shows whether it is spinning
 * or blocked. */
static volatile unsigned g_calib_iters = 0;
static volatile uint32_t g_last_mark = 0;

static void write_mark(uint32_t va)
{
    /* Per-site cap: the WinMain loop head fires once per frame and used to
     * flood the log to hundreds of MB within minutes.  The first 8 hits of
     * every site are enough to order startup progress. */
    static uint32_t m_va[64];
    static unsigned m_cnt[64];
    static int m_n = 0;
    int i;
    for (i = 0; i < m_n; ++i) if (m_va[i] == va) break;
    if (i == m_n) {
        if (m_n < (int)(sizeof(m_va) / sizeof(m_va[0]))) { m_va[m_n] = va; m_cnt[m_n] = 0; ++m_n; }
        else i = 0;
    }
    if (m_cnt[i]++ >= 8) return;
    char line[96], h[12];
    int n = 0;
    const char *q = "[stage] reached VA ";
    whex(va, h);
    while (*q) line[n++] = *q++;
    for (int i = 0; h[i]; ++i) line[n++] = h[i];
    line[n++] = '\r'; line[n++] = '\n';
    wfile(line, n);
    printf("[probe] stage %#x\n", va);
    if (va == 0x004F84DBu) {
        /* Inside Com_Error's print path: dump the formatted message buffer so
         * a boot-time error names itself instead of only its crash address. */
        const char *msg = (const char *)(uintptr_t)0x033E7958u;
        char m[240];
        int k = 0;
        const char *q = "[probe] comerror msg: ";
        while (*q && k < 30) m[k++] = *q++;
        for (i = 0; i < 200; ++i) {
            char c = msg[i];
            if (!c) break;
            m[k++] = (c >= 32 && c < 127) ? c : '.';
        }
        m[k++] = '\n'; m[k] = 0;
        printf("%s", m);
        fflush(stdout);
    }
}

/* Write the synthetic "$white" record into the asset DB using the engine's own
 * hash (0x49C870).  Must run right before the renderer loads "$white" (at
 * 0xBE7A36): a boot-time write is clobbered when Com_Init initialises the DB
 * (entry +0 becomes a free-list pointer).  hash arg: eax=type, ecx=name. */
void ol_bootstrap_white(void)
{
    /* The renderer's R_InitDefaultMaterials (0xBE7A30) loads these ten type-0xA
     * defaults back to back.  If any is missing from the DB, 0x49CF30 takes the
     * non-IFS-worker branch and polls two completion events forever: the
     * "create the type default" fallback at 0x49CFE1 is gated on being the IFS
     * worker thread (GetCurrentThreadId() == [0x7886E94]), which main never is.
     * We therefore register all ten rows ourselves.  Each row needs its OWN
     * header because the type-0xA name accessor (0x4833C0) returns
     * [[entry+8]+0x30] and the finder compares that with the requested name. */
    static const uint32_t names[11] = {
        0x00DB62FCu, /* $white            (type 0xA) */
        0x00D64734u, /* $black                       */
        0x00D64728u, /* $black_3d                    */
        0x00D6471Cu, /* $black_cube                  */
        0x00D64710u, /* $gray_cube                   */
        0x00D64704u, /* $white_cube                  */
        0x00D646F4u, /* $rainbow_cube                */
        0x00D646ECu, /* $gray                       */
        0x00D646E4u, /* $alpha                      */
        0x00D646D0u, /* $identitynormalmap          */
        0x00DB6328u  /* $default          (type 0x05) */
    };
    static const uint32_t types[11] = {
        0x0Au,0x0Au,0x0Au,0x0Au,0x0Au,0x0Au,0x0Au,0x0Au,0x0Au,0x0Au,
        0x05u
    };
    /* Host heap (VirtualAlloc) instead of BSS: 112 * 0x68 = 11.6 KB, and the
     * merged image has a hard SizeOfImage ceiling (see HANDOFF 12.25). */
    static uint8_t *host_hdrs = NULL;
#define OL_HOST_HDR(n) (host_hdrs + (size_t)(n) * 0x68u)
    /* Stub MaterialTechnique / MaterialTechniqueSet / holder for headless
     * synthetic type-5 Materials: 0x00BF86F0 reads *(mat+0x58)->(+0x08/+0x0C),
     * 0x00BF6784 indexes techSet->techniques[techType] (+0x10 + idx*4), and
     * 0x00BF64E3 skips drawing passes when *(uint16_t*)(tech+0x06) == 0. */
    static const char s_stub_tech_name[]    = "$stub_tech";
    static const char s_stub_techset_name[] = "$stub_techset";
    static const char s_stub_holder_name[]  = "$stub_holder";
    /* Heap (VirtualAlloc) instead of BSS: ~1.4 KB saved.  stub_holder[0x40]
     * is a 256B zero walk window; 0x4888B0 walks up to 49 dwords starting at
     * holder+0x10 looking for a MaterialTechnique.  Keep the whole walk window
     * zero so a repaired material presents "no technique". */
    static uint8_t *stub_tech_p = NULL;
    static uint8_t *stub_techset_p = NULL;
    static uint32_t *stub_holder_p = NULL;
#define stub_tech (stub_tech_p)
#define stub_techset (stub_techset_p)
#define stub_holder (stub_holder_p)
    uint32_t used_hdr = 11;
    uint32_t *bucket = (uint32_t *)(uintptr_t)0x01E2D338u;
    uint8_t  *entbase = (uint8_t *)(uintptr_t)0x0239B120u;
    const uint32_t base_idx = 53412u;
    DWORD o = 0;
    int k;
    if (!host_hdrs) {
        host_hdrs = (uint8_t *)VirtualAlloc(NULL, 112u * 0x68u,
                                            MEM_COMMIT | MEM_RESERVE,
                                            PAGE_READWRITE);
        if (!host_hdrs) return;
    }
    if (!stub_tech_p || !stub_techset_p || !stub_holder_p) {
        stub_tech_p = (uint8_t *)VirtualAlloc(NULL, 0x40u, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        stub_techset_p = (uint8_t *)VirtualAlloc(NULL, 0x420u, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        stub_holder_p = (uint32_t *)VirtualAlloc(NULL, 0x40u * 4u, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!stub_tech_p || !stub_techset_p || !stub_holder_p) return;
    }
    memset(stub_tech, 0, 0x40u);
    *(uint32_t *)(stub_tech + 0x00u) = (uint32_t)(uintptr_t)s_stub_tech_name;
    memset(stub_techset, 0, 0x420u);
    *(uint32_t *)(stub_techset + 0x00u) = (uint32_t)(uintptr_t)s_stub_techset_name;
    {
        uint32_t ti;
        for (ti = 0; ti < 256u; ++ti)
            *(uint32_t *)(stub_techset + 0x10u + ti * 4u) = (uint32_t)(uintptr_t)stub_tech;
    }
    memset(stub_holder, 0, 0x40u * 4u);
    stub_holder[0] = (uint32_t)(uintptr_t)s_stub_holder_name;
    stub_holder[2] = (uint32_t)(uintptr_t)stub_techset;
    stub_holder[3] = (uint32_t)(uintptr_t)stub_techset;
    if (!VirtualProtect(bucket, 0x75300u, PAGE_READWRITE, &o)) return;
    if (!VirtualProtect(entbase, 0x1D4C0u * 28u, PAGE_READWRITE, &o)) return;
    {
        uint32_t nz = 0, i;
        char l[128], h[12];
        int n = 0, j;
        const char *q;
        for (i = 0; i < 0x1D4C0u; ++i) if (bucket[i] != 0) ++nz;
        q = "[dbstat] nonzero buckets="; while (*q) l[n++] = *q++;
        whex(nz, h); for (j = 0; h[j]; ++j) l[n++] = h[j];
        l[n++] = '\r'; l[n++] = '\n';
        wfile(l, n);
    }
    for (k = 0; k < 11; ++k) {
        volatile uint32_t hash = 0xFFFFFFFFu;
        volatile uint32_t nm = names[k];
        volatile uint32_t ty = types[k];
        uint8_t *ent = entbase + (base_idx + (uint32_t)k) * 28u;
        uint8_t *hdr;
        __asm {
            mov eax, ty
            mov ecx, nm
            mov edx, 0x0049C870
            call edx
            mov hash, eax
        }
        if (hash >= 0x1D4C0u) continue;
        if (k == 0) {
            /* Keep $white on the header address already proven, but zero its
             * stale dump fields so mapType/flags do not trigger .iwi reloads. */
            hdr = (uint8_t *)(uintptr_t)0x028978D0u;
            if (!VirtualProtect(hdr, 0x68, PAGE_READWRITE, &o)) continue;
            memset(hdr, 0, 0x68);
        } else {
            hdr = OL_HOST_HDR(k);
            memset(hdr, 0, sizeof(host_hdrs[k]));
        }
        /* Per-type name-accessor offset: type 0xA reads header+0x30 (0x4833C0),
         * type 0x5 reads header+0x10 (0x4833A0).  Synthetic images use
         * mapType=5 (MAPTYPE_NONE) and delayLoad=1 so 0xBE78C0 / 0xBE7F10
         * never attempt external images/<name>.iwi loads. */
        if (types[k] == 0x05u) {
            *(uint32_t *)(hdr + 0x10) = names[k];
            *(uint32_t *)(hdr + 0x58) = (uint32_t)(uintptr_t)stub_holder;
        } else {
            hdr[0x06] = 5u;
            hdr[0x0C] = 1u;
            *(uint32_t *)(hdr + 0x2c) = 0u;
            *(uint32_t *)(hdr + 0x30) = names[k];
        }
        bucket[hash] = base_idx + (uint32_t)k;
        memset(ent, 0, 28);
        *(uint32_t *)(ent + 0x00) = types[k];
        *(uint32_t *)(ent + 0x08) = (uint32_t)(uintptr_t)hdr;
        /* Loader readiness: 0x49D03C tests entry+0x11 & 5; entry+0x10 must be 0
         * (it is a stream-member id, and the 0x49D1E4 path requires it zero). */
        ent[0x11] = 0x01u;
        ent[0x10] = 0x00u;
        {
            char l[200], h[12];
            int n = 0, i;
            const char *q = "[defmat] name=";
            while (*q) l[n++] = *q++;
            whex(names[k], h); for (i = 0; h[i]; ++i) l[n++] = h[i];
            q = " hash="; while (*q) l[n++] = *q++;
            whex(hash, h); for (i = 0; h[i]; ++i) l[n++] = h[i];
            q = " idx="; while (*q) l[n++] = *q++;
            whex(base_idx + (uint32_t)k, h); for (i = 0; h[i]; ++i) l[n++] = h[i];
            q = " hdr="; while (*q) l[n++] = *q++;
            whex((uint32_t)(uintptr_t)hdr, h); for (i = 0; h[i]; ++i) l[n++] = h[i];
            l[n++] = '\r'; l[n++] = '\n';
            wfile(l, n);
        }
    }
    /* 0xBD9C50 walks a 93-entry table of required type-5 technique sets
     * (0xD63D38..0xD64020, {name_ptr,dest_ptr} pairs) and afterwards uses the
     * LAST loaded one as a template (0xBD9CF6 reads [0x10C03C0]).  Register
     * every name in that table so none of them is NULL and the template copy
     * has a real source. */
    {
        uint32_t i, seen[96], nseen = 0;
        for (i = 0; i < 93u; ++i) {
            uint32_t nm = *(uint32_t *)(uintptr_t)(0x00D63D38u + i * 8u);
            volatile uint32_t hash = 0xFFFFFFFFu;
            volatile uint32_t ty = 5u, nmv;
            uint8_t *ent, *hdr;
            uint32_t j; int dup = 0;
            if (nm < 0x00400000u || nm >= 0x00E659000u || used_hdr >= 112) continue;
            for (j = 0; j < nseen; ++j) if (seen[j] == nm) { dup = 1; break; }
            if (dup) continue;
            seen[nseen++] = nm;
            nmv = nm;
            __asm {
                mov eax, ty
                mov ecx, nmv
                mov edx, 0x0049C870
                call edx
                mov hash, eax
            }
            if (hash >= 0x1D4C0u) continue;
            hdr = OL_HOST_HDR(used_hdr);
            memset(hdr, 0, 0x68);
            *(uint32_t *)(hdr + 0x10) = nm;
            *(uint32_t *)(hdr + 0x58) = (uint32_t)(uintptr_t)stub_holder;
            ent = entbase + (base_idx + used_hdr) * 28u;
            memset(ent, 0, 28);
            *(uint32_t *)(ent + 0x00) = 5u;
            *(uint32_t *)(ent + 0x08) = (uint32_t)(uintptr_t)hdr;
            ent[0x11] = 0x01u; ent[0x10] = 0x00u;
            bucket[hash] = base_idx + used_hdr;
            ++used_hdr;
        }
    }
    /* The engine's DB free list (head [0x1CDB524], link in entry+0) was built by
     * 0x49C72A over every table slot.  We have just repurposed slots
     * [base_idx, base_idx+used_hdr) as synthetic live entries: entry+0 now holds
     * the asset TYPE again, severing the chain at the first reserved slot.  The
     * next population would read that type (e.g. 5) as a heap pointer and fault
     * in 0x49C790 (observed [0x1CDB524]=5 -> `mov edx,[esi]` AV at 0x49C7F3).
     * Unlink the reserved block so the list jumps from its predecessor straight
     * to the first slot after the block. */
    {
        const uint32_t res_lo = 0x0239B120u + base_idx * 28u;
        const uint32_t res_hi = 0x0239B120u + (base_idx + used_hdr) * 28u;
        const uint32_t ent_end = 0x0239B120u + 0x1D4C0u * 28u;
        volatile uint32_t *head = (volatile uint32_t *)(uintptr_t)0x01CDB524u;
        uint32_t node = *head;
        uint32_t guard = 0;
        if (node >= res_lo && node < res_hi) {
            *head = res_hi;
        } else {
            while (node >= 0x0239B120u && node < ent_end && guard++ < 0x1D4C0u) {
                volatile uint32_t *np = (volatile uint32_t *)(uintptr_t)node;
                uint32_t next = *np;
                if (next >= res_lo && next < res_hi) {
                    *np = res_hi;
                    break;
                }
                if (next < 0x0239B120u || next >= ent_end) break;
                node = next;
            }
        }
        {
            char l[128], h[12];
            int n = 0, i;
            const char *q = "[dbpool] reserved slots=";
            while (*q) l[n++] = *q++;
            whex(used_hdr, h); for (i = 0; h[i]; ++i) l[n++] = h[i];
            q = " head="; while (*q) l[n++] = *q++;
            whex(*head, h); for (i = 0; h[i]; ++i) l[n++] = h[i];
            l[n++] = '\r'; l[n++] = '\n';
            wfile(l, n);
        }
    }
}

/* Host-driven server bring-up (opt-in, OL_SVDRIVE=1).
 *
 * Static analysis (workflow wf_83b0be4c) proved the engine still contains the
 * complete listen-server path:
 *   Com_Frame -> 0x4758D0 -> 0x4757D0 -> 0x617700 (SV_Map)
 *     -> 0x6172E0 (SV_SpawnServer) -> 0x616F60 -> 0x4EA390 (G_InitGame)
 *     -> 0x4EC500 (spawn-entity loop)
 * but it is gated off in the client build:
 *   - 0x617700 lazy-calls 0x616A20 (SV_Init, `this` in EAX = &sv) only when
 *     byte[0xC7341D8]==0;
 *   - then it requires dword[0x77E7D1C] != 0 and dvar '2608'
 *     ([0xC734258]+0xC) != 0, else it calls SV_Shutdown (0x6175C0).
 * [0x77E7D1C] has no .text writer in the image, so the host must set it.
 * Called from the Com_Init-return stage mark (VA 0x4FDA08). */
static volatile int g_svdrive_ready = 0;
static void *g_tls0 = 0;   /* engine per-thread TLS object captured on the main thread */
static volatile int g_svmain_done = 0;
static volatile int g_svmain_started = 0;
/* Set while ol_sv_map_main runs on the WinMain thread, so the CM trace /
 * Pmove probes inside it can run inline instead of posting a request to the
 * same thread and deadlocking in the wait loop. */
static volatile int g_in_svmain = 0;
static void ol_sv_map_main(void);
static uint32_t g_tlsraw = 0;
static void ol_tls_capture(void)
{
    __asm {
        mov eax, dword ptr fs:[0x2c]
        mov eax, dword ptr [eax]
        mov g_tlsraw, eax
    }
}
static void ol_tls_restore(void)
{
    __asm {
        mov eax, dword ptr fs:[0x2c]
        mov ecx, dword ptr g_tlsraw
        mov dword ptr [eax], ecx
    }
}
static char g_sv_map[64] = "mp_firingrange";
/* Per-map names built from g_sv_map (zones, BSP, GSC). */
static char g_map_zone[3][64];
static char g_map_dbsp[96];
static char g_map_gsc[96];
/* Per-map map_ents record captured on the first load, restored when the same
 * map is loaded again (the engine drops the asset on zone reuse). */
static struct { char name[32]; uint32_t lv, ents; } g_me_rec[8];
static void ol_me_record(uint32_t lv, uint32_t ents)
{
    int i;
    if (!lv || !ents || !g_sv_map[0]) return;
    for (i = 0; i < 8; ++i) {
        if (g_me_rec[i].name[0] && !strcmp(g_me_rec[i].name, g_sv_map)) {
            g_me_rec[i].lv = lv;
            g_me_rec[i].ents = ents;
            return;
        }
    }
    for (i = 0; i < 8; ++i) {
        if (!g_me_rec[i].name[0]) {
            snprintf(g_me_rec[i].name, sizeof(g_me_rec[i].name), "%s", g_sv_map);
            g_me_rec[i].lv = lv;
            g_me_rec[i].ents = ents;
            return;
        }
    }
}
/* map_ents (XAssetType 0x13) name: the engine's map_ents asset is what
 * [0x77E1C98] ultimately points at (HANDOFF §12.69). */
static char g_map_ents_name[96];
static void ol_map_names_init(void)
{
    static const char *suf[3] = { "", "_load", "_const" };
    int i;
    for (i = 0; i < 3; ++i)
        snprintf(g_map_zone[i], sizeof(g_map_zone[i]), "%s%s", g_sv_map, suf[i]);
    snprintf(g_map_dbsp, sizeof(g_map_dbsp), "maps/mp/%s.d3dbsp", g_sv_map);
    snprintf(g_map_gsc, sizeof(g_map_gsc), "maps/mp/%s_fx.gsc", g_sv_map);
    snprintf(g_map_ents_name, sizeof(g_map_ents_name), "maps/mp/%s.ent", g_sv_map);
    snprintf(g_cm_name, sizeof(g_cm_name), "%s", g_map_dbsp);
}

/* Readability of [p, p+n) in the host process (module image + engine heap). */
static int ol_ptr_readable(uint32_t p, uint32_t n)
{
    MEMORY_BASIC_INFORMATION mbi;
    if (!p || p + n < p) return 0;
    if (VirtualQuery((LPCVOID)(uintptr_t)p, &mbi, sizeof(mbi)) == 0) return 0;
    if (mbi.State != MEM_COMMIT) return 0;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return 0;
    return 1;
}

/* ★ 2026-12-12：转储 tag-0x2C configstring 组注册表（0x661A30 的折叠输入）。
 * 目的：把"同引擎必然同值"落到可验证的输入清单上——离线按 0x661980 排序 +
 * zlib.crc32 continue 复算，必须等于宿主写出的 [0x77D8240]。
 * 布局（静态已证）：桶表 0x1E2D338（4B/桶，上界 0x75300）；
 *   节点数组 0x239B120，步长 28：+0 tag、+8 obj、+0x14 next；
 *   组对象 obj：+0 name、+4 subtype、+8 sortkey、+0xC count、+0x10 char*[]。
 * 桶值有两种解释（节点索引 / 节点地址），两种都试，按 tag==0x2C 过滤。 */
static void ol_dump_cs_groups(const char *path)
{
    FILE *f;
    const uint32_t NODES = 0x00239B120u, NMAX = 0x75300u;
    uint32_t ni;
    int found = 0, guarded = 0;
    if (!path || !*path) return;
    f = fopen(path, "wb");
    if (!f) { printf("[svdrive] cks dump: open failed %s\n", path); fflush(stdout); return; }
    /* 直接扫节点数组（不做桶跳转链），每步都做可读性检查；整段用 SEH 兜底，
     * 因为引擎 worker 可能并发释放节点（竞态窗口不可完全消除）。 */
    __try {
        for (ni = 0; ni < NMAX; ++ni) {
            uint32_t node = NODES + ni * 28u;
            uint32_t tag;
            if (!ol_ptr_readable(node, 0x18)) continue;
            tag = *(volatile uint32_t *)(uintptr_t)node;
            if (tag != 0x2Cu) continue;
            {
                uint32_t obj = *(volatile uint32_t *)(uintptr_t)(node + 8u);
                if (obj && ol_ptr_readable(obj, 0x14)) {
                    uint32_t namep = *(volatile uint32_t *)(uintptr_t)obj;
                    uint32_t sub = *(volatile uint32_t *)(uintptr_t)(obj + 4u);
                    uint32_t key = *(volatile uint32_t *)(uintptr_t)(obj + 8u);
                    uint32_t cnt = *(volatile uint32_t *)(uintptr_t)(obj + 0xCu);
                    uint32_t arr = *(volatile uint32_t *)(uintptr_t)(obj + 0x10u);
                    char nm[128];
                    int k, q;
                    for (q = 0; q < 127; ++q) {
                        if (!namep || !ol_ptr_readable(namep + (uint32_t)q, 1)) break;
                        nm[q] = *(volatile char *)(uintptr_t)(namep + (uint32_t)q);
                        if (!nm[q]) break;
                    }
                    nm[q < 127 ? q : 127] = 0;
                    fprintf(f, "G\t%s\t%u\t%u\t%u\n", nm, sub, key, cnt);
                    if (cnt < 20000u && arr && ol_ptr_readable(arr, 4)) {
                        for (k = 0; k < (int)cnt; ++k) {
                            uint32_t sp;
                            char s[192];
                            if (!ol_ptr_readable(arr + (uint32_t)k * 4u, 4)) break;
                            sp = *(volatile uint32_t *)(uintptr_t)(arr + (uint32_t)k * 4u);
                            if (!sp || !ol_ptr_readable(sp, 1)) { fprintf(f, "S\t\n"); continue; }
                            for (q = 0; q < 191; ++q) {
                                if (!ol_ptr_readable(sp + (uint32_t)q, 1)) { s[q] = 0; break; }
                                s[q] = *(volatile char *)(uintptr_t)(sp + (uint32_t)q);
                                if (!s[q]) break;
                            }
                            s[q < 191 ? q : 191] = 0;
                            fprintf(f, "S\t%s\n", s);
                        }
                    }
                    ++found;
                }
            }
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        guarded = 1;
    }
    fclose(f);
    printf("[svdrive] cks dump: %d object(s) -> %s%s\n", found, path,
           guarded ? " (SEH guarded)" : "");
    fflush(stdout);
}

static void ol_poke32(uint32_t addr, uint32_t val)
{
    DWORD o = 0;
    if (VirtualProtect((LPVOID)(uintptr_t)addr, 4, PAGE_READWRITE, &o)) {
        *(volatile uint32_t *)(uintptr_t)addr = val;
        VirtualProtect((LPVOID)(uintptr_t)addr, 4, o, &o);
    }
}

/* Real unload of one registered zone by name: 0x49F4D0(idx,0) frees its
 * assets (destructor, hash unlink, pool return -- this is what gives the
 * 2-node map_ents pool its node back), then clear the slot name so the
 * new-slot search at 0x49EEE0 treats it as free and 0x49ED40 re-reads the
 * zone instead of reusing it by name.  Returns 1 if a slot was released. */
/* Real zone unload on map change is the default; OL_ZONE_LEGACY=1 restores
 * the old slot-reuse path (kept only for comparison runs). */
static int ol_zone_realunload(void)
{
    static int v = -1;
    if (v < 0) v = getenv("OL_ZONE_LEGACY") ? 0 : 1;
    return v;
}
/* Soak hang (2026-12-08): switch 81 never returns from 0x49F4D0.  A watchdog
 * samples the main thread once if it stays inside the unloader > 10 s. */
static volatile LONG  g_unl_busy = 0;
static volatile DWORD g_unl_t0 = 0;
static HANDLE g_unl_thread = NULL;
static DWORD  g_unl_tid = 0;
static DWORD WINAPI ol_unl_watchdog(LPVOID arg)
{
    (void)arg;
    for (;;) {
        Sleep(1000);
        if (g_unl_busy && GetTickCount() - g_unl_t0 > 10000u && g_unl_thread) {
            CONTEXT c;
            int k;
            SuspendThread(g_unl_thread);
            memset(&c, 0, sizeof(c));
            c.ContextFlags = CONTEXT_FULL;
            if (GetThreadContext(g_unl_thread, &c)) {
                printf("[watchdog] main stuck in unload %lu ms: eip=%08lX esp=%08lX ebp=%08lX eax=%08lX ebx=%08lX ecx=%08lX edx=%08lX esi=%08lX edi=%08lX\n",
                       (unsigned long)(GetTickCount() - g_unl_t0),
                       (unsigned long)c.Eip, (unsigned long)c.Esp, (unsigned long)c.Ebp,
                       (unsigned long)c.Eax, (unsigned long)c.Ebx, (unsigned long)c.Ecx,
                       (unsigned long)c.Edx, (unsigned long)c.Esi, (unsigned long)c.Edi);
                for (k = 0; k < 256; ++k) {
                    uint32_t a = (uint32_t)c.Esp + (uint32_t)k * 4u, v;
                    if (!ol_ptr_readable(a, 4)) break;
                    v = *(volatile uint32_t *)(uintptr_t)a;
                    if (v >= 0x00401000u && v < 0x00CB0000u)
                        printf("[watchdog] stk+%03X=%08X\n", k * 4, v);
                }
            }
            if (ol_ptr_readable(0x026DF7ACu, sizeof(CRITICAL_SECTION))) {
                CRITICAL_SECTION *cs = (CRITICAL_SECTION *)(uintptr_t)0x026DF7ACu;
                printf("[watchdog] cs 026DF7AC lock=%ld rec=%ld owner=%lu main_tid=%lu\n",
                       (long)cs->LockCount, (long)cs->RecursionCount,
                       (unsigned long)(uintptr_t)cs->OwningThread,
                       (unsigned long)g_unl_tid);
            }
            fflush(stdout);
            g_unl_busy = 0; /* report once */
            ResumeThread(g_unl_thread);
        }
    }
}

/* Deferred-release ring (2026-12-08): non-render-thread COM releases are queued
 * in a 1024-slot ring (count 0x18DC2B4, rd 0x18DC2B0, wr 0x18DC2C8).  Nothing
 * drains it on the dedicated host (per-frame pump 0xBF6160 never fires), so after
 * ~80 remaps the enqueue path 0xBF61E0 spins forever in Sleep(1).  Drain it from
 * the main thread around every zone unload.  OL_RELQ_MODE=drain|reset|off. */
static void ol_relq_flush(const char *tag)
{
    volatile uint32_t *cnt = (volatile uint32_t *)(uintptr_t)0x018DC2B4u;
    const char *m = getenv("OL_RELQ_MODE");
    uint32_t before;
    if (!ol_ptr_readable(0x018DC2B0u, 0x20)) return;
    before = *cnt;
    if (m && !strcmp(m, "off")) return;
    if (before) {
        if (m && !strcmp(m, "reset")) {
            *(volatile uint32_t *)(uintptr_t)0x018DC2B0u =
                *(volatile uint32_t *)(uintptr_t)0x018DC2C8u;
            *cnt = 0;
        } else {
            ((void (__cdecl *)(void))(uintptr_t)0x00BF6010u)();
        }
    }
    printf("[relq] %s count %lu -> %lu\n", tag,
           (unsigned long)before, (unsigned long)*cnt);
}

static int ol_zone_unload_named(const char *nm)
{
    uint32_t zc = *(volatile uint32_t *)(uintptr_t)0x01E2ACF4u;
    uint32_t i2;
    for (i2 = 0; i2 < zc; ++i2) {
        uint32_t idx = *(volatile uint8_t *)(uintptr_t)(0x02F1FD90u + i2);
        uint8_t *sl = (uint8_t *)(uintptr_t)(0x029C9DE8u + idx * 0xA4u);
        const char *s = (const char *)(sl + 8);
        int m = 0, eq = 1;
        DWORD o2 = 0;
        if (!ol_ptr_readable((uint32_t)(uintptr_t)s, 1) || !s[0]) continue;
        while (nm[m] || s[m]) {
            if (s[m] != nm[m]) { eq = 0; break; }
            if (++m > 0x3F) { eq = 0; break; }
        }
        if (!eq) continue;
        printf("[remap] unload enter slot=%u '%s' t=%lu\n", idx, nm,
               (unsigned long)GetTickCount());
        fflush(stdout);
        if (!g_unl_thread) {
            DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(),
                            &g_unl_thread, 0, FALSE, DUPLICATE_SAME_ACCESS);
            g_unl_tid = GetCurrentThreadId();
            CreateThread(NULL, 0, ol_unl_watchdog, NULL, 0, NULL);
        }
        ol_relq_flush("pre-unload");
        g_unl_t0 = GetTickCount();
        g_unl_busy = 1;
        ((void (__cdecl *)(uint32_t, uint32_t))(uintptr_t)0x0049F4D0u)(idx, 0);
        g_unl_busy = 0;
        ol_relq_flush("post-unload");
        printf("[remap] unload leave slot=%u t=%lu\n", idx,
               (unsigned long)GetTickCount());
        fflush(stdout);
        if (VirtualProtect(sl, 0xA4, PAGE_READWRITE, &o2)) {
            sl[8] = 0;
            VirtualProtect(sl, 0xA4, o2, &o2);
        }
        printf("[remap] zone released slot=%u '%s' (pool13 head=%08X)\n", idx, nm,
               *(volatile uint32_t *)(uintptr_t)0x0E5C3F0u);
        /* Soak (2026-12-08): the order table [0x2F1FD90] / count [0x1E2ACF4]
         * is append-only in the engine, so every switch added 3 entries and
         * the 5th switch hit exit(-1) at count 30 (+3 > 32 slots).  Drop the
         * released slot's entry so the table length stays bounded.
         * OL_ZONE_NOCOMPACT=1 keeps the old append-only behaviour. */
        if (!getenv("OL_ZONE_NOCOMPACT")) {
            uint8_t *ord = (uint8_t *)(uintptr_t)0x02F1FD90u;
            volatile uint32_t *cnt = (volatile uint32_t *)(uintptr_t)0x01E2ACF4u;
            DWORD o3 = 0, o4 = 0;
            uint32_t j, c = *cnt;
            if (i2 < c &&
                VirtualProtect(ord, 0x100, PAGE_READWRITE, &o3) &&
                VirtualProtect((LPVOID)cnt, 4, PAGE_READWRITE, &o4)) {
                for (j = i2; j + 1 < c; ++j) ord[j] = ord[j + 1];
                ord[c - 1] = 0;
                *cnt = c - 1;
                VirtualProtect((LPVOID)cnt, 4, o4, &o4);
                VirtualProtect(ord, 0x100, o3, &o3);
                printf("[remap] order entry %u dropped, zone count %u -> %u\n",
                       i2, c, c - 1);
            }
        }
        fflush(stdout);
        return 1;
    }
    return 0;
}

/* Queue + finalize + readiness-poll the three zones named by g_map_zone[].
 * Mirrors the OL_SV_ZONEQUEUE path; used by the OL_SV_REMAP experiment.
 * finalize==0 skips the 0x49F4D0 pass (used when re-loading an already
 * registered zone after a shutdown). */
static void ol_load_zone_names_ex(int finalize)
{
    static const char *nq[3];
    uint8_t *ebase = (uint8_t *)(uintptr_t)0x01D06440u;
    int k, qi;
    nq[0] = g_map_zone[0]; nq[1] = g_map_zone[1]; nq[2] = g_map_zone[2];
    /* OL_ZONE_UNLOAD: before queueing a zone that is still registered from an
     * earlier map, unload it through the engine's own per-zone unloader
     * 0x49F4D0(idx, 0) (detach + destructor + pool return).  0x49ED40 then
     * takes the "new slot" branch instead of reusing the stale one, which is
     * what makes CM_LoadMap re-fill the collision block (its +0x98 is only
     * written while the asset is (re)registered).  Measured need: the third
     * load of a map reused slot 18 and the col_map asset's +0x98 stayed 0. */
    if (getenv("OL_ZONE_UNLOAD")) {
        for (qi = 0; qi < 3; ++qi) {
            uint32_t zc = *(volatile uint32_t *)(uintptr_t)0x01E2ACF4u;
            uint32_t i2;
            const char *nm = nq[qi];
            for (i2 = 0; i2 < zc; ++i2) {
                uint32_t idx = *(volatile uint8_t *)(uintptr_t)(0x02F1FD90u + i2);
                uint32_t p = 0x029C9DE8u + idx * 0xA4u + 8u;
                const char *s = (const char *)(uintptr_t)p;
                int m = 0, eq = 1;
                if (!ol_ptr_readable(p, 1)) continue;
                while (nm[m] || s[m]) {
                    if (s[m] != nm[m]) { eq = 0; break; }
                    ++m;
                    if (m > 0x3F) { eq = 0; break; }
                }
                if (eq) {
                    ((void (__cdecl *)(uint32_t, uint32_t))(uintptr_t)0x0049F4D0u)(idx, 0);
                    printf("[remap] zone unload 0x49F4D0(slot=%u,'%s')\n", idx, nm);
                    /* 0x49F4D0(idx,0) frees the zone's assets (destructor,
                     * unlink, pool return) but leaves the slot name, so
                     * 0x49ED40 would match it by name and reuse the slot
                     * without re-reading the zone.  The new-slot search at
                     * 0x49EEE0 treats name[0]==0 as free: clear it so the
                     * zone is really re-read. */
                    if (ol_zone_realunload()) {
                        DWORD o2 = 0;
                        uint8_t *sl = (uint8_t *)(uintptr_t)(0x029C9DE8u + idx * 0xA4u);
                        if (VirtualProtect(sl, 0xA4, PAGE_READWRITE, &o2)) {
                            sl[8] = 0;
                            VirtualProtect(sl, 0xA4, o2, &o2);
                        }
                        printf("[remap] slot %u name cleared\n", idx);
                    }
                    fflush(stdout);
                    break;
                }
            }
        }
    }
    for (qi = 0; qi < 3; ++qi) {
        uint8_t *e = ebase + qi * 0x44u;
        const char *nm = nq[qi];
        for (k = 0; k < 0x3F && nm[k]; ++k) e[k] = (uint8_t)nm[k];
        e[k] = 0;
        *(volatile uint32_t *)(e + 0x40) = 0;
    }
    *(volatile uint32_t *)(uintptr_t)0x0239B11Cu = 3;
    {
        HANDLE ev = (HANDLE)(uintptr_t)*(volatile uint32_t *)(uintptr_t)0x07886B9Cu;
        if (ev) SetEvent(ev);
        for (k = 0; k < 200; ++k) {
            Sleep(50);
            if (*(volatile uint32_t *)(uintptr_t)0x0239B11Cu == 0) break;
        }
        for (qi = 0; qi < 3; ++qi) {
            uint32_t zc = *(volatile uint32_t *)(uintptr_t)0x01E2ACF4u;
            uint32_t i2;
            const char *nm = nq[qi];
            if (!finalize) break;
            /* 0x49F4D0(idx,1) is NOT a finalize: it orphans the zone's assets
             * to zone 0 and, with no default asset, memsets their headers
             * (0xC42DE0; types 0x13/0x0F/0x0E skip the error).  Skip it in
             * the real-unload experiment. */
            if (ol_zone_realunload()) break;
            for (i2 = 0; i2 < zc; ++i2) {
                uint32_t idx = *(volatile uint8_t *)(uintptr_t)(0x02F1FD90u + i2);
                uint32_t p = 0x029C9DE8u + idx * 0xA4u + 8u;
                const char *s = (const char *)(uintptr_t)p;
                int m = 0, eq = 1;
                if (!ol_ptr_readable(p, 1)) continue;
                while (nm[m] || s[m]) {
                    if (s[m] != nm[m]) { eq = 0; break; }
                    ++m;
                    if (m > 0x3F) { eq = 0; break; }
                }
                if (eq) {
                    ((void (__cdecl *)(uint32_t, uint32_t))(uintptr_t)0x0049F4D0u)(idx, 1);
                    printf("[remap] zone detach 0x49F4D0(slot=%u,'%s',1) [legacy]\n", idx, nm);
                    fflush(stdout);
                    break;
                }
            }
        }
        {
            int w;
            for (w = 0; w < 200; ++w) {
                int f = ((int (__cdecl *)(const char *))(uintptr_t)0x0049F180u)
                            (g_map_zone[0]) & 0xFF;
                if (f == 1) break;
                Sleep(50);
            }
            printf("[remap] zone ready poll: %d ms, flag=%d\n", (w + 1) * 50,
                   ((int (__cdecl *)(const char *))(uintptr_t)0x0049F180u)
                       (g_map_zone[0]) & 0xFF);
            fflush(stdout);
        }
    }
}
static void ol_load_zone_names(void) { ol_load_zone_names_ex(1); }

static void ol_poke16(uint32_t addr, uint16_t val)
{
    DWORD o = 0;
    if (VirtualProtect((LPVOID)(uintptr_t)addr, 2, PAGE_READWRITE, &o)) {
        *(volatile uint16_t *)(uintptr_t)addr = val;
        VirtualProtect((LPVOID)(uintptr_t)addr, 2, o, &o);
    }
}

/* mp/playeranimtypes.txt is a t036 asset inside common_mp.ff (77 MB), which
 * this host cannot load (the zone worker faults on stale pointers).  The
 * match frame path reads it every frame and Com_Errors when the DB lookup
 * fails, which ends in the recursive-error guard -> exit(-1).  Recovered
 * plaintext (410 B) is supplied in-place instead: patch the loader
 * 0x42CDC0 to always take the load branch and replace its DB read
 * 0x4A0060 with a host copy into the caller's hunk buffer, so the engine's
 * own parser still fills the animtype table. */
static const char g_animtypes_text[] =
    "none\nother\npistol\nsmg\nautorifle\nmg\nsniper\nrocketlauncher\n"
    "explosive\ngrenade\nturret\nc4\nm203\nhold\nbriefcase\nriotshield\n"
    "laptop\nthrowingknife\nremotecontrol\nballisticknife\ncrossbow\n"
    "zm_key\nzm_adrenaline\nzm_battery\nzm_blocker\nzm_teleporter\nradio\n"
    "katana\nkatana_dual\nkingpin\nhatchet\nknife\nstaff\nclash_knife\n"
    "clash_sword\nclash_staff\nclash_katana_dual\nbow\naxe\nadrenaline\n"
    "martyrdom_bomb\nenergybat\nfists\nsoap\nscript\nhandcuffs\n";

static void __cdecl ol_anim_fill(uint32_t buf, uint32_t cap)
{
    uint32_t n = (uint32_t)sizeof(g_animtypes_text) - 1;
    if (!buf) return;
    if (cap && n >= cap) n = cap - 1;
    memcpy((void *)(uintptr_t)buf, g_animtypes_text, n);
    ((char *)(uintptr_t)buf)[n] = 0;
}

/* Replacement for the engine allocator 0x767FB0 (reserve size, commit size).
 * Its clients (notably the renderer/image upload path 0xBE8xxx) treat the
 * returned block as 64 KB tiled: with a 0xC000-byte zone it memsets at
 * block+0xCA00 and faults.  Round every request up to a 64 KB multiple; the
 * callers only use the base pointer, so the extra committed pages are safe. */
static uint32_t __cdecl ol_zone_alloc64(uint32_t size)
{
    uint32_t sz = (size + 0xFFFFu) & ~0xFFFFu;
    void *base;
    if (sz < 0x10000u) sz = 0x10000u;
    base = VirtualAlloc(NULL, sz, MEM_RESERVE, PAGE_READWRITE);
    if (!base) return 0;
    if (!VirtualAlloc(base, sz, MEM_COMMIT, PAGE_READWRITE)) {
        VirtualFree(base, 0, MEM_RELEASE);
        return 0;
    }
    if (getenv("OL_ZALLOC")) {
        static int zn = 0;
        if (zn < 24) {
            printf("[zonealloc] req=%x round=%x base=%p ra=%08X\n",
                   (unsigned)size, (unsigned)sz, base,
                   (unsigned)(uint32_t)(uintptr_t)_ReturnAddress());
            fflush(stdout);
        }
        ++zn;
    }
    return (uint32_t)(uintptr_t)base;
}

/* Shared stubs for the dump DB's stale type-5 Material links.  mat+0x58 ->
 * g_mat_stub_holder; holder[4] is reached as MaterialType+0x10 by the
 * comparator 0xBEE8C0, so it must be a readable pointer. */
static uint32_t *g_mat_stub_holder_p = NULL;
static uint8_t  *g_mat_stub_techset_p = NULL;
static uint8_t  *g_mat_stub_mat_p = NULL;
static const char g_mat_stub_name[] = "$stub_holder";
#define g_mat_stub_holder (g_mat_stub_holder_p)
#define g_mat_stub_techset (g_mat_stub_techset_p)
#define g_mat_stub_mat (g_mat_stub_mat_p)

static void ol_mat_stubs_init(void)
{
    static int done = 0;
    if (done) return;
    done = 1;
    if (!g_mat_stub_holder_p || !g_mat_stub_techset_p || !g_mat_stub_mat_p) {
        g_mat_stub_holder_p = (uint32_t *)VirtualAlloc(NULL, 8u * 4u,
            MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        g_mat_stub_techset_p = (uint8_t *)VirtualAlloc(NULL, 0x420u,
            MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        g_mat_stub_mat_p = (uint8_t *)VirtualAlloc(NULL, 0x68u,
            MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!g_mat_stub_holder_p || !g_mat_stub_techset_p || !g_mat_stub_mat_p) return;
    }
    memset(g_mat_stub_techset, 0, 0x420u);
    memset(g_mat_stub_holder, 0, 8u * 4u);
    g_mat_stub_holder[0] = (uint32_t)(uintptr_t)g_mat_stub_name;
    g_mat_stub_holder[2] = (uint32_t)(uintptr_t)g_mat_stub_techset;
    g_mat_stub_holder[3] = (uint32_t)(uintptr_t)g_mat_stub_techset;
    g_mat_stub_holder[4] = (uint32_t)(uintptr_t)g_mat_stub_techset;
    memset(g_mat_stub_mat, 0, 0x68u);
    *(uint32_t *)(g_mat_stub_mat + 0x10) = (uint32_t)(uintptr_t)g_mat_stub_name;
    *(uint32_t *)(g_mat_stub_mat + 0x58) = (uint32_t)(uintptr_t)g_mat_stub_holder;
}

/* Returns 1 if the material header's +0x58 chain was broken and has been
 * redirected to the stub holder. */
static int ol_fix_material_hdr(uint32_t hdr)
{
    uint32_t m58, p10;
    if (!ol_ptr_readable(hdr, 0x68)) return 0;
    m58 = *(volatile uint32_t *)(uintptr_t)(hdr + 0x58);
    p10 = ol_ptr_readable(m58, 0x14) ? *(volatile uint32_t *)(uintptr_t)(m58 + 0x10) : 0;
    if (p10 && ol_ptr_readable(p10, 8)) return 0;
    ol_mat_stubs_init();
    ol_poke32(hdr + 0x58, (uint32_t)(uintptr_t)g_mat_stub_holder);
    return 1;
}

/* The dump DB (0x1E2D338 buckets -> 0x239B120 entries, stride 0x1C) is a live
 * snapshot of the source client: some type-5 Material headers survive, but
 * their MaterialType chain (mat+0x58 -> MaterialType+0x10) references zone
 * memory that is outside the captured image (e.g. 0x7A6FA6F0).  The material
 * enumeration + qsort that SV_InitGameProgs runs at 0x617001 (callee 0xBEF650,
 * comparator 0xBEE8C0) dereferences that chain, so repair the broken links in
 * place with a host-side stub holder.  Dedicated server: materials are never
 * rendered, so the stub is sufficient. */
static void ol_repair_type5_materials(void)
{
    uint32_t *bucket = (uint32_t *)(uintptr_t)0x01E2D338u;
    uint8_t *entbase = (uint8_t *)(uintptr_t)0x0239B120u;
    uint32_t i, scanned = 0, hdr_bad = 0, chain_bad = 0, repaired = 0;
    ol_mat_stubs_init();
    for (i = 0; i < 0x1D4C0u; ++i) {
        uint32_t idx = bucket[i];
        uint8_t *ent;
        uint32_t hdr;
        if (idx >= 0x1D4C0u) continue;
        ent = entbase + (uintptr_t)idx * 28u;
        if (!ol_ptr_readable((uint32_t)(uintptr_t)ent, 28)) continue;
        if (*(volatile uint32_t *)ent != 5u) continue;
        ++scanned;
        hdr = *(volatile uint32_t *)(ent + 8);
        if (!ol_ptr_readable(hdr, 0x68)) {
            ++hdr_bad;
            ol_poke32((uint32_t)(uintptr_t)(ent + 8), (uint32_t)(uintptr_t)g_mat_stub_mat);
            ++repaired;
            continue;
        }
        if (ol_fix_material_hdr(hdr)) {
            ++chain_bad;
            ++repaired;
            if (chain_bad <= 5)
                printf("[matfix] hdr=%08X m58=%08X -> stub\n", hdr,
                       *(uint32_t *)(uintptr_t)(hdr + 0x58));
        }
    }
    printf("[matfix] type5 scanned=%u hdr_bad=%u chain_bad=%u repaired=%u\n",
           scanned, hdr_bad, chain_bad, repaired);
    fflush(stdout);
}

/* Zone-decode memcpy probe: the two block-copy call sites in the engine's
 * image/data decoder (0xBE898E / 0xBE89AA) are redirected here so the
 * destination, source and size of each block copy are visible.  Used to
 * diagnose the DLC-map decode overrun (rep movsd 0xC42847). */
/* Return 1 if [d, d+n) crosses out of its VirtualAlloc block; print only the
 * offending copies (plus a few samples at the call site) so the diagnostic
 * does not perturb boot timing. */
static int zcopy_overrun(void *d, const void *s, size_t n, const char *tag)
{
    MEMORY_BASIC_INFORMATION m1, m2;
    uintptr_t base = 0;
    int over = 0;
    uint32_t end = (uint32_t)((uintptr_t)d + n);
    if (VirtualQuery(d, &m1, sizeof(m1))) base = (uintptr_t)m1.AllocationBase;
    if (n == 0) over = 0;
    else if (!VirtualQuery((void *)((uintptr_t)d + n - 1), &m2, sizeof(m2))) over = 1;
    else if (m2.State != MEM_COMMIT) over = 1;
    else if (base && (uintptr_t)m2.AllocationBase != base) over = 1;
    if (over) {
        printf("[%s] OVERRUN d=%p s=%p n=%x base=%p end=%08X\n", tag, d, s,
               (unsigned)n, (void *)base, end);
        fflush(stdout);
    }
    return over;
}

/* Largest prefix of [d, d+n) that stays inside d's allocation: stop at the
 * start of the next VirtualQuery region when it belongs to a different
 * allocation or is not committed. */
static size_t zcopy_safe_len(void *d, size_t n)
{
    MEMORY_BASIC_INFORMATION m1, m2;
    uintptr_t base;
    if (!n || !VirtualQuery(d, &m1, sizeof(m1))) return n;
    base = (uintptr_t)m1.AllocationBase;
    if (!VirtualQuery((void *)((uintptr_t)d + n - 1), &m2, sizeof(m2))) return n;
    if (m2.State == MEM_COMMIT && (uintptr_t)m2.AllocationBase == base) return n;
    if ((uintptr_t)m2.BaseAddress > (uintptr_t)d)
        return (size_t)((uintptr_t)m2.BaseAddress - (uintptr_t)d);
    return 0;
}

static void *ol_memcpy_probe(void *d, const void *s, size_t n)
{
    static int cnt = 0;
    {
        uint32_t dv = (uint32_t)(uintptr_t)d;
        if (getenv("OL_DXT_GATE") || getenv("OL_ZCOPY_ALL")) {
            int over = zcopy_overrun(d, s, n, "zcopy");
            if (over && getenv("OL_DXT_GATE")) {
                size_t safe = zcopy_safe_len(d, n);
                if (safe < n) {
                    printf("[dxtgate] clamp d=%p n=%x -> %x\n", d,
                           (unsigned)n, (unsigned)safe);
                    fflush(stdout);
                    n = safe;
                }
            }
            if (!over && cnt < 4 && getenv("OL_ZCOPY_ALL")) {
                printf("[zcopy] d=%p s=%p n=%x\n", d, s, (unsigned)n);
                fflush(stdout);
            }
            ++cnt;
        } else if (dv >= 0x27A00000u && dv < 0x27C00000u && cnt < 64) {
            printf("[zcopy] d=%p s=%p n=%x\n", d, s, (unsigned)n);
            fflush(stdout);
            ++cnt;
        }
    }
    /* 0xC427F0 is a memMOVE: it handles overlapping ranges with a backward
     * copy (0xC42804..0xC4280A -> 0xC429B0).  Using memcpy here corrupted
     * overlapping copies and broke zone loading. */
    return memmove(d, s, n);
}

static void install_zcopy_probe(void)
{
    static const uint32_t sites[2] = { 0x00BE898Eu, 0x00BE89AAu };
    int i;
    for (i = 0; i < 2; ++i) {
        uint8_t *p = (uint8_t *)(uintptr_t)sites[i];
        DWORD o = 0;
        if (p[0] != 0xE8) continue;
        if (!VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &o)) continue;
        *(int32_t *)(p + 1) = (int32_t)((uintptr_t)&ol_memcpy_probe -
                                        (uintptr_t)(p + 5));
        VirtualProtect(p, 5, o, &o);
        printf("[probe] zcopy probe at %08X\n", sites[i]);
    }
}

/* Engine memcpy entry probe (0xC427F0): logs the caller and the arguments of
 * big copies (or copies into the zone-hunk range) so the DLC-map overrun can
 * be attributed to a call site. */
static void *ol_eng_memcpy(void *d, const void *s, size_t n)
{
    uint32_t ra = (uint32_t)(uintptr_t)_ReturnAddress();
    uint32_t dv = (uint32_t)(uintptr_t)d;
    static int cnt = 0;
    if (getenv("OL_ZCOPY_ALL")) {
        /* Only inspect copies into the renderer image pools; running
         * VirtualQuery on every engine memcpy perturbs zone-load timing. */
        if (dv >= 0x25000000u && dv < 0x2E000000u) {
            int over = zcopy_overrun(d, s, n, "emc");
            if (!over && cnt < 4) {
                printf("[emc] ra=%08X d=%p s=%p n=%x\n", ra, d, s, (unsigned)n);
                fflush(stdout);
            }
        }
        ++cnt;
    } else if (((dv >= 0x27A00000u && dv < 0x27C00000u) || n >= 0x1000) && cnt < 32) {
        printf("[emc] ra=%08X d=%p s=%p n=%x\n", ra, d, s, (unsigned)n);
        fflush(stdout);
        ++cnt;
    }
    return memmove(d, s, n);
}

static void install_eng_memcpy_probe(void)
{
    uint8_t *p = (uint8_t *)(uintptr_t)0x00C427F0u;
    DWORD o = 0;
    if (!(p[0] == 0x55 && p[1] == 0x8B && p[2] == 0xEC)) {
        printf("[probe] engine memcpy probe: unexpected bytes %02X %02X\n",
               p[0], p[1]);
        return;
    }
    if (!VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &o)) return;
    p[0] = 0xE9;
    *(int32_t *)(p + 1) = (int32_t)((uintptr_t)&ol_eng_memcpy -
                                    (uintptr_t)(p + 5));
    VirtualProtect(p, 5, o, &o);
    printf("[probe] engine memcpy probe installed\n");
}

/* Zone image staging buffer: the renderer-side decoder (0xBEA90E) pushes a
 * hardcoded 0x180000 and 0xBF5530 allocates 2x that (3 MB).  Large DLC-map
 * textures decode past the end (the DLC maps died in the image-decode memcpy
 * at 0xBE898E / 0xBE89AA writing just past base+0x300000).  Grow the staging
 * buffer to 16 MB by default; OL_ZBUFSZ overrides the size, OL_NO_ZBUF
 * disables the patch. */static void install_zonebuf_patch(void)
{
    uint8_t *p = (uint8_t *)(uintptr_t)0x00BEA90Eu;
    DWORD o = 0;
    uint32_t want = 0x01000000u;
    const char *e = getenv("OL_ZBUFSZ");
    if (e && *e) want = (uint32_t)strtoul(e, NULL, 0);
    if (!(p[0] == 0x68 && p[1] == 0x00 && p[2] == 0x00 && p[3] == 0x18 && p[4] == 0x00)) {
        printf("[probe] zonebuf patch: unexpected bytes %02X %02X %02X %02X %02X\n",
               p[0], p[1], p[2], p[3], p[4]);
        return;
    }
    if (!VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &o)) return;
    *(uint32_t *)(p + 1) = want;
    VirtualProtect(p, 5, o, &o);
    printf("[probe] zone image staging buffer %08X -> %08X\n", 0x180000u, want);
}

/* Boot race: Com_Init's sound-alias init (0x40E200) looks up the rawfile
 * "soundaliases/channels.def" in the asset DB.  That rawfile lives in the
 * localized_code_pre_gfx_mp zone, which the IFS worker loads asynchronously;
 * when the machine is busy the lookup can run before the zone's rawfiles are
 * registered, the DB says "not found", and the engine calls
 * Com_Error("88 %s", path) -> "WIN_INIT_ERROR" -> a second Com_Error that
 * longjmps into a dead frame and dies in strlen (0xC4A7A1).  Observed as a
 * ~10-20% boot failure when many probes start at once; harness retries masked
 * it.
 *
 * Fix: before the sound-alias init runs, poll (wall-clock capped) until the
 * DB entry exists.  In the normal case the entry is already there and this is
 * one extra lookup.  The lookup itself does not start a load; the Sleep(1)
 * yields so the IFS worker can finish registering the zone.  If the zone
 * genuinely never loads, the poll gives up after 5000 ms and the original
 * Com_Error path still runs (a missing asset stays fatal).
 *
 * Caveat: the 5000 ms cap bounds the time between lookups, not a single
 * 0x49D3D0 call -- that call takes the engine's DB reader lock (0x49A820),
 * which waits on the writer flag 0x26DF7B0 with no timeout.  A permanently
 * stalled writer therefore blocks this poll just as it would block the
 * engine's own 0x40E200 body; the fix adds no new hang mode. */
static void ol_soundalias_wait(void)
{
    DWORD start = GetTickCount();
    for (;;) {
        /* DB lookup signature is (type, name): 0x49D3D0 hashes [ebp+0xC] and
         * compares the entry type with [ebp+8].  Passing them swapped hashes
         * the integer 0x24 as a string pointer (AV at 0x49C876). */
        int r = ((int (__cdecl *)(int, const char *))(uintptr_t)0x0049D3D0u)(
            0x24, (const char *)(uintptr_t)0x00DAF5D8u);
        if (r == 0) {
            DWORD waited = GetTickCount() - start;
            if (waited > 0) {
                printf("[soundalias] DB entry ready after %lu ms\n",
                       (unsigned long)waited);
                fflush(stdout);
            }
            return;
        }
        if (GetTickCount() - start >= 5000u) break;
        Sleep(1);
    }
    printf("[soundalias] DB entry still missing after 5000 ms\n");
    fflush(stdout);
}

static void install_soundalias_wait(void)
{
    /* Hook the sound-alias init routine 0x40E200 (it loads+looks up the fixed
     * rawfile soundaliases/channels.def and errors if the DB has no entry).
     * Prologue 55 8B EC 83 EC 14 = 6 bytes; the call site 0x4FD619 is already
     * used by the stage-marker installer. */
    uint8_t *p = (uint8_t *)(uintptr_t)0x0040E200u;
    static const uint8_t prologue[6] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x14 };
    uint8_t *stub;
    DWORD old = 0;
    int32_t rel;
    int k = 0, i;
    if (getenv("OL_NO_SAWAIT")) return;
    for (i = 0; i < 6; ++i) {
        if (p[i] != prologue[i]) {
            printf("[probe] soundalias wait: unexpected bytes %02X\n", p[0]);
            return;
        }
    }
    stub = (uint8_t *)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE,
                                   PAGE_EXECUTE_READWRITE);
    if (!stub) return;
    stub[k++] = 0x60;                                   /* pushad */
    stub[k++] = 0xE8;                                   /* call ol_soundalias_wait */
    rel = (int32_t)((uintptr_t)&ol_soundalias_wait - (uintptr_t)(stub + k + 4));
    *(int32_t *)(stub + k) = rel; k += 4;
    stub[k++] = 0x61;                                   /* popad */
    for (i = 0; i < 6; ++i) stub[k++] = prologue[i];    /* replay prologue */
    stub[k++] = 0xE9;                                   /* jmp 0x40E206 */
    rel = (int32_t)(0x0040E206u - (uintptr_t)(stub + k + 4));
    *(int32_t *)(stub + k) = rel; k += 4;
    if (!VirtualProtect(p, 8, PAGE_EXECUTE_READWRITE, &old)) return;
    p[0] = 0xE9;
    rel = (int32_t)((uintptr_t)stub - (uintptr_t)(p + 5));
    *(int32_t *)(p + 1) = rel;
    p[5] = 0x90;
    VirtualProtect(p, 8, old, &old);
    printf("[probe] soundalias DB wait installed at 0x40E200\n");
}

static void ol_svdrive_setup(void)
{
    static int done = 0;    uint32_t d;
    if (done) return;
    done = 1;    printf("[svdrive] init: call SV_Init 0x616A20 this=&sv 0xC7341D8\n");
    ol_tls_capture();
    g_tls0 = (void *)(uintptr_t)g_tlsraw;
    printf("[svdrive] main TLS0=%p (raw=%08X)\n", g_tls0, g_tlsraw);
    {
        const char *mn = getenv("OL_SV_ZONE_NAME");
        if (mn && *mn) {
            strncpy(g_sv_map, mn, sizeof(g_sv_map) - 1);
            g_sv_map[sizeof(g_sv_map) - 1] = 0;
            printf("[svdrive] map identity overridden: '%s'\n", g_sv_map);
        }
        ol_map_names_init();
    }
    fflush(stdout);
    /* Big DLC maps (battlecity/tunisia/suburbs...) exhaust the 1.5 MB
     * com_memory arena while decoding the zone; the allocator then hands out a
     * block whose tail sits next to another reservation and a decode copy runs
     * off its end (rep movsd 0xC42847 <- 0xBE898E).  Grow the arena before the
     * zone load as well, not just before the SV ticks. */
    if (getenv("OL_ARENA_EARLY")) {
        void *nb = VirtualAlloc(NULL, 0x4000000u, MEM_RESERVE, PAGE_READWRITE);
        if (nb) {
            *(volatile uint32_t *)(uintptr_t)0x0804A650u = (uint32_t)(uintptr_t)nb;
            *(volatile uint32_t *)(uintptr_t)0x0804A654u = 0;
            *(volatile uint32_t *)(uintptr_t)0x0804A658u = 0x4000000u;
            *(volatile uint32_t *)(uintptr_t)0x08064CB0u = 0;
            printf("[svdrive] com_mem arena grown early: base=%p size=64MB\n", nb);
        } else {
            printf("[svdrive] com_mem early grow FAILED err=%u\n", (unsigned)GetLastError());
        }
    }
    /* OL_SKIP_UI NOPs Com_Init_Try_Block's call to 0x4FD900 at 0x4FDAC6, and
     * 0x4FD900 is the only place the engine runs its CL reset+init wrapper
     * 0x4FE740 (-> CL_Shutdown 0x5C8A70, CL_Init 0x5C83D0(1) at
     * 0x4FE774/0x4FE77B).  Without that, the 8-slot hunk registry at
     * 0x1C1D188 and [0x76638F4] still hold dump-process heap pointers, so
     * SV_InitGameProgs -> 0x456510 dereferences stale memory at 0x4565AF /
     * 0x4565B6 (verified by workflow w8f: F2/F11).  Mirror the engine's own
     * clear-then-init here (5C83D0 early-returns while [0x3381398]!=0, so
     * the shutdown must come first). */
    printf("[svdrive] engine CL reset: 0x5C8A70 then CL_Init(1) 0x5C83D0\n");
    fflush(stdout);
    ((void (__cdecl *)(void))(uintptr_t)0x005C8A70u)();
    ((void (__cdecl *)(int))(uintptr_t)0x005C83D0u)(1);
    printf("[svdrive] CL_Init done: slots %d %d %d %d %d %d %d %d 76638F4=%08X 338139C=%08X\n",
           *(volatile int *)(uintptr_t)0x082C3B58u,
           *(volatile int *)(uintptr_t)0x082C3B5Cu,
           *(volatile int *)(uintptr_t)0x082C3B60u,
           *(volatile int *)(uintptr_t)0x082C3B64u,
           *(volatile int *)(uintptr_t)0x082C3B68u,
           *(volatile int *)(uintptr_t)0x082C3B6Cu,
           *(volatile int *)(uintptr_t)0x082C3B70u,
           *(volatile int *)(uintptr_t)0x082C3B74u,
           *(volatile uint32_t *)(uintptr_t)0x076638F4u,
           *(volatile uint32_t *)(uintptr_t)0x0338139Cu);
    fflush(stdout);
    /* 0x616A20 calls 0x75BAB0 which loads the client UI viewer assets
     * ('mp/uiViewerAnimList.csv', 'UIViewer', 'animtrees/%s.atr') and sorts
     * anim entries; in the headless image that path dereferences an
     * uninitialised anim object (fault 0xBEE8E5).  A dedicated server never
     * needs the UI viewer, so NOP that one call (inside 0x616A20 at
     * 0x616BC9, bytes E8 E2 4E 14 00). */
    {
        uint8_t *p = (uint8_t *)(uintptr_t)0x00616BC9u;
        DWORD o = 0;
        if (p[0] == 0xE8 && p[1] == 0xE2 && p[2] == 0x4E && p[3] == 0x14 && p[4] == 0x00 &&
            VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &o)) {
            p[0] = 0x90; p[1] = 0x90; p[2] = 0x90; p[3] = 0x90; p[4] = 0x90;
            VirtualProtect(p, 5, o, &o);
            printf("[svdrive] UI viewer init 0x75BAB0 skipped\n");
        }
    }
    /* 0x616A20 also loads the UI-viewer bundle table
     * ('mp/uiViewerBundleFX.csv', type 0x25) via 0x6180B0 at 0x616BD3
     * (bytes E8 D8 14 00 00); the same anim-object sort crashes when that
     * asset is actually parsed.  Client-only as well. */
    {
        uint8_t *p = (uint8_t *)(uintptr_t)0x00616BD3u;
        DWORD o = 0;
        if (p[0] == 0xE8 && p[1] == 0xD8 && p[2] == 0x14 && p[3] == 0x00 && p[4] == 0x00 &&
            VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &o)) {
            p[0] = 0x90; p[1] = 0x90; p[2] = 0x90; p[3] = 0x90; p[4] = 0x90;
            VirtualProtect(p, 5, o, &o);
            printf("[svdrive] UI bundle 0x6180B0 skipped\n");
        }
    }
    /* 0x616300 builds the client UI item-attachment tag table from
     * 'mp/uiViewerItemAttachTags.csv' (type 0x25) at 0x616394; with the
     * DB-miss->NULL policy the lookup returns NULL and 0x61639B dereferences
     * it.  Dedicated server: skip the whole client-only initializer at
     * 0x616BCE (bytes E8 2D F7 FF FF). */
    {
        uint8_t *p = (uint8_t *)(uintptr_t)0x00616BCEu;
        DWORD o = 0;
        if (p[0] == 0xE8 && p[1] == 0x2D && p[2] == 0xF7 && p[3] == 0xFF && p[4] == 0xFF &&
            VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &o)) {
            p[0] = 0x90; p[1] = 0x90; p[2] = 0x90; p[3] = 0x90; p[4] = 0x90;
            VirtualProtect(p, 5, o, &o);
            printf("[svdrive] UI attach-tags 0x616300 skipped\n");
        }
    }
    __asm {
        mov eax, 0x0C7341D8
        mov edx, 0x00616A20
        call edx
    }
    *(volatile uint32_t *)(uintptr_t)0x077E7D1Cu = 1;
    d = *(volatile uint32_t *)(uintptr_t)0x0C734258u;
    if (d) {
        int v = *(volatile int *)(uintptr_t)(d + 0xC);
        printf("[svdrive] dvar '2608' ptr=%p value=%d\n", (void *)(uintptr_t)d, v);
        if (v == 0) {
            *(volatile int *)(uintptr_t)(d + 0xC) = 1;
            printf("[svdrive] dvar '2608' value forced to 1\n");
        }
    } else {
        printf("[svdrive] dvar '2608' pointer is NULL\n");
    }
    printf("[svdrive] gate 77E7D1C=1 sv bytes: %d %d %d %d\n",
           *(volatile uint8_t *)(uintptr_t)0x0C7341D8u,
           *(volatile uint8_t *)(uintptr_t)0x0C7341D9u,
           *(volatile uint8_t *)(uintptr_t)0x0C7341DBu,
           *(volatile uint8_t *)(uintptr_t)0x0C7341DCu);
    /* Map identity: 0x456510 (the first callee of SV_InitGameProgs) reads dvar
     * 'mapname' (0xDB0DA4) and builds "maps/mp/%s.d3dbsp" (0xDDA67C); the
     * 0x60E220 level setup reads the same dvar from the playlist entry.  A
     * dedicated server must set it explicitly (default is "").  String dvars
     * keep their char* in dvar_t+0xC (type byte at +8; enum==7 uses an int
     * there, so only overwrite non-enum dvars). */
    {
        char *map_leaf = g_sv_map;
        static char gt_leaf[] = "war";
        uint32_t dv;
        dv = ((uint32_t (__cdecl *)(const char *))(uintptr_t)0x0076F190u)("mapname");
        printf("[svdrive] dvar 'mapname' ptr=%p type=%d val=%p\n", (void *)(uintptr_t)dv,
               dv ? *(volatile uint8_t *)(uintptr_t)(dv + 8) : -1,
               dv ? *(void **)(uintptr_t)(dv + 0xC) : 0);
        if (dv && *(volatile uint8_t *)(uintptr_t)(dv + 8) == 7)
            *(volatile uint32_t *)(uintptr_t)(dv + 0xC) = (uint32_t)(uintptr_t)map_leaf;
        dv = ((uint32_t (__cdecl *)(const char *))(uintptr_t)0x0076F190u)("ui_mapname");
        printf("[svdrive] dvar 'ui_mapname' ptr=%p type=%d val=%p\n", (void *)(uintptr_t)dv,
               dv ? *(volatile uint8_t *)(uintptr_t)(dv + 8) : -1,
               dv ? *(void **)(uintptr_t)(dv + 0xC) : 0);
        if (dv && *(volatile uint8_t *)(uintptr_t)(dv + 8) == 7)
            *(volatile uint32_t *)(uintptr_t)(dv + 0xC) = (uint32_t)(uintptr_t)map_leaf;
        dv = ((uint32_t (__cdecl *)(const char *))(uintptr_t)0x0076F190u)("g_gametype");
        printf("[svdrive] dvar 'g_gametype' ptr=%p type=%d val=%p\n", (void *)(uintptr_t)dv,
               dv ? *(volatile uint8_t *)(uintptr_t)(dv + 8) : -1,
               dv ? *(void **)(uintptr_t)(dv + 0xC) : 0);
        if (dv && *(volatile uint8_t *)(uintptr_t)(dv + 8) == 7)
            *(volatile uint32_t *)(uintptr_t)(dv + 0xC) = (uint32_t)(uintptr_t)gt_leaf;
        printf("[svdrive] dvars set: mapname=%s gametype=%s\n", map_leaf, gt_leaf);
    }
    /* 0x456510 is SV_InitGameProgs' first callee: it builds the level object's
     * BSP path from dvar 'mapname' (0x45674C) and then does a mix of world/CM
     * setup and client renderer/UI init.  Keep the world/CM half; NOP only the
     * renderer/material/font sites (classification verified by workflow
     * wf_06b6aa97-2c5, Task A):
     *   0x456789 -> 0x60E4E0 renderer dvar registration
     *   0x456795 -> 0xBD9C00 load material 'white'
     *   0x4567A6 -> 0xBE9030 load font 'fonts/smallDevFont'
     *   0x456844 -> 0x49D3B0 fx_map (type 0x14)
     *   0x4568C1 -> 0x451BD0 client vtable dispatch
     * plus the five R_* sites already skipped.  0x45680F (CM_LoadMap) is
     * redirected to ol_cm_wrap under OL_SV_CLIP; 0x456814 (0x669A40, CM box
     * hull init) is kept NOPed until col_map actually loads (it reads
     * cm+0x94 and would deref NULL otherwise). */
    /* OL_NOP_COMWORLD (opt-in, 2026-12-08): 0x45681C -> 0x49D3B0(0x10, name)
     * is a type-0x10 DB lookup whose result is discarded (0x456821 xor edi,edi;
     * stack cleaned by 0x456823 add esp,0x20).  It AVs at 0x49CAF0 once per map
     * load (VEH-recovered; soak_rot24 x24).  Same pattern as the already-NOPed
     * 0x456844 fx_map lookup.  Default ON since 2026-12-08 (nopcw_rot4: 0x49CAF0
     * x4 -> x0, all remap markers unchanged); OL_KEEP_COMWORLD restores it. */
    if (!getenv("OL_KEEP_COMWORLD")) {
        uint8_t *p = (uint8_t *)(uintptr_t)0x0045681Cu;
        DWORD o = 0;
        if (p[0] == 0xE8 && p[1] == 0x8F && p[2] == 0x6B && p[3] == 0x04 && p[4] == 0x00 &&
            VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &o)) {
            p[0] = 0x90; p[1] = 0x90; p[2] = 0x90; p[3] = 0x90; p[4] = 0x90;
            VirtualProtect(p, 5, o, &o);
            printf("[svdrive] NOP 0x45681C (0x49D3B0 type 0x10 lookup)\n");
        }
    }
    {
        static const struct { uint32_t va; uint8_t b[5]; const char *what; } ui[] = {
            { 0x0045680Fu, {0xE8,0x7C,0xC5,0x20,0x00}, "CM_LoadMap (wrapped)" },
            { 0x00456814u, {0xE8,0x27,0x32,0x21,0x00}, "0x669A40 CM hull (guarded)" },
            { 0x0045684Fu, {0xE8,0xFC,0x28,0x7A,0x00}, "0xBF9150 R_" },
            { 0x00456881u, {0xE8,0x6A,0x42,0x06,0x00}, "0x4BAAF0 R_" },
            { 0x00456895u, {0xE8,0x86,0x76,0x3C,0x00}, "0x81DF20 R_" },
            { 0x004568A4u, {0xE8,0x87,0x7D,0x79,0x00}, "0xBEE630 R_" },
            { 0x004568AFu, {0xE8,0x7C,0x6E,0x79,0x00}, "0xBED730 R_" },
            { 0x00456789u, {0xE8,0x52,0x7D,0x1B,0x00}, "0x60E4E0 renderer dvar" },
            { 0x00456795u, {0xE8,0x66,0x34,0x78,0x00}, "0xBD9C00 material white" },
            { 0x004567A6u, {0xE8,0x85,0x28,0x79,0x00}, "0xBE9030 font" },
            { 0x00456844u, {0xE8,0x67,0x6B,0x04,0x00}, "0x49D3B0 fx_map" },
            { 0x004568C1u, {0xE8,0x0A,0xB3,0xFF,0xFF}, "0x451BD0 client vtable" },
        };
        int ui_i;
        for (ui_i = 0; ui_i < (int)(sizeof(ui) / sizeof(ui[0])); ++ui_i) {
            uint8_t *p = (uint8_t *)(uintptr_t)ui[ui_i].va;
            DWORD o = 0;
            if (p[0] == ui[ui_i].b[0] && p[1] == ui[ui_i].b[1] && p[2] == ui[ui_i].b[2] &&
                p[3] == ui[ui_i].b[3] && p[4] == ui[ui_i].b[4] &&
                VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &o)) {
                p[0] = 0x90; p[1] = 0x90; p[2] = 0x90; p[3] = 0x90; p[4] = 0x90;
                VirtualProtect(p, 5, o, &o);
                printf("[svdrive] 0x456510 site %08X skipped (%s)\n",
                       ui[ui_i].va, ui[ui_i].what);
            } else {
                printf("[svdrive] 0x456510 site %08X skip FAILED\n", ui[ui_i].va);
            }
        }
    }
    /* Dedicated server: the three client/renderer initializers that
     * SV_InitGameProgs runs before G_InitGame are not needed and cannot run in
     * this headless image:
     *   0x617001 -> 0xBEF650  material enumeration + qsort over the dump DB
     *                         (comparator walks captured materials' type
     *                         chains into the old process' zone arena)
     *   0x617007 -> 0xC0FEC0  renderer context reset, needs [0x10C02B0]
     *   0x617010 -> 0x506C10  renderer context clear/fill, needs [0x10C02B0]
     * [0x10C02B0] is the renderer object set only by 0xBE6826/0xBF909A/
     * 0xBF944F (R_Init path, never reached headless).  The server half that
     * follows is 0x74EB60, 0x4E8990 and G_InitGame 0x4EA390. */
    {
        static const struct { uint32_t va; uint8_t b[5]; const char *what; } sk[] = {
            { 0x00617001u, {0xE8,0x4A,0x86,0x5D,0x00}, "0xBEF650 material enum" },
            { 0x00617007u, {0xE8,0xB4,0x8E,0x5F,0x00}, "0xC0FEC0 renderer reset" },
            { 0x00617010u, {0xE8,0xFB,0xFB,0xEE,0xFF}, "0x506C10 renderer clear" },
        };
        int si;
        for (si = 0; si < 3; ++si) {
            uint8_t *p = (uint8_t *)(uintptr_t)sk[si].va;
            DWORD o = 0;
            if (p[0] == sk[si].b[0] && p[1] == sk[si].b[1] && p[2] == sk[si].b[2] &&
                p[3] == sk[si].b[3] && p[4] == sk[si].b[4] &&
                VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &o)) {
                p[0] = 0x90; p[1] = 0x90; p[2] = 0x90; p[3] = 0x90; p[4] = 0x90;
                VirtualProtect(p, 5, o, &o);
                printf("[svdrive] %s skipped\n", sk[si].what);
            } else {
                printf("[svdrive] %s skip FAILED (bytes %02X %02X %02X %02X %02X)\n",
                       sk[si].what, p[0], p[1], p[2], p[3], p[4]);
            }
        }
    }
    fflush(stdout);
    /* Host-drive the SV chain directly.  Com_Frame's client frame body
     * (0x4758D0 -> 0x4757D0) runs fragile client-only subsystems (UI viewer,
     * audio mixer, renderer) in this dump-based image; a dedicated server
     * does not need them.  NOP the call at 0x4FE6B4 (E8 17 72 F7 FF) so the
     * idle thread can call SV_Map/SV_RunFrame on its own schedule. */
    {
        uint8_t *p = (uint8_t *)(uintptr_t)0x004FE6B4u;
        DWORD o = 0;
        if (p[0] == 0xE8 && p[1] == 0x17 && p[2] == 0x72 && p[3] == 0xF7 && p[4] == 0xFF &&
            VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &o)) {
            p[0] = 0x90; p[1] = 0x90; p[2] = 0x90; p[3] = 0x90; p[4] = 0x90;
            VirtualProtect(p, 5, o, &o);
            printf("[svdrive] Com_Frame client body call 0x4758D0 skipped\n");
        }
    }
    /* Com_Frame also runs CL_Frame via 0x4F7DA0 (call at 0x4FEB05) whenever
     * [0x35053DC] is set.  That path is the lobby client: it detects
     * "与大厅服务失去连接" and calls Sys_Error -> exit(-1) after a few
     * seconds, killing the host-driven server.  A dedicated server has no
     * lobby session, so skip CL_Frame (E8 96 92 FF FF). */
    {
        uint8_t *p = (uint8_t *)(uintptr_t)0x004FEB05u;
        DWORD o = 0;
        if (p[0] == 0xE8 && p[1] == 0x96 && p[2] == 0x92 && p[3] == 0xFF && p[4] == 0xFF &&
            VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &o)) {
            p[0] = 0x90; p[1] = 0x90; p[2] = 0x90; p[3] = 0x90; p[4] = 0x90;
            VirtualProtect(p, 5, o, &o);
            printf("[svdrive] Com_Frame CL_Frame call 0x4F7DA0 skipped\n");
        }
    }
    /* Load the map zone before SV_Map.  Com_Init only loads the code_pre/
     * post_gfx and ui_mp zone sets (0x4FCC00/0x4FCCA0/0x4FCD50 -> 0x49E160);
     * the SV chain itself never loads a map (workflow w8f F7).  Without the
     * map zone, G_InitGame's entity-spawn pass 0x4E8660 finds no map entity
     * lump and 0x4EC500 takes the Sys_Error branch.  Entry layout verified in
     * Com_Init at 0x4FCC3C: { char* zoneName; u32 one; u32 zero; } and the
     * call is 0x49E160(entries, count, 0). */
    if (getenv("OL_SV_ZONE")) {
        const char *map_zone = g_sv_map;
        static struct { const char *name; uint32_t one; uint32_t zero; } zs[8];
        uint32_t zn = 1;
        zs[0].name = map_zone; zs[0].one = 1; zs[0].zero = 0;
        if (getenv("OL_SV_ZONE_EXTRA")) {
            /* Comma-separated extra zone names (e.g.
             * "mp_firingrange_load,mp_firingrange_const").  The client loads
             * these as separate fastfiles; without them the DB may not have
             * the col_map_mp asset even though the main zone is open. */
            static char exbuf[256];
            const char *e = getenv("OL_SV_ZONE_EXTRA");
            int ei = 0, start = 0, tok;
            while (e[ei] && ei < 255) { exbuf[ei] = e[ei]; ++ei; }
            exbuf[ei] = 0;
            for (tok = 0; tok <= ei && zn < 7; ++tok) {
                if (exbuf[tok] == ',' || exbuf[tok] == 0) {
                    if (tok > start) {
                        exbuf[tok] = 0;
                        zs[zn].name = exbuf + start; zs[zn].one = 1; zs[zn].zero = 0;
                        printf("[svdrive] extra zone '%s'\n", zs[zn].name);
                        ++zn;
                    }
                    start = tok + 1;
                }
            }
        }
        if (getenv("OL_SV_COMMON")) {
            /* mp/playeranimtypes.txt and many other t036 assets live in
             * common_mp.ff (77 MB).  The match frame path loads them and
             * Com_Errors every frame when absent (recursive-error exit). */
            zs[zn].name = "common_mp"; zs[zn].one = 1; zs[zn].zero = 0;
            zn = zn + 1;
        }
        printf("[svdrive] load %u zone(s): first='%s'%s\n", zn, map_zone,
               zn > 1 ? " + 'common_mp'" : "");
        fflush(stdout);
        if (getenv("OL_SV_NOZONESET")) {
            /* Skip the set loader so the file is opened exactly once (by
             * 0x49ED40 below).  Two opens of the same .ff interleave the
             * shared 0x40000-byte chunked reader (globals 0x1CD1780..), which
             * made the version read land on chunk #1 (0x94C223FB). */
            printf("[svdrive] zone set load skipped (OL_SV_NOZONESET)\n");
        } else {
            ((void (__cdecl *)(void *, uint32_t, uint32_t))(uintptr_t)0x0049E160u)(zs, zn, 0);
        }
        printf("[svdrive] map zone load returned\n");
        if (getenv("OL_SV_ZONEQUEUE")) {
            /* Submit the zone loads to the engine's own IFS worker instead of
             * calling 0x49ED40 on the host thread.  The worker loop 0x49F2E0
             * waits on event 0x7886B9C, then 0x49F280 walks the request table
             * at 0x1D06440 (stride 0x44: inline name[0x40] + u32 type at
             * +0x40) and calls 0x49ED40 on that thread -- the same thread that
             * owns the async reader, so the chunk state cannot interleave.
             * Load the map plus its _load/_const companions (the DB per-type
             * lists need them), then run the per-zone finalizer 0x49F4D0 that
             * 0x49E160 would have called (its entry mask must be non-zero, so
             * the host cannot simply use the set loader). */
            static const char *nq[9];
            int nqn = 3;
            nq[0] = g_map_zone[0]; nq[1] = g_map_zone[1]; nq[2] = g_map_zone[2];
            /* ★ 2026-12-12：可选额外 zone（OL_SV_ZONE_EXTRA，逗号分隔）。
             * 动机：客户端进图时会加载 common_gametype_mp（gametype 的
             * ncs_wep_common_gametype_mp 等 configstring 组就在这个 zone 里），
             * 而本宿主原先只加载地图三件套 ⇒ 引擎自己 fold 出的
             * configStringChecksum 与客户端不同（实测 0xFCF71FF5 vs 0x7632101C）。
             * 队列路径原先只把地图三件套排进请求表；这里让 extras 一起走同一个
             * IFS worker（同一个分块读取器，避免双开交错的旧坑）。 */
            static char ckex[256];
            if (getenv("OL_SV_ZONE_EXTRA")) {
                const char *e = getenv("OL_SV_ZONE_EXTRA");
                int ei = 0, estart = 0, etok;
                while (e[ei] && ei < 255) { ckex[ei] = e[ei]; ++ei; }
                ckex[ei] = 0;
                for (etok = 0; etok <= ei && nqn < 9; ++etok) {
                    if (ckex[etok] == ',' || ckex[etok] == 0) {
                        if (etok > estart) {
                            ckex[etok] = 0;
                            nq[nqn] = ckex + estart;
                            printf("[svdrive] extra zone '%s'\n", nq[nqn]);
                            ++nqn;
                        }
                        estart = etok + 1;
                    }
                }
            }
            uint8_t *ebase = (uint8_t *)(uintptr_t)0x01D06440u;
            int k, qi;
            for (qi = 0; qi < nqn; ++qi) {
                uint8_t *e = ebase + qi * 0x44u;
                const char *nm = nq[qi];
                for (k = 0; k < 0x3F && nm[k]; ++k) e[k] = (uint8_t)nm[k];
                e[k] = 0;
                *(volatile uint32_t *)(e + 0x40) = 0;          /* zone type */
            }
            /* Phase-4 soak: remember the physmem bump cursor before the map
             * zones go in, so a remap can rewind it once they are released. */
            g_physmem_mark = *(volatile uint32_t *)(uintptr_t)0x08167ED4u;
            g_physmem_cnt_mark = *(volatile uint32_t *)(uintptr_t)0x08167ED0u;
            printf("[svdrive] physmem stack count mark=%lu\n", (unsigned long)g_physmem_cnt_mark);
            {
                static int pmem_probe = 0;
                if (!pmem_probe) { pmem_probe = 1; install_copy_mark(0x0037348Fu, 5); ol_pmem_watch_install();
                    install_copy_mark(0x0009F066u, 6); install_copy_mark(0x00083F3Au, 5); install_copy_mark(0x0009A4D0u, 6); }
            }
            printf("[svdrive] physmem mark=%08X before map zones\n", g_physmem_mark);
            ol_pool_snapshot_lightdef();
            *(volatile uint32_t *)(uintptr_t)0x0239B11Cu = (uint32_t)nqn;   /* request count */
            {
                HANDLE ev = (HANDLE)(uintptr_t)*(volatile uint32_t *)(uintptr_t)0x07886B9Cu;
                BOOL ok = ev ? SetEvent(ev) : FALSE;
                printf("[svdrive] zone queue: event=%p signal=%d\n", (void *)ev, (int)ok);
                fflush(stdout);
                for (k = 0; k < 200; ++k) {
                    Sleep(50);
                    if (*(volatile uint32_t *)(uintptr_t)0x0239B11Cu == 0) break;
                }
                printf("[svdrive] zone queue consumed after %d ms, count=%u\n",
                       (k + 1) * 50,
                       *(volatile uint32_t *)(uintptr_t)0x0239B11Cu);
                fflush(stdout);
                /* Run the engine's per-zone finalizer for every zone that the
                 * queue registered.  Without it the per-type DB asset lists
                 * stay unpopulated and col_map/com_map lookups return NULL. */
                for (qi = 0; qi < 3; ++qi) {
                    uint32_t zc = *(volatile uint32_t *)(uintptr_t)0x01E2ACF4u;
                    uint32_t i2;
                    const char *nm = nq[qi];
                    for (i2 = 0; i2 < zc; ++i2) {
                        uint32_t idx = *(volatile uint8_t *)(uintptr_t)(0x02F1FD90u + i2);
                        uint32_t p = 0x029C9DE8u + idx * 0xA4u + 8u;
                        const char *s = (const char *)(uintptr_t)p;
                        int m = 0, eq = 1;
                        if (!ol_ptr_readable(p, 1)) continue;
                        while (nm[m] || s[m]) {
                            if (s[m] != nm[m]) { eq = 0; break; }
                            ++m;
                            if (m > 0x3F) { eq = 0; break; }
                        }
                        if (eq) {
                            ((void (__cdecl *)(uint32_t, uint32_t))(uintptr_t)0x0049F4D0u)
                                (idx, 1);
                            /* NOTE (2026-12-08): disassembly shows 0x49F4D0(idx,1)
                             * detaches the zone's assets to zone 0 (and memsets
                             * those with no default asset); it is not a pure
                             * finalizer.  Kept on first boot because that path is
                             * verified; reloads skip it (ol_zone_realunload).
                             * Whether boot really needs it is still untested. */
                            printf("[svdrive] zone detach 0x49F4D0(slot=%u,'%s',1)\n",
                                   idx, nm);
                            fflush(stdout);
                            break;
                        }
                    }
                }
                /* Wait until the map zone is fully loaded (0x49F180 returns 1). */
                {
                    int w;
                    for (w = 0; w < 200; ++w) {
                        int f = ((int (__cdecl *)(const char *))(uintptr_t)0x0049F180u)
                                    (g_map_zone[0]) & 0xFF;
                        if (f == 1) break;
                        Sleep(50);
                    }
                    printf("[svdrive] zone ready poll: %d ms, flag=%d\n",
                           (w + 1) * 50,
                           ((int (__cdecl *)(const char *))(uintptr_t)0x0049F180u)
                               (g_map_zone[0]) & 0xFF);
                    fflush(stdout);
                    /* ★ 2026-12-12：额外 zone 也必须**就绪**后再 fold。
                     * 实测同一图同一 zone 集两次跑出 0x26C98263 / 0x9EAF0C86 —— 原因是
                     * 地图 zone 一就绪就调 0x661A30，而 extras 的注册表还在被 IFS worker 填。
                     * 先把每个 extra 也 poll 到 flag==1，再折叠，避免"值随启动时序变"。 */
                    for (qi = 3; qi < nqn; ++qi) {
                        int w2, f2 = 0;
                        for (w2 = 0; w2 < 200; ++w2) {
                            f2 = ((int (__cdecl *)(const char *))(uintptr_t)0x0049F180u)(nq[qi]) & 0xFF;
                            if (f2 == 1) break;
                            Sleep(50);
                        }
                        printf("[svdrive] extra zone ready '%s' flag=%d (%d ms)\n",
                               nq[qi], f2, (w2 + 1) * 50);
                        fflush(stdout);
                    }
                    /* ★ 2026-12-12：引擎侧自算 configStringChecksum（不猜值、不跳过）。
                     * 0x661A30 就是客户端 0x473180 在 flag==0 时调用的那个函数：
                     * 种子 [0x77DB834] + 该关卡已注册的 tag-0x2C 组串 fold
                     * （zlib crc32 continue，按 0x661980 排序，跳过 subtype 0xF）。
                     * 让同一套引擎代码在同一张图 + 同一 gametype zone 下算，再交给 C# 下发。
                     * 证据：memory codol-configstring-checksum-algorithm-20261109。 */
                    /* ★ 2026-12-12 输入确定性（一）：启动 zone 表实测会少项
                     *   （19/20 项、code_post_gfx_mp 时有时无），这是同一折叠函数
                     *   在相同图/相同二进制下仍算出不同值的**唯一原因**。
                     *   这里按"必须注册"的清单核对引擎 zone 表；不完整就（严格模式）
                     *   主动退出 51，让监工重启宿主 —— 绝不带着残缺输入去折叠。 */
                    if (getenv("OL_SV_ZONE_VERIFY")) {
                        static const char *reqz[] = {
                            "code_pre_gfx_mp", "localized_code_pre_gfx_mp",
                            "code_post_gfx_default_mp", "code_post_gfx_mp",
                            "localized_code_post_gfx_mp",
                            "common_mp", "localized_common_mp",
                            "ui_mp", "localized_ui_mp",
                            "common_gametype_mp", "localized_common_gametype_mp"
                        };
                        /* ★ 2026-12-12：战斗服不做商城 ⇒ marketplace zone 不列入必须项。 */
                        static const char *req_all[16];
                        int req_n = 0;
                        int allok = 0, w, ri, missing = -1;
                        for (ri = 0; ri < (int)(sizeof(reqz) / sizeof(reqz[0])); ++ri)
                            req_all[req_n++] = reqz[ri];
                        req_all[req_n++] = g_map_zone[0];   /* 当前房间地图（动态） */
                        for (w = 0; w < 200; ++w) {
                            uint32_t zc = *(volatile uint32_t *)(uintptr_t)0x01E2ACF4u;
                            uint32_t i2;
                            missing = 0;
                            for (ri = 0; ri < req_n; ++ri) {
                                int found = 0;
                                for (i2 = 0; i2 < zc && i2 < 256u; ++i2) {
                                    uint32_t idx = *(volatile uint8_t *)(uintptr_t)(0x02F1FD90u + i2);
                                    uint32_t p = 0x029C9DE8u + idx * 0xA4u + 8u;
                                    const char *s = (const char *)(uintptr_t)p;
                                    char tmp[64];
                                    int m = 0, eq = 1;
                                    /* 有界安全拷贝：名字页边界不可信，逐字节校验可读性 */
                                    for (m = 0; m < 63; ++m) {
                                        if (!ol_ptr_readable(p + (uint32_t)m, 1)) { tmp[m] = 0; break; }
                                        tmp[m] = *(volatile char *)(uintptr_t)(p + (uint32_t)m);
                                        if (!tmp[m]) break;
                                    }
                                    tmp[m < 63 ? m : 63] = 0;
                                    if (strcmp(tmp, req_all[ri]) == 0) { found = 1; break; }
                                }
                                if (!found) ++missing;
                            }
                            if (missing == 0) { allok = 1; break; }
                            Sleep(100);
                        }
                        printf("[svdrive] zone verify: %s (missing=%d, wait=%d ms)\n",
                               allok ? "OK" : "INCOMPLETE", missing, (w + 1) * 100);
                        if (!allok) {
                            uint32_t zc = *(volatile uint32_t *)(uintptr_t)0x01E2ACF4u;
                            uint32_t i2;
                            printf("[svdrive] zone table (%u):\n", zc);
                            for (i2 = 0; i2 < zc && i2 < 256u; ++i2) {
                                uint32_t idx = *(volatile uint8_t *)(uintptr_t)(0x02F1FD90u + i2);
                                uint32_t p = 0x029C9DE8u + idx * 0xA4u + 8u;
                                char tmp[64];
                                int m;
                                for (m = 0; m < 63; ++m) {
                                    if (!ol_ptr_readable(p + (uint32_t)m, 1)) { tmp[m] = 0; break; }
                                    tmp[m] = *(volatile char *)(uintptr_t)(p + (uint32_t)m);
                                    if (!tmp[m]) break;
                                }
                                tmp[m < 63 ? m : 63] = 0;
                                printf("[svdrive]   zone[%u] slot=%u '%s'\n", i2, idx, tmp);
                            }
                        }
                        fflush(stdout);
                        if (!allok && getenv("OL_SV_ZONE_VERIFY_STRICT")) {
                            printf("[svdrive] zone verify failed -> exit 51 (supervisor will retry)\n");
                            fflush(stdout);
                            ExitProcess(51);
                        }
                    }
                    if (getenv("OL_SV_CKS")) {
                        uint32_t ck = 0, prev = 0, gc = 0, pgc = 0, sd = 0;
                        int stable = 0, tries = 0, same = 0;
                        {   /* 额外等待（毫秒）：证实"值随注册完成度变"的实验口 */
                            const char *wms = getenv("OL_SV_CKS_WAIT_MS");
                            if (wms && *wms) {
                                printf("[svdrive] cks wait %d ms before fold\n", atoi(wms));
                                fflush(stdout);
                                Sleep((DWORD)atoi(wms));
                            }
                        }
                        /* ★ 2026-12-12 稳定折叠：0x661A30 是**确定的**（同输入同输出）。
                         *   之前连跑出不同值，是因为折叠时刻 tag-0x2C 注册表还没被 IFS
                         *   worker 填完（启动 zone 表都可能少项）。要求**连续 8 次**
                         *   (值, 组数) 一致（约 2.4s）才算稳定；最多等 20s。 */
                        for (tries = 0; tries < 64; ++tries) {
                            ((void (__cdecl *)(void))(uintptr_t)0x00661A30u)();
                            ck = *(volatile uint32_t *)(uintptr_t)0x077D8240u;
                            gc = *(volatile uint32_t *)(uintptr_t)0x077D8244u;
                            if (tries > 0 && ck == prev && gc == pgc) {
                                if (++same >= 8) { stable = 1; break; }
                            } else {
                                same = 0;
                            }
                            prev = ck; pgc = gc;
                            Sleep(300);
                        }
                        sd = *(volatile uint32_t *)(uintptr_t)0x077DB834u;
                        printf("[svdrive] configStringChecksum=0x%08X seed=0x%08X groups=%u stable=%d tries=%d\n",
                               ck, sd, gc, stable, tries + 1);
                        fflush(stdout);
                        {
                            const char *dp = getenv("OL_SV_CKS_DUMP");
                            if (dp && *dp) ol_dump_cs_groups(dp);
                        }
                        {
                            const char *outp = getenv("OL_SV_CKS_OUT");
                            if (outp) {
                                FILE *cf = fopen(outp, "wb");
                                if (cf) {
                                    fprintf(cf, "0x%08X\n", ck);
                                    fclose(cf);
                                    printf("[svdrive] checksum written: %s\n", outp);
                                    fflush(stdout);
                                }
                            }
                        }
                    }
                    if (getenv("OL_SV_POKE")) {
                        HANDLE pt = CreateThread(NULL, 0, ol_poke_body, NULL, 0, NULL);
                        printf("[svdrive] IFS poker thread %p\n", (void *)pt);
                        fflush(stdout);
                    }
                }
            }
        } else if (getenv("OL_SV_ZONELOAD")) {
            /* 0x49ED40(name) is the per-zone loader (builds "%s.ff", calls the
             * IFS openers 0x776F00/0x776FA0, allocates a zone slot, returns
             * the slot or -1).  The set loader 0x49E160 did not register the
             * map zone, so try the direct entry point. */
            static const char *zv[3];
            zv[0] = g_map_zone[0]; zv[1] = g_map_zone[1]; zv[2] = g_map_zone[2];
            int vi;
            /* The zone reader is a shared 0x40000-byte chunked stream
             * (0x1CD1780..).  The parser's own 0x484B70 reset initialises it;
             * avoid any extra wait here so the read/consume order is the
             * engine's normal one.  Do NOT clear 0x1CD178C: it is the read
             * size and a zero size makes ReadFileEx fail. */
            if (g_zone_worker) {
                /* The IFS async-I/O worker (0x49F2E0) also uses the shared
                 * 0x40000-byte zone reader (0x1CD1780..).  A concurrent parse
                 * interleaves the chunk state, which is how the version read
                 * ended up on chunk #1.  Suspend it for the single parse. */
                DWORD sc = SuspendThread(g_zone_worker);
                printf("[svdrive] zone worker suspended (prev count %ld)\n", (long)sc);
                fflush(stdout);
            }
            for (vi = 0; vi < 1; ++vi) {
                int r = ((int (__cdecl *)(const char *))(uintptr_t)0x0049ED40u)(zv[vi]);
                printf("[svdrive] 0x49ED40('%s') = %d\n", zv[vi], r);
            }
            if (g_zone_worker) {
                ResumeThread(g_zone_worker);
                printf("[svdrive] zone worker resumed\n");
            }
            if (getenv("OL_SV_ZONELOAD_ALL")) {
                for (vi = 1; vi < 3; ++vi) {
                    int r = ((int (__cdecl *)(const char *))(uintptr_t)0x0049ED40u)(zv[vi]);
                    printf("[svdrive] 0x49ED40('%s') = %d\n", zv[vi], r);
                }
            }
            fflush(stdout);
        }
        {
            /* 0x49F180(name) walks the zone-slot table and returns the slot
             * index (or -1): shows which zones actually registered. */
            static const char *znv[4];
            znv[0] = g_map_zone[0]; znv[1] = g_map_zone[1];
            znv[2] = g_map_zone[2]; znv[3] = "common_mp";
            int zi;
            for (zi = 0; zi < 4; ++zi) {
                int sl = ((int (__cdecl *)(const char *))(uintptr_t)0x0049F180u)(znv[zi]);
                printf("[svdrive] zone slot '%s' = %d\n", znv[zi], sl);
            }
            {
                /* List the registered zone names: count [0x1E2ACF4], order
                 * bytes at 0x2F1FD90, slot stride 0xA4, name inline at +8. */
                uint32_t zc = *(volatile uint32_t *)(uintptr_t)0x01E2ACF4u;
                uint32_t zi2;
                printf("[svdrive] zone table count=%u\n", zc);
                for (zi2 = 0; zi2 < zc && zi2 < 24; ++zi2) {
                    uint32_t idx = *(volatile uint8_t *)(uintptr_t)(0x02F1FD90u + zi2);
                    uint32_t p = 0x029C9DE8u + idx * 0xA4u + 8u;
                    if (ol_ptr_readable(p, 1))
                        printf("[svdrive]  zone[%u] slot=%u '%.40s'\n", zi2, idx,
                               (const char *)(uintptr_t)p);
                }
            }
        }
        {
            uint32_t lv = *(volatile uint32_t *)(uintptr_t)0x077E1C98u;
            uint32_t es = 0;
            if (lv && ol_ptr_readable(lv, 8)) es = *(volatile uint32_t *)(uintptr_t)(lv + 4);
            printf("[svdrive] level@77E1C98=%08X mapEnts(+4)=%08X readable=%d\n",
                   lv, es, ol_ptr_readable(es, 1));
            if (ol_ptr_readable(es, 1)) printf("[svdrive] entity string starts: %.48s\n",
                                              (const char *)(uintptr_t)es);
            printf("[svdrive] sv+0x47900=%d clientPtr[0]=%08X [1]=%08X [2]=%08X\n",
                   *(volatile int *)(uintptr_t)(0x0C7341D8u + 0x47900u),
                   *(volatile uint32_t *)(uintptr_t)0x0C77ACC4u,
                   *(volatile uint32_t *)(uintptr_t)0x0C77ACECu,
                   *(volatile uint32_t *)(uintptr_t)0x0C77AD14u);
        }
    }
    /* SV_RunFrame (0x617750) -> 0x619810 walks the per-client pointer table
     * at 0xC77ACC4 (stride 0x28, indexed by sv+0x47900) and dereferences
     * client+6 as an entity number.  The dump captured the source client's
     * client_t (0x077E99A8) with a stale entity word, so edi =
     * type4World + (word-1)*0x270 runs far past the object and the
     * XOR-obfuscated call `(edi+0x1C) ^ [edi+0x18] ^ [0xE60B34]` jumps to
     * garbage.  A dedicated server with no connected clients has no such
     * pointer: clear the table so 0x619810 takes its `eax==0` skip path. */
    {
        int ci;
        uint32_t old0 = *(volatile uint32_t *)(uintptr_t)0x0C77ACC4u;
        for (ci = 0; ci < 16; ++ci)
            ol_poke32(0x0C77ACC4u + (uint32_t)ci * 0x28u, 0);
        printf("[svdrive] client table 0xC77ACC4 cleared (old[0]=%08X)\n", old0);
    }
    /* SV_RunFrame's active block calls 0x619470 (call at 0x61788F) when
     * sv+8 == 3: it builds client 'loc trace' messages through the engine
     * message writer 0x46E780 and faults at 0x667F34 writing through a null
     * message context in this headless process.  The 28960 bridge will be
     * host-owned (workflow wf_42030607-739: the engine has no server TX
     * netchan), so skip this packet-building path. */
    {
        uint8_t *p = (uint8_t *)(uintptr_t)0x0061788Fu;
        DWORD o = 0;
        if (p[0] == 0xE8 && p[1] == 0xDC && p[2] == 0x1B && p[3] == 0x00 && p[4] == 0x00 &&
            VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &o)) {
            p[0] = 0x90; p[1] = 0x90; p[2] = 0x90; p[3] = 0x90; p[4] = 0x90;
            VirtualProtect(p, 5, o, &o);
            printf("[svdrive] 0x619470 client message builder skipped\n");
        }
    }
    /* SV_RunFrame tail: 0x5722B0 (call at 0x6178F7, edi=frame-ms, ecx=0)
     * runs the engine's client message/voice pump; with state 3 it faults
     * inside 0x572D26 -> 0x50AEEE (access 0x20) before the frame can
     * complete.  Host-owned networking replaces it.  Skip the call
     * (E8 B4 A9 F5 FF). */
    {
        uint8_t *p = (uint8_t *)(uintptr_t)0x006178F7u;
        DWORD o = 0;
        if (p[0] == 0xE8 && p[1] == 0xB4 && p[2] == 0xA9 && p[3] == 0xF5 && p[4] == 0xFF &&
            VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &o)) {
            p[0] = 0x90; p[1] = 0x90; p[2] = 0x90; p[3] = 0x90; p[4] = 0x90;
            VirtualProtect(p, 5, o, &o);
            printf("[svdrive] 0x5722B0 client pump skipped\n");
        }
    }
    /* Com_Init reserves only 0x180000 (1.5 MB) of 'universal\com_memory.cpp'
     * arena at 0x4FCFCB (VirtualAlloc type 0x2000) and the allocator only
     * commits inside it.  The SV frame path (zone/vision/gamestate records)
     * exhausts that within ~15 frames and the fixed-address commit fails
     * -> Sys_Error "内存不足".  Existing allocations stay committed, so point
     * the arena globals at a fresh, much larger reservation before ticking. */
    if (getenv("OL_SV_TICK")) {
        /* Per-client game update (0x61F8E0 / 0x61FAD0) calls the renderer
         * sink 0xBED7C0 with 4 stack args; with [0x10C02B0]==0 it faults.
         * The caller cleans exactly 0x10 bytes (4 args) after the call, so
         * NOPing the call keeps the stack balanced. */
        static const struct { uint32_t va; uint8_t b[5]; } rs[] = {
            { 0x0061FC0Cu, {0xE8,0xAF,0xDB,0x5C,0x00} },  /* 0x61FAD0 -> 0xBED7C0 */
            { 0x0061FA54u, {0xE8,0x67,0xDD,0x5C,0x00} },  /* 0x61F8E0 -> 0xBED7C0 */
        };
        int ri;
        for (ri = 0; ri < 2; ++ri) {
            uint8_t *p = (uint8_t *)(uintptr_t)rs[ri].va;
            DWORD o = 0;
            if (p[0] == rs[ri].b[0] && p[1] == rs[ri].b[1] && p[2] == rs[ri].b[2] &&
                p[3] == rs[ri].b[3] && p[4] == rs[ri].b[4] &&
                VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &o)) {
                p[0] = 0x90; p[1] = 0x90; p[2] = 0x90; p[3] = 0x90; p[4] = 0x90;
                VirtualProtect(p, 5, o, &o);
                printf("[svdrive] renderer sink call %08X skipped\n", rs[ri].va);
            }
        }
    }
    /* Dedicated-server mode: stop WinMain from running the client Com_Frame
     * (call at 0x77FA64) at all.  The SV loop is driven from the idle thread;
     * the client frame keeps pulling HUD/UI assets and faulting headlessly. */
    if (getenv("OL_NO_CFRAME")) {
        uint8_t *p = (uint8_t *)(uintptr_t)0x0077FA64u;
        DWORD o = 0;
        if (p[0] == 0xE8 && p[1] == 0xB7 && p[2] == 0xEF && p[3] == 0xD7 && p[4] == 0xFF &&
            VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &o)) {
            p[0] = 0x90; p[1] = 0x90; p[2] = 0x90; p[3] = 0x90; p[4] = 0x90;
            VirtualProtect(p, 5, o, &o);
            printf("[svdrive] WinMain Com_Frame call 0x77FA64 skipped\n");
        }
        /* 0x759890 (called right after Com_Frame at 0x77FA69) is the client
         * post-frame pump; after a zone load its baked buffer pointer lands in
         * the unmapped 0x2675xxxx arena tail and its memset faults
         * (0x7598F9 -> 0xC42DE0).  A dedicated server does not need it. */
        {
            uint8_t *q = (uint8_t *)(uintptr_t)0x0077FA69u;
            DWORD o2 = 0;
            if (q[0] == 0xE8 && q[1] == 0x22 && q[2] == 0x9E && q[3] == 0xFD && q[4] == 0xFF &&
                VirtualProtect(q, 5, PAGE_EXECUTE_READWRITE, &o2)) {
                q[0] = 0x90; q[1] = 0x90; q[2] = 0x90; q[3] = 0x90; q[4] = 0x90;
                VirtualProtect(q, 5, o2, &o2);
                printf("[svdrive] WinMain post-frame call 0x759890 skipped\n");
            }
        }
    }
    fflush(stdout);
    g_svdrive_ready = 1;
}

/* Path/cover nodes are server-AI entities: in the retail client the GSC spawn
 * functions turn each node_pathnode into a path node and free the gentity, so
 * the live entity count stays well under the engine's 2046 cap.  We do not
 * run GSC, so every node_* block would stay allocated as a gentity; big maps
 * (mp_highrise: 2856 blocks, 1410 of them node_pathnode) then trip G_Spawn's
 * "too many entities" Com_Error.  Copy the entity string without node_*
 * blocks and hand the engine that copy instead. */
static char *ol_filter_node_entities(const char *src, int ln, int *pkept, int *pdropped)
{
    char *out;
    int k = 0, o = 0, kept = 0, dropped = 0;
    /* Every kept block is copied verbatim AND gets one extra '\n'.  A kept
     * block is at least "{}" (2 bytes), so the newline total is at most
     * ln/2; the old ln+4096 bound overflowed for >4096 kept blocks. */
    out = (char *)VirtualAlloc(NULL, (SIZE_T)ln + (SIZE_T)ln / 2u + 8u,
                               MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!out) return NULL;
    while (k < ln) {
        int s0, d = 0, is_node = 0, t;
        while (k < ln && src[k] != '{') ++k;
        if (k >= ln) break;
        s0 = k;
        while (k < ln) {
            char c = src[k++];
            if (c == '{') ++d;
            else if (c == '}' && --d == 0) break;
        }
        for (t = s0; t + 11 < k; ++t) {
            if (src[t] == '"' && !strncmp(src + t, "\"classname\"", 11)) {
                t += 11;
                while (t < k && (src[t] == ' ' || src[t] == '\t' ||
                                 src[t] == '\r' || src[t] == '\n')) ++t;
                if (t < k && src[t] == '"') {
                    ++t;
                    if (t + 5 <= k && !strncmp(src + t, "node_", 5)) is_node = 1;
                }
                break;
            }
        }
        if (is_node) { ++dropped; }
        else {
            memcpy(out + o, src + s0, (size_t)(k - s0));
            o += k - s0;
            out[o++] = '\n';    /* Com_Parse needs whitespace between tokens */
            ++kept;
        }
    }
    out[o] = 0;
    *pkept = kept;
    *pdropped = dropped;
    return out;
}

static void __cdecl mark_probe_id(uint32_t va)
{
    static uint32_t frame_n = 0;
    static uint32_t b70_n = 0, be0_n = 0;
    g_last_mark = va;
    if (va == 0x0077FA04u && g_trace_req == 1) {
        /* Run the pending CM trace on the main thread (engine TLS exists). */
        g_trace_req = 3;
        ol_run_trace();
        g_trace_req = 2;
    }
    if (va == 0x0077FA04u && g_pmove_req == 1) {
        g_pmove_req = 3;
        ol_run_pmove();
        g_pmove_req = 2;
    }
    if (va == 0x0077FA04u && getenv("OL_SKIP_FRAME1") && !g_svdrive_ready &&
        !g_svmain_started) {
        /* Experiment: run the SV setup from the WinMain loop instead of from
         * inside the first Com_Frame, so the client frame never executes. */
        printf("[frame1] pre-frame ol_svdrive_setup from mark 0x77FA04\n");
        fflush(stdout);
        ol_svdrive_setup();
    }
    if (va == 0x0077FA04u && g_net_on) ol_net_poll(GetTickCount());
    if (va == 0x0077FA04u && g_live_req) {
        g_live_req = 0;
        /* Chained remap guard: the third load of a map (A->B->A) reuses the
         * zone slot, so CM_LoadMap leaves the collision block empty and
         * [0x77E1C58] (CM plane array) is NULL.  The live loop would then
         * deref it at 0x665A19.  Stop the live simulation with a diagnostic
         * instead of crashing: the world is loaded and spawns parsed, but
         * collision is not usable until CM is reloaded for real (HANDOFF
         * §12.70).  Only active once a remap has happened. */
        if (g_remap_next > 1 &&
            *(volatile uint32_t *)(uintptr_t)0x077E1C58u == 0) {
            if (!g_live_halted) {
                g_live_halted = 1;
                printf("[remap] CM not reloaded after '%s' (0x77E1C58 NULL): "
                       "live simulation halted, world/spawns are loaded\n", g_sv_map);
                fflush(stdout);
            }
        } else {
            ol_live_step();
        }
    }
    if (va == 0x0077FA04u && g_svmain_done && g_remap_next < g_remap_n &&
        g_remap_delay_ms > 0) {
        /* Delayed map rotation: count wall-clock ms from the first map. */
        static uint32_t t0 = 0;
        uint32_t now = GetTickCount();
        if (!t0) t0 = now;
        if (now - t0 >= g_remap_due_ms) {
            char m[64];
            strncpy(m, OL_REMAP_AT(g_remap_next), sizeof(m) - 1);
            ++g_remap_next;
            m[sizeof(m) - 1] = 0;
            g_remap_due_ms += g_remap_delay_ms;
            g_in_svmain = 1;
            ol_sv_remap(m);
            g_in_svmain = 0;
        }
    }
    if (va == 0x0077FA04u && getenv("OL_SV_MAIN") && g_svdrive_ready &&
        !g_svmain_done && !g_svmain_started) {
        g_svmain_started = 1;
        g_in_svmain = 1;
        printf("[svmain] main-thread SV_Map enter tid=%u\n",
               (unsigned)GetCurrentThreadId());
        fflush(stdout);
        ol_sv_map_main();
        g_in_svmain = 0;
        ol_remap_parse();
        if (g_remap_n > 0) {
            g_remap_due_ms = g_remap_delay_ms;
            printf("[remap] %d map(s) queued%s\n", g_remap_n,
                   g_remap_delay_ms ? " (delayed)" : "");
            fflush(stdout);
            if (g_remap_delay_ms == 0) {
                while (g_remap_next < g_remap_n) {
                    g_in_svmain = 1;
                    ol_sv_remap(OL_REMAP_AT(g_remap_next));
                    ++g_remap_next;
                    g_in_svmain = 0;
                }
            }
        }
        g_svmain_done = 1;
        printf("[svmain] main-thread SV_Map returned\n");
        fflush(stdout);
    }
    if (va == 0x004FDA08u && getenv("OL_SVDRIVE")) ol_svdrive_setup();
    if (va == 0x00617045u) {
        uint32_t lv = *(volatile uint32_t *)(uintptr_t)0x077E1C98u;
        uint32_t es = (lv && ol_ptr_readable(lv, 8)) ? *(volatile uint32_t *)(uintptr_t)(lv + 4) : 0;
        /* [0x77E1C98] is byte 0x98 of the 0x100-byte collision block at
         * 0x77E1C00, copied by CM_LoadMap from the col_map asset's +0x98
         * (HANDOFF §12.69).  On the FIRST load of a map the engine fills that
         * field with the map_ents pool node it just registered; on a RELOAD
         * of a map that was already registered, the asset's +0x98 is already
         * 0 (measured: firingrange 0x0295FED4 first, 0x00000000 on the third
         * load), so this global is left NULL and the spawn parse below derefs
         * NULL at 0x61704B.
         *
         * Earlier attempt (removed): restoring the previous *level* pointer.
         * That was wrong because the pointer was not a level at all.  The
         * correct repair is to re-derive the map_ents asset for the current
         * map and write it into the block, which is exactly what a first load
         * would have done.  The CM plane/node globals (0x77E1C58) belong to
         * the map that was just loaded, so this does not mix two maps. */
        if (!lv) {
            static uint32_t (*db_look)(int, const char *, int) = 0;
            uint32_t me = 0;
            if (!db_look) db_look = (uint32_t (__cdecl *)(int, const char *, int))
                                    (uintptr_t)0x0049D3B0u;
            me = db_look(0x13, g_map_ents_name, 0);
            if (!me) me = db_look(0x13, g_map_zone[0], 0);
            if (!me) {
                char n[96];
                snprintf(n, sizeof(n), "maps/mp/%s", g_sv_map);
                me = db_look(0x13, n, 0);
            }
            if (me && ol_ptr_readable(me, 8) && ol_ptr_readable(*(volatile uint32_t *)(uintptr_t)(me + 4), 1) &&
                *(volatile char *)(uintptr_t)(*(volatile uint32_t *)(uintptr_t)(me + 4)) == '{') {
                *(volatile uint32_t *)(uintptr_t)0x077E1C98u = me;
                lv = me;
                es = *(volatile uint32_t *)(uintptr_t)(me + 4);
                printf("[svdrive] 77E1C98 re-derived from map_ents asset: %08X (ents=%08X)\n",
                       me, es);
            } else {
                /* The engine unregisters the map_ents asset when the zone is
                 * reused/unloaded, so the DB cannot re-derive it.  Keep the
                 * record each map was first parsed with (name -> map_ents
                 * pointer + entity string) and restore it for the same map.
                 * Both are host-owned or still-alive zone memory; the pointer
                 * is only used when the entity string still reads as a '{'
                 * lump. */
                int i, hit = 0;
                for (i = 0; i < 8; ++i) {
                    if (!g_me_rec[i].name[0] || strcmp(g_me_rec[i].name, g_sv_map)) continue;
                    if (!ol_ptr_readable(g_me_rec[i].ents, 1) ||
                        *(volatile char *)(uintptr_t)g_me_rec[i].ents != '{') continue;
                    *(volatile uint32_t *)(uintptr_t)0x077E1C98u = g_me_rec[i].lv;
                    lv = g_me_rec[i].lv;
                    es = g_me_rec[i].ents;
                    hit = 1;
                    printf("[svdrive] 77E1C98 restored from record '%s': %08X (ents=%08X)\n",
                           g_me_rec[i].name, lv, es);
                    break;
                }
                if (!hit) {
                    static char host_me_name[96];
                    static uint32_t host_me[2];
                    static char host_me_lump[] =
                        "{\n\"classname\" \"worldspawn\"\n}\n"
                        "{\n\"classname\" \"info_player_start\"\n"
                        "\"origin\" \"355 1371 0\"\n\"angles\" \"0 90 0\"\n}\n"
                        "{\n\"classname\" \"info_player_deathmatch\"\n"
                        "\"origin\" \"872 996 -12\"\n}\n";
                    snprintf(host_me_name, sizeof(host_me_name), "maps/mp/%s.ent", g_sv_map);
                    host_me[0] = (uint32_t)(uintptr_t)host_me_name;
                    host_me[1] = (uint32_t)(uintptr_t)host_me_lump;
                    *(volatile uint32_t *)(uintptr_t)0x077E1C98u = (uint32_t)(uintptr_t)host_me;
                    lv = (uint32_t)(uintptr_t)host_me;
                    es = host_me[1];
                    printf("[svdrive] 77E1C98 NULL; using host map_ents record %08X "
                           "(ents=%08X, name='%s')\n", lv, es, host_me_name);
                }
            }
        }
        printf("[svdrive] pre-spawn 77E1C98=%08X mapEnts=%08X read=%d\n",
               lv, es, ol_ptr_readable(es, 1));
        if (lv && es && ol_ptr_readable(es, 1) && *(volatile char *)(uintptr_t)es == '{')
            ol_me_record(lv, es);
        if (ol_ptr_readable(es, 1))
            printf("[svdrive] mapEnts head: %.48s\n", (const char *)(uintptr_t)es);
        /* The captured level struct still points at the source process' zone
         * arena (0x1DE05270, above the image), so the parse session set up at
         * 0x617045 would start from unmapped memory and the spawn loop would
         * fail its '{' check (0x4E8660 -> Sys_Error 342/418).  Supply a
         * minimal dedicated-server entity lump through the same field.  The
         * parser only reads it. */
        /* With the map zone loaded, level+4 already points at the real map
         * entity lump (readable, starts with '{').  Only inject the minimal
         * fallback lump when that is not the case (or when forced). */
        if (lv && ol_ptr_readable(lv, 8) &&
            (getenv("OL_FORCE_LUMP") || !ol_ptr_readable(es, 1) ||
             *(volatile char *)(uintptr_t)es != '{')) {
            /* ol_filter_node_entities returns a host allocation; never free it
             * (the engine keeps the pointer in level+4). */
            static char ent_lump[] =
                "{\n\"classname\" \"worldspawn\"\n}\n"
                "{\n\"classname\" \"info_player_start\"\n"
                "\"origin\" \"355 1371 0\"\n\"angles\" \"0 90 0\"\n}\n"
                "{\n\"classname\" \"info_player_deathmatch\"\n"
                "\"origin\" \"872 996 -12\"\n}\n"
                "{\n\"classname\" \"info_player_deathmatch\"\n"
                "\"origin\" \"48 -572 -126\"\n}\n";
            ol_poke32(lv + 4, (uint32_t)(uintptr_t)ent_lump);
            printf("[svdrive] entity lump injected at level+4 (%u bytes)\n",
                   (unsigned)(sizeof(ent_lump) - 1));
            es = (uint32_t)(uintptr_t)ent_lump;
            printf("[svdrive] using injected entity lump at %08X\n", es);
            {
                int nn = ol_nav_build((const char *)(uintptr_t)es,
                                      (int)sizeof(ent_lump) - 1);
                printf("[nav] graph: %d node(s) from injected lump\n", nn);
            }
        } else if (lv && ol_ptr_readable(es, 1) &&
                   *(volatile char *)(uintptr_t)es == '{') {
            int ln;
            int nsp;
            const char *nav_lump;
            int nav_len;
            printf("[svdrive] using real map entity lump at %08X\n", es);
            ln = (int)strnlen((const char *)(uintptr_t)es, 0x200000);
            nav_lump = (const char *)(uintptr_t)es;
            nav_len = ln;
            nsp = ol_entity_lump_spawns((const char *)(uintptr_t)es, ln);
            {
                int k, d = 0, nent = 0;
                for (k = 0; k < ln; ++k) {
                    char c = ((const char *)(uintptr_t)es)[k];
                    if (c == '{') { if (d == 0) ++nent; ++d; }
                    else if (c == '}' && d > 0) --d;
                }
                printf("[spawns] entity blocks in lump: %d\n", nent);
                if (getenv("OL_DUMP_LUMP")) {
                    FILE *f = fopen(getenv("OL_DUMP_LUMP"), "wb");
                    if (f) { fwrite((const void *)(uintptr_t)es, 1, (size_t)ln, f); fclose(f); }
                }
                if (nent > 1900 && !getenv("OL_NO_NODEFILTER")) {
                    int kept = 0, dropped = 0;
                    char *f = ol_filter_node_entities((const char *)(uintptr_t)es,
                                                      ln, &kept, &dropped);
                    if (f) {
                        ol_poke32(lv + 4, (uint32_t)(uintptr_t)f);
                        printf("[spawns] lump filtered: %d -> %d entities (%d node_* dropped)\n",
                               nent, kept, dropped);
                        es = (uint32_t)(uintptr_t)f;
                        ln = (int)strlen(f);
                        if (getenv("OL_DUMP_LUMP")) {
                            char fp[512];
                            snprintf(fp, sizeof(fp), "%s.filt", getenv("OL_DUMP_LUMP"));
                            FILE *g = fopen(fp, "wb");
                            if (g) { fwrite(f, 1, (size_t)ln, g); fclose(g); }
                        }
                    }
                }
            }
            if (getenv("OL_SPAWN_CENSUS"))
                ol_classname_census((const char *)(uintptr_t)es, ln);
            /* Build the host navigation graph from the ORIGINAL (pre-filter)
             * lump captured above: node_* entities are what the graph is made
             * of, and the big-map filter replaced `es` with a lump that has
             * every node_* dropped (measured: mp_highrise 2856 -> 1025, 1831
             * nodes dropped -> the graph was 0 nodes and bots stood still). */
            {
                int nn = ol_nav_build(nav_lump, nav_len);
                printf("[nav] graph: %d node(s) from %d-byte lump\n", nn, nav_len);
                if (nn > 0 && getenv("OL_NAV_DUMP")) {
                    int ni;
                    for (ni = 0; ni < nn && ni < 16; ++ni) {
                        const ol_nav_node_t *n = ol_nav_node(ni);
                        printf("[nav] %d kind=%u (%.0f %.0f %.0f) links=%u\n",
                               ni, n->kind, n->origin[0], n->origin[1],
                               n->origin[2], n->link_count);
                    }
                }
                fflush(stdout);
            }
            printf("[spawns] %d spawn points parsed (info_player/mp_*spawn, lump %d bytes)\n",
                   nsp, ln);
            if (nsp > 0) {
                static float *sxyz_p = NULL;
                static float *syaw_p = NULL;
                float *sxyz, *syaw;
                int si;
                if (!sxyz_p)
                    sxyz_p = (float *)VirtualAlloc(NULL, 64u * 3u * sizeof(float),
                        MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
                if (!syaw_p)
                    syaw_p = (float *)VirtualAlloc(NULL, 64u * sizeof(float),
                        MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
                if (!sxyz_p || !syaw_p) return;
                sxyz = sxyz_p; syaw = syaw_p;
                printf("[spawns] first=(%.0f %.0f %.0f)\n",
                       g_spawns[0].origin[0], g_spawns[0].origin[1],
                       g_spawns[0].origin[2]);
                for (si = 0; si < nsp && si < 8; ++si)
                    printf("[spawns] %d=(%.0f %.0f %.0f) yaw=%.0f\n",
                           si, g_spawns[si].origin[0], g_spawns[si].origin[1],
                           g_spawns[si].origin[2], g_spawns[si].yaw);
                for (si = 0; si < nsp && si < 64; ++si) {
                    sxyz[si * 3 + 0] = g_spawns[si].origin[0];
                    sxyz[si * 3 + 1] = g_spawns[si].origin[1];
                    sxyz[si * 3 + 2] = g_spawns[si].origin[2];
                    syaw[si] = g_spawns[si].yaw;
                }
                ol_game_set_spawns(sxyz, syaw, nsp);
            }
        }
        fflush(stdout);
    }
    /* Com_Frame (VA 0x4FEA20) runs once per game frame; logging every hit would
     * drown the log, so report the first call and then every 300 frames. */
    if (va == 0x004FEA20u) {
        ++frame_n;
        if (frame_n != 1 && (frame_n % 300u) != 0) return;
        {
            char line[96], d[12];
            int n = 0, i;
            const char *q = "[frame] Com_Frame n=";
            while (*q) line[n++] = *q++;
            wdec(frame_n, d); for (i = 0; d[i]; ++i) line[n++] = d[i];
            line[n++] = '\r'; line[n++] = '\n';
            wfile(line, n);
        }
        return;
    }
    /* Barrier 0xBECB10 sleep loops: sample its three globals so a stuck frame
     * can be attributed (0x10BA350 enabled / 0x10BA354 frame-ready / 0x10BA358 waiters). */
    if (va == 0x00BECB70u || va == 0x00BECBE0u) {
        uint32_t *n = (va == 0x00BECB70u) ? &b70_n : &be0_n;
        if ((++*n % 100u) != 0) return;
        {
            char line[160], d[12];
            int k = 0, i;
            const char *q = (va == 0x00BECB70u) ? "[barrier:A] n=" : "[barrier:B] n=";
            while (*q) line[k++] = *q++;
            wdec(*n, d); for (i = 0; d[i]; ++i) line[k++] = d[i];
            q = " f350="; while (*q) line[k++] = *q++;
            whex(*(volatile uint32_t *)(uintptr_t)0x010BA350u, d);
            for (i = 0; d[i]; ++i) line[k++] = d[i];
            q = " f354="; while (*q) line[k++] = *q++;
            whex(*(volatile uint32_t *)(uintptr_t)0x010BA354u, d);
            for (i = 0; d[i]; ++i) line[k++] = d[i];
            q = " f358="; while (*q) line[k++] = *q++;
            wdec(*(volatile uint32_t *)(uintptr_t)0x010BA358u, d);
            for (i = 0; d[i]; ++i) line[k++] = d[i];
            line[k++] = '\r'; line[k++] = '\n';
            wfile(line, k);
        }
        return;
    }
    /* Worker pump loop (0x67CA95: mov eax,[0x7886E64]): sample the two idle
     * events so we can see which worker group the main thread is waiting on. */
    if (va == 0x0067CA95u) {
        static uint32_t pump_n = 0;
        if ((++pump_n % 200u) != 0) return;
        {
            char line[220], d[12];
            int k = 0, i;
            uint32_t v60 = *(volatile uint32_t *)(uintptr_t)0x07886E60u;
            uint32_t v64 = *(volatile uint32_t *)(uintptr_t)0x07886E64u;
            const char *q = "[pump] n=";
            while (*q) line[k++] = *q++;
            wdec(pump_n, d); for (i = 0; d[i]; ++i) line[k++] = d[i];
            q = " e60="; while (*q) line[k++] = *q++;
            whex(v60, d); for (i = 0; d[i]; ++i) line[k++] = d[i];
            q = " e64="; while (*q) line[k++] = *q++;
            whex(v64, d); for (i = 0; d[i]; ++i) line[k++] = d[i];
            q = " b11c="; while (*q) line[k++] = *q++;
            wdec(*(volatile uint32_t *)(uintptr_t)0x0239B11Cu, d);
            for (i = 0; d[i]; ++i) line[k++] = d[i];
            line[k++] = '\r'; line[k++] = '\n';
            wfile(line, k);
        }
        return;
    }
    /* Bisect where [0x8168E78] (PMem hi cursor) stops being 0x10000000 during the
     * switch-166 load.  Each point counts hits; the first bad sighting is logged. */
    if (va == 0x0049F066u || va == 0x00483F3Au || va == 0x0049A4D0u) {
        static int bad_seen = 0;
        static volatile LONG h66 = 0, h3a = 0, hd0 = 0;
        uint32_t hi = *(volatile uint32_t *)(uintptr_t)0x08168E78u;
        if (va == 0x0049F066u) InterlockedIncrement(&h66);
        else if (va == 0x00483F3Au) InterlockedIncrement(&h3a);
        else InterlockedIncrement(&hd0);
        if (hi != 0x10000000u && !bad_seen) {
            bad_seen = 1;
            printf("[pmem-bisect] first bad hi=%08X at va=%08X tid=%lu main=%lu hits f066=%ld 3f3a=%ld a4d0=%ld lo=%08X\n",
                   hi, va, (unsigned long)GetCurrentThreadId(), (unsigned long)g_unl_tid,
                   (long)h66, (long)h3a, (long)hd0,
                   *(volatile uint32_t *)(uintptr_t)0x08167ED4u);
            fflush(stdout);
        }
        return;
    }
    /* PMem overflow fatal branch in 0x773470 (2026-12-08 soak exit at switch 166).
     * pushad frame follows va: [1]=edi [2]=esi [3]=ebp [4]=esp [5]=ebx [6]=edx [7]=ecx [8]=eax. */
    if (va == 0x0077348Fu) {
        /* [0]=ret [1]=va [2]=edi [3]=esi [4]=ebp [5]=esp [6]=ebx [7]=edx [8]=ecx [9]=eax */
        volatile uint32_t *r = (volatile uint32_t *)_AddressOfReturnAddress();
        uint32_t sp = r[5];
        printf("[pmem-fatal] cur=%08X size=%08X end=%08X over=%08X | g_cur=%08X g_base=%08X g_limit=%08X\n",
               r[3], r[7], r[2], r[9],
               *(volatile uint32_t *)(uintptr_t)0x08167ED4u,
               *(volatile uint32_t *)(uintptr_t)0x08167EC8u,
               *(volatile uint32_t *)(uintptr_t)0x08168E78u);
        if (ol_ptr_readable(sp, 0x40)) {
            int k;
            printf("[pmem-fatal] ret=%08X stk:", *(volatile uint32_t *)(uintptr_t)(sp + 12));
            for (k = 0; k < 12; ++k)
                printf(" %08X", *(volatile uint32_t *)(uintptr_t)(sp + (uint32_t)k * 4u));
            printf("\n");
        }
        fflush(stdout);
        return;
    }
    write_mark(va);
    if (va == 0x00BE7A36u) ol_bootstrap_white();   /* just before "$white" load */
}

/* Copy-and-continue probe for an arbitrary instruction.  Overwrites the first
 * `len` bytes of the target (len >= 5) with a jump to a stub that logs, replays
 * those `len` bytes verbatim, and jumps back to target+len.  Unlike the
 * push-imm32 marks above this works on any instruction, including the
 * `cmp dword ptr [abs],0` that starts WinMain's frame loop. */
static void install_copy_mark(uint32_t rva, int len)
{
    uint8_t *p = (uint8_t *)(uintptr_t)(ENGINE_BASE + rva);
    uint8_t orig[16];
    uint8_t *stub;
    DWORD old = 0;
    int32_t rel;
    int i;
    if (len < 5 || len > 16) return;
    memcpy(orig, p, len);
    stub = (uint8_t *)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!stub) return;
    /* pushad ; push va ; call mark_probe_id ; add esp,4 ; popad */
    stub[0] = 0x60;
    stub[1] = 0x68;
    *(uint32_t *)(stub + 2) = rva + 0x400000u;
    stub[6] = 0xE8;
    rel = (int32_t)((uintptr_t)&mark_probe_id - (uintptr_t)(stub + 11));
    *(int32_t *)(stub + 7) = rel;
    stub[11] = 0x83; stub[12] = 0xC4; stub[13] = 0x04;
    stub[14] = 0x61;
    memcpy(stub + 15, orig, len);          /* replay the overwritten bytes */
    {
        /* Relocate rel32 control flow.  A relative CALL/JMP carries a
         * displacement that is relative to its own address; replayed verbatim
         * at the stub it would target garbage near the stub (this was the
         * "wild EIP ending in E53C" crash).  Rewrite the displacement so the
         * relocated instruction reaches the original absolute target. */
        uint32_t orig_va = rva + 0x400000u;
        uint32_t stub_va = (uint32_t)(uintptr_t)(stub + 15);
        int k = 0;
        while (k < len) {
            uint8_t op = orig[k];
            int isz = 0, relpos = -1;
            if (op == 0xE8 || op == 0xE9) { isz = 5; relpos = 1; }
            else if (op == 0x0F && k + 1 < len && (orig[k + 1] & 0xF0) == 0x80) { isz = 6; relpos = 2; }
            else if (op == 0x6A) { isz = 2; }
            else if (op == 0x68 || op == 0xB8) { isz = 5; }
            else break;
            if (relpos >= 0) {
                int32_t oldrel = *(int32_t *)(orig + k + relpos);
                uint32_t target = orig_va + (uint32_t)k + (uint32_t)isz + (uint32_t)oldrel;
                int32_t newrel = (int32_t)(target - (stub_va + (uint32_t)k + (uint32_t)isz));
                *(int32_t *)(stub + 15 + k + relpos) = newrel;
                break;
            }
            k += isz;
        }
    }
    i = 15 + len;
    stub[i] = 0xE9;
    rel = (int32_t)((uintptr_t)(p + len) - (uintptr_t)(stub + i + 5));
    *(int32_t *)(stub + i + 1) = rel;
    if (!VirtualProtect(p, 16, PAGE_EXECUTE_READWRITE, &old)) return;
    p[0] = 0xE9;
    rel = (int32_t)((uintptr_t)stub - (uintptr_t)(p + 5));
    *(int32_t *)(p + 1) = rel;
    for (i = 5; i < len; ++i) p[i] = 0x90;
    VirtualProtect(p, 16, old, &old);
    printf("[probe] copy mark %#x (len %d) stub=%p\n", rva + 0x400000u, len, (void *)stub);
    if (rva == 0x0007EFA89u) {
        printf("[probe]   reloc: old=%08x new=%08x at=%p\n",
               *(uint32_t *)(stub + 16), *(uint32_t *)(stub + 16), (void *)(stub + 16));
    }
}

static void __cdecl mark_probe(void) { ++g_calib_iters; }

/* The engine's Sleep(1) wrapper at 0xBB1040 is where the main thread parks
 * when it waits (message pump / init wait loops).  Log the distinct caller
 * return addresses so we can identify which engine function is waiting. */
static uint32_t g_sleep_callers[48];
static int g_sleep_n;

static int safe_rd32(uint32_t va, uint32_t *out)
{
    MEMORY_BASIC_INFORMATION m;
    if (!VirtualQuery((LPCVOID)(uintptr_t)va, &m, sizeof(m))) return 0;
    if (m.State != MEM_COMMIT) return 0;
    if (m.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return 0;
    *out = *(volatile uint32_t *)(uintptr_t)va;
    return 1;
}

static void __cdecl sleep_probe(uint32_t ra)
{
    int i, done = 0;
    for (i = 0; i < g_sleep_n; ++i) if (g_sleep_callers[i] == ra) return;
    if (g_sleep_n >= 48) return;
    g_sleep_callers[g_sleep_n++] = ra;
    {
        char line[400], h[12];
        int n = 0;
        const char *q = "[sleepcaller] ra=";
        while (*q) line[n++] = *q++;
        whex(ra, h); for (i = 0; h[i]; ++i) line[n++] = h[i];
        q = " code@ra-8:"; while (*q) line[n++] = *q++;
        for (i = -8; i < 16 && !done; i += 4) {
            uint32_t v;
            if (!safe_rd32(ra + (uint32_t)i, &v)) { done = 1; break; }
            line[n++] = ' ';
            whex(v, h); /* little-endian printed as value is fine for eyeballing */
            for (int k = 0; h[k]; ++k) line[n++] = h[k];
        }
        line[n++] = '\r'; line[n++] = '\n';
        wfile(line, n);
    }
}

static void install_sleep_probe(void)
{
    uint8_t *p = (uint8_t *)(uintptr_t)(ENGINE_BASE + 0x007B1040u);
    uint8_t orig[8];
    uint8_t *stub;
    DWORD old = 0;
    int32_t rel;
    if (!(p[0] == 0x55 && p[1] == 0x8B && p[2] == 0xEC)) return;   /* push ebp;mov ebp,esp */
    memcpy(orig, p, 6);
    stub = (uint8_t *)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!stub) return;
    stub[0] = 0x60;                                  /* pushad */
    stub[1] = 0x8B; stub[2] = 0x44; stub[3] = 0x24; stub[4] = 0x20;  /* mov eax,[esp+0x20] */
    stub[5] = 0x50;                                  /* push eax */
    stub[6] = 0xE8;                                  /* call sleep_probe */
    rel = (int32_t)((uintptr_t)&sleep_probe - (uintptr_t)(stub + 11));
    *(int32_t *)(stub + 7) = rel;
    stub[11] = 0x83; stub[12] = 0xC4; stub[13] = 0x04;   /* add esp,4 */
    stub[14] = 0x61;                                 /* popad */
    memcpy(stub + 15, orig, 6);                      /* replay push ebp; mov ebp,esp; mov eax,[ebp+8] */
    stub[21] = 0xE9;                                 /* jmp 0xBB1046 */
    rel = (int32_t)((uintptr_t)(p + 6) - (uintptr_t)(stub + 26));
    *(int32_t *)(stub + 22) = rel;
    if (!VirtualProtect(p, 8, PAGE_EXECUTE_READWRITE, &old)) return;
    p[0] = 0xE9;
    rel = (int32_t)((uintptr_t)stub - (uintptr_t)(p + 5));
    *(int32_t *)(p + 1) = rel;
    p[5] = 0x90;
    VirtualProtect(p, 8, old, &old);
    printf("[probe] sleep-caller probe installed stub=%p\n", (void *)stub);
}


static void __cdecl calib_probe(void)
{
    ++g_calib_iters;
    if (g_calib_iters == 1 || g_calib_iters == 1000 || (g_calib_iters % 20000) == 0) {
        char line[96], h[12];
        int n = 0;
        const char *q = "[calib] iterations=";
        while (*q) line[n++] = *q++;
        whex(g_calib_iters, h);
        for (int i = 0; h[i]; ++i) line[n++] = h[i];
        line[n++] = '\r'; line[n++] = '\n';
        wfile(line, n);
        printf("[probe] calib loop %u\n", g_calib_iters);
    }
}

static void install_calib_probe(void)
{
    static const uint32_t marks[] = { 0 };   /* diagnostics off; see OL_NOSTAGE */
    size_t k;
    int installed = 0, not_e8 = 0, alloc_fail = 0, prot_fail = 0;
    if (getenv("OL_NOSTAGE")) { printf("[probe] stage marks disabled\n"); return; }
    /* Log each critical-section hand-off in Com_Init / Com_Init_Try_Block.
     * Each site starts with `push 0x81A55A0` (68 imm32, exactly 5 bytes), which
     * our E9 replaces -- so the stub must REPLAY that push before resuming. */
    {
        static const uint32_t lock_sites[] = {
            0x000FD08Du, 0x000FD0A5u, 0x000FDA91u, 0x000FDA98u,
        };
        /* WinMain's frame loop head: 0x77FA04 `cmp dword [0x81AA764],0`
         * (83 3D 64 A7 1A 08 00 = 7 bytes).  If this never fires, WinMain
         * returned from Com_Init_Try_Block and never looped. */
        install_copy_mark(0x0037FA04u, 7);
        /* Waypoints between Com_Init_Try_Block returning (0x77F8B3) and the
         * loop head, so the point where WinMain bails out is pinned down. */
        install_copy_mark(0x0037F8B8u, 5);   /* call 0x437A80 */
        /* Inside Com_Init_Try_Block: 0x4FDA08 is the instruction right after
         * `call Com_Init`.  If this never fires, Com_Init never returned and
         * the main thread is stuck inside it (the observed "wait cmd" loop),
         * not in WinMain's post-init path. */
        install_copy_mark(0x000FDA08u, 6);   /* mov ebx,[0xca819c] */
        /* Com_Frame entry (push ebp;mov ebp,esp;push esi;push edi = 5 bytes):
         * proves whether the game frame loop is actually advancing. */
        install_copy_mark(0x000FEA20u, 5);
        /* Com_Init_Try_Block ends by calling 0x4FD900, which loads the
         * front-end ("menu"/"ui_mp") and never returns; that is why WinMain's
         * frame loop at 0x77FA04 (the only caller of Com_Frame) is unreachable.
         * OL_SKIP_UI skips that call so control returns to WinMain and the
         * Com_Frame loop can run. */
        if (getenv("OL_SKIP_UI")) {
            uint8_t *q = (uint8_t *)(uintptr_t)(ENGINE_BASE + 0x000FDAC6u);
            DWORD qold = 0;
            /* 0x4F7950 submits work via 0x5BF3E0 and then, unless the caller is
             * the render worker, spins on [0xC9FFD48] with Sleep(1) until the
             * render thread drains it.  With the render thread idled that spin
             * never ends.  Force the function's "no sync" branch
             * (0x4F7964 `je 0x4F79AD` -> jmp). */
            {
                uint8_t *sp = (uint8_t *)(uintptr_t)(ENGINE_BASE + 0x000F7964u);
                DWORD sold = 0;
                if (sp[0] == 0x74 && VirtualProtect(sp, 1, PAGE_EXECUTE_READWRITE, &sold)) {
                    sp[0] = 0xEB;
                    VirtualProtect(sp, 1, sold, &sold);
                    printf("[probe] 0x4F7964 render-sync wait -> skipped (jmp)\n");
                }
            }
            /* The preceding call at 0x4F7955 goes to 0x5BF3E0, a protector-
             * rewritten page whose body is not valid code in our image
             * (`call 0x569B2019` into an absent module).  NOP the call so the
             * caller continues without the protector work. */
            {
                uint8_t *cp = (uint8_t *)(uintptr_t)(ENGINE_BASE + 0x000F7955u);
                DWORD cold = 0;
                if (cp[0] == 0xE8 && VirtualProtect(cp, 5, PAGE_EXECUTE_READWRITE, &cold)) {
                    cp[0] = 0x90; cp[1] = 0x90; cp[2] = 0x90; cp[3] = 0x90; cp[4] = 0x90;
                    VirtualProtect(cp, 5, cold, &cold);
                    printf("[probe] 0x4F7955 protector-thunk call -> NOP\n");
                }
            }
            /* 0x5B1490 is another protector-rewritten function entry: the dump
             * holds `call 0x569B2FB9` over the first five bytes of
             * `push ebp; mov ebp,esp; sub esp,0x14`, leaving the imm8 0x14 at
             * 0x5B1495 (return address = mid-instruction).  The body from
             * 0x5B1496 on is intact (cookie A1 40 F2 E3 00 / 33 C5 / 89 45 F8
             * and locals at [ebp-0x14..]).  Restore the prologue; this
             * function is called from WinMain's per-frame input path
             * (0x77ADF2), so without it every iteration jumps into the
             * absent protector module. */
            {
                uint8_t *fp = (uint8_t *)(uintptr_t)(ENGINE_BASE + 0x001B1490u);
                DWORD fold = 0;
                if (fp[0] == 0xE8 && fp[5] == 0x14 &&
                    VirtualProtect(fp, 6, PAGE_EXECUTE_READWRITE, &fold)) {
                    fp[0] = 0x55; fp[1] = 0x8B; fp[2] = 0xEC;
                    fp[3] = 0x83; fp[4] = 0xEC; fp[5] = 0x14;
                    VirtualProtect(fp, 6, fold, &fold);
                    printf("[probe] 0x5B1490 protector entry thunk -> prologue restored\n");
                }
            }
            /* The 0x5B15C3..0x5B1612 block is cursor/input processing guarded
             * by `if ([0x3381398] > 0)`.  It contains virtualized protector
             * code (xor-encoded pointer at 0x76638F4, a 5-byte protector call
             * spliced at 0x5B15EC whose displaced instruction is not in the
             * image).  The function's frame-timing work (GetTickCount /
             * QueryPerformanceCounter into 0x81AA110/114/0x76446BC) happens
             * earlier and is unaffected.  A dedicated server has no mouse, so
             * force the guard's "skip block" branch (0x5B15CA jle -> jmp). */
            {
                uint8_t *jp = (uint8_t *)(uintptr_t)(ENGINE_BASE + 0x001B15CAu);
                DWORD jold = 0;
                if (jp[0] == 0x7E && VirtualProtect(jp, 2, PAGE_EXECUTE_READWRITE, &jold)) {
                    jp[0] = 0xEB;
                    VirtualProtect(jp, 2, jold, &jold);
                    printf("[probe] 0x5B15CA input block -> skipped (jmp)\n");
                }
            }
            /* A second protector call is spliced into 0x5B1490's body at
             * 0x5B15EC (`call 0x569B2C99`).  The bytes after it (0x5B15F1
             * `01 BC 86 3C3C0000` ...) decode as the engine's own code, so the
             * call is a protector notification, not a displaced instruction:
             * NOP it and continue at 0x5B15F1. */
            {
                uint8_t *np = (uint8_t *)(uintptr_t)(ENGINE_BASE + 0x001B15ECu);
                DWORD nold = 0;
                if (np[0] == 0xE8 && np[1] == 0xA8 && np[2] == 0x16 &&
                    np[3] == 0x40 && np[4] == 0x56 &&
                    VirtualProtect(np, 5, PAGE_EXECUTE_READWRITE, &nold)) {
                    np[0] = 0x90; np[1] = 0x90; np[2] = 0x90; np[3] = 0x90; np[4] = 0x90;
                    VirtualProtect(np, 5, nold, &nold);
                    printf("[probe] 0x5B15EC protector call -> NOP\n");
                }
            }
            /* 0x4FE6DB `mov ecx,[0x779570C]; mov edx,[ecx]` is the per-frame
             * renderer/present hook, taken only when the caller's thread id
             * equals [0x7886E68].  The renderer singleton is never created in
             * a headless boot, so force the guard's skip branch
             * (0x4FE6D9 jne 0x4FE6F9 -> jmp). */
            {
                uint8_t *rp = (uint8_t *)(uintptr_t)(ENGINE_BASE + 0x000FE6D9u);
                DWORD rold = 0;
                if (rp[0] == 0x75 && VirtualProtect(rp, 2, PAGE_EXECUTE_READWRITE, &rold)) {
                    rp[0] = 0xEB;
                    VirtualProtect(rp, 2, rold, &rold);
                    printf("[probe] 0x4FE6D9 renderer hook -> skipped (jmp)\n");
                }
            }
            /* Experimental: 0x5BF3E0 is a runtime-patched thunk in the dumped
             * image whose first instruction is `call 0x569B2019` (outside the
             * image; the protector module that used to sit there is absent).
             * Turn it into `xor eax,eax; ret` to see whether the caller path
             * survives without the protector call. */
            if (getenv("OL_STUB_5BF3E0")) {
                uint8_t *tp = (uint8_t *)(uintptr_t)(ENGINE_BASE + 0x001BF3E0u);
                DWORD told = 0;
                if (VirtualProtect(tp, 4, PAGE_EXECUTE_READWRITE, &told)) {
                    tp[0] = 0x33; tp[1] = 0xC0; tp[2] = 0xC3; tp[3] = 0x90;
                    VirtualProtect(tp, 4, told, &told);
                    printf("[probe] stubbed runtime thunk 0x5BF3E0\n");
                }
            }
            if (q[0] == 0xE8 && VirtualProtect(q, 5, PAGE_EXECUTE_READWRITE, &qold)) {
                q[0] = 0x90; q[1] = 0x90; q[2] = 0x90; q[3] = 0x90; q[4] = 0x90;
                VirtualProtect(q, 5, qold, &qold);
                printf("[probe] call 0x4FD900 (front-end) skipped (OL_SKIP_UI)\n");
            }
            /* Waypoints inside the post-frame function 0x759890 (called right
             * after Com_Frame in WinMain's loop), to find where it blocks. */
            install_copy_mark(0x003598AAu, 5);   /* call 0x75A210 */
            install_copy_mark(0x003598AFu, 5);   /* call 0x780000 */
            install_copy_mark(0x003598F9u, 5);   /* call 0xC42DE0 (memset) */
            install_copy_mark(0x00359901u, 5);   /* call 0x803830 */
            install_copy_mark(0x00359972u, 6);   /* call [0xca81f4] */
            install_copy_mark(0x003599DDu, 6);   /* call [0xca8158] */
            /* Com_Frame -> 0x4F7DA0 callees: which one blocks the frame? */
            install_copy_mark(0x007ECB10u, 6);   /* 0xBECB10 render-wait */
            install_copy_mark(0x007F4360u, 5);   /* 0xBF4360 */
            install_copy_mark(0x00368652u, 5);   /* call 0x7ECB10 in 0x768650 */
            /* 0xBECB10 barrier sleep-loop heads: sample its globals. */
            install_copy_mark(0x007ECB70u, 5);
            install_copy_mark(0x007ECBE0u, 5);
            install_copy_mark(0x0027CA95u, 5);   /* worker pump loop head */
            if (getenv("OL_MARK_RFEX")) install_copy_mark(0x00084740u, 6);   /* ReadFileEx completion routine */
        }
        install_copy_mark(0x000FD9EDu, 5);   /* call 0xC435C0 (pre-check) */
        install_copy_mark(0x0009C72Au, 10);  /* DB free-list build head */        install_copy_mark(0x000FD9B3u, 5);   /* mov eax,0x200c (fn entry) */
        install_copy_mark(0x000FD9BDu, 5);   /* mov eax,[0xe3f240] */
        install_copy_mark(0x000FD9D5u, 10);  /* mov [ebp-0x200c],0x81a76e8 (10 bytes) */
        install_copy_mark(0x000FDAE6u, 5);   /* call 0x77C930 (WIN_INIT_ERROR reporter) */
        install_copy_mark(0x000FDA03u, 5);   /* call Com_Init 0x4FCEE0 */
        install_copy_mark(0x000FDAE1u, 5);   /* push 0xDBD8BC (WIN_INIT_ERROR branch) */
        /* Progress waypoints inside the last stretch of Com_Init, so the exact
         * blocking call is identified instead of inferred.  The observed
         * main-thread stack is 0x67C34D (WaitForSingleObject) <- 0x7F37D6,
         * i.e. the engine's command-worker dispatch; these marks say how far
         * Com_Init got before that hand-off. */
        install_copy_mark(0x000FD287u, 5);   /* call 0x808650 */
        install_copy_mark(0x000FD28Cu, 7);   /* push 0x18 (2) + call 0xb74220 (5) = 7 */
        install_copy_mark(0x000FD2ABu, 6);   /* mov [0x80F4E0C],esi */
        install_copy_mark(0x000FD0D3u, 5);   /* call 0x4FB600 */
        install_copy_mark(0x000FD0D8u, 5);   /* after: push 0xdae091 */
        install_copy_mark(0x000FD0E5u, 5);   /* call 0x770890 (dvar find) */
        install_copy_mark(0x000FD0FCu, 5);
        install_copy_mark(0x000FD113u, 5);
        install_copy_mark(0x000FD1E6u, 5);   /* call 0x4FB130 */
        install_copy_mark(0x000FD254u, 5);   /* call 0x4F89E0 */
        install_copy_mark(0x000FD270u, 5);   /* call 0xB76D80 (net) */
        install_copy_mark(0x000FD278u, 5);   /* call 0xB94E60 */
        install_copy_mark(0x000FD98Bu, 5);   /* call 0x4FE740 */
        /* Bisect the 0x4FD2AB..0x4FD98B stretch where Com_Init stops.  Each
         * entry is a verified 5-byte E8 call boundary; the last one reached
         * names the call that never returns. */
        {
            static const uint32_t calls[] = {
                0x000FD2BEu,0x000FD2F0u,0x000FD333u,0x000FD358u,0x000FD373u,
                0x000FD395u,0x000FD3ADu,0x000FD3D9u,0x000FD3F2u,0x000FD40Eu,
                0x000FD41Bu,0x000FD439u,0x000FD44Eu,0x000FD462u,0x000FD4EEu,
                0x000FD4F6u,0x000FD501u,0x000FD548u,0x000FD55Au,0x000FD56Cu,
                0x000FD579u,0x000FD5A0u,0x000FD5A5u,0x000FD5B5u,0x000FD60Cu,
                0x000FD614u,0x000FD619u,0x000FD620u,0x000FD685u,0x000FD68Au,
                0x000FD68Fu,0x000FD694u,0x000FD699u,0x000FD6C1u,0x000FD708u,
                0x000FD712u,0x000FD723u,0x000FD777u,0x000FD77Cu,0x000FD781u,
                0x000FD78Eu,0x000FD79Fu,0x000FD7A4u,0x000FD7B4u,0x000FD7C8u,
                0x000FD7EAu,0x000FD801u,0x000FD806u,0x000FD816u,0x000FD83Bu,
                0x000FD857u,0x000FD883u,0x000FD8A1u,0x000FD8C1u,0x000FD8D7u,
                0x000FD8EEu,0x000FD91Cu,0x000FD965u,0x000FD973u,0x000FD981u,
                0x000FD986u
            };
            size_t q;
            for (q = 0; q < sizeof(calls) / sizeof(calls[0]); ++q)
                install_copy_mark(calls[q], 5);
        }
        /* 0x4FD68F -> 0x5C2CD0 (renderer / font / console init) never returns.
         * Mark each call inside it to name the blocking step. */
        {
            static const uint32_t rinit[] = {
                0x001C2CE3u,  /* call 0xBE68E0 */
                0x001C2CF8u,  /* call 0x5C2C60 */
                0x001C2D04u,  /* call 0xBD9C00 */
                0x001C2D15u,  /* call 0xBD9C00 */
                0x001C2D21u,  /* call 0xBE9030 */
                0x001C2D46u,  /* call 0xC42DE0 (memset) */
                0x001C2D5Du,  /* call 0x5284E0 */
                0x001C2DA9u   /* call 0x5EE2C0 */
            };
            size_t q;
            for (q = 0; q < sizeof(rinit) / sizeof(rinit[0]); ++q)
                install_copy_mark(rinit[q], 5);
        }
        /* Inside 0xBE68E0 / 0xBE6750 (the D3D device/globals init the renderer
         * call blocks in) -- name the exact waiting step. */
        {
            static const uint32_t rdev[] = {
                0x007E68EAu,  /* call 0x67C170 (worker 1) */
                0x007E6750u,  /* call 0x774500 */
                0x007E6755u,  /* call 0xBD7780 */
                0x007E675Au,  /* call 0xC1F650 */
                0x007E675Fu,  /* call 0xBE5690 */
                0x007E6764u,  /* call 0xC101A0 */
                0x007E6769u,  /* call 0xBE6490 */
                0x007E676Eu,  /* call 0xBE0D30 */
                0x007E6773u,  /* call 0xBF5050 */
                0x007E6778u,  /* call 0xBE01C0 */
                0x007E6937u   /* call 0x67C170 (worker 1) */
            };
            size_t q;
            for (q = 0; q < sizeof(rdev) / sizeof(rdev[0]); ++q)
                install_copy_mark(rdev[q], 5);
        }
        /* Inside 0xBE6370 (D3D bring-up) and 0xBE6490 (device init loop).
         * Explicit instruction lengths -- these are not all E8 calls. */
        {
            static const struct { uint32_t rva; int len; } d3dinit[] = {
                { 0x007E64B3u, 5 },  /* call 0xBE6370 (else branch) */
                { 0x007E63ACu, 6 },  /* call [IAT LoadLibraryA] */
                { 0x007E63BEu, 6 },  /* call [IAT GetProcAddress] */
                { 0x007E63D0u, 6 },  /* call [IAT FreeLibrary] */
                { 0x007E63F1u, 5 },  /* push 0xD64538 (factory alloc failed) */
                { 0x007E6400u, 5 },  /* push 0x11C0E88 */
                { 0x007E640Eu, 6 },  /* call [0x11C41EC] Direct3DCreate9Ex */
                { 0x007E641Fu, 5 },  /* push 0xD64514 (Create9Ex failed) */
                { 0x007E642Au, 5 },  /* call 0x77C3C0 (error print) */
                { 0x007E643Au, 5 },  /* call 0xBE4960 */
                { 0x007E6446u, 5 },  /* call 0xBE6060 */
                { 0x007E607Cu, 5 },  /* inside 0xBE6060: call 0xBE3DE0 */
                { 0x007E6086u, 5 },  /* inside 0xBE6060: call 0xC1F560 */
                { 0x007E60A5u, 5 },  /* inside 0xBE6060: call 0x4F82E0 */
                { 0x007E61E3u, 5 },  /* inside 0xBE6060: call 0xBE3E40 */
                { 0x007E60ADu, 6 },  /* inside 0xBE6060: mov edx,[0xE89B48] */
                { 0x007E60C8u, 6 },  /* inside 0xBE6060: mov ecx,[0xE899F4] */
                { 0x007E60D5u, 7 },  /* inside 0xBE6060: mov eax,[esp+0xA8] */
                { 0x007E60E1u, 5 },  /* inside 0xBE6060: mov [0x10BA340],eax */
                { 0x007E6123u, 10 }, /* inside 0xBE6060: mov [0x11C41B0],6 */
                { 0x007E617Au, 5 },  /* inside 0xBE6060: mov eax,[0xE899B4] */
                { 0x007E6469u, 5 },  /* call 0xBE4370 */
                { 0x007E64E5u, 6 },  /* mov ecx,[0xE899B4] */
                { 0x007E6500u, 6 },  /* mov ecx,[0xE89B50] */
                { 0x007E6521u, 6 },  /* mov ecx,[0xE898FC] */
                { 0x007E6552u, 5 },  /* mov eax,[0xE89BB0] */
                { 0x007E656Du, 5 },  /* push 0xD64554 (DirectX unrecoverable) */
                { 0x007E6572u, 5 },  /* call 0x77C3C0 (that message) */
                { 0x007E4CF0u, 5 },  /* 0xBE4CE0: call 0x4995F0 */
                { 0x007E4D1Du, 6 },  /* 0xBE4CE0: call GetSystemMetrics */
                { 0x007E4D71u, 6 },  /* 0xBE4CE0: call [0xCA83DC] */
                { 0x007E4D79u, 6 },  /* 0xBE4CE0: call [0xCA8160] */
                { 0x007E4BAAu, 5 },  /* 0xBE4B10: call 0xBE46B0 (CreateDevice) */
                { 0x007E46E5u, 7 },  /* 0xBE46B0: cmp [0x11C0E84] */
                { 0x007E4735u, 6 },  /* 0xBE46B0: call [Sleep] after fail */
                { 0x007E4772u, 5 },  /* 0xBE46B0: after device created */
                { 0x007EF860u, 5 },  /* renderer RT helper entry */
                { 0x007EFA89u, 5 },  /* call 0xBEF860 */
                { 0x007EFC1Fu, 5 },  /* mov edi,0x14C4794 */
                { 0x0009D4A3u, 6 },  /* DB_FindXAsset: found tail */
                { 0x0009D4D2u, 5 },  /* DB_FindXAsset: not-found tail */
                { 0x0081F5B0u, 5 },  /* inside 0xC1F560: log cap miss #1 */
                { 0x0081F600u, 5 },  /* inside 0xC1F560: log cap miss #2 */
                { 0x000EC684u, 5 },  /* longjmp call site A (VA 0x4EC684) */
                { 0x000F84DBu, 5 },  /* longjmp call site B (VA 0x4F84DB) */
                { 0x004FBE2Au, 5 },  /* longjmp call site C (VA 0x8FBE2A) */
                { 0x00840680u, 6 }   /* longjmp() entry itself */
            };
            size_t q;
            for (q = 0; q < sizeof(d3dinit) / sizeof(d3dinit[0]); ++q)
                install_copy_mark(d3dinit[q].rva, d3dinit[q].len);
        }
        install_copy_mark(0x007E7A36u, 5);  /* renderer default-material: bootstrap $white */
        install_copy_mark(0x0037F990u, 5);   /* push 0xdd8e3c */
        install_copy_mark(0x0037F9F3u, 6);   /* mov edi,[0xca819c] */
        /* 0x4FDA08 is the instruction right after `call Com_Init`; if it runs,
         * Com_Init returned normally.  Probe it via a push-free patch. */
        size_t j;
        for (j = 0; j < sizeof(lock_sites) / sizeof(lock_sites[0]); ++j) {
            uint8_t *p = (uint8_t *)(uintptr_t)(ENGINE_BASE + lock_sites[j]);
            uint8_t *stub;
            DWORD old = 0;
            int32_t rel;
            uint32_t va = lock_sites[j] + 0x400000u;
            if (p[0] != 0x68) { printf("[probe] skip %#x (not push)\n", va); continue; }
            stub = (uint8_t *)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE,
                                           PAGE_EXECUTE_READWRITE);
            if (!stub) continue;
            stub[0] = 0x60;                                   /* pushad */
            stub[1] = 0x68;                                   /* push va */
            *(uint32_t *)(stub + 2) = va;
            stub[6] = 0xE8;                                   /* call mark_probe_id */
            rel = (int32_t)((uintptr_t)&mark_probe_id - (uintptr_t)(stub + 11));
            *(int32_t *)(stub + 7) = rel;
            stub[11] = 0x83; stub[12] = 0xC4; stub[13] = 0x04; /* add esp,4 */
            stub[14] = 0x61;                                   /* popad */
            stub[15] = 0x68;                                   /* replay push imm32 */
            *(uint32_t *)(stub + 16) = *(uint32_t *)(p + 1);
            stub[20] = 0xE9;                                   /* jmp p+5 */
            rel = (int32_t)((uintptr_t)(p + 5) - (uintptr_t)(stub + 25));
            *(int32_t *)(stub + 21) = rel;
            if (!VirtualProtect(p, 8, PAGE_EXECUTE_READWRITE, &old)) continue;
            p[0] = 0xE9;
            rel = (int32_t)((uintptr_t)stub - (uintptr_t)(p + 5));
            *(int32_t *)(p + 1) = rel;
            VirtualProtect(p, 8, old, &old);
        }
        printf("[probe] lock-site probes installed\n");
    }
    {
    size_t k;
    int installed = 0, not_e8 = 0, alloc_fail = 0, prot_fail = 0;
    for (k = 0; k < sizeof(marks) / sizeof(marks[0]); ++k) {
        uint8_t *p = (uint8_t *)(uintptr_t)(ENGINE_BASE + marks[k]);
        uint8_t *stub;
        DWORD old = 0;
        int32_t rel;
        if (p[0] != 0xE8) { ++not_e8; continue; }
        stub = (uint8_t *)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        if (!stub) { ++alloc_fail; continue; }
        stub[0] = 0x60;
        stub[1] = 0xE8;
        rel = (int32_t)((uintptr_t)&mark_probe - (uintptr_t)(stub + 6));
        *(int32_t *)(stub + 2) = rel;
        stub[6] = 0x61;
        stub[7] = 0x68;
        *(uint32_t *)(stub + 8) = marks[k];
        stub[12] = 0xE8;
        rel = (int32_t)((uintptr_t)&mark_probe_id - (uintptr_t)(stub + 17));
        *(int32_t *)(stub + 13) = rel;
        stub[17] = 0x83; stub[18] = 0xC4; stub[19] = 0x04;   /* add esp,4 */
        stub[20] = 0xE9;
        rel = (int32_t)((uintptr_t)(p + 5) - (uintptr_t)(stub + 25));
        *(int32_t *)(stub + 21) = rel;
        if (!VirtualProtect(p, 8, PAGE_EXECUTE_READWRITE, &old)) continue;
        p[0] = 0xE9;
        rel = (int32_t)((uintptr_t)stub - (uintptr_t)(p + 5));
        *(int32_t *)(p + 1) = rel;
        VirtualProtect(p, 8, old, &old);
        ++installed;
    }
    printf("[probe] stage marks: %d installed, %d not-E8, %d alloc-fail, %d prot-fail\n",
           installed, not_e8, alloc_fail, prot_fail);
    }
}

/* Localisation loader probe: log the file handle it gets and the result it
 * returns, so a "Could not load localization.txt" box can be attributed. */
typedef int (__cdecl *fn_localization)(void);
static fn_localization g_real_loc = 0;

static int __cdecl loc_probe(void)
{
    FILE *f = fopen("localization.txt", "rt");
    int err = errno;
    char line[160], h[12];
    int n = 0;
    const char *q = "[loc] fopen(localization.txt,rt)=";
    whex((uint32_t)(uintptr_t)f, h);
    while (*q) line[n++] = *q++;
    for (int i = 0; h[i]; ++i) line[n++] = h[i];
    q = " errno="; while (*q) line[n++] = *q++;
    line[n++] = (char)('0' + (err / 100) % 10);
    line[n++] = (char)('0' + (err / 10) % 10);
    line[n++] = (char)('0' + err % 10);
    line[n++] = '\r'; line[n++] = '\n';
    wfile(line, n);
    if (f) fclose(f);
    return g_real_loc ? g_real_loc() : 0;
}

static void install_localization_probe(void)
{
    DWORD old = 0;
    if (!VirtualProtect((LPVOID)(uintptr_t)0x0077B020u, 8, PAGE_EXECUTE_READWRITE, &old)) return;
    g_real_loc = (fn_localization)(uintptr_t)(ENGINE_BASE + 0x0037B020u);
    printf("[probe] localization loader probe armed at 0x77B020\n");
    VirtualProtect((LPVOID)(uintptr_t)0x0077B020u, 8, old, &old);
}

/* MessageBox hooks: log the text + call site, then forward to the real API.
 * The fatal "请使用腾讯游戏登录器" box is produced through one of these. */
#define SLOT_MBOX_A 0x00CA8434u
#define SLOT_MBOX_W 0x00CA8458u
static int (WINAPI *g_real_mbA)(HWND, LPCSTR, LPCSTR, UINT);
static int (WINAPI *g_real_mbW)(HWND, LPCWSTR, LPCWSTR, UINT);

static void wlog_raw(const char *s)
{
    DWORD wrote = 0, n = 0;
    if (g_log == INVALID_HANDLE_VALUE) return;
    while (s[n]) ++n;
    WriteFile(g_log, s, n, &wrote, NULL);
}

/* One-shot asset-DB census, run when the first message box appears: how many
 * bucket slots are occupied, and what bucket hash("$white", type 0xA) maps to.
 * Tells whether zone loading populated the DB at all vs. $white specifically. */
static void db_diag(void)
{
    static int done = 0;
    uint32_t *buck = (uint32_t *)(uintptr_t)0x01E2D338u;
    uint32_t i, nz = 0, h = 0x0Au, bkt, ent;
    const char *s;
    char line[176], hx[12], dc[12];
    int n = 0;
    const char *p;
    if (done) return;
    done = 1;
    for (i = 0; i < 120000u; ++i) if (buck[i]) ++nz;
    for (s = "$white"; *s; ++s) {
        unsigned c = (unsigned char)*s;
        if (c >= 'a' && c <= 'z') c -= 32;
        h = c + h * 31u;
    }
    bkt = h % 120000u;
    ent = buck[bkt];
    p = "[dbdiag] nonzero_buckets="; while (*p) line[n++] = *p++;
    wdec(nz, dc); for (i = 0; dc[i]; ++i) line[n++] = dc[i];
    p = " white_bucket="; while (*p) line[n++] = *p++;
    wdec(bkt, dc); for (i = 0; dc[i]; ++i) line[n++] = dc[i];
    p = " white_head="; while (*p) line[n++] = *p++;
    whex(ent, hx); for (i = 0; hx[i]; ++i) line[n++] = hx[i];
    line[n++] = '\r'; line[n++] = '\n';
    wfile(line, n);
    {
        /* Runtime engine hash for ("$white", 0x0A) and the synthetic entry's
         * state, so we can see whether the bootstrap record is intact and what
         * bucket the engine actually probes at this moment. */
        volatile uint32_t eh = 0xFFFFFFFFu;
        uint32_t *e = (uint32_t *)(uintptr_t)(0x0239B120u + 53412u * 28u);
        uint32_t *h2 = (uint32_t *)(uintptr_t)0x028978D0u;
        uint32_t bv = 0;
        __asm {
            mov eax, 0x0A
            mov ecx, 0x00DB62FC
            mov edx, 0x0049C870
            call edx
            mov eh, eax
        }
        if (eh < 120000u) bv = buck[eh];
        n = 0;
        p = "[dbdiag2] eng_hash="; while (*p) line[n++] = *p++;
        wdec(eh, dc); for (i = 0; dc[i]; ++i) line[n++] = dc[i];
        p = " head="; while (*p) line[n++] = *p++;
        whex(bv, hx); for (i = 0; hx[i]; ++i) line[n++] = hx[i];
        p = " e[0]="; while (*p) line[n++] = *p++;
        whex(e[0], hx); for (i = 0; hx[i]; ++i) line[n++] = hx[i];
        p = " e[+8]="; while (*p) line[n++] = *p++;
        whex(e[2], hx); for (i = 0; hx[i]; ++i) line[n++] = hx[i];
        p = " hdr[+30]="; while (*p) line[n++] = *p++;
        whex(h2[12], hx); for (i = 0; hx[i]; ++i) line[n++] = hx[i];
        line[n++] = '\r'; line[n++] = '\n';
        wfile(line, n);
    }
}

static void log_box(const char *kind, const char *text, const char *cap, uint32_t site)
{
    char head[96], h[12];
    db_diag();
    int n = 0;
    const char *p;
    whex(site, h);
    p = "[msgbox:"; while (*p) head[n++] = *p++;
    while (*kind) head[n++] = *kind++;
    p = "] site="; while (*p) head[n++] = *p++;
    for (int i = 0; h[i]; ++i) head[n++] = h[i];
    p = " cap="; while (*p) head[n++] = *p++;
    {
        /* head[] must also hold " text=" + NUL after the caption.  The old
         * bound (120) assumed the caption was the last thing written and
         * overran head[96] for captions >= 66 bytes. */
        int room = (int)sizeof(head) - 8;          /* " text=" + NUL */
        for (int i = 0; cap && cap[i] && i < 120 && n < room; ++i) head[n++] = cap[i];
    }
    p = " text="; while (*p) head[n++] = *p++;
    head[n] = 0;
    wlog_raw(head);
    if (text) wlog_raw(text);
    wlog_raw("\r\n");
}

static int WINAPI mbA_hook(HWND h, LPCSTR text, LPCSTR cap, UINT type)
{
    log_box("A", text, cap, (uint32_t)(uintptr_t)_ReturnAddress());
    if (getenv("OL_NOMODAL")) return IDOK;
    return g_real_mbA ? g_real_mbA(h, text, cap, type) : 0;
}

/* EBP captured at MessageBox hook entry: the caller's frame is still live, so
 * the EBP chain gives the full engine call stack that raised the box. */
static volatile uint32_t g_ebp_msg = 0;

static void log_stack(const char *tag)
{
    uint32_t ebp = g_ebp_msg;
    char line[128], h[12];
    int i;
    char tc = tag ? tag[0] : '?';
    if (!ebp) return;
    __try {
        for (i = 0; i < 24; ++i) {
            uint32_t ra, next;
            int n = 0;
            const char *p;
            if (ebp < 0x10000u || (ebp & 3u) || ebp > 0x7FFE0000u) break;
            if (!ol_ptr_readable(ebp, 8)) break;   /* avoid faulting inside the walker */
            ra = *(uint32_t *)(uintptr_t)(ebp + 4);
            next = *(uint32_t *)(uintptr_t)ebp;
            if (!ra) break;
            whex(ra, h);
            p = "[stack:"; while (*p) line[n++] = *p++;
            line[n++] = tc;
            p = "] #"; while (*p) line[n++] = *p++;
            line[n++] = (char)('0' + (i / 10) % 10);
            line[n++] = (char)('0' + i % 10);
            p = " ra="; while (*p) line[n++] = *p++;
            for (int k = 0; h[k]; ++k) line[n++] = h[k];
            line[n++] = '\r'; line[n++] = '\n';
            wfile(line, n);
            ebp = next;
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { (void)0; }
}

static int WINAPI mbW_c(HWND h, LPCWSTR text, LPCWSTR cap, UINT type);

__declspec(naked) static int WINAPI mbW_hook(HWND h, LPCWSTR text, LPCWSTR cap, UINT type)
{
    __asm {
        mov g_ebp_msg, ebp
        mov eax, offset mbW_c
        jmp eax
    }
}

static int WINAPI mbW_c(HWND h, LPCWSTR text, LPCWSTR cap, UINT type)
{
    char buf[1024];
    int n = 0;
    if (text) {
        n = WideCharToMultiByte(65001 /*CP_UTF8*/, 0, text, -1, buf, sizeof(buf) - 1, NULL, NULL);
        if (n > 0) --n;              /* drop the terminator */
        else n = 0;
    }
    buf[n] = 0;
    log_box("W", buf, "", (uint32_t)(uintptr_t)_ReturnAddress());
    log_stack("W");
    /* A dedicated server has no one to click OK.  Swallow the box and report
     * it in the log; the engine's Sys_Error path continues after MessageBoxW
     * returns, which is what we want during bring-up. */
    if (getenv("OL_NOMODAL")) return IDOK;
    return g_real_mbW ? g_real_mbW(h, text, cap, type) : 0;
}

static void install_msgbox_hooks(void)
{
    DWORD old = 0;
    if (!VirtualProtect((LPVOID)(uintptr_t)0x00CA8000u, 0x800, PAGE_READWRITE, &old)) return;
    g_real_mbA = (int (WINAPI *)(HWND, LPCSTR, LPCSTR, UINT))(uintptr_t)
                 *(volatile uint32_t *)(uintptr_t)SLOT_MBOX_A;
    g_real_mbW = (int (WINAPI *)(HWND, LPCWSTR, LPCWSTR, UINT))(uintptr_t)
                 *(volatile uint32_t *)(uintptr_t)SLOT_MBOX_W;
    if (g_real_mbA) *(volatile uint32_t *)(uintptr_t)SLOT_MBOX_A = (uint32_t)(uintptr_t)&mbA_hook;
    if (g_real_mbW) *(volatile uint32_t *)(uintptr_t)SLOT_MBOX_W = (uint32_t)(uintptr_t)&mbW_hook;
    VirtualProtect((LPVOID)(uintptr_t)0x00CA8000u, 0x800, old, &old);
}

/* CreateFileA tracer.  The zone loader reports only the bare zone name
 * ("无法找到'code_pre_gfx_mp'文件"), which does not say which directory it
 * actually probed.  Log the full path argument plus the result so the search
 * path is a fact rather than an inference from the disassembly. */
static HANDLE (WINAPI *g_real_cfa)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES,
                                   DWORD, DWORD, HANDLE);

static HANDLE WINAPI cfa_hook(LPCSTR path, DWORD access, DWORD share,
                              LPSECURITY_ATTRIBUTES sa, DWORD disp,
                              DWORD flags, HANDLE tmpl)
{
    static int cf_all = -1;
    HANDLE h = g_real_cfa ? g_real_cfa(path, access, share, sa, disp, flags, tmpl) : INVALID_HANDLE_VALUE;
    char line[384];
    int n = 0;
    const char *q = "[createfile] ok=";
    /* Missing .iwi/.model assets flood the log (each probe tries 8 search
     * paths).  By default only .ff (zone) opens are traced; OL_CFTRACE=1
     * restores the full trace. */
    if (cf_all < 0) cf_all = getenv("OL_CFTRACE") != 0;
    if (!cf_all) {
        const char *dot = path ? strrchr(path, '.') : 0;
        if (!dot || _stricmp(dot, ".ff") != 0) return h;
    }
    line[n++] = (h != INVALID_HANDLE_VALUE) ? '1' : '0';
    q = " err="; while (*q) line[n++] = *q++;
    {
        char d[12]; wdec(GetLastError(), d);
        for (int i = 0; d[i]; ++i) line[n++] = d[i];
    }
    q = " site="; while (*q) line[n++] = *q++;
    {
        char hx[12]; whex((uint32_t)(uintptr_t)_ReturnAddress(), hx);
        for (int i = 0; hx[i]; ++i) line[n++] = hx[i];
    }
    q = " path="; while (*q) line[n++] = *q++;
    if (path) {
        for (int i = 0; path[i] && i < 240; ++i) {
            unsigned char c = (unsigned char)path[i];
            line[n++] = (c >= 32 && c < 127) ? (char)c : '.';
        }
    } else {
        static const char nul[] = "(null)";
        for (int i = 0; nul[i]; ++i) line[n++] = nul[i];
    }
    line[n++] = '\r'; line[n++] = '\n';
    wfile(line, n);
    return h;
}

static void install_createfile_probe(void)
{
    DWORD old = 0;
    if (!VirtualProtect((LPVOID)(uintptr_t)0x00CA8000u, 0x800, PAGE_READWRITE, &old)) return;
    g_real_cfa = (HANDLE (WINAPI *)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE))
                 (uintptr_t)*(volatile uint32_t *)(uintptr_t)0x00CA8208u;
    if (g_real_cfa) *(volatile uint32_t *)(uintptr_t)0x00CA8208u = (uint32_t)(uintptr_t)&cfa_hook;
    VirtualProtect((LPVOID)(uintptr_t)0x00CA8000u, 0x800, old, &old);
    printf("[probe] CreateFileA tracer=%d slot=%#010x\n", g_real_cfa != 0,
           *(volatile uint32_t *)(uintptr_t)0x00CA8208u);
}

/* Zone-open tracer.  0x776F7A is the single CreateFileA call in the sync zone
 * loader (0x776F00); by then the full path has been sprintf'd into the local
 * buffer at [ebp-0x108] and pushed as the first argument.  The Sys_Error text
 * only carries the bare zone name, so the directory actually probed is
 * invisible without this.
 *
 * Implemented as a naked thunk rather than a wrapper: the original instruction
 * is `ff 15 <CreateFileA>` (6 bytes).  We overwrite 5 with an E9 and pad the
 * 6th with a nop.  The thunk logs the path straight off the stack, then tail-
 * jumps to the real CreateFileA with the caller's arguments untouched, so
 * __stdcall argument cleanup still belongs to the real API -- a C wrapper that
 * returned the handle would also have to reproduce that, and getting it wrong
 * crashes inside CreateFileA itself. */
static void __cdecl zone_path_log(LPCSTR path)
{
    char line[384];
    int n = 0;
    const char *q = "[zoneopen] path=";
    while (*q) line[n++] = *q++;
    if (path) {
        for (int i = 0; path[i] && i < 260; ++i) {
            unsigned char c = (unsigned char)path[i];
            line[n++] = (c >= 32 && c < 127) ? (char)c : '.';
        }
    } else {
        static const char nul[] = "(null)";
        for (int i = 0; nul[i]; ++i) line[n++] = nul[i];
    }
    line[n++] = '\r'; line[n++] = '\n';
    wfile(line, n);
}

static void * volatile g_cfa_slot = (void *)0x00CA8208u;

__declspec(naked) static void zone_open_thunk(void)
{
    __asm {
        push dword ptr [esp + 4]      /* the path argument pushed by the caller */
        call zone_path_log
        add  esp, 4
        jmp  dword ptr [g_cfa_slot]    /* tail-call the real CreateFileA */
    }
}

static void install_zone_open_probe(void)
{
    uint8_t *p = (uint8_t *)(uintptr_t)(ENGINE_BASE + 0x00376F7Au);
    uint8_t *stub;
    DWORD old = 0;
    int32_t rel;
    if (!(p[0] == 0xFF && p[1] == 0x15 && p[2] == 0x08 && p[3] == 0x82 && p[4] == 0xCA && p[5] == 0x00)) {
        printf("[probe] zone-open call site unexpected\n");
        return;
    }
    stub = (uint8_t *)VirtualAlloc(NULL, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!stub) return;
    stub[0] = 0xE9;
    rel = (int32_t)((uintptr_t)&zone_open_thunk - (uintptr_t)(stub + 5));
    *(int32_t *)(stub + 1) = rel;
    if (!VirtualProtect(p, 8, PAGE_EXECUTE_READWRITE, &old)) return;
    p[0] = 0xE9;
    rel = (int32_t)((uintptr_t)stub - (uintptr_t)(p + 5));
    *(int32_t *)(p + 1) = rel;
    p[5] = 0x90;
    VirtualProtect(p, 8, old, &old);
    printf("[probe] zone-open tracer installed\n");
}

/* Window-class hooks: the WndProc is a function pointer taken from engine data.
 * Logging it shows whether a crash is user32 calling a bogus callback. */
#define SLOT_RC_A    0x00CA8420u
#define SLOT_RC_EX_A 0x00CA8470u
#define SLOT_CW_EX_A 0x00CA8430u
static ATOM (WINAPI *g_real_rcA)(const WNDCLASSA *);
static ATOM (WINAPI *g_real_rcExA)(const WNDCLASSEXA *);
static HWND (WINAPI *g_real_cwExA)(DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);

static void log_proc(const char *tag, uint32_t site, const char *name, uint32_t proc)
{
    char line[256], h1[12], h2[12];
    int n = 0;
    const char *p;
    int i;
    whex(site, h1); whex(proc, h2);
    p = "[wndclass:"; while (*p) line[n++] = *p++;
    while (*tag) line[n++] = *tag++;
    p = "] site="; while (*p) line[n++] = *p++;
    for (i = 0; h1[i]; ++i) line[n++] = h1[i];
    p = " name="; while (*p) line[n++] = *p++;
    for (i = 0; name && name[i] && i < 60; ++i) line[n++] = name[i];
    p = " proc="; while (*p) line[n++] = *p++;
    for (i = 0; h2[i]; ++i) line[n++] = h2[i];
    line[n++] = '\r'; line[n++] = '\n';
    wfile(line, n);
}

static void log_ret(const char *tag, uint32_t val, uint32_t err)
{
    char line[160], h1[12], h2[12];
    int n = 0, i;
    const char *p = "[";
    while (*p) line[n++] = *p++;
    while (*tag) line[n++] = *tag++;
    p = "] val="; while (*p) line[n++] = *p++;
    whex(val, h1); for (i = 0; h1[i]; ++i) line[n++] = h1[i];
    p = " err="; while (*p) line[n++] = *p++;
    whex(err, h2); for (i = 0; h2[i]; ++i) line[n++] = h2[i];
    line[n++] = '\r'; line[n++] = '\n';
    wfile(line, n);
}

static ATOM WINAPI rcA_hook(const WNDCLASSA *wc)
{
    if (wc) log_proc("A", (uint32_t)(uintptr_t)_ReturnAddress(), wc->lpszClassName,
                     (uint32_t)(uintptr_t)wc->lpfnWndProc);
    return g_real_rcA ? g_real_rcA(wc) : 0;
}

static ATOM WINAPI rcExA_hook(const WNDCLASSEXA *wc)
{
    ATOM a; DWORD e;
    if (wc) log_proc("EXA", (uint32_t)(uintptr_t)_ReturnAddress(), wc->lpszClassName,
                     (uint32_t)(uintptr_t)wc->lpfnWndProc);
    SetLastError(0);
    a = g_real_rcExA ? g_real_rcExA(wc) : 0;
    e = GetLastError();
    log_ret("rcret", (uint32_t)a, e);
    return a;
}

static HWND WINAPI cwExA_hook(DWORD exStyle, LPCSTR cls, LPCSTR title, DWORD style,
                              int x, int y, int w, int h, HWND parent, HMENU menu,
                              HINSTANCE inst, LPVOID param)
{
    HWND r; DWORD e;
    /* The engine creates its game window WS_POPUP|WS_VISIBLE at the fake
     * 1920x1080 mode.  Under the headless Null-D3D stub that shows up as an
     * unresponsive full-screen black window on the user's desktop, so create
     * the window hidden and keep it hidden.  Message dispatch still works:
     * PeekMessage/GetMessage/DispatchMessage do not require visibility. */
    const DWORD WS_VISIBLE_ = 0x10000000u;
    log_proc("CW", (uint32_t)(uintptr_t)_ReturnAddress(), cls, 0);
    style &= ~WS_VISIBLE_;
    SetLastError(0);
    r = g_real_cwExA ? g_real_cwExA(exStyle, cls, title, style, x, y, w, h,
                                    parent, menu, inst, param) : 0;
    e = GetLastError();
    if (r) {
        typedef BOOL (WINAPI *fn_sw)(HWND, int);
        HMODULE u32 = GetModuleHandleA("user32.dll");
        fn_sw p_sw = u32 ? (fn_sw)GetProcAddress(u32, "ShowWindow") : 0;
        if (p_sw) p_sw(r, SW_HIDE);
    }
    log_ret("cwret", (uint32_t)(uintptr_t)r, e);
    return r;
}

/* Window-visibility hooks.  The engine creates the game window WS_POPUP and
 * then shows it through win32u NtUserShowWindow / NtUserSetWindowPos (the
 * USER32 CreateWindowExA hook alone cannot stop that).  A dedicated server
 * must never put a full-screen window on the desktop, so ShowWindow is forced
 * to SW_HIDE, SetWindowPos never gets SWP_SHOWWINDOW, SetWindowLongA never
 * gets WS_VISIBLE, and ChangeDisplaySettingsA is answered without touching
 * the display mode.  Message dispatch still works while hidden. */
#define SLOT_NT_SHOWWND   0x00CA8454u
#define SLOT_NT_SETWNDPOS 0x00CA83F8u
#define SLOT_CHGDISP_A    0x00CA847Cu
#define SLOT_SETWNDLONG_A 0x00CA8484u
#define SLOT_GETMSG_A     0x00CA8444u
#define SLOT_RESETEVENT   0x00CA8174u
#define SLOT_SETEVENT     0x00CA816Cu
#define SLOT_WAITSINGLE   0x00CA8168u
#define SLOT_CREATEEVENT  0x00CA8170u
#define SLOT_SLEEPEX      0x00CA8118u
#define SLOT_READFILEEX   0x00CA8120u

static BOOL (WINAPI *g_real_ntShow)(HWND, int);
static BOOL (WINAPI *g_real_ntPos)(HWND, HWND, int, int, int, int, UINT);
static LONG (WINAPI *g_real_chgDispA)(void *, DWORD);
static LONG (WINAPI *g_real_setWndLongA)(HWND, int, LONG);
static BOOL (WINAPI *g_real_getMsgA)(LPMSG, HWND, UINT, UINT);
static BOOL (WINAPI *g_real_resetEvent)(HANDLE);
static BOOL (WINAPI *g_real_setEvent)(HANDLE);
static DWORD (WINAPI *g_real_waitSingle)(HANDLE, DWORD);
static HANDLE (WINAPI *g_real_createEventA)(LPSECURITY_ATTRIBUTES, BOOL, BOOL, LPCSTR);
static DWORD (WINAPI *g_real_sleepEx)(DWORD, BOOL);
static BOOL (WINAPI *g_real_readFileEx)(HANDLE, LPVOID, DWORD, LPOVERLAPPED, LPOVERLAPPED_COMPLETION_ROUTINE);

static DWORD WINAPI sleepEx_hook(DWORD ms, BOOL alertable)
{    static uint32_t s_ra[48], s_ms[48], s_al[48], s_tid[48];
    static int s_n = 0;
    uint32_t ra = (uint32_t)(uintptr_t)_ReturnAddress();
    uint32_t tid = (uint32_t)GetCurrentThreadId();
    int i, dup = 0;
    for (i = 0; i < s_n; ++i)
        if (s_ra[i] == ra && s_ms[i] == ms && s_al[i] == (uint32_t)alertable && s_tid[i] == tid) { dup = 1; break; }
    if (!dup && s_n < 48) {
        char line[128], x[12];
        int k = 0;
        const char *q = "[sleepex] ra=";
        while (*q) line[k++] = *q++;
        whex(ra, x); for (i = 0; x[i]; ++i) line[k++] = x[i];
        q = " ms="; while (*q) line[k++] = *q++;
        whex(ms, x); for (i = 0; x[i]; ++i) line[k++] = x[i];
        q = " alert="; while (*q) line[k++] = *q++;
        line[k++] = (char)('0' + (alertable ? 1 : 0));
        q = " tid="; while (*q) line[k++] = *q++;
        whex(GetCurrentThreadId(), x); for (i = 0; x[i]; ++i) line[k++] = x[i];
        line[k++] = '\r'; line[k++] = '\n';
        wfile(line, k);
        s_ra[s_n] = ra; s_ms[s_n] = ms; s_al[s_n] = (uint32_t)alertable;
        s_tid[s_n] = tid; ++s_n;
    }
    return g_real_sleepEx ? g_real_sleepEx(ms, alertable) : 0;
}

static volatile HANDLE g_lastOvlH = NULL;
static volatile void  *g_lastOvlP = NULL;

static BOOL WINAPI readFileEx_hook(HANDLE h, LPVOID buf, DWORD n, LPOVERLAPPED ovl,
                                   LPOVERLAPPED_COMPLETION_ROUTINE cb)
{
    static int nlog = 0;
    BOOL r;
    DWORD err;
    SetLastError(0);
    r = g_real_readFileEx ? g_real_readFileEx(h, buf, n, ovl, cb) : FALSE;
    err = GetLastError();
    if (ovl) { g_lastOvlH = h; g_lastOvlP = ovl; }
    if (nlog++ < 40) {
        char line[512], x[12];
        int k = 0;
        const char *q = "[rfex] h=";
        while (*q) line[k++] = *q++;
        whex((uint32_t)(uintptr_t)h, x); for (int i = 0; x[i]; ++i) line[k++] = x[i];
        q = " n="; while (*q) line[k++] = *q++;
        whex(n, x); for (int i = 0; x[i]; ++i) line[k++] = x[i];
        q = " ret="; while (*q) line[k++] = *q++;
        line[k++] = (char)('0' + (r ? 1 : 0));
        q = " err="; while (*q) line[k++] = *q++;
        whex(err, x); for (int i = 0; x[i]; ++i) line[k++] = x[i];
        q = " tid="; while (*q) line[k++] = *q++;
        whex(GetCurrentThreadId(), x); for (int i = 0; x[i]; ++i) line[k++] = x[i];
        if (ovl) {
            q = " off="; while (*q) line[k++] = *q++;
            whex(ovl->Offset, x); for (int i = 0; x[i]; ++i) line[k++] = x[i];
        }
        {
            char fn[MAX_PATH];
            DWORD fl = GetFinalPathNameByHandleA((HANDLE)h, fn, MAX_PATH, 0);
            if (fl > 0 && fl < MAX_PATH) {
                q = " file="; while (*q) line[k++] = *q++;
                for (DWORD z = 0; z < fl && k < 470; ++z) {
                    char c = fn[z];
                    if (c == '\\') c = '/';
                    line[k++] = c;
                }
            }
        }
        line[k++] = '\r'; line[k++] = '\n';
        wfile(line, k);
    }
    return r;
}

/* Record the first CreateEventA calls so the handles stored in the worker
 * globals (0x7886B9C/E64/7887040/BA8/E60) can be identified by value. */
static HANDLE WINAPI createEventA_hook(LPSECURITY_ATTRIBUTES sa, BOOL manual, BOOL initial, LPCSTR name)
{
    static int n = 0;
    HANDLE r = g_real_createEventA ? g_real_createEventA(sa, manual, initial, name) : NULL;
    if (n++ < 16) {
        char line[128], x[12];
        int k = 0;
        const char *q = "[cevent] h=";
        while (*q) line[k++] = *q++;
        whex((uint32_t)(uintptr_t)r, x); for (int i = 0; x[i]; ++i) line[k++] = x[i];
        q = " manual="; while (*q) line[k++] = *q++;
        line[k++] = (char)('0' + (manual ? 1 : 0));
        q = " init="; while (*q) line[k++] = *q++;
        line[k++] = (char)('0' + (initial ? 1 : 0));
        line[k++] = '\r'; line[k++] = '\n';
        wfile(line, k);
    }
    return r;
}

/* Log each distinct (caller, handle, timeout) WaitForSingleObject site once.
 * This is how the IFS worker's blocking syscall gets a return address. */
static DWORD WINAPI waitSingle_hook(HANDLE h, DWORD ms)
{
    static uint32_t s_ra[96], s_h[96], s_ms[96];
    static int s_n = 0;
    uint32_t ra = (uint32_t)(uintptr_t)_ReturnAddress();
    uint32_t hv = (uint32_t)(uintptr_t)h;
    int i, dup = 0;
    for (i = 0; i < s_n; ++i)
        if (s_ra[i] == ra && s_h[i] == hv && s_ms[i] == ms) { dup = 1; break; }
    if (!dup && s_n < 96) {
        char line[160], x[12], d[12];
        int k = 0;
        const char *q = "[wait] ra=";
        while (*q) line[k++] = *q++;
        whex(ra, x); for (i = 0; x[i]; ++i) line[k++] = x[i];
        q = " h="; while (*q) line[k++] = *q++;
        whex(hv, x); for (i = 0; x[i]; ++i) line[k++] = x[i];
        q = " ms="; while (*q) line[k++] = *q++;
        whex(ms, x); for (i = 0; x[i]; ++i) line[k++] = x[i];
        q = " tid="; while (*q) line[k++] = *q++;
        whex(GetCurrentThreadId(), x); for (i = 0; x[i]; ++i) line[k++] = x[i];
        line[k++] = '\r'; line[k++] = '\n';
        wfile(line, k);
        s_ra[s_n] = ra; s_h[s_n] = hv; s_ms[s_n] = ms; ++s_n;
        (void)d;
    }
    return g_real_waitSingle ? g_real_waitSingle(h, ms) : 0xFFFFFFFFu;
}

static void log_event_call(const char *tag, HANDLE h, void *ra)
{
    uint32_t v = (uint32_t)(uintptr_t)h;
    uint32_t e60 = *(volatile uint32_t *)(uintptr_t)0x07886E60u;
    uint32_t e64 = *(volatile uint32_t *)(uintptr_t)0x07886E64u;
    uint32_t ba8 = *(volatile uint32_t *)(uintptr_t)0x07886BA8u;
    if (v == e60 || v == e64 || v == ba8) {
        char line[128], x[12];
        int k = 0;
        const char *q = tag;
        while (*q) line[k++] = *q++;
        q = " h="; while (*q) line[k++] = *q++;
        whex(v, x); for (int i = 0; x[i]; ++i) line[k++] = x[i];
        q = " tgt="; while (*q) line[k++] = *q++;
        line[k++] = (v == ba8) ? 'C' : (v == e60 ? 'A' : 'B');
        q = " ra="; while (*q) line[k++] = *q++;
        whex((uint32_t)(uintptr_t)ra, x); for (int i = 0; x[i]; ++i) line[k++] = x[i];
        q = " b11c="; while (*q) line[k++] = *q++;
        wdec(*(volatile uint32_t *)(uintptr_t)0x0239B11Cu, x);
        for (int i = 0; x[i]; ++i) line[k++] = x[i];
        line[k++] = '\r'; line[k++] = '\n';
        wfile(line, k);
    }
}

static BOOL WINAPI resetEvent_hook(HANDLE h)
{
    void *ra = _ReturnAddress();
    log_event_call("[reset]", h, ra);
    return g_real_resetEvent ? g_real_resetEvent(h) : FALSE;
}

static BOOL WINAPI setEvent_hook(HANDLE h)
{
    void *ra = _ReturnAddress();
    log_event_call("[set]", h, ra);
    return g_real_setEvent ? g_real_setEvent(h) : FALSE;
}

static BOOL WINAPI getMsgA_hook(LPMSG msg, HWND hwnd, UINT first, UINT last)
{
    static uint32_t n = 0;
    if (n++ < 40) {
        char line[160], h[12];
        int k = 0;
        const char *q = "[getmsg] hwnd=";
        while (*q) line[k++] = *q++;
        whex((uint32_t)(uintptr_t)hwnd, h); for (int i = 0; h[i]; ++i) line[k++] = h[i];
        q = " min="; while (*q) line[k++] = *q++;
        whex(first, h); for (int i = 0; h[i]; ++i) line[k++] = h[i];
        q = " max="; while (*q) line[k++] = *q++;
        whex(last, h); for (int i = 0; h[i]; ++i) line[k++] = h[i];
        q = " ra="; while (*q) line[k++] = *q++;
        whex((uint32_t)(uintptr_t)_ReturnAddress(), h); for (int i = 0; h[i]; ++i) line[k++] = h[i];
        line[k++] = '\r'; line[k++] = '\n';
        wfile(line, k);
    }
    if (getenv("OL_FAKE_MSG")) {
        /* A hidden headless window never receives input; a blocking
         * GetMessageA would park the frame forever.  Hand back WM_NULL. */
        if (msg) {
            memset(msg, 0, sizeof(*msg));
            msg->hwnd = hwnd ? hwnd : GetDesktopWindow();
            msg->message = WM_NULL;
            msg->time = GetTickCount();
        }
        return TRUE;
    }
    return g_real_getMsgA ? g_real_getMsgA(msg, hwnd, first, last) : FALSE;
}

static BOOL WINAPI ntShow_hook(HWND h, int cmd)
{
    (void)cmd;
    if (g_real_ntShow) g_real_ntShow(h, SW_HIDE);
    return 1;
}

static BOOL WINAPI ntPos_hook(HWND h, HWND after, int x, int y, int cx, int cy, UINT flags)
{
    flags &= ~(0x0040u | 0x0010u);   /* SWP_SHOWWINDOW | SWP_NOACTIVATE */
    flags |= 0x0010u;                /* never activate / steal focus */
    if (g_real_ntPos) return g_real_ntPos(h, after, x, y, cx, cy, flags);
    return 1;
}

static LONG WINAPI chgDispA_hook(void *dm, DWORD flags)
{
    (void)dm; (void)flags;
    return 0;                         /* DISP_CHANGE_SUCCESSFUL, mode untouched */
}

static LONG WINAPI setWndLongA_hook(HWND h, int idx, LONG val)
{
    if (idx == -16 /*GWL_STYLE*/) val &= ~(LONG)0x10000000;  /* WS_VISIBLE */
    if (g_real_setWndLongA) return g_real_setWndLongA(h, idx, val);
    return 0;
}

/* RaiseException hook: MSVC throws C++ exceptions through RaiseException with
 * code 0xE06D7363.  The 4th argument is the _ThrowInfo pointer, whose
 * pCatchableTypeArray leads to the _TypeDescriptor with the demangled name. */
#define SLOT_RAISE 0x00CA8198u
static VOID (WINAPI *g_real_raise)(DWORD, DWORD, DWORD, const ULONG_PTR *);

static void cstr_to_line(const char *tag, uint32_t va, char *line, int *pn)
{
    int n = *pn, k;
    const char *q = tag;
    while (*q) line[n++] = *q++;
    line[n++] = '=';
    for (k = 0; k < 160; ++k) {
        MEMORY_BASIC_INFORMATION m;
        char c;
        if (!VirtualQuery((LPCVOID)(uintptr_t)(va + k), &m, sizeof(m))) break;
        if (m.State != MEM_COMMIT) break;
        c = *(const char *)(uintptr_t)(va + k);
        if (!c) break;
        line[n++] = (c >= 32 && c < 127) ? c : '.';
    }
    line[n++] = '\r'; line[n++] = '\n';
    *pn = n;
}

static void __stdcall raise_hook(DWORD code, DWORD flags, DWORD nargs, const ULONG_PTR *args)
{
    if (code == 0xE06D7363u && args && nargs >= 4) {
        char line[2048];
        int n = 0;
        uint32_t info = (uint32_t)args[3];
        uint32_t obj = (uint32_t)args[2];
        const char *q = "[cxxthrow] ret=";
        char h[12];
        whex((uint32_t)(uintptr_t)_ReturnAddress(), h);
        while (*q) line[n++] = *q++;
        for (int i = 0; h[i]; ++i) line[n++] = h[i];
        q = " throwinfo="; while (*q) line[n++] = *q++;
        whex(info, h);
        for (int i = 0; h[i]; ++i) line[n++] = h[i];
        q = " obj="; while (*q) line[n++] = *q++;
        whex(obj, h);
        for (int i = 0; h[i]; ++i) line[n++] = h[i];
        line[n++] = '\r'; line[n++] = '\n';
        wfile(line, n);
        /* _ThrowInfo: pCatchableTypeArray at +0x0C -> array of RVA/VA to
         * _CatchableType -> +0x00 _TypeDescriptor -> +0x08 name string. */
        __try {
            uint32_t cta = *(uint32_t *)(uintptr_t)(info + 0x0C);
            if (cta) {
                int cnt = *(int *)(uintptr_t)cta;
                int i;
                n = 0; q = "[cxxcatch] count="; while (*q) line[n++] = *q++;
                line[n++] = (char)('0' + cnt % 10);
                line[n++] = '\r'; line[n++] = '\n';
                wfile(line, n);
                for (i = 0; i < cnt && i < 8; ++i) {
                    uint32_t ct = *(uint32_t *)(uintptr_t)(cta + 4 + i * 4);
                    uint32_t td, nm;
                    n = 0; q = "[cxxcatch] ct="; while (*q) line[n++] = *q++;
                    whex(ct, h);
                    for (int t = 0; h[t]; ++t) line[n++] = h[t];
                    td = *(uint32_t *)(uintptr_t)ct;
                    n = 0; q = "[cxxcatch]   td="; while (*q) line[n++] = *q++;
                    whex(td, h);
                    for (int t = 0; h[t]; ++t) line[n++] = h[t];
                    nm = *(uint32_t *)(uintptr_t)(td + 8);
                    cstr_to_line(" name", nm, line, &n);
                    wfile(line, n);
                }
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { (void)0; }
    }
    if (g_real_raise) g_real_raise(code, flags, nargs, args);
}

static void install_raise_hook(void)
{
    DWORD old = 0;
    if (!VirtualProtect((LPVOID)(uintptr_t)0x00CA8000u, 0x800, PAGE_READWRITE, &old)) return;
    g_real_raise = (VOID (WINAPI *)(DWORD, DWORD, DWORD, const ULONG_PTR *))(uintptr_t)
                   *(volatile uint32_t *)(uintptr_t)SLOT_RAISE;
    if (g_real_raise) *(volatile uint32_t *)(uintptr_t)SLOT_RAISE = (uint32_t)(uintptr_t)&raise_hook;
    VirtualProtect((LPVOID)(uintptr_t)0x00CA8000u, 0x800, old, &old);
    printf("[probe] RaiseException hook=%d\n", g_real_raise != 0);
}

/* CreateThread hook: the engine's render thread (body 0xBE23F0) drives the D3D
 * device that a dedicated server never creates.  Refuse to create it so the
 * boot continues down the server path instead of dying on a null device. */
#define SLOT_CTHREAD 0x00CA81C0u
static HANDLE (WINAPI *g_real_ct)(LPSECURITY_ATTRIBUTES, SIZE_T, LPTHREAD_START_ROUTINE, LPVOID, DWORD, LPDWORD);

static void ol_sv_map_body(void)
{
                {
                    uint32_t here = 0;
                    printf("[svmain] stack~=%08X\n", (unsigned)(uint32_t)(uintptr_t)&here);
                    fflush(stdout);
                    wfile("[host] sv_map_main enter\r\n", 26);
                }
                printf("[svdrive] host: call SV_Map 0x617700\n");
                fflush(stdout);
                {
                    /* Re-apply the map identity immediately before SV_Map:
                     * something between setup and here (dvar re-registration
                     * or CL reset) leaves mapname at the UI default
                     * "mp_ui_viewer", which makes 0x456510 build
                     * maps/mp/mp_ui_viewer.d3dbsp. */
                    uint32_t dv = ((uint32_t (__cdecl *)(const char *))(uintptr_t)0x0076F190u)("mapname");
                    printf("[svdrive] pre-map dvar mapname ptr=%08X type=%d val=%08X\n",
                           dv, dv ? *(volatile uint8_t *)(uintptr_t)(dv + 8) : -1,
                           dv ? *(volatile uint32_t *)(uintptr_t)(dv + 0xC) : 0);
                    if (dv && *(volatile uint8_t *)(uintptr_t)(dv + 8) == 7)
                        *(volatile uint32_t *)(uintptr_t)(dv + 0xC) = (uint32_t)(uintptr_t)g_sv_map;
                    dv = ((uint32_t (__cdecl *)(const char *))(uintptr_t)0x0076F190u)("ui_mapname");
                    if (dv && *(volatile uint8_t *)(uintptr_t)(dv + 8) == 7)
                        *(volatile uint32_t *)(uintptr_t)(dv + 0xC) = (uint32_t)(uintptr_t)g_sv_map;
                    printf("[svdrive] pre-map mapname re-set to '%s'\n", g_sv_map);
                    fflush(stdout);
                }
                if (getenv("OL_SV_CLIP")) {
                    /* col_map_mp (XAssetType 0x0F) pre-resolve.  The engine's
                     * CM_LoadMap (0x662D90) is skipped by the UI-skip table
                     * entry at 0x45680F.  Restore that call only when the
                     * asset exists: the fallback path at 0x662E58 does an
                     * unchecked `rep movsd` from a NULL asset. */
                    typedef uint32_t (__cdecl *db_find_fn)(int, const char *, int);
                    static char cv[4][96];
                    snprintf(cv[0], sizeof(cv[0]), "%s", g_map_dbsp);
                    snprintf(cv[1], sizeof(cv[1]), "%s", g_map_zone[0]);
                    snprintf(cv[2], sizeof(cv[2]), "maps/mp/%s", g_map_zone[0]);
                    snprintf(cv[3], sizeof(cv[3]), "%s.d3dbsp", g_map_zone[0]);
                    uint32_t a = 0;
                    for (int ci = 0; ci < 4; ++ci) {
                        uint32_t r = ((db_find_fn)(uintptr_t)0x0049D3B0u)(0x0F, cv[ci], 1);
                        printf("[svdrive] col_map(0x0F) '%s' = %08X\n", cv[ci], r);
                        if (!a) a = r;
                    }
                    {
                        uint32_t r = ((db_find_fn)(uintptr_t)0x0049D3B0u)(
                            0x24, g_map_gsc, 1);
                        printf("[svdrive] rawfile(0x24) fx.gsc = %08X\n", r);
                    }
                    printf("[svdrive] col_map_mp resolve = %08X\n", a);
                    /* Replace the skipped CM_LoadMap call with our wrapper,
                     * which forces the BSP path then tail-calls 0x662D90. */
                    {
                        DWORD po = 0;
                        uint8_t *p = (uint8_t *)(uintptr_t)0x0045680Fu;
                        if (VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &po)) {
                            int32_t rel = (int32_t)((uintptr_t)&ol_cm_wrap - (uintptr_t)(p + 5));
                            p[0] = 0xE8;
                            *(int32_t *)(p + 1) = rel;
                            VirtualProtect(p, 5, po, &po);
                            printf("[svdrive] CM_LoadMap call 0x45680F -> wrapper %p\n",
                                   (void *)&ol_cm_wrap);
                        }
                    }
                }
                /* The captured image was dumped from a live client: the world
                 * creation step in it stores a baked heap pointer
                 * 0x0EA4CF38 into [0x77E7D28], which is unmapped here.  Some
                 * paths then read [0x77E7D28] into ESI before any fault and
                 * dereference ESI+0x48/0x54 (the 0x764D23 crash).  Point the
                 * global at a zeroed host buffer up front: that is exactly the
                 * shape the working runs end up with. */
                {
                    uint32_t oldw = *(volatile uint32_t *)(uintptr_t)0x077E7D28u;
                    *(volatile uint32_t *)(uintptr_t)0x077E7D28u =
                        (uint32_t)(uintptr_t)g_world_vec;
                    printf("[svdrive] world ptr 0x77E7D28: %08X -> %08X (host zero buffer)\n",
                           oldw, (unsigned)(uint32_t)(uintptr_t)g_world_vec);
                }
                ((void (__cdecl *)(void))(uintptr_t)0x00617700u)();
                printf("[svdrive] host: SV_Map returned\n");
                if (getenv("OL_SV_CLIP")) {
                    printf("[svdrive] cm: brushN=%u brushes=%08X nodeN=%u nodes=%08X leafN=%u leafs=%08X subN=%u models=%08X\n",
                           *(volatile uint32_t *)(uintptr_t)0x077E1C4Cu,
                           *(volatile uint32_t *)(uintptr_t)0x077E1C50u,
                           *(volatile uint32_t *)(uintptr_t)0x077E1C54u,
                           *(volatile uint32_t *)(uintptr_t)0x077E1C58u,
                           *(volatile uint32_t *)(uintptr_t)0x077E1C5Cu,
                           *(volatile uint32_t *)(uintptr_t)0x077E1C60u,
                           *(volatile uint32_t *)(uintptr_t)0x077E1C90u,
                           *(volatile uint32_t *)(uintptr_t)0x077E1C94u);
                    {
                        uint32_t pn = *(volatile uint32_t *)(uintptr_t)0x077E1C58u;
                        uint32_t pb = *(volatile uint32_t *)(uintptr_t)0x077E1C50u;
                        uint32_t pm = *(volatile uint32_t *)(uintptr_t)0x077E1C94u;
                        MEMORY_BASIC_INFORMATION mb;
                        printf("[svdrive] cm ptrs: nodes=%08X readable=%d brushes=%08X readable=%d models=%08X readable=%d\n",
                               pn, ol_ptr_readable(pn, 0x10),
                               pb, ol_ptr_readable(pb, 0x10),
                               pm, ol_ptr_readable(pm, 0x10));
                        if (ol_ptr_readable(pn, 0x14)) {
                            float nx = *(volatile float *)(uintptr_t)(pn + 0);
                            float ny = *(volatile float *)(uintptr_t)(pn + 4);
                            float nz = *(volatile float *)(uintptr_t)(pn + 8);
                            float d  = *(volatile float *)(uintptr_t)(pn + 0xC);
                            int16_t c0 = *(volatile int16_t *)(uintptr_t)(pn + 0x10);
                            int16_t c1 = *(volatile int16_t *)(uintptr_t)(pn + 0x12);
                            printf("[svdrive] cm node0: n=(%.2f %.2f %.2f) d=%.2f children=(%d %d)\n",
                                   nx, ny, nz, d, c0, c1);
                        }
                        if (VirtualQuery((LPCVOID)(uintptr_t)pn, &mb, sizeof(mb)))
                            printf("[svdrive] cm node page: st=%X pr=%X base=%08X size=%X\n",
                                   (unsigned)mb.State, (unsigned)mb.Protect,
                                   (unsigned)(uintptr_t)mb.BaseAddress,
                                   (unsigned)mb.RegionSize);
                        if (getenv("OL_CM_TEST")) {
                            float p0[3] = { 48.0f, -572.0f, -116.0f };
                            float p1[3] = { 0.0f, 0.0f, 0.0f };
                            float p2[3] = { 100.0f, 100.0f, 100.0f };
                            float p3[3] = { 355.0f, 1371.0f, 0.0f };
                            float p4[3] = { 872.0f, 996.0f, -12.0f };
                            int l0, l1, l2, l3, l4;
                            g_cm_pt = (uint32_t)(uintptr_t)p0; l0 = ol_cm_leafnum();
                            g_cm_pt = (uint32_t)(uintptr_t)p1; l1 = ol_cm_leafnum();
                            g_cm_pt = (uint32_t)(uintptr_t)p2; l2 = ol_cm_leafnum();
                            g_cm_pt = (uint32_t)(uintptr_t)p3; l3 = ol_cm_leafnum();
                            g_cm_pt = (uint32_t)(uintptr_t)p4; l4 = ol_cm_leafnum();
                            printf("[cmtest] leaf(spawn48)=%d origin=%d (100,100,100)=%d "
                                   "leaf(355,1371,0)=%d leaf(872,996,-12)=%d\n",
                                   l0, l1, l2, l3, l4);
                            {
                                /* CM trace via 0x46E780: point trace (zero
                                 * minsmaxs) then a standing player AABB,
                                 * sweeping down at the map spawn. */
                                typedef void (__cdecl *bt_fn)(void *, void *, int, int,
                                                              int, int, void *, void *);
                                float st[3] = { 355.0f, 1371.0f, 32.0f };
                                float en[3] = { 355.0f, 1371.0f, -64.0f };
                                float sm0[6] = { 0, 0, 0, 0, 0, 0 };
                                float smb[6] = { -15.0f, -15.0f, 0.0f, 15.0f, 15.0f, 72.0f };
                                uint8_t tr[0x40];
                                int q;
                                for (q = 0; q < 0x40; ++q) tr[q] = 0;
                                if (getenv("OL_CM_TRACE_MAIN")) {
                                    int w2;
                                    if (g_in_svmain) {
                                        /* Already on the WinMain thread: the
                                         * request would wait on ourselves. */
                                        g_trace_req = 3;
                                        ol_run_trace();
                                        g_trace_req = 2;
                                    } else {
                                        g_trace_req = 1;
                                        for (w2 = 0; w2 < 150; ++w2) {
                                            Sleep(20);
                                            if (g_trace_req == 2) break;
                                        }
                                    }
                                    printf("[cmtrace3] main trace req=%d point=%d box=%d "
                                           "frac=%.4f n=(%.2f %.2f %.2f) solid=%d/%d/%d\n",
                                           g_trace_req, g_trace_hit[0], g_trace_hit[1],
                                           g_trace_frac, g_trace_n[0], g_trace_n[1],
                                           g_trace_n[2], g_trace_solid[0],
                                           g_trace_solid[1], g_trace_solid[2]);
                                    fflush(stdout);
                                    g_trace_req = 0;
                                } else {
                                    /* Boolean world-trace wrapper 0x46E740
                                     * (plain cdecl): (clip, start, end,
                                     * minsmaxs, modelIndex, mask) -> bool.
                                     * It calls 0x6690A0 directly and does not
                                     * need the runtime node tree 0x1C0C52C. */
                                    typedef int (__cdecl *bt_bool_fn)(int, void *,
                                                     void *, void *, int, int);
                                    int h0 = ((bt_bool_fn)(uintptr_t)0x0046E740u)(
                                        0, st, en, sm0, 0, 0x02814011);
                                    int hb = ((bt_bool_fn)(uintptr_t)0x0046E740u)(
                                        0, st, en, smb, 0, 0x02814011);
                                    printf("[cmtrace2] bool point=%d box=%d\n", h0, hb);
                                    fflush(stdout);
                                }
                                if (getenv("OL_PM_TEST")) {
                                    int w3;
                                    if (g_in_svmain) {
                                        g_pmove_req = 3;
                                        ol_run_pmove();
                                        g_pmove_req = 2;
                                    } else {
                                        g_pmove_req = 1;
                                        for (w3 = 0; w3 < 150; ++w3) {
                                            Sleep(20);
                                            if (g_pmove_req == 2) break;
                                        }
                                    }
                                    printf("[pmtest] req=%d from=(%.1f %.1f %.1f) "
                                           "to=(%.2f %.2f %.2f) vel=(%.2f %.2f %.2f)\n",
                                           g_pmove_req,
                                           g_pmove_from[0], g_pmove_from[1], g_pmove_from[2],
                                           g_pmove_to[0], g_pmove_to[1], g_pmove_to[2],
                                           g_pmove_vel[0], g_pmove_vel[1], g_pmove_vel[2]);
                                    fflush(stdout);
                                    g_pmove_req = 0;
                                }
                                if (getenv("OL_HIT_TEST")) {
                                    /* P4.4: eye ray + CM obstruction + AABB
                                     * target + damage pipeline, all on the
                                     * main thread with the world loaded. */
                                    static ol_game_t hg;
                                    ol_fire_hit_t fh;
                                    ol_damage_result_t dr;
                                    float eye[3] = { 355.0f, 1371.0f, 92.0f };
                                    float dir[3] = { 1.0f, 0.0f, 0.0f };
                                    float end[3], walld;
                                    uint8_t tr2[0x40];
                                    int q2, hit;
                                    for (q2 = 0; q2 < 0x40; ++q2) tr2[q2] = 0;
                                    end[0] = eye[0] + 8192.0f; end[1] = eye[1]; end[2] = eye[2];
                                    ((bt_fn)(uintptr_t)ol_boxtrace8)(tr2, eye, 0, 0x02814011, 0, 0, end, sm0);
                                    walld = *(float *)(void *)(tr2 + 0) * 8192.0f;
                                    ol_game_init(&hg, 0);
                                    ol_game_join(&hg, 0, 0, NULL, 0.0f);
                                    {
                                        float o1[3] = { 600.0f, 1371.0f, 32.0f };
                                        ol_game_join(&hg, 1, 1, o1, 0.0f);
                                    }
                                    hit = ol_fire_resolve(&hg, 0, eye, dir, 8192.0f,
                                                          walld, &fh);
                                    if (hit) {
                                        ol_damage_apply(&hg, fh.target, 0,
                                            ol_weapondef_for_base(106), fh.distance,
                                            fh.hitloc, NULL, &dr);
                                        printf("[hit] target=%d dist=%.0f loc=%d dmg=%d "
                                               "hp=%d->%d killed=%d wall=%.0f\n",
                                               fh.target, fh.distance, fh.hitloc,
                                               dr.damage, dr.target_health_before,
                                               dr.target_health_after, dr.killed, walld);
                                    } else {
                                        printf("[hit] no target (wall=%.0f)\n", walld);
                                    }
                                    /* same dummy behind the wall: must be blocked */
                                    {
                                        float o2[3] = { 1100.0f, 1371.0f, 32.0f };
                                        ol_fire_hit_t fh2;
                                        ol_game_leave(&hg, 1);   /* only the wall-blocked dummy */
                                        ol_game_join(&hg, 2, 1, o2, 0.0f);
                                        hit = ol_fire_resolve(&hg, 0, eye, dir, 8192.0f,
                                                              walld, &fh2);
                                        printf("[hit] behind-wall target=%d (want -1), wall=%.0f\n",
                                               hit ? fh2.target : -1, walld);
                                    }
                                    fflush(stdout);
                                }
                                if (getenv("OL_CM_TRACE780")) {
                                for (q = 0; q < 0x40; ++q) tr[q] = 0;
                                ((bt_fn)(uintptr_t)ol_boxtrace8)(
                                    tr, st, 0, 0x02814011, 0, 0, en, sm0);
                                printf("[cmtrace] point frac=%.4f n=(%.2f %.2f %.2f) surf=%08X cont=%08X solid=%d/%d walk=%d\n",
                                       *(float *)(void *)(tr + 0),
                                       *(float *)(void *)(tr + 4),
                                       *(float *)(void *)(tr + 8),
                                       *(float *)(void *)(tr + 0xC),
                                       *(uint32_t *)(void *)(tr + 0x10),
                                       *(uint32_t *)(void *)(tr + 0x14),
                                       tr[0x24], tr[0x25], tr[0x26]);
                                for (q = 0; q < 0x40; ++q) tr[q] = 0;
                                ((bt_fn)(uintptr_t)ol_boxtrace8)(
                                    tr, st, 0, 0x02814011, 0, 0, en, smb);
                                printf("[cmtrace] box   frac=%.4f n=(%.2f %.2f %.2f) surf=%08X cont=%08X solid=%d/%d walk=%d\n",
                                       *(float *)(void *)(tr + 0),
                                       *(float *)(void *)(tr + 4),
                                       *(float *)(void *)(tr + 8),
                                       *(float *)(void *)(tr + 0xC),
                                       *(uint32_t *)(void *)(tr + 0x10),
                                       *(uint32_t *)(void *)(tr + 0x14),
                                       tr[0x24], tr[0x25], tr[0x26]);
                                fflush(stdout);
                                }
                            }
                            fflush(stdout);
                        }
                    }
                }
                printf("[svdrive] script: prog_count=%u head=%08X limit=%08X values=%u ready=%u\n",
                       *(volatile uint32_t *)(uintptr_t)0x07AA4174u,
                       *(volatile uint32_t *)(uintptr_t)0x07AA4170u,
                       *(volatile uint32_t *)(uintptr_t)0x07AA4164u,
                       *(volatile uint32_t *)(uintptr_t)0x07A5E8B8u,
                       *(volatile uint8_t *)(uintptr_t)0x07A5E8C0u);
                /* Static audit (workflow wf_42030607-739): SV_RunFrame gates on
                 * sv+3 (0xC7341DB) and the master enable sv+0x2C (0xC734204);
                 * SV_Init writes sv+0x2C=0 and the first-spawn path does not
                 * set sv+3, so every RunFrame so far returned at 0x617909
                 * without doing work.  The SV_Frame body 0x618A00 switches on
                 * sv+8 (0xC7341E0), refreshed each frame from the registered
                 * var sv+0x84 ('2117') +0xC.  Force the live state (3) so the
                 * state-3 branch and entity loops are exercised. */
                {
                    uint32_t sv = 0x0C7341D8u;
                    uint32_t g2117 = *(volatile uint32_t *)(uintptr_t)(sv + 0x84u);
                    uint32_t dv2117 = (g2117 && ol_ptr_readable(g2117, 0x10))
                                      ? *(volatile uint32_t *)(uintptr_t)(g2117 + 0xCu) : 0xDEADBEEF;
                    printf("[svdrive] post-map gates: sv3=%d sv4=%d sv2C=%d sv8=%d dvar2117=%d\n",
                           *(volatile uint8_t *)(uintptr_t)(sv + 3u),
                           *(volatile uint8_t *)(uintptr_t)(sv + 4u),
                           *(volatile uint8_t *)(uintptr_t)(sv + 0x2Cu),
                           *(volatile int *)(uintptr_t)(sv + 8u), (int)dv2117);
                    printf("[svdrive] com_mem: base=%08X off=%08X size=%08X cb0=%08X\n",
                           *(volatile uint32_t *)(uintptr_t)0x0804A650u,
                           *(volatile uint32_t *)(uintptr_t)0x0804A654u,
                           *(volatile uint32_t *)(uintptr_t)0x0804A658u,
                           *(volatile uint32_t *)(uintptr_t)0x08064CB0u);
                    /* Com_Init reserves only 0x180000 (1.5 MB) of the
                     * universal\com_memory.cpp arena (0x4FCFCB) and the
                     * allocator only commits inside it; the SV frame path
                     * exhausts that within ~15 frames -> Sys_Error 内存不足.
                     * Grow the arena only after SV_Map has finished, so the
                     * spawn/zone loads above still use the original arena;
                     * existing allocations stay committed. */
                    /* Soak (2026-12-08): every remap re-ran this and reserved a
                     * fresh 64MB arena, leaking the previous one; after ~29
                     * switches the bases reached 0xBFFF0000 and the engine's
                     * next allocation failed (fatal via 0x77CA30).  The remap
                     * keeps base == our arena (only off is rewound), so reuse
                     * it.  OL_ARENA_NOREUSE=1 restores the old behaviour. */
                    static void *s_grown_arena = NULL;
                    if (getenv("OL_SV_TICK") && s_grown_arena && !getenv("OL_ARENA_NOREUSE") &&
                        *(volatile uint32_t *)(uintptr_t)0x0804A650u ==
                            (uint32_t)(uintptr_t)s_grown_arena) {
                        printf("[svdrive] com_mem arena reused: base=%p off=%08X\n",
                               s_grown_arena, *(volatile uint32_t *)(uintptr_t)0x0804A654u);
                    } else if (getenv("OL_SV_TICK")) {
                        void *nb = VirtualAlloc(NULL, 0x4000000u, MEM_RESERVE, PAGE_READWRITE);
                        if (nb) s_grown_arena = nb;
                        if (nb) {
                            *(volatile uint32_t *)(uintptr_t)0x0804A650u = (uint32_t)(uintptr_t)nb;
                            *(volatile uint32_t *)(uintptr_t)0x0804A654u = 0;
                            *(volatile uint32_t *)(uintptr_t)0x0804A658u = 0x4000000u;
                            *(volatile uint32_t *)(uintptr_t)0x08064CB0u = 0;
                            printf("[svdrive] com_mem arena grown: base=%p size=64MB\n", nb);
                        } else {
                            printf("[svdrive] com_mem arena grow FAILED err=%u\n",
                                   (unsigned)GetLastError());
                        }
                    }
                    if (getenv("OL_SV_TICK")) {
                        *(volatile uint8_t *)(uintptr_t)(sv + 3u) = 1;
                        *(volatile uint8_t *)(uintptr_t)(sv + 0x2Cu) = 1;
                        {
                            const char *es = getenv("OL_SV_STATE");
                            int st = (es && *es) ? atoi(es) : 1;
                            if (g2117 && ol_ptr_readable(g2117, 0x10))
                                *(volatile uint32_t *)(uintptr_t)(g2117 + 0xCu) = (uint32_t)st;
                            *(volatile int *)(uintptr_t)(sv + 8u) = st;
                            printf("[svdrive] gates forced: sv3=1 sv2C=1 state=%d\n", st);
                        }
                    } else {
                        printf("[svdrive] OL_SV_TICK not set: gates left closed "
                               "(SV_RunFrame is a no-op at 0x617909)\n");
                    }
                    /* Fake listening client for engine-sim experiments:
                     * client pool 0x77E9720 (stride 0xD8), entity word +6 = 1;
                     * slot[0] at 0xC77ACC4 with +0x25 active and +0x18=0 so
                     * SV_RunFrame calls the no-cmd update 0x61FAD0.  Entity 1
                     * of the type-4 hunk object gets its obfuscated think
                     * pointer aimed at host stub ol_think_stub via key 0xE60B38
                     * (encoding must include the lea(+0x18) address term).
                     * sv+0x47900 is moved to 89 so the separate 0x619810
                     * (which would use key 0xE60B34) skips a free slot. */
                    if (getenv("OL_SV_FAKECLI")) {
                        uint32_t think_stub = (uint32_t)(uintptr_t)&ol_think_stub;
                        /* Host-resident client_t-shaped object: the engine only
                         * reads +6 (entity number) and +0x9C here, and deriving
                         * a pool index from the pointer is not done on this
                         * path.  Using host BSS avoids clobbering the engine's
                         * own local-client pool entry (pool idx 0), which was
                         * the likely cause of the post-init HUD-load death. */
                        static uint8_t fake_cli[0xD8];
                        uint32_t cli = (uint32_t)(uintptr_t)fake_cli;
                        uint32_t slot = 0x0C77ACC4u;
                        uint32_t idx = *(volatile uint32_t *)(uintptr_t)0x082C3B60u;
                        uint32_t ent = 0;
                        uint32_t key38, i;
                        if (idx < 8u)
                            ent = (*(volatile uint32_t *)(uintptr_t)(0x01C1D188u + idx * 4u)) ^ 0x2168F672u;
                        if (getenv("OL_FAKE_NOOP")) {
                            printf("[svdrive] fake client NOOP (isolation test)\n");
                            fflush(stdout);
                        } else {
                        if (!getenv("OL_FAKE_NO_SLOT")) {
                        g_think_cli = cli;
                        for (i = 0; i < 0xD8u; i += 4) ol_poke32(cli + i, 0);
                        ol_poke16(cli + 6u, 1);
                        ol_poke32(slot + 0x00u, cli);
                        ol_poke32(slot + 0x04u, 0x42C80000u);  /* 100.0f */
                        ol_poke32(slot + 0x08u, 0x42C80000u);
                        ol_poke32(slot + 0x0Cu, 0);            /* +0xC/+0xD bytes */
                        ol_poke32(slot + 0x10u, 0);
                        ol_poke32(slot + 0x14u, 0);
                        ol_poke32(slot + 0x18u, 0);            /* use 0x61FAD0 */
                        /* OL_FAKE_PULSE: keep the slot inactive outside the
                         * idle tick; the RunFrame wrapper toggles +0x25. */
                        ol_poke32(slot + 0x24u,
                                  getenv("OL_FAKE_PULSE") ? 0x00000000u : 0x00000100u);
                        ol_poke32((uint32_t)(uintptr_t)0x0C77BAD8u, 89); /* sv+0x47900 */
                        }
                        if (!getenv("OL_FAKE_NO_ENT") && ent && ol_ptr_readable(ent, 0xA0)) {
                            key38 = *(volatile uint32_t *)(uintptr_t)0x00E60B38u;
                            /* Keep +0x18 (the A-path decode uses its value);
                             * encode the B-path pointer with the mandatory
                             * address term: fn = lea(+0x18) ^ [ent+0x1C] ^ key. */
                            ol_poke32(ent + 0x1Cu,
                                      think_stub ^ (ent + 0x18u) ^ key38);
                            printf("[svdrive] fake client: cli=%08X ent=%08X think=%08X enc=%08X\n",
                                   cli, ent, think_stub,
                                   *(volatile uint32_t *)(uintptr_t)(ent + 0x1Cu));
                        } else if (!getenv("OL_FAKE_NO_ENT")) {
                            printf("[svdrive] fake client: entity base invalid idx=%u ent=%08X\n",
                                   idx, ent);
                        }
                        }  /* !OL_FAKE_NOOP */
                        fflush(stdout);
                    }
                    fflush(stdout);
                }
                fflush(stdout);
                /* Persistent server loop (OL_LIVE): decode the command stream
                 * and bring the host server online; the idle SV tick posts one
                 * command per tick to the main-thread service slot. */
                if (getenv("OL_LIVE")) ol_live_start();
                /* OL_CENTER_DIAG: the generic origin codec's 16-bit centered
                 * form uses three float constants at 0xC7AF6C8/CC/D0.  The
                 * image dump shows 0, but they may be written at map load. */
                if (getenv("OL_CENTER_DIAG")) {
                    int k;
                    for (k = 0; k < 3; ++k) {
                        uint32_t va = 0x0C7AF6C8u + (uint32_t)k * 4u;
                        uint32_t u = *(volatile uint32_t *)(uintptr_t)va;
                        float f;
                        memcpy(&f, &u, 4);
                        printf("[center] %#x raw=%08X float=%.6f\n", va, u, f);
                    }
                    {
                        /* 0x5AD3C3..0x5AD3F6 copies the parsed values here. */
                        float c0, c1, c2;
                        uint32_t fw = *(volatile uint32_t *)(uintptr_t)0x077D8260u;
                        c0 = *(volatile float *)(uintptr_t)0x033E7910u;
                        c1 = *(volatile float *)(uintptr_t)0x033E7914u;
                        c2 = *(volatile float *)(uintptr_t)0x033E7918u;
                        printf("[center] flag(0x77D8260)=%u active=(%.3f %.3f %.3f)\n",
                               fw, c0, c1, c2);
                    }
                    fflush(stdout);
                }
                if (getenv("OL_SV_SHUTDOWN_TEST")) {
                    uint32_t sv = 0x00C7341D8u;
                    printf("[shutdown-test] before: sv1=%u sv3=%u sv4=%u\n",
                           (unsigned)*(volatile uint8_t *)(uintptr_t)(sv + 1),
                           (unsigned)*(volatile uint8_t *)(uintptr_t)(sv + 3),
                           (unsigned)*(volatile uint8_t *)(uintptr_t)(sv + 4));
                    fflush(stdout);
                    ol_sv_shutdown_main();
                    printf("[shutdown-test] after: sv1=%u sv3=%u sv4=%u\n",
                           (unsigned)*(volatile uint8_t *)(uintptr_t)(sv + 1),
                           (unsigned)*(volatile uint8_t *)(uintptr_t)(sv + 3),
                           (unsigned)*(volatile uint8_t *)(uintptr_t)(sv + 4));
                    fflush(stdout);
                }
}

/* Wrap SV_Map in a live engine setjmp context.
 *
 * Com_Error (0x4F82E0) ends in longjmp through the jmp_buf the CRT keeps in
 * the per-thread data ([fs:0x2c] -> slot0 -> +0x10 -> +8).  During boot
 * 0x4F8B20 installs one there; once that boot frame has been unwound the
 * pointer still names a dead stack frame, so an error raised while the host
 * drives SV_Map (missing assets on some maps) longjmps into recycled memory
 * and the process dies on a garbage execute address.  Install our own buffer
 * for the duration of SV_Map: an error then returns here, the message
 * Com_Error formatted at 0x33E7958 is logged, and the load is abandoned
 * cleanly instead of crashing. */
static uint8_t g_sv_jmpbuf[0x100];

static void ol_sv_map_main(void)
{
    volatile uint32_t holder = 0, saved = 0;
    volatile int installed = 0;
    uint32_t tls = (uint32_t)__readfsdword(0x2C);
    if (tls) {
        uint32_t b0 = *(volatile uint32_t *)(uintptr_t)tls;
        if (b0) {
            holder = *(volatile uint32_t *)(uintptr_t)(b0 + 0x10);
            if (holder) {
                saved = *(volatile uint32_t *)(uintptr_t)(holder + 8);
                *(volatile uint32_t *)(uintptr_t)(holder + 8) =
                    (uint32_t)(uintptr_t)g_sv_jmpbuf;
                installed = 1;
            }
        }
    }
    if (((int (__cdecl *)(void *, int))(uintptr_t)0x00C435C0u)(g_sv_jmpbuf, 0) == 0) {
        ol_sv_map_body();
    } else {
        char line[256];
        int n = 0, i;
        const char *q = "[comerror] SV_Map aborted by Com_Error: ";
        const char *msg = (const char *)(uintptr_t)0x033E7958u;
        while (*q) line[n++] = *q++;
        for (i = 0; i < 200; ++i) {
            char c = msg[i];
            if (!c) break;
            line[n++] = (c >= 32 && c < 127) ? c : '.';
        }
        line[n++] = '\r'; line[n++] = '\n';
        wfile(line, n);
        printf("[comerror] SV_Map aborted by Com_Error\n");
        fflush(stdout);
    }
    if (installed) *(volatile uint32_t *)(uintptr_t)(holder + 8) = saved;
}

/* Opt-in (OL_SV_SHUTDOWN_TEST): call SV_Shutdown(arg=0) under our jmp_buf to
 * find out whether the headless renderer/CL teardown survives.  0x6175C0 is
 * stdcall with one argument (ret 4), so the caller must NOT adjust esp. */
static void ol_sv_shutdown_main(void)
{
    volatile uint32_t holder = 0, saved = 0;
    volatile int installed = 0;
    uint32_t tls = (uint32_t)__readfsdword(0x2C);
    if (getenv("OL_SHUTDOWN_TRACE")) {
        int s;
        printf("[sd] enter sv1=%u sv3=%u sv4=%u slots:",
               (unsigned)*(volatile uint8_t *)(uintptr_t)(0x0C7341D8u + 1),
               (unsigned)*(volatile uint8_t *)(uintptr_t)(0x0C7341D8u + 3),
               (unsigned)*(volatile uint8_t *)(uintptr_t)(0x0C7341D8u + 4));
        for (s = 0; s < 90; ++s) {
            uint32_t cli = *(volatile uint32_t *)(uintptr_t)(0x0C77ACC4u + (uint32_t)s * 0x28u);
            if (cli) printf(" %d=%08X", s, cli);
        }
        printf("\n");
        fflush(stdout);
    }
    if (tls) {
        uint32_t b0 = *(volatile uint32_t *)(uintptr_t)tls;
        if (b0) {
            holder = *(volatile uint32_t *)(uintptr_t)(b0 + 0x10);
            if (holder) {
                saved = *(volatile uint32_t *)(uintptr_t)(holder + 8);
                *(volatile uint32_t *)(uintptr_t)(holder + 8) =
                    (uint32_t)(uintptr_t)g_sv_jmpbuf;
                installed = 1;
            }
        }
    }
    if (((int (__cdecl *)(void *, int))(uintptr_t)0x00C435C0u)(g_sv_jmpbuf, 0) == 0) {
        /* SV_Shutdown takes its `this` in EDI and one stack argument (ret 4). */
        __asm {
            push edi
            push 0
            mov edi, 0x0C7341D8
            mov eax, 0x006175C0
            call eax
            pop edi
        }
        printf("[shutdown-test] SV_Shutdown returned\n");
    } else {
        printf("[shutdown-test] SV_Shutdown aborted by Com_Error\n");
    }
    fflush(stdout);
    if (installed) *(volatile uint32_t *)(uintptr_t)(holder + 8) = saved;
}

/* OL_SV_REMAP experiment: reload the engine with a second map in the same
 * process.  The first SV_Map has completed; switch the host's map identity,
 * load the new zones, shut the server down (safe headless), clear the state
 * SV_Map would otherwise reuse, then run SV_Map again.  Evidence target: the
 * entity lump at [0x77E1C98]+4 must belong to map2. */
static void ol_sv_remap(const char *map2)
{
    uint32_t lv, es;
    /* The client clears its entity array on level reset (0x5BEC9A); mirror
     * that so the first frame on the new map is encoded from a zero baseline. */
    codol_snapshot_entity_baseline_reset();
    printf("[remap] switching '%s' -> '%s' (%d/%d)\n", g_sv_map, map2,
           g_remap_next, g_remap_n);
    fflush(stdout);
    if (ol_zone_realunload()) {
        /* Real rotation: stop the old map, release its zones (returns its
         * map_ents pool node -- the pool holds only 2), then load map2.  At
         * most one map owns zone assets at any time. */
        int zi, rel = 0;
        printf("[remap] shutdown enter (sv1=%u sv3=%u sv4=%u)\n",
               (unsigned)*(volatile uint8_t *)(uintptr_t)(0x0C7341D8u + 1),
               (unsigned)*(volatile uint8_t *)(uintptr_t)(0x0C7341D8u + 3),
               (unsigned)*(volatile uint8_t *)(uintptr_t)(0x0C7341D8u + 4));
        fflush(stdout);
        ol_sv_shutdown_main();
        printf("[remap] shutdown returned\n");
        fflush(stdout);
        for (zi = 0; zi < 3; ++zi) rel += ol_zone_unload_named(g_map_zone[zi]);
        printf("[remap] old map '%s': %d zone(s) released, zone count=%u\n",
               g_sv_map, rel, *(volatile uint32_t *)(uintptr_t)0x01E2ACF4u);
        /* physicalmemory_dynamic_reserved bump allocator 0x773470:
         * cursor [0x8167ED4], base [0x8167EC8], limit [0x8168E78]. */
        printf("[remap] physmem cursor=%08X base=%08X limit=%08X\n",
               *(volatile uint32_t *)(uintptr_t)0x08167ED4u,
               *(volatile uint32_t *)(uintptr_t)0x08167EC8u,
               *(volatile uint32_t *)(uintptr_t)0x08168E78u);
        {
            /* Free-list length per asset pool (head [0xE5C3F0+t*4], next at
             * node+0).  lightdef (0x16, limit 32) ran dry at switch 29. */
            static const uint32_t tt[2] = { 0x13u, 0x16u };
            int ti;
            for (ti = 0; ti < 2; ++ti) {
                uint32_t p = *(volatile uint32_t *)(uintptr_t)(0x00E5C3F0u + tt[ti] * 4u);
                int nfree = 0;
                while (p && nfree < 100000 && ol_ptr_readable(p, 4)) {
                    p = *(volatile uint32_t *)(uintptr_t)p;
                    ++nfree;
                }
                printf("[remap] pool type=0x%02X free=%d\n", tt[ti], nfree);
            }
            if (getenv("OL_REMAP_DIAG")) {
                /* List every lightdef (0x16) entry: buckets [0x1E2D338],
                 * 0x1D4C0 of them; entry = 0x239B120 + i*0x1C: +0 type,
                 * +8 header, +0x10 zone, +0x14 next, +0x18 override. */
                uint32_t b, shown = 0;
                for (b = 0; b < 0x1D4C0u && shown < 64; ++b) {
                    uint32_t i = *(volatile uint32_t *)(uintptr_t)(0x01E2D338u + b * 4u);
                    int guard = 0;
                    while (i && guard++ < 64) {
                        uint32_t e = 0x0239B120u + i * 0x1Cu;
                        uint32_t ov = *(volatile uint32_t *)(uintptr_t)(e + 0x18u);
                        int depth = 0;
                        uint32_t cur = e;
                        for (;;) {
                            if (*(volatile uint32_t *)(uintptr_t)cur == 0x16u) {
                                uint32_t h = *(volatile uint32_t *)(uintptr_t)(cur + 8u);
                                uint32_t np = (h && ol_ptr_readable(h, 4)) ? *(volatile uint32_t *)(uintptr_t)h : 0;
                                printf("[remap] lightdef e=%08X zone=%u depth=%d hdr=%08X name='%s'\n",
                                       cur, *(volatile uint8_t *)(uintptr_t)(cur + 0x10u), depth, h,
                                       (np && ol_ptr_readable(np, 1)) ? (const char *)(uintptr_t)np : "?");
                                ++shown;
                            }
                            if (!ov || depth > 16) break;
                            cur = 0x0239B120u + ov * 0x1Cu;
                            ov = *(volatile uint32_t *)(uintptr_t)(cur + 0x18u);
                            ++depth;
                        }
                        i = *(volatile uint32_t *)(uintptr_t)(e + 0x14u);
                    }
                }
                printf("[remap] lightdef entries listed: %u\n", shown);
            }
        }
        /* The cursor is never rewound by the engine on zone release, so each
         * map load pushed it ~48MB and the 5th switch passed the 256MB limit
         * (fatal at 0x77348F, physicalmemory_dynamic_reserved.cpp:0x1B2).
         * All map zones are released here, so rewind to the boot mark. */
        if (rel == 3) ol_pool_restore_lightdef();
        if (g_physmem_mark && rel == 3 && !getenv("OL_PHYSMEM_NOREWIND")) {
            uint32_t cur = *(volatile uint32_t *)(uintptr_t)0x08167ED4u;
            if (cur > g_physmem_mark) {
                *(volatile uint32_t *)(uintptr_t)0x08167ED4u = g_physmem_mark;
                printf("[remap] physmem rewound %08X -> %08X\n", cur, g_physmem_mark);
                if (g_physmem_cnt_mark <= 500u && !getenv("OL_PMEM_NOPOP")) {
                    volatile uint32_t *pc = (volatile uint32_t *)(uintptr_t)0x08167ED0u;
                    uint32_t was = *pc, j;
                    for (j = g_physmem_cnt_mark; j < was && j < 500u; ++j) {
                        *(volatile uint32_t *)(uintptr_t)(0x08167ED8u + j * 8u) = 0;
                        *(volatile uint32_t *)(uintptr_t)(0x08167EDCu + j * 8u) = 0;
                    }
                    *pc = g_physmem_cnt_mark;
                    printf("[remap] physmem stack popped %lu -> %lu (hi=%08X)\n",
                           (unsigned long)was, (unsigned long)g_physmem_cnt_mark,
                           *(volatile uint32_t *)(uintptr_t)0x08168E78u);
                }
            }
        }
        fflush(stdout);
        strncpy(g_sv_map, map2, sizeof(g_sv_map) - 1);
        g_sv_map[sizeof(g_sv_map) - 1] = 0;
        ol_map_names_init();
        ol_load_zone_names();
    } else {
        strncpy(g_sv_map, map2, sizeof(g_sv_map) - 1);
        g_sv_map[sizeof(g_sv_map) - 1] = 0;
        ol_map_names_init();
        ol_load_zone_names();
        printf("[remap] shutdown enter (sv1=%u sv3=%u sv4=%u)\n",
               (unsigned)*(volatile uint8_t *)(uintptr_t)(0x0C7341D8u + 1),
               (unsigned)*(volatile uint8_t *)(uintptr_t)(0x0C7341D8u + 3),
               (unsigned)*(volatile uint8_t *)(uintptr_t)(0x0C7341D8u + 4));
        fflush(stdout);
        ol_sv_shutdown_main();
        printf("[remap] shutdown returned\n");
        fflush(stdout);
    }
    {
        /* OL_CMLOAD_DIAG: query the DB directly for the col_map asset of both
         * the primary and fallback names to see whether the registry still
         * holds it after the second shutdown. */
        if (getenv("OL_CMLOAD_DIAG")) {
            typedef uint32_t (__cdecl *db_find_fn)(int, const char *, int);
            db_find_fn find = (db_find_fn)(uintptr_t)0x0049CF30u;
            uint32_t a0 = find(0x0F, g_map_dbsp, 0);
            uint32_t a1 = find(0x0F, g_map_zone[0], 0);
            printf("[remap] db col_map '%s'=%08X '%s'=%08X\n",
                   g_map_dbsp, a0, g_map_zone[0], a1);
            fflush(stdout);
        }
    }
    {
        /* CM_LoadMap resolves col_map with 0x49D3B0, which only LOOKS UP a
         * registered asset (it never loads one).  After SV_Shutdown the asset
         * is unloaded, so the lookup returns NULL and CM_LoadMap walks a NULL
         * pointer.  Force the load with 0x49CF30 (the loader) first. */
        typedef uint32_t (__cdecl *db_fn)(int, const char *, int);
        db_fn find = (db_fn)(uintptr_t)0x0049CF30u;
        db_fn look = (db_fn)(uintptr_t)0x0049D3B0u;
        uint32_t got = look(0x0F, g_map_dbsp, 0);
        printf("[remap] col_map lookup '%s' -> %08X\n", g_map_dbsp, got);
        /* Always run the loader: the lookup handle may be stale after the
         * shutdown (registered but not loaded), which is what makes the later
         * in-CM_LoadMap 0x49D3B0 return NULL. */
        {
            uint32_t ld = find(0x0F, g_map_dbsp, 0);
            uint32_t again = look(0x0F, g_map_dbsp, 0);
            printf("[remap] forced load -> %08X, lookup again -> %08X\n", ld, again);
        }
        fflush(stdout);
    }
    memset((void *)(uintptr_t)0x0C77ACC4u, 0, 90u * 0x28u);
    ol_poke32(0x0C7341D8u + 0x47900u, 0);
    ol_poke32(0x0C7341D8u + 0x47990u, 0);
    memset(g_world_vec, 0, OL_WORLD_VEC_LEN);
    ol_poke32(0x077E7D28u, (uint32_t)(uintptr_t)g_world_vec);
    ol_poke32(0x077E7D1Cu, 1);
    fflush(stdout);
    if (getenv("OL_REMAP_DIAG")) {
        /* Static audit (HANDOFF §12.69): [0x77E1C98] is byte 0x98 of the
         * 0x100-byte collision block 0x77E1C00, copied by CM_LoadMap from the
         * col_map asset's +0x98.  That value is the map_ents pool node the
         * map was registered with -- i.e. a *baked* pointer into the type=0x13
         * pool (2 nodes, 0x0295FED0/0x0295FEF8).  If the reloaded map_ents
         * lands on a different node, the baked value points at a node that is
         * being reused, which is the A->B->A AV.  Print both sides. */
        typedef uint32_t (__cdecl *db_fn)(int, const char *, int);
        uint32_t cm = ((db_fn)(uintptr_t)0x0049D3B0u)(0x0F, g_map_dbsp, 0);
        uint32_t me = ((db_fn)(uintptr_t)0x0049D3B0u)(0x13, g_map_ents_name, 0);
        if (!me) me = ((db_fn)(uintptr_t)0x0049D3B0u)(0x13, g_map_zone[0], 0);
        if (!me) {
            char n[96];
            snprintf(n, sizeof(n), "maps/mp/%s", g_sv_map);
            me = ((db_fn)(uintptr_t)0x0049D3B0u)(0x13, n, 0);
        }
        printf("[remapdiag] col_map=%08X baked+0x98=%08X | map_ents asset=%08X "
               "| pool13 head=%08X limit=%u\n",
               cm, (cm && ol_ptr_readable(cm, 0xA0)) ? *(volatile uint32_t *)(uintptr_t)(cm + 0x98) : 0,
               me,
               *(volatile uint32_t *)(uintptr_t)0x0E5C3F0u,
               *(volatile uint32_t *)(uintptr_t)0x0E5C110u);
        printf("[remapdiag] node0: +0=%08X +4=%08X ; node1: +0=%08X +4=%08X\n",
               *(volatile uint32_t *)(uintptr_t)0x0295FED0u,
               *(volatile uint32_t *)(uintptr_t)0x0295FED4u,
               *(volatile uint32_t *)(uintptr_t)0x0295FEF8u,
               *(volatile uint32_t *)(uintptr_t)0x0295FEFCu);
        fflush(stdout);
    }
    printf("[remap] second SV_Map enter\n");
    fflush(stdout);
    ol_sv_map_main();
    lv = *(volatile uint32_t *)(uintptr_t)0x077E1C98u;
    es = (lv && ol_ptr_readable(lv, 8)) ? *(volatile uint32_t *)(uintptr_t)(lv + 4) : 0;
    printf("[remap] second SV_Map returned level=%08X ents=%08X readable=%d cm1C50=%08X cm1C58=%08X cm1C94=%08X\n",
           lv, es, ol_ptr_readable(es, 1),
           *(volatile uint32_t *)(uintptr_t)0x077E1C50u,
           *(volatile uint32_t *)(uintptr_t)0x077E1C58u,
           *(volatile uint32_t *)(uintptr_t)0x077E1C94u);
    printf("[remap] pmem after map: lo=%08X hi=%08X legit_hi_writes=%ld odd=%ld\n",
           *(volatile uint32_t *)(uintptr_t)0x08167ED4u,
           *(volatile uint32_t *)(uintptr_t)0x08168E78u,
           (long)g_pw_legit, (long)g_pw_hits);
    if (getenv("OL_REMAP_DIAG")) {
        uint32_t me = ((uint32_t (__cdecl *)(int, const char *, int))(uintptr_t)0x0049D3B0u)(
            0x13, g_map_ents_name, 0);
        if (!me) me = ((uint32_t (__cdecl *)(int, const char *, int))(uintptr_t)0x0049D3B0u)(
            0x13, g_map_zone[0], 0);
        printf("[remapdiag] after map: 77E1C98=%08X map_ents asset=%08X "
               "match=%d pool13 head=%08X\n",
               lv, me, lv == me,
               *(volatile uint32_t *)(uintptr_t)0x0E5C3F0u);
        fflush(stdout);
    }
    if (ol_ptr_readable(es, 1))
        printf("[remap] ents head: %.64s\n", (const char *)(uintptr_t)es);
    /* Re-derive spawn points from the new entity lump: ol_sv_map_body ran
     * again, so g_spawns/g_spawn_count now describe map2.  Mark everyone dead
     * with a due respawn so ol_game_tick re-places them via the new table. */
    {
        int ci;
        printf("[remap] spawns re-parsed: %d point(s)\n", g_spawn_count);
        for (ci = 0; ci < OL_SERVER_MAX_CLIENTS; ++ci) {
            if (!g_live.game.players[ci].connected) continue;
            g_live.game.players[ci].alive = 0;
            g_live.game.players[ci].respawn_at_ms = g_live.game.now_ms + 1u;
        }
    }
    fflush(stdout);
}
static DWORD WINAPI idle_thread_body(LPVOID p)
{
    (void)p;
    /* Stand in for the render thread: the main thread's render-command path
     * (0x7EC9B0) blocks until [0x10BA354] is non-zero, then clears it and
     * waits again for the next frame.  Toggling it here keeps that handshake
     * satisfied without touching the D3D device at all.
     * The worker pump 0x67CA80 also waits (WaitForSingleObject(...,0)) on the
     * two worker events at 0x7886E64 / 0x7886E60.  Signalling them from here
     * (OL_WAKE_EVENTS) unblocked the pump but derailed the engine at 0xBDFF5B,
     * so it is opt-in only; the pump needs a better solution (see handoff). */
    for (;;) {
        *(volatile uint32_t *)(uintptr_t)0x010BA354u = 1;
        /* Consume the render task the way the real render thread does at
         * 0xBE2356/0xBE23A8 (which are never executed because the body is
         * idled here):
         *   call 0x67C950 -> InterlockedExchange(&[0x7886BC4], 0)
         *   call 0x67C960 -> SetEvent([0x7886BBC]) + InterlockedDecrement([0x7886D48])
         * The main thread's 0xBEAAE0 "wake renderer" (0x67CA00) sets
         * [0x7886BC4] to the renderer singleton and increments [0x7886D48],
         * then Sys_RunWorkerInline(1, 0xBEAAC0) spins until the predicate
         * 0x67C9E0 sees the flag == 0.  Without this the frame path blocks at
         * 0xC04A80 on the first frame that reaches it. */
        {
            volatile LONG *rdone = (volatile LONG *)(uintptr_t)0x07886BC4u;
            volatile LONG *pending = (volatile LONG *)(uintptr_t)0x07886D48u;
            LONG v = *rdone;
            if (v) {
                static int rn = 0;
                InterlockedExchange(rdone, 0);
                {
                    HANDLE ev = (HANDLE)(uintptr_t)*(volatile uint32_t *)(uintptr_t)0x07886BBCu;
                    if (ev) SetEvent(ev);
                }
                {
                    HANDLE ev = (HANDLE)(uintptr_t)*(volatile uint32_t *)(uintptr_t)0x07886EECu;
                    if (ev) SetEvent(ev);
                }
                *(volatile uint32_t *)(uintptr_t)0x011C0EECu = 1;
                if (rn++ < 20) {
                    char line[128], h[12], d[12];
                    int k = 0, i;
                    const char *q = "[rdone] clear old=";
                    while (*q) line[k++] = *q++;
                    whex((uint32_t)v, h); for (i = 0; h[i]; ++i) line[k++] = h[i];
                    q = " pending="; while (*q) line[k++] = *q++;
                    wdec((uint32_t)*pending, d);
                    for (i = 0; d[i]; ++i) line[k++] = d[i];
                    line[k++] = '\r'; line[k++] = '\n';
                    wfile(line, k);
                }
            }
            /* 0xBE58E0 (predicate of Sys_RunWorkerInline at 0xBE59FA) returns
             * 1 only when [0x7886D48] <= 1; 0x67C980 blocks until it reaches
             * 0.  Every 0x67CA00 wake bumps the counter, but several wakes can
             * collapse into one observable [0x7886BC4] value, so the paired
             * decrement above under-counts.  With the render thread idled
             * there is no consumer at all, so drain the in-flight counter and
             * wake the drain waiters (0x67C960 does exactly this on the last
             * task). */
            {
                LONG drained = 0;
                while (*pending > 0) {
                    InterlockedDecrement(pending);
                    ++drained;
                }
                if (drained) {
                    HANDLE ev = (HANDLE)(uintptr_t)*(volatile uint32_t *)(uintptr_t)0x07886EECu;
                    if (ev) SetEvent(ev);
                    *(volatile uint32_t *)(uintptr_t)0x011C0EECu = 1;
                }
            }
            /* The render command ring (producer tail [0x10BA364], consumer
             * head [0x10BA304], final tail [0x10BA30C], 8 slots at
             * 0x11C41CC) is drained by 0xBE4A00, normally called by the
             * render thread's frame pump 0xBE4A90.  With that thread idled the
             * head stays behind the tail; the 0xBE58E0 predicate (via
             * Sys_RunWorkerInline at 0xBE59FA) then waits for
             * finalTail-head <= 1 forever.  Run the engine's own consumer here
             * (it invokes each command object's vtable+0x1C and advances the
             * head atomically). */
            {
                volatile uint32_t *head = (volatile uint32_t *)(uintptr_t)0x010BA304u;
                volatile uint32_t *prod = (volatile uint32_t *)(uintptr_t)0x010BA364u;
                volatile uint32_t *fin  = (volatile uint32_t *)(uintptr_t)0x010BA30Cu;
                if (*head != *prod) {
                    static int cn = 0;
                    uint32_t h0 = *head, t0 = *prod;
                    ((void (__cdecl *)(void))(uintptr_t)0x00BE4A00u)();
                    if (cn++ < 20) {
                        char line[128], h[12], d[12];
                        int k = 0, i;
                        const char *q = "[cmdring] drain ";
                        while (*q) line[k++] = *q++;
                        whex(h0, h); for (i = 0; h[i]; ++i) line[k++] = h[i];
                        q = "->"; while (*q) line[k++] = *q++;
                        whex(t0, h); for (i = 0; h[i]; ++i) line[k++] = h[i];
                        q = " head="; while (*q) line[k++] = *q++;
                        whex(*(volatile uint32_t *)(uintptr_t)0x010BA304u, h);
                        for (i = 0; h[i]; ++i) line[k++] = h[i];
                        line[k++] = '\r'; line[k++] = '\n';
                        wfile(line, k);
                    }
                }
                /* 0xBE4A90 finishes each render frame by committing the final
                 * tail: [0x10BA364]=[0x10BA304]=[0x10BA30C].  When the ring is
                 * empty (head==producer tail) but the final tail is still
                 * ahead, the 0xBE58E0 predicate waits for finalTail-head<=1
                 * even though there is no command to run.  Do the commit. */
                else if (*fin != *head && (uint32_t)(*fin - *head) <= 8u) {
                    uint32_t f = *fin;
                    static int fn = 0;
                    InterlockedExchange((volatile LONG *)(uintptr_t)0x010BA364u, (LONG)f);
                    InterlockedExchange((volatile LONG *)(uintptr_t)0x010BA304u, (LONG)f);
                    if (fn++ < 20) {
                        char line[128], h[12];
                        int k = 0, i;
                        const char *q = "[cmdring] commit head=";
                        while (*q) line[k++] = *q++;
                        whex(f, h); for (i = 0; h[i]; ++i) line[k++] = h[i];
                        line[k++] = '\r'; line[k++] = '\n';
                        wfile(line, k);
                    }
                }
            }
        }
        /* The engine's protector may call RemoveVectoredExceptionHandler on
         * our handler (anti-debug).  Re-register it periodically; duplicate
         * registrations are harmless. */
        {
            static uint32_t veh_tick = 0;
            if ((++veh_tick % 20u) == 0)
                AddVectoredExceptionHandler(1, veh_first_chance);
        }
        /* One-shot dump of the code page that produced the wild call target
         * 0x569B2019 (return address 0x5BF3E5 seen on the faulting stack). */
        {
            static int dumped = 0;
            static uint32_t tick = 0;
            if (!dumped && ++tick > 50) {
                char line[160];
                static const char hx[] = "0123456789abcdef";
                const uint8_t *p = (const uint8_t *)(uintptr_t)0x005BF3E0u;
                int k = 0;
                const char *q = "[code5bf3e0] ";
                while (*q) line[k++] = *q++;
                for (int i = 0; i < 24; ++i) {
                    line[k++] = hx[p[i] >> 4]; line[k++] = hx[p[i] & 15];
                }
                line[k++] = '\r'; line[k++] = '\n';
                wfile(line, k);
                dumped = 1;
            }
        }
        /* Poll the last ReadFileEx OVERLAPPED (non-blocking, non-consuming) to
         * tell whether the pending read is stuck in the OS or only its APC
         * completion is not being delivered. */
        if (getenv("OL_OVLPOLL")) {
            static uint32_t ovl_tick = 0;
            if ((++ovl_tick % 1000u) == 0) {
                static int bs = 0;
                if (bs++ < 10) {
                    uint32_t bh = *(volatile uint32_t *)(uintptr_t)0x07886BA8u;
                    DWORD sig = 0xFFFFFFFFu;
                    if (bh) sig = WaitForSingleObject((HANDLE)(uintptr_t)bh, 0);
                    {
                        char line[160], x[12], d[12];
                        int k = 0;
                        const char *q = "[ba8st] h=";
                        while (*q) line[k++] = *q++;
                        whex(bh, x); for (int i = 0; x[i]; ++i) line[k++] = x[i];
                        q = " wait="; while (*q) line[k++] = *q++;
                        whex(sig, x); for (int i = 0; x[i]; ++i) line[k++] = x[i];
                        q = " st784="; while (*q) line[k++] = *q++;
                        wdec(*(volatile uint32_t *)(uintptr_t)0x01CD1784u, d);
                        for (int i = 0; d[i]; ++i) line[k++] = d[i];
                        q = " st7b0="; while (*q) line[k++] = *q++;
                        whex(*(volatile uint32_t *)(uintptr_t)0x01CD17B0u, x);
                        for (int i = 0; x[i]; ++i) line[k++] = x[i];
                        line[k++] = '\r'; line[k++] = '\n';
                        wfile(line, k);
                    }
                }
            }
        }
        if (getenv("OL_OVLPOLL")) {
            static uint32_t ovl_tick = 0;
            if ((++ovl_tick % 500u) == 0) {
                HANDLE oh = (HANDLE)g_lastOvlH;
                void *op = (void *)g_lastOvlP;
                if (oh && op) {
                    DWORD got = 0;
                    SetLastError(0);
                    BOOL rr = GetOverlappedResult(oh, (LPOVERLAPPED)op, &got, FALSE);
                    DWORD ee = GetLastError();
                    if (rr || ee != 996u) {
                        static int ol = 0;
                        if (ol++ < 12) {
                            char line[160], x[12], d[12];
                            int k = 0;
                            const char *q = "[ovlstat] r=";
                            while (*q) line[k++] = *q++;
                            line[k++] = (char)('0' + (rr ? 1 : 0));
                            q = " got="; while (*q) line[k++] = *q++;
                            wdec(got, d); for (int i = 0; d[i]; ++i) line[k++] = d[i];
                            q = " err="; while (*q) line[k++] = *q++;
                            whex(ee, x); for (int i = 0; x[i]; ++i) line[k++] = x[i];
                            line[k++] = '\r'; line[k++] = '\n';
                            wfile(line, k);
                        }
                    }
                }
            }
        }
        /* Recovery for a lost IFS wakeup: the worker (0x49F2E0 loop) clears
         * [0x7886B9C] before draining; a request posted in that window leaves
         * [0x239B11C] set but the worker asleep, and E64 (0x7886E64) never
         * gets SetEvent -> the main thread's worker pump 0x67CA80 spins.
         * Re-signalling the work event lets the worker drain and set E64. */
        if (getenv("OL_IFS_REWAKE")) {
            /* Experimental.  Observed: when the IFS worker is busy inside the
             * renderer completion chain it does not return to the wait, so
             * re-signalling [0x7886B9C] does not drain the queued batch.
             * Only poke when there is actually queued work ([0x239B11C]). */
            uint32_t b11c = *(volatile uint32_t *)(uintptr_t)0x0239B11Cu;
            if (b11c) {
                uint32_t w = *(volatile uint32_t *)(uintptr_t)0x07886B9Cu;
                static int re_n = 0;
                if (re_n++ < 20) {
                    char line[128], d[12];
                    int k = 0, i;
                    const char *q = "[rewake] n=";
                    while (*q) line[k++] = *q++;
                    wdec((uint32_t)re_n, d); for (i = 0; d[i]; ++i) line[k++] = d[i];
                    q = " b11c="; while (*q) line[k++] = *q++;
                    wdec(b11c, d); for (i = 0; d[i]; ++i) line[k++] = d[i];
                    q = " b9c="; while (*q) line[k++] = *q++;
                    whex(w, d); for (i = 0; d[i]; ++i) line[k++] = d[i];
                    line[k++] = '\r'; line[k++] = '\n';
                    wfile(line, k);
                }
                if (w) SetEvent((HANDLE)(uintptr_t)w);
            }
        }
        if (getenv("OL_WAKE_EVENTS")) {
            HANDLE e;
            e = *(HANDLE volatile *)(uintptr_t)0x07886E64u;
            if (e) SetEvent(e);
            e = *(HANDLE volatile *)(uintptr_t)0x07886E60u;
            if (e) SetEvent(e);
        }
        /* Asset-pool diagnostics (opt-in): the "12000 material" abort is a
         * type-5 free-list pop returning 0 at 0x49C600 (called from
         * 0x49C620, error at 0x49C67A).  Sample the pool head, the active
         * type-5 count and the material name-hash count so we can tell
         * whether the engine rebuilt the 12000-node pool at 0x4FD04F and
         * how fast it drains.  0x26DF7F8 = type-5 pool base; 0x1CDF438 =
         * the secondary 0x68 pool; 0x1E2ACF8[5] = active materials;
         * 0x10C0204 = material hash registrations. */
        if (getenv("OL_POOLDBG")) {
            static uint32_t pt = 0, pn = 0;
            if ((pt++ % 250u) == 0 && pn < 60) {
                char line[256], h[12], d[12];
                int k = 0, i;
                const char *q;
                ++pn;
                q = "[pool] t="; while (*q) line[k++] = *q++;
                wdec(pt, d); for (i = 0; d[i]; ++i) line[k++] = d[i];
                q = " mat_head="; while (*q) line[k++] = *q++;
                whex(*(volatile uint32_t *)(uintptr_t)0x026DF7F8u, h);
                for (i = 0; h[i]; ++i) line[k++] = h[i];
                q = " mat_cnt="; while (*q) line[k++] = *q++;
                wdec(*(volatile uint32_t *)(uintptr_t)0x01E2AD0Cu, d);
                for (i = 0; d[i]; ++i) line[k++] = d[i];
                q = " pool2="; while (*q) line[k++] = *q++;
                whex(*(volatile uint32_t *)(uintptr_t)0x01CDF438u, h);
                for (i = 0; h[i]; ++i) line[k++] = h[i];
                q = " hashcnt="; while (*q) line[k++] = *q++;
                wdec(*(volatile uint32_t *)(uintptr_t)0x010C0204u, d);
                for (i = 0; d[i]; ++i) line[k++] = d[i];
                q = " rdone="; while (*q) line[k++] = *q++;
                whex(*(volatile uint32_t *)(uintptr_t)0x07886BC4u, h);
                for (i = 0; h[i]; ++i) line[k++] = h[i];
                q = " rend="; while (*q) line[k++] = *q++;
                whex(*(volatile uint32_t *)(uintptr_t)0x011C4700u, h);
                for (i = 0; h[i]; ++i) line[k++] = h[i];
                q = " cmdA="; while (*q) line[k++] = *q++;
                whex(*(volatile uint32_t *)(uintptr_t)0x010BA304u, h);
                for (i = 0; h[i]; ++i) line[k++] = h[i];
                q = " cmdB="; while (*q) line[k++] = *q++;
                whex(*(volatile uint32_t *)(uintptr_t)0x010BA30Cu, h);
                for (i = 0; h[i]; ++i) line[k++] = h[i];
                q = " ee8="; while (*q) line[k++] = *q++;
                whex(*(volatile uint8_t *)(uintptr_t)0x011C0EE8u, h);
                for (i = 0; h[i]; ++i) line[k++] = h[i];
                q = " eec="; while (*q) line[k++] = *q++;
                whex(*(volatile uint32_t *)(uintptr_t)0x011C0EECu, h);
                for (i = 0; h[i]; ++i) line[k++] = h[i];
                line[k++] = '\r'; line[k++] = '\n';
                wfile(line, k);
            }
        }
        /* Host-driven server loop (OL_SVDRIVE): once Com_Init has returned
         * and the SV gates are set, spawn the map through SV_Map and then
         * tick SV_RunFrame at ~64 Hz from this thread. */
        if (g_svdrive_ready) {
            /* This thread is the substituted render thread (created without
             * the engine trampoline), so it has no engine TLS object; world
             * load traces dereference fs:[0x2c]->slot0.  Copy the main
             * thread's object into this thread's slot. */
            /* Give this thread the main thread's engine TLS object so the
             * world-load trace path (0x6693A1 reads fs:[0x2c]->slot0->+0x10)
             * works here; the earlier 0x483398 failure was the material stub,
             * not the TLS copy. */
            if (g_tlsraw) ol_tls_restore();
            static int sphase = 0;
            static uint32_t stick = 0;
            if (!getenv("OL_SV_MAIN")) {
                if (sphase == 0) { sphase = 2; ol_sv_map_main(); }
            }
            if ((getenv("OL_SV_MAIN") ? (g_svmain_done != 0) : (sphase != 0)) &&
                (++stick % 16u) == 0) {
                static int fn = 0;
                if (g_live_on) g_live_req = 1;   /* one live cmd per SV tick */
                if (getenv("OL_FAKE_DRIVE")) {
                    /* Host-side input test: vary the no-cmd slot transform
                     * inputs; 0x61FAD0 copies them to gentity+0x30/+0x34/+0x38
                     * as VIEW ANGLES in degrees (pitch forced 0, +0x34<-slot+4,
                     * +0x38<-slot+8; scaled by pi/180 at 0x7679D0).  These
                     * fields are not an origin. */
                    float dx = (float)(fn + 1) * 8.0f;
                    float dy = (float)(fn + 1) * 16.0f;
                    uint32_t ux, uy;
                    memcpy(&ux, &dx, 4); memcpy(&uy, &dy, 4);
                    ol_poke32(0x0C77ACC4u + 0x04u, ux);
                    ol_poke32(0x0C77ACC4u + 0x08u, uy);
                }
                if (getenv("OL_FAKE_PULSE"))
                    ol_poke32(0x0C77ACC4u + 0x24u, 0x00000100u);   /* +0x25=1 */
                ((void (__cdecl *)(void))(uintptr_t)0x00617750u)();
                if (getenv("OL_FAKE_PULSE"))
                    ol_poke32(0x0C77ACC4u + 0x24u, 0);              /* inactive */
                if (fn++ < 5) {
                    printf("[svdrive] host: SV_RunFrame #%d\n", fn);
                    fflush(stdout);
                } else if ((fn % 4) == 0 && fn < 80) {
                    /* Prove whether the tick advances: frame ms + entity 1
                     * origin (gentity = hunk[0x82C3B60]^0x2168F672 +
                     * (entnum-1)*0x270; origin at +0x30..+0x38). */
                    uint32_t cnt = *(volatile uint32_t *)(uintptr_t)0x082E13A4u;
                    uint32_t idx = *(volatile uint32_t *)(uintptr_t)0x082C3B60u;
                    uint32_t base = 0;
                    if (idx < 8u)
                        base = (*(volatile uint32_t *)(uintptr_t)(0x01C1D188u + idx * 4u)) ^ 0x2168F672u;
                    if (!ol_ptr_readable(base, 0x40)) base = 0;
                    printf("[svtick] n=%d ms=%u sv8=%d cnt=%u think=%u base=%08X ang=(%.1f %.1f %.1f)\n",
                           fn, *(volatile uint32_t *)(uintptr_t)0x0C77BAE4u,
                           *(volatile int *)(uintptr_t)0x0C7341E0u, cnt, g_think_calls, base,
                           base ? *(volatile float *)(uintptr_t)(base + 0x30u) : 0.0f,
                           base ? *(volatile float *)(uintptr_t)(base + 0x34u) : 0.0f,
                           base ? *(volatile float *)(uintptr_t)(base + 0x38u) : 0.0f);
                    fflush(stdout);
                }
                if (fn >= 256 && (fn % 256) == 0) {
                    uint32_t cnt = *(volatile uint32_t *)(uintptr_t)0x082E13A4u;
                    uint32_t idx = *(volatile uint32_t *)(uintptr_t)0x082C3B60u;
                    uint32_t base = 0;
                    if (idx < 8u)
                        base = (*(volatile uint32_t *)(uintptr_t)(0x01C1D188u + idx * 4u)) ^ 0x2168F672u;
                    if (!ol_ptr_readable(base, 0x40)) base = 0;
                    printf("[svrun] frames=%d ms=%u sv8=%d cnt=%u think=%u ang=(%.1f %.1f %.1f)\n",
                           fn, *(volatile uint32_t *)(uintptr_t)0x0C77BAE4u,
                           *(volatile int *)(uintptr_t)0x0C7341E0u, cnt, g_think_calls,
                           base ? *(volatile float *)(uintptr_t)(base + 0x30u) : 0.0f,
                           base ? *(volatile float *)(uintptr_t)(base + 0x34u) : 0.0f,
                           base ? *(volatile float *)(uintptr_t)(base + 0x38u) : 0.0f);
                    fflush(stdout);
                }
            }
        }
        Sleep(1);
    }
    return 0;
}

static HANDLE WINAPI ct_hook(LPSECURITY_ATTRIBUTES sa, SIZE_T stack, LPTHREAD_START_ROUTINE fn,
                             LPVOID param, DWORD flags, LPDWORD tid)
{
    uint32_t f = (uint32_t)(uintptr_t)fn;
    uint32_t body = f;
    char line[160], h[12];
    int n = 0;
    const char *q = "[createthread] body=";

    /* Every engine thread starts at the common trampoline 0x67C690, which
     * dispatches through kThreadBody[param] (0x7887048 + param*4). */
    if (f == 0x0067C690u) {
        uint32_t idx = (uint32_t)(uintptr_t)param;
        body = *(volatile uint32_t *)(uintptr_t)(0x07887048u + idx * 4);
    }
    /* record for the sampler */
    if (g_tid_count < MAX_TRACKED) {
        int slot = g_tid_count++;
        g_body[slot] = body;
    }
    whex(f, h);
    while (*q) line[n++] = *q++;
    for (int i = 0; h[i]; ++i) line[n++] = h[i];
    q = " real="; while (*q) line[n++] = *q++;
    whex(body, h);
    for (int i = 0; h[i]; ++i) line[n++] = h[i];

    /* Threads a dedicated server must not run.  Only the render thread
     * qualifies: it owns the D3D device, which a dedicated server never
     * creates, and letting it run either blocks or raises fatal dialogs.
     *   0xBE23F0  render thread: owns the D3D device
     * 0x49F2E0 must NOT be idled -- it is the IFS async-I/O worker (created
     * at 0x67C844 with its body stored at 0x7887074).  It is the only thread
     * that calls the real file loader (0x499560) and signals the I/O event
     * 0x7887040 that the main thread waits on at 0x49D116.  Idling it makes
     * every file open (default_mp.cfg is the first) spin forever. */
    if (body == 0x00BE23F0u && !getenv("OL_KEEPRENDER")) {
        q = " -> idle (render)";
        while (*q) line[n++] = *q++;
        line[n++] = '\r'; line[n++] = '\n';
        wfile(line, n);
        return g_real_ct ? g_real_ct(sa, stack, idle_thread_body, NULL, flags, tid) : NULL;
    }
    line[n++] = '\r'; line[n++] = '\n';
    wfile(line, n);
    {
        HANDLE h = g_real_ct ? g_real_ct(sa, stack, fn, param, flags, tid) : NULL;
        if (h && g_tid_count > 0 && g_tid_count <= MAX_TRACKED) {
            g_tid[g_tid_count - 1] = (tid && *tid) ? *tid : GetThreadId(h);
        }
        if (h && body == 0x0049F2E0u) g_zone_worker = h;
        return h;
    }
}

/* Zone path prefix is patched in ol_boot.c (ol_engine_flatten_zone_prefix):
 * it installs a shim at 0x77B3B0 that returns "" (main\) or, with
 * OL_IIPS_CACHE=1, "zcache\" for maps extracted from IIPS .ifs. */

/* __report_gsfailure entry 0xC48370.  The CRT calls it from the epilogue of
 * any function whose /GS stack cookie no longer matches, i.e. from the
 * function whose frame was smashed.  It builds an EXCEPTION_RECORD for
 * STATUS_STACK_BUFFER_OVERRUN (0xC0000409) and then calls
 * TerminateProcess(GetCurrentProcess(), 0xC0000409) through the KERNEL32 slot
 * 0xCA82DC -- a slot the IAT table does not carry, so in this process it holds
 * a stale dump-time address and the termination itself faults.  Log the
 * return address (the epilogue of the offending function) and the frame chain
 * before replaying the original prologue. */
static void gs_log(uint32_t ra, uint32_t ebp, uint32_t esp)
{
    char line[256], h[12];
    int n = 0, i;
    const char *q;
    uint32_t caller = 0, caller2 = 0, next = 0;
    if (ebp > 0x10000u && ebp < 0x7FFE0000u) {
        __try {
            caller = *(uint32_t *)(uintptr_t)(ebp + 4);
            next = *(uint32_t *)(uintptr_t)ebp;
        } __except (EXCEPTION_EXECUTE_HANDLER) { caller = 0; next = 0; }
    }
    if (next > 0x10000u && next < 0x7FFE0000u) {
        __try { caller2 = *(uint32_t *)(uintptr_t)(next + 4); }
        __except (EXCEPTION_EXECUTE_HANDLER) { caller2 = 0; }
    }
    q = "[gsfail] ra="; while (*q) line[n++] = *q++;
    whex(ra, h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    q = " rva="; while (*q) line[n++] = *q++;
    whex(ra - 0x400000u, h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    q = " ebp="; while (*q) line[n++] = *q++;
    whex(ebp, h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    q = " caller="; while (*q) line[n++] = *q++;
    whex(caller, h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    q = " caller2="; while (*q) line[n++] = *q++;
    whex(caller2, h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    q = " esp="; while (*q) line[n++] = *q++;
    whex(esp, h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    q = " tid="; while (*q) line[n++] = *q++;
    whex((uint32_t)GetCurrentThreadId(), h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    line[n++] = '\r'; line[n++] = '\n';
    wfile(line, n);
    /* Cookie arithmetic: [ebp-4] must equal [0xE3F240] ^ ebp.  Logging both
     * sides separates a clobbered frame from a changed global. */
    __try {
        uint32_t g = *(volatile uint32_t *)(uintptr_t)0x00E3F240u;
        uint32_t saved = 0, expect = g ^ ebp, buf0 = 0;
        int z = 0;
        const char *q2;
        if (ebp > 0x10000u) {
            saved = *(uint32_t *)(uintptr_t)(ebp - 4);
            buf0 = *(uint32_t *)(uintptr_t)(ebp - 0x410);
        }
        q2 = "[gsfail2] global="; while (*q2) line[z++] = *q2++;
        whex(g, h); for (i = 0; h[i]; ++i) line[z++] = h[i];
        q2 = " saved="; while (*q2) line[z++] = *q2++;
        whex(saved, h); for (i = 0; h[i]; ++i) line[z++] = h[i];
        q2 = " expect="; while (*q2) line[z++] = *q2++;
        whex(expect, h); for (i = 0; h[i]; ++i) line[z++] = h[i];
        q2 = " match="; while (*q2) line[z++] = *q2++;
        line[z++] = (saved == expect) ? '1' : '0';
        line[z++] = '\r'; line[z++] = '\n';
        wfile(line, z);
        (void)buf0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { (void)0; }
}

static void install_gs_hook(void)
{
    uint8_t *p = (uint8_t *)(uintptr_t)0x00C48370u;
    uint8_t *s;
    DWORD old = 0;
    int k = 0;
    int32_t rel;
    if (!(p[0] == 0x8B && p[1] == 0xFF && p[2] == 0x55 && p[3] == 0x8B && p[4] == 0xEC)) {
        printf("[probe] gs hook: unexpected bytes\n");
        return;
    }
    s = (uint8_t *)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!s) return;
    s[k++] = 0x60;                                   /* pushad */
    s[k++] = 0x54;                                   /* push esp */
    s[k++] = 0x55;                                   /* push ebp */
    s[k++] = 0xFF; s[k++] = 0x74; s[k++] = 0x24; s[k++] = 0x28; /* push [esp+40] */
    s[k++] = 0xE8;
    rel = (int32_t)((uintptr_t)&gs_log - (uintptr_t)(s + k + 4));
    *(int32_t *)(s + k) = rel; k += 4;
    s[k++] = 0x83; s[k++] = 0xC4; s[k++] = 0x0C;     /* add esp, 12 */
    s[k++] = 0x61;                                   /* popad */
    s[k++] = 0x8B; s[k++] = 0xFF;                    /* mov edi, edi */
    s[k++] = 0x55;                                   /* push ebp */
    s[k++] = 0x8B; s[k++] = 0xEC;                    /* mov ebp, esp */
    s[k++] = 0xE9;
    rel = (int32_t)(0x00C48375u - (uintptr_t)(s + k + 4));
    *(int32_t *)(s + k) = rel; k += 4;
    if (!VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &old)) return;
    p[0] = 0xE9;
    rel = (int32_t)((uintptr_t)s - (uintptr_t)(p + 5));
    *(int32_t *)(p + 1) = rel;
    VirtualProtect(p, 5, old, &old);
    printf("[probe] gs-failure hook installed\n");
}

/* Entry-side cookie trace for the Com_Init command-line wrapper 0x4F8B20.
 * Its prologue stores (__security_cookie ^ ebp) at [ebp-4] and its epilogue
 * re-checks it after Com_Init's body has run.  Logging the global and the
 * stored word right after the store shows whether the frame was clobbered or
 * the global changed underneath it. */
static void gs_entry_log(uint32_t ebp, uint32_t stored, uint32_t global)
{
    char line[160], h[12];
    int n = 0, i;
    const char *q = "[gsentry] ebp=";
    whex(ebp, h); while (*q) line[n++] = *q++;
    for (i = 0; h[i]; ++i) line[n++] = h[i];
    q = " global="; while (*q) line[n++] = *q++;
    whex(global, h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    q = " tid="; while (*q) line[n++] = *q++;
    whex((uint32_t)GetCurrentThreadId(), h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    q = " stored="; while (*q) line[n++] = *q++;
    whex(stored, h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    q = " ra="; while (*q) line[n++] = *q++;
    whex(*(uint32_t *)(uintptr_t)(ebp + 4), h);
    for (i = 0; h[i]; ++i) line[n++] = h[i];
    q = " expect="; while (*q) line[n++] = *q++;
    whex(global ^ ebp, h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    line[n++] = '\r'; line[n++] = '\n';
    wfile(line, n);
    /* What the command loop is about to walk: count + the first four names. */
    {
        uint32_t cnt = *(volatile uint32_t *)(uintptr_t)0x033E9990u;
        int z = 0;
        const char *q2 = "[gsentry2] count=";
        while (*q2) line[z++] = *q2++;
        wdec(cnt, h); for (i = 0; h[i]; ++i) line[z++] = h[i];
        for (i = 0; i < 4 && (uint32_t)i < cnt; ++i) {
            uint32_t sp = *(volatile uint32_t *)(uintptr_t)(0x0337EAC8u + (uint32_t)i * 4);
            int k;
            line[z++] = ' ';
            line[z++] = '[';
            if (sp && ol_ptr_readable(sp, 1)) {
                for (k = 0; k < 20; ++k) {
                    char c = *(const char *)(uintptr_t)(sp + (uint32_t)k);
                    if (!c) break;
                    line[z++] = (c >= 32 && c < 127) ? c : '.';
                }
            }
            line[z++] = ']';
        }
        line[z++] = '\r'; line[z++] = '\n';
        wfile(line, z);
    }
}

static void install_gs_entry_hook(void)
{
    /* 0x4F8B33: 64 A1 2C 00 00 00   mov eax, fs:[0x2c]  (6 bytes, after the
     * cookie store at 0x4F8B30). */
    uint8_t *p = (uint8_t *)(uintptr_t)0x004F8B33u;
    uint8_t *s;
    DWORD old = 0;
    int k = 0;
    int32_t rel;
    if (!(p[0] == 0x64 && p[1] == 0xA1 && p[2] == 0x2C && p[3] == 0 &&
          p[4] == 0 && p[5] == 0)) {
        printf("[probe] gs entry hook: unexpected bytes\n");
        return;
    }
    s = (uint8_t *)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!s) return;
    s[k++] = 0x60;                                   /* pushad */
    s[k++] = 0xFF; s[k++] = 0x35;                    /* push [0xE3F240] */
    *(uint32_t *)(s + k) = 0x00E3F240u; k += 4;
    s[k++] = 0xFF; s[k++] = 0x75; s[k++] = 0xFC;     /* push [ebp-4] */
    s[k++] = 0x55;                                   /* push ebp */
    s[k++] = 0xE8;
    rel = (int32_t)((uintptr_t)&gs_entry_log - (uintptr_t)(s + k + 4));
    *(int32_t *)(s + k) = rel; k += 4;
    s[k++] = 0x83; s[k++] = 0xC4; s[k++] = 0x0C;     /* add esp, 12 */
    s[k++] = 0x61;                                   /* popad */
    s[k++] = 0x64; s[k++] = 0xA1; s[k++] = 0x2C;
    s[k++] = 0x00; s[k++] = 0x00; s[k++] = 0x00;     /* mov eax, fs:[0x2c] */
    s[k++] = 0xE9;
    rel = (int32_t)(0x004F8B39u - (uintptr_t)(s + k + 4));
    *(int32_t *)(s + k) = rel; k += 4;
    if (!VirtualProtect(p, 6, PAGE_EXECUTE_READWRITE, &old)) return;
    p[0] = 0xE9;
    rel = (int32_t)((uintptr_t)s - (uintptr_t)(p + 5));
    *(int32_t *)(p + 1) = rel;
    p[5] = 0x90;
    VirtualProtect(p, 6, old, &old);
    printf("[probe] gs-entry hook installed\n");
}

static void install_ct_hook(void)
{
    DWORD old = 0;
    if (!VirtualProtect((LPVOID)(uintptr_t)0x00CA8000u, 0x800, PAGE_READWRITE, &old)) return;
    g_real_ct = (HANDLE (WINAPI *)(LPSECURITY_ATTRIBUTES, SIZE_T, LPTHREAD_START_ROUTINE, LPVOID, DWORD, LPDWORD))(uintptr_t)
                *(volatile uint32_t *)(uintptr_t)SLOT_CTHREAD;
    if (g_real_ct) *(volatile uint32_t *)(uintptr_t)SLOT_CTHREAD = (uint32_t)(uintptr_t)&ct_hook;
    VirtualProtect((LPVOID)(uintptr_t)0x00CA8000u, 0x800, old, &old);
    printf("[probe] CreateThread hook=%d\n", g_real_ct != 0);
}

/* VirtualAlloc hook: the TP3 runtime executes generated code from buffers it
 * allocates.  Give every committed allocation execute rights and log it. */
#define SLOT_VALLOC 0x00CA8204u
static LPVOID (WINAPI *g_real_va)(LPVOID, SIZE_T, DWORD, DWORD);

static LPVOID WINAPI va_hook(LPVOID addr, SIZE_T size, DWORD type, DWORD protect)
{
    LPVOID r;
    DWORD p = protect;
    SIZE_T req_size = size;
    char line[192], h[12];
    int n = 0;
    const char *q;
    /* com_memory (0x767FB0) reserves each object's exact size, e.g. 0xC000,
     * leaving the tail of the 64 KB allocation granule MEM_FREE.  A later
     * renderer write that overruns the object (observed: DXT decode writing
     * at base+0xCA00) then lands in that free tail, and neither the engine
     * nor the VEH backing path can commit it: an explicit MEM_RESERVE must
     * be 64 KB aligned, so a 4 KB MEM_COMMIT in a non-reserved tail returns
     * ERROR_INVALID_ADDRESS.  Reserve the whole granule instead (only for
     * engine base-0 reservations, so the returned address is unchanged);
     * the fault handler can then commit the tail page on demand. */
    if ((type & MEM_RESERVE) && !(type & MEM_COMMIT) &&
        addr == 0 && size < 0x10000)
        size = 0x10000;
    /* The TP3 runtime executes code out of buffers it allocates, but the page
     * protection argument is a small enum, not a bitmask: OR-ing PAGE_EXECUTE
     * (0x10) onto PAGE_READWRITE (0x04) yields 0x14, an invalid value, and
     * VirtualAlloc then fails with ERROR_INVALID_PARAMETER.  Map the value
     * explicitly instead. */
    if (type & MEM_COMMIT) {
        switch (p & 0xFFu) {
        case PAGE_READWRITE:        p = PAGE_EXECUTE_READWRITE; break;
        case PAGE_READONLY:         p = PAGE_EXECUTE_READ;      break;
        case PAGE_WRITECOPY:        p = PAGE_EXECUTE_WRITECOPY; break;
        default: break;             /* already executable, or PAGE_NOACCESS */
        }
    }
    r = g_real_va ? g_real_va(addr, size, type, p) : 0;
    q = "[valloc] site="; while (*q) line[n++] = *q++;
    whex((uint32_t)(uintptr_t)_ReturnAddress(), h);
    for (int i = 0; h[i]; ++i) line[n++] = h[i];
    q = " req="; while (*q) line[n++] = *q++;
    whex((uint32_t)(uintptr_t)addr, h);
    for (int i = 0; h[i]; ++i) line[n++] = h[i];
    q = " size="; while (*q) line[n++] = *q++;
    whex((uint32_t)size, h);
    for (int i = 0; h[i]; ++i) line[n++] = h[i];
    q = " prot="; while (*q) line[n++] = *q++;
    whex(protect, h);
    for (int i = 0; h[i]; ++i) line[n++] = h[i];
    q = " got="; while (*q) line[n++] = *q++;
    whex((uint32_t)(uintptr_t)r, h);
    for (int i = 0; h[i]; ++i) line[n++] = h[i];
    line[n++] = '\r'; line[n++] = '\n';
    wfile(line, n);
    return r;
}

static void install_va_hook(void)
{
    DWORD old = 0;
    if (!VirtualProtect((LPVOID)(uintptr_t)0x00CA8000u, 0x800, PAGE_READWRITE, &old)) return;
    g_real_va = (LPVOID (WINAPI *)(LPVOID, SIZE_T, DWORD, DWORD))(uintptr_t)
                *(volatile uint32_t *)(uintptr_t)SLOT_VALLOC;
    if (g_real_va) *(volatile uint32_t *)(uintptr_t)SLOT_VALLOC = (uint32_t)(uintptr_t)&va_hook;
    VirtualProtect((LPVOID)(uintptr_t)0x00CA8000u, 0x800, old, &old);
    printf("[probe] VirtualAlloc hook=%d\n", g_real_va != 0);
}

static void install_wnd_hooks(void)
{
    DWORD old = 0;
    if (!VirtualProtect((LPVOID)(uintptr_t)0x00CA8000u, 0x800, PAGE_READWRITE, &old)) return;
    g_real_rcA   = (ATOM (WINAPI *)(const WNDCLASSA *))(uintptr_t)*(volatile uint32_t *)(uintptr_t)SLOT_RC_A;
    g_real_rcExA = (ATOM (WINAPI *)(const WNDCLASSEXA *))(uintptr_t)*(volatile uint32_t *)(uintptr_t)SLOT_RC_EX_A;
    g_real_cwExA = (HWND (WINAPI *)(DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID))(uintptr_t)*(volatile uint32_t *)(uintptr_t)SLOT_CW_EX_A;
    if (g_real_rcA)   *(volatile uint32_t *)(uintptr_t)SLOT_RC_A = (uint32_t)(uintptr_t)&rcA_hook;
    if (g_real_rcExA) *(volatile uint32_t *)(uintptr_t)SLOT_RC_EX_A = (uint32_t)(uintptr_t)&rcExA_hook;
    if (g_real_cwExA) *(volatile uint32_t *)(uintptr_t)SLOT_CW_EX_A = (uint32_t)(uintptr_t)&cwExA_hook;
    g_real_ntShow = (BOOL (WINAPI *)(HWND, int))(uintptr_t)*(volatile uint32_t *)(uintptr_t)SLOT_NT_SHOWWND;
    g_real_ntPos  = (BOOL (WINAPI *)(HWND, HWND, int, int, int, int, UINT))(uintptr_t)*(volatile uint32_t *)(uintptr_t)SLOT_NT_SETWNDPOS;
    g_real_chgDispA = (LONG (WINAPI *)(void *, DWORD))(uintptr_t)*(volatile uint32_t *)(uintptr_t)SLOT_CHGDISP_A;
    g_real_setWndLongA = (LONG (WINAPI *)(HWND, int, LONG))(uintptr_t)*(volatile uint32_t *)(uintptr_t)SLOT_SETWNDLONG_A;
    g_real_getMsgA = (BOOL (WINAPI *)(LPMSG, HWND, UINT, UINT))(uintptr_t)*(volatile uint32_t *)(uintptr_t)SLOT_GETMSG_A;
    g_real_resetEvent = (BOOL (WINAPI *)(HANDLE))(uintptr_t)*(volatile uint32_t *)(uintptr_t)SLOT_RESETEVENT;
    g_real_setEvent = (BOOL (WINAPI *)(HANDLE))(uintptr_t)*(volatile uint32_t *)(uintptr_t)SLOT_SETEVENT;
    g_real_waitSingle = (DWORD (WINAPI *)(HANDLE, DWORD))(uintptr_t)*(volatile uint32_t *)(uintptr_t)SLOT_WAITSINGLE;
    g_real_createEventA = (HANDLE (WINAPI *)(LPSECURITY_ATTRIBUTES, BOOL, BOOL, LPCSTR))(uintptr_t)*(volatile uint32_t *)(uintptr_t)SLOT_CREATEEVENT;
    g_real_sleepEx = (DWORD (WINAPI *)(DWORD, BOOL))(uintptr_t)*(volatile uint32_t *)(uintptr_t)SLOT_SLEEPEX;
    g_real_readFileEx = (BOOL (WINAPI *)(HANDLE, LPVOID, DWORD, LPOVERLAPPED, LPOVERLAPPED_COMPLETION_ROUTINE))(uintptr_t)*(volatile uint32_t *)(uintptr_t)SLOT_READFILEEX;
    if (g_real_ntShow) *(volatile uint32_t *)(uintptr_t)SLOT_NT_SHOWWND = (uint32_t)(uintptr_t)&ntShow_hook;
    if (g_real_ntPos)  *(volatile uint32_t *)(uintptr_t)SLOT_NT_SETWNDPOS = (uint32_t)(uintptr_t)&ntPos_hook;
    if (g_real_chgDispA) *(volatile uint32_t *)(uintptr_t)SLOT_CHGDISP_A = (uint32_t)(uintptr_t)&chgDispA_hook;
    if (g_real_setWndLongA) *(volatile uint32_t *)(uintptr_t)SLOT_SETWNDLONG_A = (uint32_t)(uintptr_t)&setWndLongA_hook;
    if (g_real_getMsgA) *(volatile uint32_t *)(uintptr_t)SLOT_GETMSG_A = (uint32_t)(uintptr_t)&getMsgA_hook;
    if (g_real_resetEvent) *(volatile uint32_t *)(uintptr_t)SLOT_RESETEVENT = (uint32_t)(uintptr_t)&resetEvent_hook;
    if (g_real_setEvent) *(volatile uint32_t *)(uintptr_t)SLOT_SETEVENT = (uint32_t)(uintptr_t)&setEvent_hook;
    /* Heavy I/O / wait tracing is opt-in: it calls extra APIs inside the hooks
     * (GetFinalPathNameByHandleA, WaitForSingleObject probes) and can perturb
     * the very timing it is meant to observe.  Enable with OL_EVTRACE=1. */
    if (getenv("OL_EVTRACE")) {
        if (g_real_waitSingle) *(volatile uint32_t *)(uintptr_t)SLOT_WAITSINGLE = (uint32_t)(uintptr_t)&waitSingle_hook;
        if (g_real_createEventA) *(volatile uint32_t *)(uintptr_t)SLOT_CREATEEVENT = (uint32_t)(uintptr_t)&createEventA_hook;
        if (g_real_sleepEx) *(volatile uint32_t *)(uintptr_t)SLOT_SLEEPEX = (uint32_t)(uintptr_t)&sleepEx_hook;
        if (g_real_readFileEx) *(volatile uint32_t *)(uintptr_t)SLOT_READFILEEX = (uint32_t)(uintptr_t)&readFileEx_hook;
    }
    VirtualProtect((LPVOID)(uintptr_t)0x00CA8000u, 0x800, old, &old);
    printf("[probe] wnd hooks: rcA=%d rcExA=%d cwExA=%d ntShow=%d ntPos=%d chgDisp=%d setLong=%d getMsg=%d reset=%d set=%d wait=%d\n",
           g_real_rcA != 0, g_real_rcExA != 0, g_real_cwExA != 0,
           g_real_ntShow != 0, g_real_ntPos != 0,
           g_real_chgDispA != 0, g_real_setWndLongA != 0, g_real_getMsgA != 0,
           g_real_resetEvent != 0, g_real_setEvent != 0, g_real_waitSingle != 0);
}

/* Byte patches: RVA, offset, value.  The TCLS launch-provenance gate at
 * WinMain+0x31 is `cmp [0xE1F80C0],0xB7; jne ok`; force the jump. */
typedef struct OlBytePatch { uint32_t rva; uint8_t off; uint8_t val; } OlBytePatch;
static const OlBytePatch kBytePatches[] = {
    { 0x0037EE71u, 0, 0xEB },   /* 75 2D -> EB 2D : always take the success path */
    /* 0x66A8C9: `test eax,eax; je 0x66A8E2`.  The wait at 0x66A8C3 is on the
     * file-I/O completion event, which never fires once the IFS tables are
     * empty; turning the conditional into an unconditional jump makes the
     * reader take its synchronous-completion path instead of reporting 1161. */
    { 0x0026A8CBu, 0, 0xEB },   /* 74 15 -> EB 15 */
    /* 0x4F6A2C: `test eax,eax; jg 0x4F6A44`.  0x4F5120 loads fileSysCheck.cfg,
     * the client's file-integrity manifest; a dedicated server has no use for
     * it and the file is not present, so the failure branch pops the fatal
     * "client data incomplete" box.  Always take the success path -- this keeps
     * every push/pop intact, unlike jumping over the block. */
    { 0x000F6A2Eu, 0, 0xEB },   /* 7F 14 -> EB 14 */
    /* 0xC202CF: inside Image_LoadFromFileWithExts (0xC20270).  When a loose
     * images/<name>.iwi file is absent in headless mode, skip the fatal
     * Com_Error(0, "WIN_FILE_NOT_FOUND") at 0xC202DB and jump to 0xC202E3
     * (`pop ebx; xor al,al; ...; ret`) so the caller takes its fallback path. */
    { 0x008202CFu, 0, 0xEB },   /* jmp 0xC202E3 */
    { 0x008202CFu, 1, 0x12 },
    /* 0xBE7572: `test al,al; jne 0xBE7596` inside Image_LoadGfxImage (0xBE7470).
     * When 0xC204B0 returns 0 because an .iwi is absent, skip the fatal
     * Com_Error(2, "490 %s", name) at 0xBE758E and fall straight into
     * 0xBE7596 cleanup & return. */
    { 0x007E7572u, 0, 0xEB },   /* 75 22 -> EB 22 */
    /* 0xBF61B7: `test eax,eax; je 0xBF61D3` inside R_SyncRenderThread (0xBF61A0).
     * Because the render thread (0xBE23F0) is idled headless, nothing drains
     * [0x18DC2B4], so the DB worker (0x49F2E0) spins here forever and never
     * signals evE64 (0x7886E64).  Take the done branch immediately. */
    { 0x007F61B7u, 0, 0xEB },   /* 74 1A -> EB 1A */
};

static void install_trace_wrappers(uint8_t *null_stubs, unsigned count)
{
    uint8_t *w;
    uint32_t *iat = (uint32_t *)(uintptr_t)IAT_BEGIN;
    unsigned i, wrapped = 0;
    DWORD old = 0;
    if (getenv("OL_NO_TRACE")) { printf("[probe] trace wrappers disabled\n"); return; }
    w = (uint8_t *)VirtualAlloc(NULL, count * STUB_STRIDE,
                                MEM_RESERVE | MEM_COMMIT,
                                PAGE_EXECUTE_READWRITE);
    if (!w) { printf("[probe] trace alloc failed\n"); return; }
    g_wrap_page = w;
    printf("[probe] wrapper page=%p (%u stubs)\n", (void *)w, count);
    if (!VirtualProtect((LPVOID)(uintptr_t)IAT_BEGIN, IAT_END - IAT_BEGIN,
                        PAGE_READWRITE, &old)) return;
    for (i = 0; i < count; ++i) {
        uint8_t *s = w + i * STUB_STRIDE;
        uint32_t real = iat[i];
        uint32_t va = IAT_BEGIN + i * 4;
        int32_t rel;
        if (!real) continue;
        if (real >= (uint32_t)(uintptr_t)null_stubs &&
            real <  (uint32_t)(uintptr_t)null_stubs + count * STUB_STRIDE) continue; /* unknown stub */
        if (va == 0x00CA8210u || va == 0x00CA8318u ||
            va == SLOT_MBOX_A || va == SLOT_MBOX_W || va == 0x00CA82F0u ||
            va == SLOT_RC_A || va == SLOT_RC_EX_A || va == SLOT_CW_EX_A ||
            va == SLOT_VALLOC || va == SLOT_CTHREAD || va == SLOT_RAISE ||
            va == 0x00CA819Cu || va == 0x00CA8190u ||
            va == 0x00CA84C8u) continue;   /* timeGetTime: called from the
                                            * timing path before wrappers are
                                            * settled; trace it by counter
                                            * instead of by trampoline */
        s[0] = 0x68; *(uint32_t *)(s + 1) = i;          /* push idx */
        s[5] = 0xE8; rel = (int32_t)((uintptr_t)&ol_probe_log - (uintptr_t)(s + 10));
        *(int32_t *)(s + 6) = rel;                       /* call ol_probe_log */
        s[10] = 0x83; s[11] = 0xC4; s[12] = 0x04;        /* add esp,4 */
        s[13] = 0xFF; s[14] = 0x25;                      /* jmp [cell] */
        *(uint32_t *)(s + 15) = (uint32_t)(uintptr_t)(s + 24);
        for (int k = 19; k < 24; ++k) s[k] = 0x90;
        *(uint32_t *)(s + 24) = real;
        iat[i] = (uint32_t)(uintptr_t)s;
        ++wrapped;
    }
    VirtualProtect((LPVOID)(uintptr_t)IAT_BEGIN, IAT_END - IAT_BEGIN, old, &old);
    printf("[probe] trace wrappers: %u bound slots\n", wrapped);
}

static void dump_ring(void)
{
    unsigned k, start;
    char line[96], h1[12], h2[12];
    if (!g_ring_n) return;
    start = (g_ring_n > 64) ? (g_ring_n - 64) : 0;
    for (k = start; k < g_ring_n; ++k) {
        int m = 0;
        const char *p = "[last] slot ";
        while (*p) line[m++] = *p++;
        whex(g_ring_va[k & 63], h1);
        for (int t = 0; h1[t]; ++t) line[m++] = h1[t];
        p = " site="; while (*p) line[m++] = *p++;
        whex(g_ring_site[k & 63], h2);
        for (int t = 0; h2[t]; ++t) line[m++] = h2[t];
        line[m++] = '\r'; line[m++] = '\n';
        wfile(line, m);
    }
}

static void module_name(uint32_t addr, char *out, int cap)
{
    MEMORY_BASIC_INFORMATION mbi;
    WCHAR wbuf[260];
    char nb[260 * 4];
    int n, i;
    out[0] = 0;
    if (!VirtualQuery((LPCVOID)(uintptr_t)addr, &mbi, sizeof(mbi))) return;
    if (!mbi.AllocationBase) return;
    n = GetModuleFileNameW((HMODULE)mbi.AllocationBase, wbuf, 260);
    if (n <= 0) return;
    n = WideCharToMultiByte(65001, 0, wbuf, n, nb, sizeof(nb) - 1, NULL, NULL);
    if (n <= 0) return;
    for (i = 0; i < n && i < cap - 1; ++i) out[i] = nb[i];
    out[i] = 0;
}

static void log_fault_module(uint32_t at)
{
    char nb[600], line[900], h1[12], h2[12];
    int m = 0, n;
    const char *p;
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery((LPCVOID)(uintptr_t)at, &mbi, sizeof(mbi))) return;
    if (!mbi.AllocationBase) return;
    module_name(at, nb, sizeof(nb));
    if (!nb[0]) return;
    whex((uint32_t)(uintptr_t)mbi.AllocationBase, h1);
    whex(at - (uint32_t)(uintptr_t)mbi.AllocationBase, h2);
    p = "[fault] module="; while (*p) line[m++] = *p++;
    for (n = 0; nb[n] && m < 800; ++n) line[m++] = nb[n];
    p = " base="; while (*p) line[m++] = *p++;
    for (n = 0; h1[n]; ++n) line[m++] = h1[n];
    p = " off="; while (*p) line[m++] = *p++;
    for (n = 0; h2[n]; ++n) line[m++] = h2[n];
    line[m++] = '\r'; line[m++] = '\n';
    wfile(line, m);
}

static void dump_modules(void)
{
    typedef BOOL (WINAPI *EPM)(HANDLE, HMODULE *, DWORD, DWORD *);
    HMODULE ps = LoadLibraryW(L"psapi.dll");
    EPM epm;
    HMODULE mods[512];
    DWORD need = 0;
    int n, i;
    char nb[600], line[900], h1[12];
    if (!ps) return;
    epm = (EPM)(void *)GetProcAddress(ps, "EnumProcessModules");
    if (!epm) return;
    if (!epm(GetCurrentProcess(), mods, sizeof(mods), &need)) return;
    n = (int)(need / sizeof(HMODULE));
    if (n > 512) n = 512;
    for (i = 0; i < n; ++i) {
        int m = 0, t;
        const char *p = "[module] base=";
        module_name((uint32_t)(uintptr_t)mods[i], nb, sizeof(nb));
        if (!nb[0]) continue;
        whex((uint32_t)(uintptr_t)mods[i], h1);
        while (*p) line[m++] = *p++;
        for (t = 0; h1[t]; ++t) line[m++] = h1[t];
        p = " name="; while (*p) line[m++] = *p++;
        for (t = 0; nb[t] && m < 850; ++t) line[m++] = nb[t];
        line[m++] = '\r'; line[m++] = '\n';
        wfile(line, m);
    }
}

static void dump_stack_raw(uint32_t esp)
{
    char line[128], h1[12];
    int i, n;
    const char *p;
    if (esp < 0x10000u || esp > 0x7FFE0000u) return;
    __try {
        for (i = 0; i < 96; ++i) {
            uint32_t v = *(uint32_t *)(uintptr_t)(esp + i * 4);
            if (!v) continue;
            n = 0;
            p = "[rawstack] +"; while (*p) line[n++] = *p++;
            line[n++] = (char)('0' + (i * 4 / 100) % 10);
            line[n++] = (char)('0' + (i * 4 / 10) % 10);
            line[n++] = (char)('0' + (i * 4) % 10);
            p = " = "; while (*p) line[n++] = *p++;
            whex(v, h1);
            for (int t = 0; h1[t]; ++t) line[n++] = h1[t];
            line[n++] = '\r'; line[n++] = '\n';
            wfile(line, n);
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { (void)0; }
}

/* Unmapped execute targets (high 16 bits often hold a stale byte from the
 * dumping process while the low 24 bits are a valid engine RVA) need context:
 * which thread, which registers, and which module frames sit on its stack.
 * Print only stack values that resolve to a loaded image so the caller chain
 * is visible in a handful of lines. */
static void dump_fault_frames(EXCEPTION_POINTERS *ep)
{
    char line[320], h[12];
    int n, i;
    const char *q;
    uint32_t esp = 0, tid = (uint32_t)GetCurrentThreadId();
    CONTEXT *c = ep ? ep->ContextRecord : 0;
    if (!c) return;
    esp = (uint32_t)c->Esp;
    n = 0;
    q = "[faultreg] tid="; while (*q) line[n++] = *q++;
    whex(tid, h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    q = " eip="; while (*q) line[n++] = *q++;
    whex((uint32_t)c->Eip, h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    q = " eax="; while (*q) line[n++] = *q++;
    whex((uint32_t)c->Eax, h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    q = " ebx="; while (*q) line[n++] = *q++;
    whex((uint32_t)c->Ebx, h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    q = " ecx="; while (*q) line[n++] = *q++;
    whex((uint32_t)c->Ecx, h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    q = " edx="; while (*q) line[n++] = *q++;
    whex((uint32_t)c->Edx, h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    q = " esi="; while (*q) line[n++] = *q++;
    whex((uint32_t)c->Esi, h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    q = " edi="; while (*q) line[n++] = *q++;
    whex((uint32_t)c->Edi, h); for (i = 0; h[i]; ++i) line[n++] = h[i];
    line[n++] = '\r'; line[n++] = '\n';
    wfile(line, n);
    if (!esp) return;
    __try {
        /* The arguments the faulting callee was handed sit just above ESP. */
        int k;
        for (k = 8; k >= 1; --k) {
            uint32_t va = esp + (uint32_t)(k * 4);
            uint32_t v = *(uint32_t *)(uintptr_t)va;
            char l2[96];
            int z = 0;
            const char *q2 = "[faultarg] -";
            while (*q2) l2[z++] = *q2++;
            l2[z++] = (char)('0' + k / 10);
            l2[z++] = (char)('0' + k % 10);
            q2 = " = "; while (*q2) l2[z++] = *q2++;
            whex(v, h); for (int t = 0; h[t]; ++t) l2[z++] = h[t];
            l2[z++] = '\r'; l2[z++] = '\n';
            wfile(l2, z);
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { (void)0; }
    __try {
        for (i = 0; i < 192; ++i) {
            uint32_t v = *(uint32_t *)(uintptr_t)(esp + i * 4);
            MEMORY_BASIC_INFORMATION mbi;
            char mp[MAX_PATH];
            DWORD ml;
            const char *bn;
            DWORD z;
            if (!v) continue;
            if (!VirtualQuery((LPCVOID)(uintptr_t)v, &mbi, sizeof(mbi))) continue;
            if (mbi.State != MEM_COMMIT || mbi.Type != MEM_IMAGE) continue;
            ml = GetModuleFileNameA((HMODULE)(uintptr_t)mbi.AllocationBase,
                                    mp, MAX_PATH);
            if (!ml) continue;
            bn = mp;
            for (z = 0; z < ml; ++z) if (mp[z] == '\\' || mp[z] == '/') bn = mp + z + 1;
            n = 0;
            q = "[faultmod] +"; while (*q) line[n++] = *q++;
            line[n++] = (char)('0' + (i * 4 / 100) % 10);
            line[n++] = (char)('0' + (i * 4 / 10) % 10);
            line[n++] = (char)('0' + (i * 4) % 10);
            q = " = "; while (*q) line[n++] = *q++;
            whex(v, h); for (int t = 0; h[t]; ++t) line[n++] = h[t];
            q = " base="; while (*q) line[n++] = *q++;
            whex((uint32_t)(uintptr_t)mbi.AllocationBase, h);
            for (int t = 0; h[t]; ++t) line[n++] = h[t];
            q = " off="; while (*q) line[n++] = *q++;
            whex(v - (uint32_t)(uintptr_t)mbi.AllocationBase, h);
            for (int t = 0; h[t]; ++t) line[n++] = h[t];
            q = " "; while (*q) line[n++] = *q++;
            for (const char *z2 = bn; *z2 && n < 300; ++z2) line[n++] = *z2;
            line[n++] = '\r'; line[n++] = '\n';
            wfile(line, n);
            if (i > 24) break;   /* first few image frames are enough */
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { (void)0; }
}

/* An execute fault on an unmapped page is a wild jump: the CPU never ran the
 * target, so the frame pointer (often omitted) and the pushed return address
 * are the only way back to the caller.  Walk the whole committed stack above
 * ESP and print every value that lands in engine code (0x401000..0xCA7000) or
 * the host tail (0xEA00000..).  Those are the return addresses of the frames
 * that are still active; the topmost one is the call that jumped. */
static int ol_engine_code(uint32_t v)
{
    return (v >= 0x00401000u && v < 0x00CA7000u) ||
           (v >= 0x0EA00000u && v < 0x0EA99000u);
}

static void dump_fault_scan(uint32_t esp)
{
    char line[200], h[12];
    uint32_t p, end;
    int pages = 0, shown = 0;
    if (!esp) return;
    end = esp + 0x60000u;
    if (end < esp) return;
    for (p = esp & ~0xFFFu; p < end && pages < 96 && shown < 24; p += 0x1000u) {
        MEMORY_BASIC_INFORMATION m;
        uint32_t i, n4;
        if (!VirtualQuery((LPCVOID)(uintptr_t)p, &m, sizeof(m))) break;
        ++pages;
        if (m.State != MEM_COMMIT) continue;
        n4 = (uint32_t)(m.RegionSize < 0x1000 ? m.RegionSize : 0x1000);
        __try {
            for (i = 0; i + 4 <= n4; i += 4) {
                uint32_t va = p + i;
                uint32_t v;
                int n = 0;
                const char *q;
                if (va < esp) continue;
                v = *(uint32_t *)(uintptr_t)va;
                if (!ol_engine_code(v)) continue;
                {
                    /* Stack data is full of UTF-16 text that also looks like an
                     * engine VA; only a page the loader mapped executable can
                     * be a return address. */
                    MEMORY_BASIC_INFORMATION mv;
                    if (!VirtualQuery((LPCVOID)(uintptr_t)v, &mv, sizeof(mv)))
                        continue;
                    if (!(mv.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ |
                                        PAGE_EXECUTE_READWRITE |
                                        PAGE_EXECUTE_WRITECOPY)))
                        continue;
                }
                q = "[faultscan] +"; while (*q) line[n++] = *q++;
                whex(va - esp, h); for (int t = 0; h[t]; ++t) line[n++] = h[t];
                q = " = "; while (*q) line[n++] = *q++;
                whex(v, h); for (int t = 0; h[t]; ++t) line[n++] = h[t];
                q = " rva="; while (*q) line[n++] = *q++;
                whex(v - 0x400000u, h); for (int t = 0; h[t]; ++t) line[n++] = h[t];
                line[n++] = '\r'; line[n++] = '\n';
                wfile(line, n);
                if (++shown >= 24) break;
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { (void)0; }
    }
}

static void dump_fault_live(EXCEPTION_POINTERS *ep)
{
    char line[256], h[12];
    int n, m;
    const char *p;
    uint32_t code, at, info0 = 0, info1 = 0, ebp = 0, esp = 0;

    if (!ep || !ep->ExceptionRecord) return;
    code = (uint32_t)ep->ExceptionRecord->ExceptionCode;
    at = (uint32_t)(uintptr_t)ep->ExceptionRecord->ExceptionAddress;
    if (ep->ExceptionRecord->NumberParameters > 1) {
        info0 = (uint32_t)ep->ExceptionRecord->ExceptionInformation[0];
        info1 = (uint32_t)ep->ExceptionRecord->ExceptionInformation[1];
    }
    if (ep->ContextRecord) {
        ebp = (uint32_t)ep->ContextRecord->Ebp;
        esp = (uint32_t)ep->ContextRecord->Esp;
    }

    whex(code, h);
    m = 0; p = "[fault] code="; while (*p) line[m++] = *p++;
    for (n = 0; h[n]; ++n) line[m++] = h[n];
    p = " at="; while (*p) line[m++] = *p++;
    whex(at, h); for (n = 0; h[n]; ++n) line[m++] = h[n];
    line[m++] = '\r'; line[m++] = '\n';
    wfile(line, m);

    m = 0; p = "[faultinfo] op="; while (*p) line[m++] = *p++;
    whex(info0, h); for (n = 0; h[n]; ++n) line[m++] = h[n];
    p = " access="; while (*p) line[m++] = *p++;
    whex(info1, h); for (n = 0; h[n]; ++n) line[m++] = h[n];
    p = " ebp="; while (*p) line[m++] = *p++;
    whex(ebp, h); for (n = 0; h[n]; ++n) line[m++] = h[n];
    p = " esp="; while (*p) line[m++] = *p++;
    whex(esp, h); for (n = 0; h[n]; ++n) line[m++] = h[n];
    line[m++] = '\r'; line[m++] = '\n';
    wfile(line, m);

    log_fault_module(at);
    dump_stack_raw(esp);
    if (info0 == 8) {
        MEMORY_BASIC_INFORMATION mbf;
        if (!VirtualQuery((LPCVOID)(uintptr_t)at, &mbf, sizeof(mbf)) ||
            mbf.State != MEM_COMMIT) {
            dump_fault_frames(ep);
            dump_fault_scan(esp);
        }
    }
    /* C++ throws have no usable EBP chain (the unwinder rewrote the stack), so
     * also scan the raw stack for values that look like engine code addresses
     * and report the module + offset for each. */
    __try {
        int i;
        for (i = 0; i < 256; ++i) {
            uint32_t v = *(uint32_t *)(uintptr_t)(esp + i * 4);
            if (v < 0x00401000u || v >= 0x0EA59000u) continue;
            {
                char l4[200], h7[12];
                int z = 0;
                const char *p4 = "[codeptr] +";
                MEMORY_BASIC_INFORMATION m2;
                uint32_t off;
                if (!VirtualQuery((LPCVOID)(uintptr_t)v, &m2, sizeof(m2))) continue;
                if (!(m2.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ |
                                    PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))) continue;
                while (*p4) l4[z++] = *p4++;
                l4[z++] = (char)('0' + (i * 4 / 100) % 10);
                l4[z++] = (char)('0' + (i * 4 / 10) % 10);
                l4[z++] = (char)('0' + (i * 4) % 10);
                p4 = " = "; while (*p4) l4[z++] = *p4++;
                whex(v, h7);
                for (int t = 0; h7[t]; ++t) l4[z++] = h7[t];
                p4 = " rva="; while (*p4) l4[z++] = *p4++;
                off = v - 0x400000u;
                whex(off, h7);
                for (int t = 0; h7[t]; ++t) l4[z++] = h7[t];
                l4[z++] = '\r'; l4[z++] = '\n';
                wfile(l4, z);
            }
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { (void)0; }
    {
        char l3[160], hh[12];
        int q = 0;
        const char *pp = "[pages] stub=";
        uint32_t s0 = (uint32_t)(uintptr_t)g_stub_page;
        uint32_t s1 = s0 + g_stub_count * STUB_STRIDE;
        uint32_t w0 = (uint32_t)(uintptr_t)g_wrap_page;
        uint32_t w1 = w0 + g_stub_count * STUB_STRIDE;
        uint32_t v84c8 = *(volatile uint32_t *)(uintptr_t)0x00CA84C8u;
        while (*pp) l3[q++] = *pp++;
        whex(s0, hh); for (n = 0; hh[n]; ++n) l3[q++] = hh[n];
        l3[q++] = '-'; whex(s1, hh); for (n = 0; hh[n]; ++n) l3[q++] = hh[n];
        pp = " wrap="; while (*pp) l3[q++] = *pp++;
        whex(w0, hh); for (n = 0; hh[n]; ++n) l3[q++] = hh[n];
        l3[q++] = '-'; whex(w1, hh); for (n = 0; hh[n]; ++n) l3[q++] = hh[n];
        pp = " slot84C8="; while (*pp) l3[q++] = *pp++;
        whex(v84c8, hh); for (n = 0; hh[n]; ++n) l3[q++] = hh[n];
        l3[q++] = '\r'; l3[q++] = '\n';
        wfile(l3, q);
    }

    __try {
        int i;
        for (i = 0; i < 24 && ebp > 0x10000u && !(ebp & 3u) && ebp < 0x7FFE0000u; ++i) {
            uint32_t ra, nx;
            if (!ol_ptr_readable(ebp, 8)) break;
            ra = *(uint32_t *)(uintptr_t)(ebp + 4);
            nx = *(uint32_t *)(uintptr_t)ebp;
            int z = 0;
            const char *p3 = "[fstack] #";
            if (!ra) break;
            while (*p3) line[z++] = *p3++;
            line[z++] = (char)('0' + (i / 10) % 10);
            line[z++] = (char)('0' + i % 10);
            p3 = " ra="; while (*p3) line[z++] = *p3++;
            whex(ra, h);
            for (n = 0; h[n]; ++n) line[z++] = h[n];
            line[z++] = '\r'; line[z++] = '\n';
            wfile(line, z);
            ebp = nx;
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { (void)0; }
}

static volatile LONG g_wp_armed = 0;
static volatile LONG g_wp_traps = 0;
static volatile LONG g_wp_lock = 0;
static volatile uint32_t g_wp_step_tid = 0;

/* Safe stand-in for the renderer resource object at [0x11C3BC4].  The engine
 * calls vtable+0x18 (this, 1) from 0xBDFF50 and vtable+8 (this) from the
 * teardown at 0xBE623C.  A real object (with real virtual methods) keeps the
 * stack/return conventions intact, unlike skipping the call. */
static int __stdcall ol_fakeres_i1(void *self) { (void)self; return 0; }
static int __stdcall ol_fakeres_i2(void *self, int a) { (void)self; (void)a; return 0; }
static int __stdcall ol_fakeres_i4(void *self, int a, int b, int c, int d)
{ (void)self; (void)a; (void)b; (void)c; (void)d; return 0; }
static uint32_t g_olFakeResVtbl[8] = {
    0, 0, (uint32_t)(uintptr_t)&ol_fakeres_i1, 0, 0, 0,
    (uint32_t)(uintptr_t)&ol_fakeres_i2, (uint32_t)(uintptr_t)&ol_fakeres_i4
};
static uint32_t g_olFakeResObj[2] = { (uint32_t)(uintptr_t)g_olFakeResVtbl, 0 };
static uint32_t *ol_fake_res_obj(void)
{
    g_olFakeResObj[0] = (uint32_t)(uintptr_t)g_olFakeResVtbl;
    return g_olFakeResObj;
}

/* Material free-list guard.
 *
 * 0x49B250 is the type-5 (material) "return node to free list" callback.  Its
 * arguments are (base=pool head cell, node, type, entry+0x10 byte); it pushes
 * `node` onto the list whose head lives at `base`.  A real client only frees
 * pool nodes, but in this dump-based environment the missing-asset fallback
 * also materialises materials in the engine hunk (sampled: 0x0EA44338), and
 * those get pushed into the pool.  The head then points at non-pool memory,
 * [node] is taken as "next", and the chain eventually yields 0; the engine
 * then aborts with WIN_EXCEEDED_LIMIT ("超出12000 'material' 资源限制") at
 * 0x49C67A.  Keep the original semantics for the secondary 0x1CDF440 pool
 * (1536 nodes) and for nodes inside the material pool
 * (base .. base+12000*0x68); drop anything else, logging the first few. */
void __cdecl ol_material_free_guard(uint32_t base, uint32_t node,
                                    uint32_t type, uint32_t b)
{
    if (node) {
        int32_t off = (int32_t)(node - 0x1CDF440u);
        int32_t idx = off / 0x68;
        if ((uint32_t)idx < 0x600u) {
            uint32_t h = *(uint32_t *)(uintptr_t)0x01CDF438u;
            *(uint32_t *)(uintptr_t)0x01CDF438u = node;
            *(uint32_t *)(uintptr_t)node = h;
            return;
        }
        if (base && node > base && node < base + 12000u * 0x68u) {
            uint32_t h = *(uint32_t *)(uintptr_t)base;
            *(uint32_t *)(uintptr_t)base = node;
            *(uint32_t *)(uintptr_t)node = h;
            return;
        }
        {
            static volatile LONG drops = 0;
            LONG n = InterlockedIncrement(&drops);
            if (n <= 20) {
                char line[160], h[12];
                int k = 0, i;
                const char *q = "[matfree] drop node=";
                while (*q) line[k++] = *q++;
                whex(node, h); for (i = 0; h[i]; ++i) line[k++] = h[i];
                q = " base="; while (*q) line[k++] = *q++;
                whex(base, h); for (i = 0; h[i]; ++i) line[k++] = h[i];
                q = " type="; while (*q) line[k++] = *q++;
                whex(type, h); for (i = 0; h[i]; ++i) line[k++] = h[i];
                line[k++] = '\r'; line[k++] = '\n';
                wfile(line, k);
            }
        }
        return;
    }
    (void)type; (void)b;
}

static LONG CALLBACK veh_first_chance(EXCEPTION_POINTERS *ep)
{
    if (ep && ep->ExceptionRecord) {
        uint32_t code = (uint32_t)ep->ExceptionRecord->ExceptionCode;
        /* 0x406D1388 = MSVC "SetThreadName" notification; 0x4001xxxx =
         * OutputDebugString/DBG_PRINTEXCEPTION notifications.  Without a
         * debugger these are meant to be ignored; swallowing them keeps the
         * engine from unwinding into our __except handler. */
        if (code == 0x406D1388u || (code & 0xFFFF0000u) == 0x40010000u)
            return EXCEPTION_CONTINUE_EXECUTION;
        /* Capture the context first, before any logging/processing: the
         * EXCEPTION_POINTERS is only valid during this VEH call, and if this
         * handler itself faults or is skipped the main __except still needs a
         * usable copy. */
        {
            static EXCEPTION_RECORD rec_top;
            static CONTEXT ctx_top;
            memcpy(&rec_top, ep->ExceptionRecord, sizeof(rec_top));
            g_fault_copy.ExceptionRecord = &rec_top;
            if (ep->ContextRecord) {
                memcpy(&ctx_top, ep->ContextRecord, sizeof(ctx_top));
                g_fault_copy.ContextRecord = &ctx_top;
            } else {
                g_fault_copy.ContextRecord = NULL;
            }
        }
        if (code == 0x80000004u && g_wp_armed &&
            GetCurrentThreadId() == g_wp_step_tid) {
            DWORD oldp = 0;
            VirtualProtect((LPVOID)(uintptr_t)0x01968000u, 0x1000, PAGE_READONLY, &oldp);
            g_wp_step_tid = 0;
            InterlockedExchange(&g_wp_lock, 0);
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        if (code == 0xC0000005u && g_wp_armed &&
            ep->ExceptionRecord->NumberParameters >= 2) {
            uint32_t op = (uint32_t)ep->ExceptionRecord->ExceptionInformation[0];
            uint32_t acc = (uint32_t)ep->ExceptionRecord->ExceptionInformation[1];
            if (op == 1 && acc >= 0x01968000u && acc < 0x01969000u) {
                DWORD oldp = 0;
                LONG t;
                while (InterlockedCompareExchange(&g_wp_lock, 1, 0) != 0) {
                    if (!g_wp_armed) return EXCEPTION_CONTINUE_EXECUTION;
                    Sleep(0);
                }
                if (!g_wp_armed) {
                    InterlockedExchange(&g_wp_lock, 0);
                    return EXCEPTION_CONTINUE_EXECUTION;
                }
                t = InterlockedIncrement(&g_wp_traps);
                VirtualProtect((LPVOID)(uintptr_t)0x01968000u, 0x1000, PAGE_READWRITE, &oldp);
                if (acc >= 0x019689BCu && acc < 0x019689D0u) {
                    char wl[520], wh[12];
                    int wn = 0;
                    const char *wq = "[watch19689C4] at=";
                    uint32_t eip = (uint32_t)(uintptr_t)ep->ExceptionRecord->ExceptionAddress;
                    while (*wq) wl[wn++] = *wq++;
                    whex(eip, wh); for (int wi = 0; wh[wi]; ++wi) wl[wn++] = wh[wi];
                    wq = " rva="; while (*wq) wl[wn++] = *wq++;
                    whex(eip - 0x400000u, wh); for (int wi = 0; wh[wi]; ++wi) wl[wn++] = wh[wi];
                    wq = " addr="; while (*wq) wl[wn++] = *wq++;
                    whex(acc, wh); for (int wi = 0; wh[wi]; ++wi) wl[wn++] = wh[wi];
                    if (ep->ContextRecord) {
                        wq = " eax="; while (*wq) wl[wn++] = *wq++;
                        whex((uint32_t)ep->ContextRecord->Eax, wh); for (int wi = 0; wh[wi]; ++wi) wl[wn++] = wh[wi];
                        wq = " ecx="; while (*wq) wl[wn++] = *wq++;
                        whex((uint32_t)ep->ContextRecord->Ecx, wh); for (int wi = 0; wh[wi]; ++wi) wl[wn++] = wh[wi];
                        wq = " edx="; while (*wq) wl[wn++] = *wq++;
                        whex((uint32_t)ep->ContextRecord->Edx, wh); for (int wi = 0; wh[wi]; ++wi) wl[wn++] = wh[wi];
                    }
                    {
                        static const char hexd[] = "0123456789abcdef";
                        const uint8_t *ip = (const uint8_t *)(uintptr_t)eip;
                        uint32_t guess = 0; int have = 0;
                        wq = " insn="; while (*wq) wl[wn++] = *wq++;
                        for (int bi = 0; bi < 12; ++bi) {
                            uint8_t c = ip[bi];
                            wl[wn++] = hexd[c >> 4]; wl[wn++] = hexd[c & 15];
                        }
                        if (ep->ContextRecord) {
                            if (ip[0] == 0xA3) { guess = (uint32_t)ep->ContextRecord->Eax; have = 1; }
                            else if (ip[0] == 0x89 && (ip[1] & 0xC7) == 0x05) {
                                int r = (ip[1] >> 3) & 7;
                                guess = (uint32_t)(r == 0 ? ep->ContextRecord->Eax :
                                                   r == 1 ? ep->ContextRecord->Ecx :
                                                   r == 2 ? ep->ContextRecord->Edx :
                                                   r == 3 ? ep->ContextRecord->Ebx :
                                                   r == 6 ? ep->ContextRecord->Esi :
                                                   r == 7 ? ep->ContextRecord->Edi : 0);
                                have = 1;
                            } else if (ip[0] == 0xC7 && ip[1] == 0x05) {
                                guess = *(const uint32_t *)(ip + 6); have = 1;
                            }
                        }
                        if (have) {
                            wq = " writes="; while (*wq) wl[wn++] = *wq++;
                            whex(guess, wh); for (int wi = 0; wh[wi]; ++wi) wl[wn++] = wh[wi];
                        }
                    }
                    wl[wn++] = '\r'; wl[wn++] = '\n';
                    wfile(wl, wn);
                }
                if (t > 4000 || !ep->ContextRecord) {
                    g_wp_armed = 0;
                    InterlockedExchange(&g_wp_lock, 0);
                    if (t > 4000) wfile("[watch19689C4] disarmed (>4000 page traps)\r\n", 44);
                } else {
                    g_wp_step_tid = GetCurrentThreadId();
                    ep->ContextRecord->EFlags |= 0x100u;
                }
                return EXCEPTION_CONTINUE_EXECUTION;
            }
        }
        /* Record the *first* stack-buffer-overrun / C++ throw with a live stack:
         * at this point the engine frames are still intact.  Also record the
         * first few access violations: an AV inside Com_Init is swallowed by
         * Com_Init_Try_Block's SEH (-> WIN_INIT_ERROR), so this is the only place
         * the real renderer-init fault is visible. */
        {
            static int av_logged = 0;
            static int ex_logged = 0;
            static uint32_t seen_codes[32];
            static int seen_n = 0;
            int fresh = 1, si;
            for (si = 0; si < seen_n; ++si) if (seen_codes[si] == code) { fresh = 0; break; }
            if (fresh && seen_n < 32) { seen_codes[seen_n++] = code; }
            int want = ((code == 0xC0000029u || code == 0xE06D7363u) && !g_fault_ep);
            if (code == 0xC0000005u && av_logged < 6) { want = 1; ++av_logged; }
            if (code >= 0x80000000u && ex_logged < 80) { want = 1; ++ex_logged; }
            if (fresh) { want = 1; }   /* every distinct exception code, once */
            if (code == 0x40010006u) {
                static int dbg_n = 0;
                if (dbg_n < 400) { want = 1; ++dbg_n; }
            }
            if (want) {
            char line[200], h[12], ha[12];
            int n = 0;
            const char *q = "[livefault] code=";
            whex(code, h);
            whex((uint32_t)(uintptr_t)ep->ExceptionRecord->ExceptionAddress, ha);
            while (*q) line[n++] = *q++;
            for (int i = 0; h[i]; ++i) line[n++] = h[i];
            q = " at="; while (*q) line[n++] = *q++;
            for (int i = 0; ha[i]; ++i) line[n++] = ha[i];
            q = " tid="; while (*q) line[n++] = *q++;
            { char ht[12]; whex((uint32_t)GetCurrentThreadId(), ht);
              for (int i = 0; ht[i]; ++i) line[n++] = ht[i]; }
            q = " lmark="; while (*q) line[n++] = *q++;
            { char hm[12]; whex(g_last_mark, hm);
              for (int i = 0; hm[i]; ++i) line[n++] = hm[i]; }
            line[n++] = '\r'; line[n++] = '\n';
            wfile(line, n);
            /* also the raw EBP chain, which is still valid here */
            {
                uint32_t ebp = ep->ContextRecord ? (uint32_t)ep->ContextRecord->Ebp : 0;
                int i;
                __try {
                    for (i = 0; i < 20 && ebp > 0x10000u && !(ebp & 3u) && ebp < 0x7FFE0000u; ++i) {
                        uint32_t ra, nx;
                        if (!ol_ptr_readable(ebp, 8)) break;
                        ra = *(uint32_t *)(uintptr_t)(ebp + 4);
                        nx = *(uint32_t *)(uintptr_t)ebp;
                        int z = 0;
                        const char *p = "[livefault] ebp #";
                        if (!ra) break;
                        while (*p) line[z++] = *p++;
                        line[z++] = (char)('0' + (i / 10) % 10);
                        line[z++] = (char)('0' + i % 10);
                        line[z++] = ' ';
                        whex(ra, h);
                        for (int t = 0; h[t]; ++t) line[z++] = h[t];
                        line[z++] = '\r'; line[z++] = '\n';
                        wfile(line, z);
                        ebp = nx;
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER) { (void)0; }
            }
            }
        }
        if (code == 0xE06D7363u && ep->ExceptionRecord->NumberParameters >= 4) {
            /* MSVC C++ throw: [0]=magic, [1]=&ThrowInfo, [2]=&object, [3]=&_TypeDescriptor */
            uint32_t obj = (uint32_t)ep->ExceptionRecord->ExceptionInformation[2];
            uint32_t info = (uint32_t)ep->ExceptionRecord->ExceptionInformation[1];
            uint32_t tdesc = (uint32_t)ep->ExceptionRecord->ExceptionInformation[3];
            char line[700], h[12];
            int n = 0, k;
            const char *q;
            q = "[cxxthrow] obj="; while (*q) line[n++] = *q++;
            whex(obj, h);
            for (k = 0; h[k]; ++k) line[n++] = h[k];
            q = " info="; while (*q) line[n++] = *q++;
            whex(info, h);
            for (k = 0; h[k]; ++k) line[n++] = h[k];
            q = " td="; while (*q) line[n++] = *q++;
            whex(tdesc, h);
            for (k = 0; h[k]; ++k) line[n++] = h[k];
            line[n++] = '\r'; line[n++] = '\n';
            wfile(line, n);
            if (tdesc > 0x10000u) {
                n = 0;
                cstr_to_line("[cxxthrow] tdname", tdesc + 8, line, &n);
                wfile(line, n);
            }
            if (obj > 0x10000u && obj < 0x7FFE0000u) {
                uint32_t words[8];
                int ok = 1;
                for (k = 0; k < 8; ++k) {
                    MEMORY_BASIC_INFORMATION m3;
                    if (!VirtualQuery((LPCVOID)(uintptr_t)(obj + k * 4), &m3, sizeof(m3)) ||
                        m3.State != MEM_COMMIT) { ok = 0; break; }
                    words[k] = *(uint32_t *)(uintptr_t)(obj + k * 4);
                }
                if (ok) {
                    n = 0; q = "[cxxobj] "; while (*q) line[n++] = *q++;
                    for (k = 0; k < 8; ++k) {
                        whex(words[k], h);
                        for (int t = 0; h[t]; ++t) line[n++] = h[t];
                        line[n++] = ' ';
                    }
                    line[n++] = '\r'; line[n++] = '\n';
                    wfile(line, n);
                }
            }
        }
        if (code == 0x80000003u) {
            /* __debugbreak inside the CRT's _invoke_watson tail.  The engine
             * reached it because a TP3-shell callback was null; there is nothing
             * to break to in a dedicated process, so step over the int3. */
            if (ep->ContextRecord) {
                char l[96], h[12];
                int n = 0;
                const char *q = "[int3] skipped at=";
                while (*q) l[n++] = *q++;
                whex((uint32_t)(uintptr_t)ep->ExceptionRecord->ExceptionAddress, h);
                for (int i = 0; h[i]; ++i) l[n++] = h[i];
                l[n++] = '\r'; l[n++] = '\n';
                wfile(l, n);
                ep->ContextRecord->Eip += 1;
                return EXCEPTION_CONTINUE_EXECUTION;
            }
        }
        if (code == 0xC0000417u) {
            /* STATUS_INVALID_CRUNTIME_PARAMETER: the TP3 shell's telemetry path
             * calls fclose() on a stream it could not open.  The invalid
             * parameter handler raises this; treat it as a no-op and continue
             * past the call (the CRT call is the last thing before the epilogue
             * in that path, so skipping it is safe). */
            char l[128], h[12];
            int n = 0;
            const char *q = "[crtparam] ignored at=";
            while (*q) l[n++] = *q++;
            whex((uint32_t)(uintptr_t)ep->ExceptionRecord->ExceptionAddress, h);
            for (int i = 0; h[i]; ++i) l[n++] = h[i];
            l[n++] = '\r'; l[n++] = '\n';
            wfile(l, n);
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        /* Record the FIRST non-DEP fault with a live stack.  Com_Init_Try_Block
         * wraps its body in __try/__except and turns any fault into a
         * WIN_INIT_ERROR Sys_Error, which then dies in vsnprintf and hides the
         * original site.  This is the only place the original is visible. */
        if (code >= 0x80000000u && !g_first_fault_va && code != 0xC0000417u) {
            char l[512], h[12];
            int n = 0;
            const char *q;
            uint32_t at0 = (uint32_t)(uintptr_t)ep->ExceptionRecord->ExceptionAddress;
            uint32_t ebp0 = ep->ContextRecord ? (uint32_t)ep->ContextRecord->Ebp : 0;
            g_first_fault_va = at0;
            q = "[firstfault] code="; while (*q) l[n++] = *q++;
            whex(code, h);
            for (int i = 0; h[i]; ++i) l[n++] = h[i];
            q = " at="; while (*q) l[n++] = *q++;
            whex(at0, h);
            for (int i = 0; h[i]; ++i) l[n++] = h[i];
            q = " rva="; while (*q) l[n++] = *q++;
            whex(at0 - 0x400000u, h);
            for (int i = 0; h[i]; ++i) l[n++] = h[i];
            if (ep->ContextRecord) {
                q = " eax="; while (*q) l[n++] = *q++;
                whex((uint32_t)ep->ContextRecord->Eax, h);
                for (int i = 0; h[i]; ++i) l[n++] = h[i];
                q = " ecx="; while (*q) l[n++] = *q++;
                whex((uint32_t)ep->ContextRecord->Ecx, h);
                for (int i = 0; h[i]; ++i) l[n++] = h[i];
                q = " edx="; while (*q) l[n++] = *q++;
                whex((uint32_t)ep->ContextRecord->Edx, h);
                for (int i = 0; h[i]; ++i) l[n++] = h[i];
                q = " ebx="; while (*q) l[n++] = *q++;
                whex((uint32_t)ep->ContextRecord->Ebx, h);
                for (int i = 0; h[i]; ++i) l[n++] = h[i];
                q = " edi="; while (*q) l[n++] = *q++;
                whex((uint32_t)ep->ContextRecord->Edi, h);
                for (int i = 0; h[i]; ++i) l[n++] = h[i];
                q = " esi="; while (*q) l[n++] = *q++;
                whex((uint32_t)ep->ContextRecord->Esi, h);
                for (int i = 0; h[i]; ++i) l[n++] = h[i];
                q = " cs-iat="; while (*q) l[n++] = *q++;
                whex(*(volatile uint32_t *)(uintptr_t)0x00CA819Cu, h);
                for (int i = 0; h[i]; ++i) l[n++] = h[i];
                /* The faulting address may be a jump target, not the instruction
                 * that faulted.  Dump the bytes around EIP and the return slot
                 * so the real site is identifiable. */
                q = " eip="; while (*q) l[n++] = *q++;
                whex((uint32_t)ep->ContextRecord->Eip, h);
                for (int i = 0; h[i]; ++i) l[n++] = h[i];
                q = " esp="; while (*q) l[n++] = *q++;
                whex((uint32_t)ep->ContextRecord->Esp, h);
                for (int i = 0; h[i]; ++i) l[n++] = h[i];
                q = " ret="; while (*q) l[n++] = *q++;
                whex(*(volatile uint32_t *)(uintptr_t)ep->ContextRecord->Esp, h);
                for (int i = 0; h[i]; ++i) l[n++] = h[i];
                /* Dump the object eax points at: the `call 0` usually comes from
                 * a vtable slot inside it. */
                {
                    uint32_t obj = (uint32_t)ep->ContextRecord->Eax;
                    MEMORY_BASIC_INFORMATION m;
                    if (VirtualQuery((LPCVOID)(uintptr_t)obj, &m, sizeof(m)) &&
                        m.State == MEM_COMMIT) {
                        uint32_t k2;
                        q = " obj="; while (*q) l[n++] = *q++;
                        for (k2 = 0; k2 < 4; ++k2) {
                            whex(*(volatile uint32_t *)(uintptr_t)(obj + k2 * 4), h);
                            for (int i = 0; h[i]; ++i) l[n++] = h[i];
                            l[n++] = ',';
                        }
                    }
                }
            }
            l[n++] = '\r'; l[n++] = '\n';
            wfile(l, n);
            __try {
                int k;
                for (k = 0; k < 16 && ebp0 > 0x10000u && !(ebp0 & 3u) && ebp0 < 0x7FFE0000u; ++k) {
                    uint32_t ra, nx;
                    if (!ol_ptr_readable(ebp0, 8)) break;
                    ra = *(uint32_t *)(uintptr_t)(ebp0 + 4);
                    nx = *(uint32_t *)(uintptr_t)ebp0;
                    int z = 0;
                    const char *p6 = "[firstfault] #";
                    if (!ra) break;
                    while (*p6) l[z++] = *p6++;
                    l[z++] = (char)('0' + (k / 10) % 10);
                    l[z++] = (char)('0' + k % 10);
                    p6 = " ra="; while (*p6) l[z++] = *p6++;
                    whex(ra, h);
                    for (int i = 0; h[i]; ++i) l[z++] = h[i];
                    p6 = " rva="; while (*p6) l[z++] = *p6++;
                    whex(ra - 0x400000u, h);
                    for (int i = 0; h[i]; ++i) l[z++] = h[i];
                    l[z++] = '\r'; l[z++] = '\n';
                    wfile(l, z);
                    ebp0 = nx;
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { (void)0; }
        }
        if (code == 0xC0000005u && ep->ExceptionRecord->NumberParameters >= 2) {
            uint32_t op = (uint32_t)ep->ExceptionRecord->ExceptionInformation[0];
            uint32_t at = (uint32_t)(uintptr_t)ep->ExceptionRecord->ExceptionAddress;
            /* 0xBDFF50 touches the renderer resource object at [0x11C3BC4].
             * If that dword is a small non-pointer (0x90040 etc.) or its
             * vtable slot +0x18 is NULL, substitute a safe host object and
             * re-enter the same instruction so the virtual call runs with
             * correct stack/return semantics. */
            if (at == 0x00BDFF59u || at == 0x00BDFF5Bu) {
                if (ep->ContextRecord) {
                    uint32_t fp = (uint32_t)(uintptr_t)ol_fake_res_obj();
                    *(volatile uint32_t *)(uintptr_t)0x011C3BC4u = fp;
                    ep->ContextRecord->Eax = fp;
                    ep->ContextRecord->Eip = 0x00BDFF59u;
                    return EXCEPTION_CONTINUE_EXECUTION;
                }
            }
            /* 0xC1F500 (device-lost/present poll) reloads [0x11C3BC4] after
             * 0xBDFF50 set [0x11C3BC8]=1.  If the reloaded object is still
             * bogus, substitute the safe vtable for the +0x1C method call
             * (4 args already pushed). */
            if (at == 0x00C1F51Bu) {
                if (ep->ContextRecord) {
                    uint32_t fp = (uint32_t)(uintptr_t)ol_fake_res_obj();
                    *(volatile uint32_t *)(uintptr_t)0x011C3BC4u = fp;
                    ep->ContextRecord->Ecx = (uint32_t)(uintptr_t)g_olFakeResVtbl;
                    return EXCEPTION_CONTINUE_EXECUTION;
                }
            }
            /* The vtable slot itself was NULL or pointed at non-code data
             * (observed: 0x725F6D6F, ASCII from a resource name).  The CPU
             * faulted at that target with return address 0xBDFF63 (`call edx`
             * at 0xBDFF5E).  The engine had pushed two arguments (`push 1;
             * push eax`) before the call, so all three dwords must be
             * discarded before re-running 0xBDFF59 -- that instruction
             * performs the pushes itself.  Popping only the return address
             * left the stack 8 bytes short. */
            if (ep->ContextRecord) {
                uint32_t ra = 0;
                if (safe_rd32((uint32_t)ep->ContextRecord->Esp, &ra) &&
                    ra == 0x00BDFF63u) {
                    uint32_t fp = (uint32_t)(uintptr_t)ol_fake_res_obj();
                    *(volatile uint32_t *)(uintptr_t)0x011C3BC4u = fp;
                    ep->ContextRecord->Esp += 12;
                    ep->ContextRecord->Eax = fp;
                    ep->ContextRecord->Eip = 0x00BDFF59u;
                    return EXCEPTION_CONTINUE_EXECUTION;
                }
            }
            /* Renderer cleanup 0x7F3770 walks two globals ([0x84ABA70],
             * [0x84ABA74]) and calls [obj]->vtable[0](obj,1).  With the fake
             * renderer these objects can exist while their vtable dword is
             * NULL; the engine only tests the object pointer.  Drop the
             * virtual call (the object is being discarded anyway). */
            if ((at == 0x007F3785u || at == 0x007F379Du) && ep->ContextRecord &&
                ep->ExceptionRecord->NumberParameters >= 2) {
                uint32_t op = (uint32_t)ep->ExceptionRecord->ExceptionInformation[0];
                uint32_t acc = (uint32_t)(uintptr_t)ep->ExceptionRecord->ExceptionInformation[1];
                if (op == 0 && acc == 0) {
                    ep->ContextRecord->Eip = (at == 0x007F3785u) ? 0x007F378Bu : 0x007F37A3u;
                    return EXCEPTION_CONTINUE_EXECUTION;
                }
            }
            /* Material qsort comparator 0xBEE8C0 (0xBEE8E5: movzx eax,word
             * [ecx+4], ecx = [[esp+4]+0x58]+0x10) walks every enumerated
             * type-5 material.  Captured headers can still carry an old-process
             * zone pointer in that chain (0x7A6FA6F0 -> unmapped).  Redirect
             * the header to the stub holder and re-run the comparator with the
             * untouched stack frame (arg at [esp+4]). */
            if (at == 0x00BEE8E5u && ep->ContextRecord) {
                uint32_t hdr = 0;
                uint32_t sp = (uint32_t)ep->ContextRecord->Esp;
                if (safe_rd32(sp + 4, &hdr)) {
                    uint32_t m58 = 0, p10 = 0;
                    safe_rd32(hdr + 0x58, &m58);
                    if (m58) safe_rd32(m58 + 0x10, &p10);
                    static int shown = 0;
                    if (shown < 6) {
                        MEMORY_BASIC_INFORMATION mb;
                        ++shown;
                        printf("[matfix] VEH at=%08X sp=%08X hdr=%08X m58=%08X p10=%08X r=%d/%d\n",
                               at, sp, hdr, m58, p10,
                               ol_ptr_readable(hdr, 0x68),
                               ol_ptr_readable(p10, 8));
                        if (VirtualQuery((LPCVOID)(uintptr_t)p10, &mb, sizeof(mb)))
                            printf("[matfix] vq p10 state=%X prot=%X base=%08X size=%X\n",
                                   (unsigned)mb.State, (unsigned)mb.Protect,
                                   (unsigned)(uintptr_t)mb.BaseAddress, (unsigned)mb.RegionSize);
                        fflush(stdout);
                    }
                }
                if (safe_rd32(sp + 4, &hdr) && hdr) {
                    int fx = ol_fix_material_hdr(hdr);
                    static int nfix = 0;
                    if (nfix++ < 10) {
                        printf("[matfix] VEH hdr=%08X fix=%d\n", hdr, fx);
                        fflush(stdout);
                    }
                    if (fx) {
                        ep->ContextRecord->Eip = 0x00BEE8C0u;
                        return EXCEPTION_CONTINUE_EXECUTION;
                    }
                }
            }
            if ((at == 0x00C07176u || at == 0x00C07178u) && ep->ContextRecord) {
                char l[160], h[12];
                int n = 0, i;
                const char *q = "[ctx071] esi=";
                uint32_t esi = (uint32_t)ep->ContextRecord->Esi;
                uint32_t g = *(uint32_t *)(uintptr_t)0x019689C4u;
                (void)at;
                while (*q) l[n++] = *q++;
                whex(esi, h); for (i = 0; h[i]; ++i) l[n++] = h[i];
                q = " global="; while (*q) l[n++] = *q++;
                whex(g, h); for (i = 0; h[i]; ++i) l[n++] = h[i];
                q = " eax="; while (*q) l[n++] = *q++;
                whex((uint32_t)ep->ContextRecord->Eax, h); for (i = 0; h[i]; ++i) l[n++] = h[i];
                l[n++] = '\r'; l[n++] = '\n';
                wfile(l, n);
                /* The engine installed a bogus render-context pointer in the
                 * baked singleton [0x19689C4] (0xF08AA9DA is not committed
                 * memory), so `mov eax,[esi]` faults.  Treat it as "no render
                 * context": clear the singleton, drop the two arguments
                 * pushed at 0xC0715B/0xC07163, and take 0xC070CC
                 * (xor eax,eax; pop esi; pop ecx; ret) so the frame renderer
                 * returns 0 exactly as its own null-context path does. */
                if (ep->ContextRecord->Eax == 0) {
                    *(volatile uint32_t *)(uintptr_t)0x019689C4u = 0;
                    ep->ContextRecord->Esp += 8;
                    ep->ContextRecord->Eax = 0;
                    ep->ContextRecord->Eip = 0x00C070CCu;
                    return EXCEPTION_CONTINUE_EXECUTION;
                }
            }
            /* Renderer "upload/destroy" helpers take an object pointer from a
             * baked table and call vtable[0x2C] (self+4 args) / vtable[0x30]
             * (self).  When that pointer is null, supply the benign object. */
            if (op == 0 && ep->ContextRecord &&
                ep->ExceptionRecord->NumberParameters >= 2) {
                uint32_t acc0 = (uint32_t)ep->ExceptionRecord->ExceptionInformation[1];
                if (acc0 == 0x2Cu || acc0 == 0x30u) {
                    void *o = ol_null_upload_object();
                    uint32_t vt = *(uint32_t *)(uintptr_t)o;
                    if (ep->ContextRecord->Ecx == 0) {
                        ep->ContextRecord->Ecx = vt;
                        return EXCEPTION_CONTINUE_EXECUTION;
                    } else if (ep->ContextRecord->Edx == 0) {
                        ep->ContextRecord->Edx = vt;
                        return EXCEPTION_CONTINUE_EXECUTION;
                    }
                }
            }
            /* The engine image is a live-process snapshot, so a number of baked
             * heap pointers (0x13xxxxxx / 0x14xxxxxx / 0x41xxxxxx ...) are
             * dereferenced as scratch buffers.  Give them real backing pages on
             * demand and retry the faulting instruction. */
            if (op != 8 && !getenv("OL_NO_BACKING")) {
                uint32_t acc = (uint32_t)ep->ExceptionRecord->ExceptionInformation[1];
                if (acc >= 0x10000000u && acc < 0x60000000u) {
                    uint32_t page = acc & ~0xFFFFu;   /* 64 KB granularity */
                    void *m = VirtualAlloc((LPVOID)(uintptr_t)page, 0x10000,
                                           MEM_COMMIT, PAGE_READWRITE);
                    if (!m)
                        m = VirtualAlloc((LPVOID)(uintptr_t)page, 0x10000,
                                         MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
                    if (!m) {
                        /* The 64 KB block can straddle an already-committed
                         * region plus a free tail (observed at 0x26750000:
                         * 0xC000 committed, access at +0xCA04).  Commit just
                         * the faulting 4 KB page instead; try commit-only for
                         * a page that is already reserved, then commit+reserve
                         * for a free one. */
                        uint32_t p4 = acc & ~0xFFFu;
                        m = VirtualAlloc((LPVOID)(uintptr_t)p4, 0x1000,
                                         MEM_COMMIT, PAGE_READWRITE);
                        if (!m)
                            m = VirtualAlloc((LPVOID)(uintptr_t)p4, 0x1000,
                                             MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
                        if (m) page = p4;
                    }
                    if (m) {
                        char l[128], h[12];
                        int n = 0, i;
                        const char *q = "[backing] mapped ";
                        while (*q) l[n++] = *q++;
                        whex(page, h); for (i = 0; h[i]; ++i) l[n++] = h[i];
                        q = " for access "; while (*q) l[n++] = *q++;
                        whex(acc, h); for (i = 0; h[i]; ++i) l[n++] = h[i];
                        l[n++] = '\r'; l[n++] = '\n';
                        wfile(l, n);
                        return EXCEPTION_CONTINUE_EXECUTION;
                    } else {
                        char l[200], h[12];
                        int n = 0, i;
                        MEMORY_BASIC_INFORMATION mb2;
                        const char *q = "[backing] FAIL ";
                        while (*q) l[n++] = *q++;
                        whex(page, h); for (i = 0; h[i]; ++i) l[n++] = h[i];
                        q = " err="; while (*q) l[n++] = *q++;
                        whex((uint32_t)GetLastError(), h); for (i = 0; h[i]; ++i) l[n++] = h[i];
                        if (VirtualQuery((LPCVOID)(uintptr_t)page, &mb2, sizeof(mb2))) {
                            q = " st="; while (*q) l[n++] = *q++;
                            whex((uint32_t)mb2.State, h); for (i = 0; h[i]; ++i) l[n++] = h[i];
                            q = " pr="; while (*q) l[n++] = *q++;
                            whex((uint32_t)mb2.Protect, h); for (i = 0; h[i]; ++i) l[n++] = h[i];
                            q = " rg="; while (*q) l[n++] = *q++;
                            whex((uint32_t)mb2.RegionSize, h); for (i = 0; h[i]; ++i) l[n++] = h[i];
                            q = " ty="; while (*q) l[n++] = *q++;
                            whex((uint32_t)mb2.Type, h); for (i = 0; h[i]; ++i) l[n++] = h[i];
                        }
                        {
                            MEMORY_BASIC_INFORMATION mb4;
                            uint32_t p4 = acc & ~0xFFFu;
                            if (VirtualQuery((LPCVOID)(uintptr_t)p4, &mb4, sizeof(mb4))) {
                                q = " p4st="; while (*q) l[n++] = *q++;
                                whex((uint32_t)mb4.State, h); for (i = 0; h[i]; ++i) l[n++] = h[i];
                                q = " p4pr="; while (*q) l[n++] = *q++;
                                whex((uint32_t)mb4.Protect, h); for (i = 0; h[i]; ++i) l[n++] = h[i];
                                q = " p4rg="; while (*q) l[n++] = *q++;
                                whex((uint32_t)mb4.RegionSize, h); for (i = 0; h[i]; ++i) l[n++] = h[i];
                            }
                        }
                        l[n++] = '\r'; l[n++] = '\n';
                        wfile(l, n);
                        /* The target can be an already-committed image page
                         * (MEM_IMAGE, PAGE_EXECUTE_READ): VirtualAlloc cannot
                         * take it, but the engine treats the address as
                         * scratch.  Make the faulting page writable and retry. */
                        {
                            DWORD oldp = 0;
                            uint32_t p4 = acc & ~0xFFFu;
                            MEMORY_BASIC_INFORMATION mbp;
                            int exec_page = 0;
                            if (VirtualQuery((LPCVOID)(uintptr_t)p4, &mbp,
                                             sizeof(mbp))) {
                                exec_page = (mbp.Protect & (PAGE_EXECUTE |
                                             PAGE_EXECUTE_READ |
                                             PAGE_EXECUTE_READWRITE)) != 0;
                            }
                            /* Never make a code page writable: the engine
                             * would corrupt the image and later execute junk
                             * (cargoship hit 0x920133B2). */
                            if (!exec_page &&
                                VirtualProtect((LPVOID)(uintptr_t)p4, 0x1000,
                                               PAGE_READWRITE, &oldp)) {
                                static int plogged = 0;
                                if (plogged < 8) {
                                    char l2[96];
                                    int n2 = 0;
                                    const char *q2 = "[backing] protect ";
                                    while (*q2) l2[n2++] = *q2++;
                                    whex(p4, h); for (i = 0; h[i]; ++i) l2[n2++] = h[i];
                                    l2[n2++] = '\r'; l2[n2++] = '\n';
                                    wfile(l2, n2);
                                    ++plogged;
                                }
                                return EXCEPTION_CONTINUE_EXECUTION;
                            }
                        }
                    }
                }
            }
            /* 0xBF5170 uploads into a texture whose pointer came from a baked
             * renderer table (stale heap VA).  With no real texture there,
             * 0xBF5178 `mov ecx,[eax]` faults on a null/stale object.  Skip the
             * upload: resume after the call and emulate its stdcall cleanup
             * (self + 4 args = 20 bytes; the call itself was never made). */
            if (ep->ContextRecord && at == 0x00BF5178u &&
                (ep->ContextRecord->Eax == 0 ||
                 (uint32_t)ep->ContextRecord->Eax > 0x10000u)) {
                /* Redirect to the benign upload object; the call then executes
                 * with the engine's real argument frame. */
                ep->ContextRecord->Eax = (uint32_t)(uintptr_t)ol_null_upload_object();
                return EXCEPTION_CONTINUE_EXECUTION;
            }
            if (ep->ContextRecord && at == 0x00BF518Bu && ep->ContextRecord->Ecx == 0) {
                void *o = ol_null_upload_object();
                ep->ContextRecord->Ecx = *(uint32_t *)(uintptr_t)o;
                return EXCEPTION_CONTINUE_EXECUTION;
            }
            if (ep->ContextRecord && at == 0x00BF51C6u && ep->ContextRecord->Ecx == 0) {
                void *o = ol_null_upload_object();
                ep->ContextRecord->Ecx = *(uint32_t *)(uintptr_t)o;
                return EXCEPTION_CONTINUE_EXECUTION;
            }
            if (ep->ContextRecord && at == 0x00BF5626u && ep->ContextRecord->Ecx == 0) {
                void *o = ol_null_upload_object();
                ep->ContextRecord->Ecx = *(uint32_t *)(uintptr_t)o;
                return EXCEPTION_CONTINUE_EXECUTION;
            }
            /* `call 0x8` reports the fault address as the *target*, so the
             * instruction that made the call is only visible on the stack.  Walk
             * the raw stack for the first value that lands inside our image and
             * log it: that is the caller's return address. */
            if (at < 0x10000u && ep->ContextRecord) {
                uint32_t sp = (uint32_t)ep->ContextRecord->Esp;
                int i;
                char l[160], h[12];
                int n = 0;
                const char *q = "[lowcall] target=";
                whex(at, h);
                while (*q) l[n++] = *q++;
                for (int t = 0; h[t]; ++t) l[n++] = h[t];
                l[n++] = '\r'; l[n++] = '\n';
                wfile(l, n);
                __try {
                    for (i = 0; i < 48; ++i) {
                        uint32_t v = *(uint32_t *)(uintptr_t)(sp + i * 4);
                        if (v < 0x00401000u || v >= 0x00CA8000u) continue;
                        n = 0;
                        q = "[lowcall] stack+"; while (*q) l[n++] = *q++;
                        l[n++] = (char)('0' + (i * 4 / 100) % 10);
                        l[n++] = (char)('0' + (i * 4 / 10) % 10);
                        l[n++] = (char)('0' + (i * 4) % 10);
                        q = " = "; while (*q) l[n++] = *q++;
                        whex(v, h);
                        for (int t = 0; h[t]; ++t) l[n++] = h[t];
                        l[n++] = '\r'; l[n++] = '\n';
                        wfile(l, n);
                    }
                }
                __except (EXCEPTION_EXECUTE_HANDLER) { (void)0; }
            }
            /* IFS hash-chain walk (0x49CA70): the dump's entry table holds name
             * pointers that belonged to the dumping process.  Following them
             * faults inside the _stricmp loop at 0x49CAF0.  The correct answer
             * for a name we cannot compare is "not found", so return NULL from
             * the lookup instead of dying. */
            if (at == 0x0049CAF0u || at == 0x0049CAF4u ||
                at == 0x0049CBE0u || at == 0x0049CBE4u ||
                at == 0x0049CC29u || at == 0x0049CC2Eu) {
                if (ep->ContextRecord) {
                    char l[128], h[12];
                    int n = 0;
                    const char *q = "[ifs] bad chain, lookup -> not found at ";
                    whex(at, h);
                    while (*q) l[n++] = *q++;
                    for (int i = 0; h[i]; ++i) l[n++] = h[i];
                    l[n++] = '\r'; l[n++] = '\n';
                    wfile(l, n);
                    /* Resume at the "not found" epilogue of whichever lookup
                     * tripped: 0x49CB4B for the first, 0x49CC3B for the second. */
                    if (at < 0x0049CB60u) ep->ContextRecord->Eip = 0x0049CB4Bu;
                    else                  ep->ContextRecord->Eip = 0x0049CC3Bu;
                    ep->ContextRecord->Eax = 0;
                    return EXCEPTION_CONTINUE_EXECUTION;
                }
            }
            if (op == 8) {   /* DEP: execution from a non-executable page */
                MEMORY_BASIC_INFORMATION mbi;
                /* A call whose target is a bare NTSTATUS value means the TP3
                 * shell decoded a garbage function pointer out of state that
                 * belonged to the dumping process.  Skip the call instead of
                 * trying to execute it. */
                if (at >= 0xC0000000u || at < 0x10000u) {
                    if (ep->ContextRecord) {
                        char l[128], h[12];
                        int n = 0;
                        const char *q = "[badcall] target=";
                        while (*q) l[n++] = *q++;
                        whex(at, h);
                        for (int i = 0; h[i]; ++i) l[n++] = h[i];
                        q = " -> skipped, eax=0"; while (*q) l[n++] = *q++;
                        l[n++] = '\r'; l[n++] = '\n';
                        wfile(l, n);
                        ep->ContextRecord->Eip = *(uint32_t *)(uintptr_t)ep->ContextRecord->Esp;
                        ep->ContextRecord->Esp += 4;
                        ep->ContextRecord->Eax = 0;
                        return EXCEPTION_CONTINUE_EXECUTION;
                    }
                }
                /* A function pointer baked from the dumping process (heap VA in
                 * 0x10000000..0x60000000) whose page is not even mapped here:
                 * there is no code to run.  Treat it like the bare-status
                 * targets above -- pop the return address, return 0.  Seen in
                 * the async IFS worker during zone load (target 0x1D6EB8B8). */
                if (at >= 0x10000000u && at < 0x60000000u &&
                    !ol_ptr_readable(at, 1)) {
                    if (ep->ContextRecord) {
                        char l[128], h[12];
                        int n = 0;
                        const char *q = "[badcall2] baked target=";
                        while (*q) l[n++] = *q++;
                        whex(at, h);
                        for (int i = 0; h[i]; ++i) l[n++] = h[i];
                        q = " -> skipped, eax=0"; while (*q) l[n++] = *q++;
                        l[n++] = '\r'; l[n++] = '\n';
                        wfile(l, n);
                        ep->ContextRecord->Eip = *(uint32_t *)(uintptr_t)ep->ContextRecord->Esp;
                        ep->ContextRecord->Esp += 4;
                        ep->ContextRecord->Eax = 0;
                        return EXCEPTION_CONTINUE_EXECUTION;
                    }
                }
                if (VirtualQuery((LPCVOID)(uintptr_t)at, &mbi, sizeof(mbi)) &&
                    mbi.State == MEM_COMMIT) {
                    DWORD old = 0;
                    SIZE_T base = (SIZE_T)(uintptr_t)mbi.BaseAddress;
                    SIZE_T off = (SIZE_T)(at - (uint32_t)base);
                    SIZE_T left = (off > 0x1000) ? (off & ~(SIZE_T)0xFFF) : 0;
                    /* A jump/return into a stack page is a corrupted target.
                     * Log it and let the exception propagate: executing stack
                     * bytes destroys exception state (seen as a malformed
                     * EXCEPTION_RECORD later).  The root cause of the first such
                     * fault was the unbound PeekMessageA IAT slot whose null
                     * stub did not pop its 5 stdcall arguments. */
                    if (ep->ContextRecord) {
                        uint32_t sp0 = (uint32_t)ep->ContextRecord->Esp;
                        if (at + 0x4000u >= sp0 && at <= sp0 + 0x80000u) {
                            char l[220], h[12];
                            int n = 0, i;
                            const char *q = "[depstack] at=";
                            while (*q) l[n++] = *q++;
                            whex(at, h); for (i = 0; h[i]; ++i) l[n++] = h[i];
                            q = " esp="; while (*q) l[n++] = *q++;
                            whex(sp0, h); for (i = 0; h[i]; ++i) l[n++] = h[i];
                            q = " ra="; while (*q) l[n++] = *q++;
                            whex(*(uint32_t *)(uintptr_t)sp0, h); for (i = 0; h[i]; ++i) l[n++] = h[i];
                            q = " d1="; while (*q) l[n++] = *q++;
                            whex(*(uint32_t *)(uintptr_t)(sp0 + 4), h); for (i = 0; h[i]; ++i) l[n++] = h[i];
                            q = " d2="; while (*q) l[n++] = *q++;
                            whex(*(uint32_t *)(uintptr_t)(sp0 + 8), h); for (i = 0; h[i]; ++i) l[n++] = h[i];
                            q = " -> NOT executing stack"; while (*q) l[n++] = *q++;
                            l[n++] = '\r'; l[n++] = '\n';
                            wfile(l, n);
                            return EXCEPTION_CONTINUE_SEARCH;
                        }
                    }
                    if (VirtualProtect((LPVOID)(base + left),
                                       mbi.RegionSize - left,
                                       PAGE_EXECUTE_READWRITE, &old)) {
                        char l[128], h[12];
                        int n = 0;
                        const char *q = "[dep] made exec: ";
                        while (*q) l[n++] = *q++;
                        whex((uint32_t)(base + left), h);
                        for (int i = 0; h[i]; ++i) l[n++] = h[i];
                        q = " size="; while (*q) l[n++] = *q++;
                        whex((uint32_t)(mbi.RegionSize - left), h);
                        for (int i = 0; h[i]; ++i) l[n++] = h[i];
                        q = " at="; while (*q) l[n++] = *q++;
                        whex(at, h);
                        for (int i = 0; h[i]; ++i) l[n++] = h[i];
                        l[n++] = '\r'; l[n++] = '\n';
                        wfile(l, n);
                        return EXCEPTION_CONTINUE_EXECUTION;
                    }
                }
            }
        }
        /* CM_LoadMap fallback (0x662E58) with a NULL col_map_mp asset does an
         * unchecked rep movsd.  Log the requested name (arg1 = level+0xAC) and
         * return from CM_LoadMap (epilogue 0x662E82) so SV_Map can proceed. */
        if ((uint32_t)(uintptr_t)ep->ExceptionRecord->ExceptionAddress == 0x00662E58u &&
            ep->ContextRecord) {
            uint32_t sp = (uint32_t)ep->ContextRecord->Esp;
            uint32_t name = 0, sec = 0;
            char nm[72];
            int nn = 0;
            safe_rd32(sp + 4, &name);
            safe_rd32(sp + 8, &sec);
            if (name && ol_ptr_readable(name, 1)) {
                while (nn < 70) {
                    char c;
                    if (!ol_ptr_readable(name + (uint32_t)nn, 1)) break;
                    c = *(volatile char *)(uintptr_t)(name + (uint32_t)nn);
                    nm[nn++] = c ? c : '.';
                    if (!c) break;
                }
            }
            nm[nn] = 0;
            printf("[cmload] NULL col_map; buf=%08X '%s' arg2=%08X\n",
                   name, nm, sec);
            fflush(stdout);
            {
                /* 0x662E82 is a bare `ret`: at 0x662E58 the stack still holds
                 * 2 pushed args + saved edi/esi/ebx + 0x50 locals, so jumping
                 * there popped an argument as the return address (measured:
                 * EIP = name buffer, 0xC0000096).  Replay the epilogue
                 * (0x662E75 pop edi/esi/ebx, 0x662E7F mov esp,ebp; pop ebp)
                 * and return 0 through the ret. */
                uint32_t bp = (uint32_t)ep->ContextRecord->Ebp;
                uint32_t sedi = 0, sesi = 0, sebx = 0, sebp = 0;
                if (safe_rd32(bp - 0x5Cu, &sedi) && safe_rd32(bp - 0x58u, &sesi) &&
                    safe_rd32(bp - 0x54u, &sebx) && safe_rd32(bp, &sebp)) {
                    ep->ContextRecord->Edi = sedi;
                    ep->ContextRecord->Esi = sesi;
                    ep->ContextRecord->Ebx = sebx;
                    ep->ContextRecord->Ebp = sebp;
                    ep->ContextRecord->Esp = bp + 4u;
                    ep->ContextRecord->Eip = 0x00662E82u;
                    ep->ContextRecord->Eax = 0;
                    return EXCEPTION_CONTINUE_EXECUTION;
                }
                printf("[cmload] frame unreadable (ebp=%08X); not resuming\n", bp);
                fflush(stdout);
                return EXCEPTION_CONTINUE_SEARCH;
            }
        }
        /* Zone block-table walker 0x4888B0 (called by the SV_Map zone-group
         * loader): one block entry resolves to a small integer (observed 1)
         * instead of a pointer, and 0x4888CC does `movzx edx,[eax+6]`.
         * Convert that into the engine's own null-entry skip: the loop
         * continue block at 0x4888EB advances to the next entry. */
        if ((uint32_t)(uintptr_t)ep->ExceptionRecord->ExceptionAddress == 0x004888CCu &&
            ep->ContextRecord && (uint32_t)ep->ContextRecord->Eax < 0x10000u) {
            printf("[zonefix] skip bad zone-block entry eax=%08X\n",
                   (unsigned)ep->ContextRecord->Eax);
            fflush(stdout);
            ep->ContextRecord->Eip = 0x004888EBu;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        /* Material-technique pass shader-name getter 0x483390 (call site
         * 0x4886E0 = `call [0xE5C8DC]`, type 7 vertexShader) faults at
         * 0x483398 when the pass slot holds 0xFFFFFFFF.  Root cause: the
         * "gfx_fxt_sparks_rndhit" Material header (0x026F4C70) is a stale
         * DB-dump record baked inside the engine image; its +0x58 chain is
         * readable snapshot data but not a real MaterialTechniqueSet, so the
         * 0x4885F0 pass validator reads pass[0].vertexShader = -1 (an
         * unresolved captured-client pointer).  Treat it like a NULL pass:
         * tear down 0x483390's tiny frame and resume 0x4885F0 at the
         * next-pass continue (0x48879C).  Only safe for the 0x4886E6 caller;
         * the 0x49DDA0 caller (0x488743 pixelShader path) has another frame. */
        if ((uint32_t)(uintptr_t)ep->ExceptionRecord->ExceptionAddress == 0x00483398u &&
            ep->ContextRecord && (uint32_t)ep->ContextRecord->Ecx == 0xFFFFFFFFu) {
            uint32_t ebp = (uint32_t)ep->ContextRecord->Ebp;
            uint32_t ra = 0;
            int have_ra = safe_rd32(ebp + 4u, &ra);
            if (have_ra && ra == 0x004886E6u) {
                uint32_t argp = 0, val = 0, passp = 0, mat = 0, m58 = 0;
                uint32_t nam = 0, tech = 0, w6 = 0, vdecl = 0, vsh = 0;
                uint32_t a0 = 0, a1 = 0, a2 = 0, a3 = 0;
                char nm[72];
                int nn = 0;
                static int shown = 0;
                safe_rd32(ebp + 8u, &argp);
                if (argp) safe_rd32(argp, &val);
                safe_rd32(0x01CD1B68u, &passp);
                safe_rd32(0x01CD1918u, &mat);
                if (mat) {
                    safe_rd32(mat + 0x10u, &nam);   /* type-5 name accessor 0x4833A0 */
                    safe_rd32(mat + 0x58u, &m58);
                    if (m58) {
                        safe_rd32(m58 + 0x00u, &a0);
                        safe_rd32(m58 + 0x08u, &a1);
                        safe_rd32(m58 + 0x0Cu, &a2);
                        safe_rd32(m58 + 0x10u, &a3);
                    }
                    if (nam && ol_ptr_readable(nam, 1)) {
                        while (nn < 68) {
                            char c;
                            if (!ol_ptr_readable(nam + (uint32_t)nn, 1)) break;
                            c = *(volatile char *)(uintptr_t)(nam + (uint32_t)nn);
                            nm[nn++] = c ? c : '.';
                            if (!c) break;
                        }
                    }
                    if (nn == 0) { nm[0] = '?'; nm[1] = 0; }
                    nm[nn < 71 ? nn : 71] = 0;
                    if (passp > 8u) {
                        uint32_t d4 = 0;
                        tech = passp - 8u;             /* MaterialTechnique base */
                        safe_rd32(tech + 4u, &d4);
                        w6 = (d4 >> 16) & 0xFFFFu;      /* u16 passCount at +6 */
                        safe_rd32(passp + 0u, &vdecl);  /* pass[0].vertexDecl  */
                        safe_rd32(passp + 4u, &vsh);    /* pass[0].vertexShader */
                    }
                }
                if (shown++ < 8) {
                    printf("[p483398] ecx=%08X arg=%08X val=%08X pass=%08X tech=%08X "
                           "w6=%u vdecl=%08X vsh=%08X mat=%08X name='%s' m58=%08X "
                           "m58[0.8.C.10]=%08X,%08X,%08X,%08X\n",
                           (unsigned)ep->ContextRecord->Ecx, argp, val, passp, tech,
                           (unsigned)w6, vdecl, vsh, mat, nm, m58, a0, a1, a2, a3);
                    fflush(stdout);
                }
                {
                    uint32_t cbp = 0;
                    safe_rd32(ebp, &cbp);
                    ep->ContextRecord->Ebp = cbp;
                    ep->ContextRecord->Esp = ebp + 8u;
                    ep->ContextRecord->Eax = 0;
                    ep->ContextRecord->Eip = 0x0048879Cu;
                }
                return EXCEPTION_CONTINUE_EXECUTION;
            }
        }
        /* SV_InitGameProgs 0x617176 normalizes the vector at [0x77E7D28]+0x48.
         * With the real map entity lump the engine leaves that global NULL, so
         * the call becomes fn(0x48).  Substitute a zeroed host world object so
         * the normalize (which maps the zero vector to (1,1,1)) succeeds; the
         * caller's Edx is the same vector pointer and must be fixed too. */
        if ((uint32_t)(uintptr_t)ep->ExceptionRecord->ExceptionAddress == 0x007669A6u &&
            ep->ContextRecord && (uint32_t)ep->ContextRecord->Ecx < 0x10000u) {
            printf("[zonefix] 77E7D28 NULL -> host world vec\n");
            fflush(stdout);
            *(volatile uint32_t *)(uintptr_t)0x077E7D28u = (uint32_t)(uintptr_t)g_world_vec;
            /* ESI was already loaded from 0x77E7D28 before this call and the
             * caller (0x61716A) keeps using it (+0x54 at 0x6171C1), so repair
             * ESI too or the next normalize faults at 0x764D23. */
            ep->ContextRecord->Esi = (uint32_t)(uintptr_t)g_world_vec;
            ep->ContextRecord->Ecx = (uint32_t)(uintptr_t)(g_world_vec + 0x48);
            ep->ContextRecord->Edx = (uint32_t)(uintptr_t)(g_world_vec + 0x48);
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        /* ignore debug prints (0x40010006) and other informational exceptions. */
        if (code >= 0x80000000u && !g_fault_ep) {
            g_fault_ep = ep;
            dump_fault_live(ep);
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static void apply_client_skips(void)
{
    size_t i;
    for (i = 0; i < sizeof(kSkipRvas) / sizeof(kSkipRvas[0]); ++i) {
        uint8_t *p = (uint8_t *)(uintptr_t)(ENGINE_BASE + kSkipRvas[i]);
        DWORD old = 0;
        if (kSkipRvas[i] == 0x000F69E0u) {
            /* Partial skip: enter at 0x4F69E0, jump to 0x4F6A12, past the
             * render-thread wait but before the useful tail.
             *
             * The function opens with `push esi` (0x56) and closes with
             * `pop esi; ret` at 0x4F6A89, so the stub MUST replay that push --
             * jumping straight to 0x4F6A12 leaves ESP 4 bytes short and the
             * final `ret` jumps to garbage (this was the source of the
             * repeated `call 0x8` crashes). */
            if (getenv("OL_NOSKIPRENDER")) continue;
            if (VirtualProtect(p, 8, PAGE_EXECUTE_READWRITE, &old)) {
                uint8_t *stub = (uint8_t *)VirtualAlloc(NULL, 32, MEM_COMMIT | MEM_RESERVE,
                                                        PAGE_EXECUTE_READWRITE);
                if (stub) {
                    int32_t rel;
                    stub[0] = 0x56;                    /* replay push esi */
                    stub[1] = 0xE9;                    /* jmp 0x4F6A12 */
                    rel = (int32_t)((uintptr_t)(p + 0x32) - (uintptr_t)(stub + 6));
                    *(int32_t *)(stub + 2) = rel;
                    p[0] = 0xE9;
                    rel = (int32_t)((uintptr_t)stub - (uintptr_t)(p + 5));
                    *(int32_t *)(p + 1) = rel;
                    VirtualProtect(p, 8, old, &old);
                    printf("[probe] render wait skipped: 0x4F69E0 -> 0x4F6A12 (esi replayed)\n");
                }
            }
            continue;
        }        if (VirtualProtect(p, 8, PAGE_EXECUTE_READWRITE, &old)) {
            p[0] = 0x33; p[1] = 0xC0; p[2] = 0xC3;   /* xor eax,eax ; ret */
            for (int k = 3; k < 8; ++k) p[k] = 0xCC;
            VirtualProtect(p, 8, old, &old);
        }
    }
    /* Restore stale live-dump hooks in Com_Frame_Try_Block_Function (0x4FE220 / 0x4FE735)
     * that jump to unmapped 0x569B3149 / 0x569B32D9. */
    {
        uint8_t *f0 = (uint8_t *)(uintptr_t)(ENGINE_BASE + 0x000FE220u);
        uint8_t *f1 = (uint8_t *)(uintptr_t)(ENGINE_BASE + 0x000FE735u);
        DWORD old = 0;
        if (f0[0] == 0xE8 && f0[5] == 0x0C && VirtualProtect(f0, 8, PAGE_EXECUTE_READWRITE, &old)) {
            f0[0] = 0x55; f0[1] = 0x8B; f0[2] = 0xEC; f0[3] = 0x83; f0[4] = 0xEC;
            VirtualProtect(f0, 8, old, &old);
            printf("[probe] restored 0x4FE220 prologue\n");
        }
        if (f1[0] == 0xE8 && f1[5] == 0x5D && VirtualProtect(f1, 8, PAGE_EXECUTE_READWRITE, &old)) {
            f1[0] = 0x5F; f1[1] = 0x5E; f1[2] = 0x5B; f1[3] = 0x8B; f1[4] = 0xE5;
            VirtualProtect(f1, 8, old, &old);
            printf("[probe] restored 0x4FE735 epilogue\n");
        }
    }
    /* fileSysCheck.cfg is the client's file-integrity manifest.  A dedicated
     * server has no use for it and the file is not on disk, but the code after
     * the load assumes the manifest object exists and calls through its vtable
     * (0x4F6A76 uses 0x7658D80, which is all zeros) -> `call [0x8]`.
     *
     * Do NOT jump from 0x4F6A17 to 0x4F6A44: that landing point expects the two
     * arguments the failed call leaves on the stack, so skipping the pushes
     * unbalances ESP and breaks everything after it.  Instead neutralise only
     * the failure report by forcing 0x4F6A2C's `jg` (see kBytePatches), which
     * keeps every push/pop intact. */
    {
        /* Did Com_Init return?  Patch 0x4FDA08 (`mov ebx,[0xca819c]`, 6 bytes)
         * with a probe that logs and replays it. */
        uint8_t *p = (uint8_t *)(uintptr_t)(ENGINE_BASE + 0x000FDA08u);
        uint8_t *stub;
        DWORD old = 0;
        int32_t rel;
        if (p[0] == 0x8B && p[1] == 0x1D) {
            stub = (uint8_t *)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE,
                                           PAGE_EXECUTE_READWRITE);
            if (stub) {
                stub[0] = 0x60;
                stub[1] = 0x68;
                *(uint32_t *)(stub + 2) = 0x004FDA08u;
                stub[6] = 0xE8;
                rel = (int32_t)((uintptr_t)&mark_probe_id - (uintptr_t)(stub + 11));
                *(int32_t *)(stub + 7) = rel;
                stub[11] = 0x83; stub[12] = 0xC4; stub[13] = 0x04;
                stub[14] = 0x61;
                stub[15] = 0x8B; stub[16] = 0x1D;             /* replay */
                *(uint32_t *)(stub + 17) = *(uint32_t *)(p + 2);
                stub[21] = 0xE9;
                rel = (int32_t)((uintptr_t)(p + 6) - (uintptr_t)(stub + 26));
                *(int32_t *)(stub + 22) = rel;
                if (VirtualProtect(p, 8, PAGE_EXECUTE_READWRITE, &old)) {
                    p[0] = 0xE9;
                    rel = (int32_t)((uintptr_t)stub - (uintptr_t)(p + 5));
                    *(int32_t *)(p + 1) = rel;
                    VirtualProtect(p, 8, old, &old);
                    printf("[probe] post-Com_Init probe installed\n");
                }
            }
        }
    }
    /* 0x4F3055: `push esi; call ebx; add esp,4`.  ebx is a command handler
     * taken from the table at 0x3402818, which the dump left populated with
     * pointers from the dumping process; a null entry turns into `call 0`.
     * Jump over the push/call/add so an unregistered command is simply
     * skipped instead of executed. */
    {
        uint8_t *p = (uint8_t *)(uintptr_t)(ENGINE_BASE + 0x000F3055u);
        DWORD old = 0;
        if (p[0] == 0x56 && p[1] == 0xFF && p[2] == 0xD3 &&
            VirtualProtect(p, 8, PAGE_EXECUTE_READWRITE, &old)) {
            p[0] = 0xEB;   /* jmp */
            p[1] = 0x05;   /* +5: past call ebx (2) and add esp,4 (3) */
            VirtualProtect(p, 8, old, &old);
            printf("[probe] command dispatch guarded at 0x4F3055\n");
        }
    }
    for (i = 0; i < sizeof(kBytePatches) / sizeof(kBytePatches[0]); ++i) {
        uint8_t *q = (uint8_t *)(uintptr_t)(ENGINE_BASE + kBytePatches[i].rva);
        DWORD old = 0;
        if (VirtualProtect(q, 8, PAGE_EXECUTE_READWRITE, &old)) {
            q[kBytePatches[i].off] = kBytePatches[i].val;
            VirtualProtect(q, 8, old, &old);
            printf("[probe] patch %#x:%u = %#x\n",
                   kBytePatches[i].rva, kBytePatches[i].off, kBytePatches[i].val);
        }
    }
    if (getenv("OL_SKIP_RINIT")) {
        /* Diagnostic: 0x5C2CD0 is renderer / font / console init, reached from
         * Com_Init at 0x4FD68F; it blocks inside 0xBE68E0 (D3D device init).
         * A headless server has no use for it.  Neutralise the whole routine
         * so we can see whether Com_Init then completes. */
        uint8_t *q = (uint8_t *)(uintptr_t)(ENGINE_BASE + 0x001C2CD0u);
        DWORD old = 0;
        if (VirtualProtect(q, 8, PAGE_EXECUTE_READWRITE, &old)) {
            q[0] = 0xC3;   /* ret */
            VirtualProtect(q, 8, old, &old);
            printf("[probe] OL_SKIP_RINIT: 0x5C2CD0 -> ret\n");
        }
    }
    if (getenv("OL_FIXA")) {
        /* Surgical fix for the Sys_RunWorker(1) deadlock.  The host idles the
         * render thread (engine worker slot 1), so slot 1 is never registered.
         * 0xBE68E8 is `push 1` (the worker index passed to Sys_RunWorker at
         * 0xBE68EA); changing the immediate to 0 makes it Sys_RunWorker(0), and
         * since the caller (main thread) is worker 0, 0x67C17F self-affinity
         * returns immediately -- no SwitchToFiber, no deadlock -- while keeping
         * every side effect of 0xBE68E0/0x5C2CD0 (incl. [0xC7AF690]=1). */
        uint8_t *q = (uint8_t *)(uintptr_t)(ENGINE_BASE + 0x007E68E8u);
        DWORD old = 0;
        if (q[0] == 0x6A && q[1] == 0x01 &&
            VirtualProtect(q, 8, PAGE_EXECUTE_READWRITE, &old)) {
            q[1] = 0x00;   /* push 1 -> push 0 */
            VirtualProtect(q, 8, old, &old);
            printf("[probe] OL_FIXA: 0xBE68E8 push 1 -> push 0\n");
        }
    }
    if (getenv("OL_ZONEFIRST")) {
        /* The renderer init at 0x4FD68F loads default materials ($white/$black)
         * from the asset DB, but the DB is empty until the zone load at 0x4FD98B
         * runs (later in Com_Init).  Redirect 0x4FD68F through a stub that runs
         * the zone load (0x4FE740, no args -- loads the default zone list) FIRST,
         * then the renderer init, so $white exists. */
        uint8_t *stub = (uint8_t *)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE,
                                                PAGE_EXECUTE_READWRITE);
        uint8_t *p = (uint8_t *)(uintptr_t)(ENGINE_BASE + 0x000FD68Fu);
        DWORD old = 0;
        int32_t rel;
        if (stub && (p[0] == 0xE8 || p[0] == 0xE9)) {
            stub[0] = 0xE8;   /* call 0x4FE740 (zone load) */
            rel = (int32_t)((ENGINE_BASE + 0x000FE740u) - (uintptr_t)(stub + 5));
            *(int32_t *)(stub + 1) = rel;
            stub[5] = 0xE8;   /* call 0x5C2CD0 (renderer init) */
            rel = (int32_t)((ENGINE_BASE + 0x001C2CD0u) - (uintptr_t)(stub + 10));
            *(int32_t *)(stub + 6) = rel;
            stub[10] = 0xE9;  /* jmp 0x4FD694 (resume Com_Init) */
            rel = (int32_t)((ENGINE_BASE + 0x000FD694u) - (uintptr_t)(stub + 15));
            *(int32_t *)(stub + 11) = rel;
            if (VirtualProtect(p, 8, PAGE_EXECUTE_READWRITE, &old)) {
                p[0] = 0xE9;
                rel = (int32_t)((uintptr_t)stub - (uintptr_t)(p + 5));
                *(int32_t *)(p + 1) = rel;
                VirtualProtect(p, 8, old, &old);
                printf("[probe] OL_ZONEFIRST: 0x4FD68F -> zone_load; renderer_init\n");
            }
        }
    }
    if (getenv("OL_INLINE_RUNWORKER")) {
        /* 0x67C222 `push eax` (50) + 0x67C223 `call edi` (FF D7): Sys_RunWorker
         * switches into the CALLER thread's own worker fiber (0x7886fc0[idx]),
         * whose 0x67C2F0 loop never switches back when no command is pending --
         * so the main thread deadlocks inside Com_Init's renderer init.  NOP the
         * push+call so the target fn runs inline on the caller's fiber instead,
         * keeping the stack balanced (0x67C225 `call esi` follows). */
        uint8_t *q = (uint8_t *)(uintptr_t)(ENGINE_BASE + 0x0027C222u);
        DWORD old = 0;
        if (q[0] == 0x50 && q[1] == 0xFF && q[2] == 0xD7 &&
            VirtualProtect(q, 8, PAGE_EXECUTE_READWRITE, &old)) {
            q[0] = 0x90; q[1] = 0x90; q[2] = 0x90;
            VirtualProtect(q, 8, old, &old);
            printf("[probe] OL_INLINE_RUNWORKER: 0x67C222 push+call -> nop\n");
        }
    }
}

int ol_probe_run(void)
{
    uint32_t *iat = (uint32_t *)(uintptr_t)IAT_BEGIN;
    const uint32_t count = (IAT_END - IAT_BEGIN) / 4;
    uint8_t *stubs;
    DWORD old_prot = 0;
    uint32_t i, bound = 0;
    char line[160], h1[12], d1[12];
    int n;

    if (ol_boot_static_check() != 0) return 10;
    {
        int am = ol_addrbook_init();
        printf("[addr] anchor book %s (missing=%d) last=%s\n",
               am ? "INCOMPLETE" : "READY", am, ol_addr_last_error());
        fflush(stdout);
    }

    {
        const char *uc = getenv("OL_USERCMD_TEST");
        if (uc && *uc) {
            int mm = ol_usercmd_selftest(uc);
            printf("[ucselftest] %s (mismatches=%d)\n", mm == 0 ? "PASS" : "FAIL", mm);
            fflush(stdout);
            return mm == 0 ? 0 : 30;
        }
    }
    {
        const char *snt = getenv("OL_SNAP_TEST");
        if (snt && *snt) {
            int fails = ol_snapshot_selftest();
            fflush(stdout);
            return fails == 0 ? 0 : 37;
        }
    }
    {
        const char *st = getenv("OL_SERVER_TEST");
        if (st && *st) {
            int fails = ol_server_selftest();
            fflush(stdout);
            return fails == 0 ? 0 : 36;
        }
    }
    {
        const char *ft = getenv("OL_FIRE_TEST");
        if (ft && *ft) {
            int fails = ol_fire_selftest();
            fflush(stdout);
            return fails == 0 ? 0 : 35;
        }
    }
    {
        const char *ct = getenv("OL_COMBAT_TEST");
        if (ct && *ct) {
            int fails = ol_combat_selftest();
            fflush(stdout);
            return fails == 0 ? 0 : 34;
        }
    }
    {
        const char *wt = getenv("OL_WEAPON_TEST");
        if (wt && *wt) {
            int fails = ol_weapondef_selftest();
            fflush(stdout);
            return fails == 0 ? 0 : 33;
        }
    }
    {
        const char *eq = getenv("OL_EQUIP_TEST");
        if (eq && *eq) {
            int fails = ol_equip_selftest();
            fflush(stdout);
            return fails == 0 ? 0 : 32;
        }
    }
    {
        const char *nv = getenv("OL_NAV_TEST");
        if (nv && *nv) {
            int fails = ol_nav_selftest();
            fflush(stdout);
            return fails == 0 ? 0 : 38;
        }
    }
    {
        const char *gs = getenv("OL_GSC_TEST");
        if (gs && *gs) {
            int fails = ol_gsc_selftest();
            fflush(stdout);
            return fails == 0 ? 0 : 39;
        }
    }
    {
        const char *gt = getenv("OL_GAME_TEST");
        if (gt && *gt) {
            static ol_game_t g;
            static const float sp[6] = { 355.0f, 1371.0f, 0.0f,
                                         872.0f, 996.0f, -12.0f };
            static const float sp_yaw[2] = { 90.0f, 0.0f };
            float out[24];
            int n, ok = 1, killed;
            ol_game_set_spawns(sp, sp_yaw, 2);
            ol_game_init(&g, 1000);
            ol_game_join(&g, 0, 0, NULL, 0.0f);
            printf("[gametest] join: alive=%d hp=%d at=(%.0f %.0f %.0f) state=%d\n",
                   g.players[0].alive, g.players[0].health,
                   g.players[0].origin[0], g.players[0].origin[1],
                   g.players[0].origin[2], g.state);
            ok &= g.players[0].alive && g.players[0].health == 100 && g.state == 1;
            killed = ol_game_damage(&g, 0, 60, -1);
            printf("[gametest] hit60: killed=%d hp=%d\n", killed, g.players[0].health);
            ok &= !killed && g.players[0].health == 40;
            killed = ol_game_damage(&g, 0, 60, -1);
            printf("[gametest] hit60: killed=%d hp=%d respawn_at=%u\n",
                   killed, g.players[0].health, g.players[0].respawn_at_ms);
            ok &= killed && !g.players[0].alive && g.players[0].respawn_at_ms == 4000;
            n = ol_game_tick(&g, 3999, out);
            printf("[gametest] tick3999: respawned=%d\n", n);
            ok &= n == 0;
            n = ol_game_tick(&g, 4001, out);
            printf("[gametest] tick4001: respawned=%d alive=%d hp=%d at=(%.0f %.0f %.0f)\n",
                   n, g.players[0].alive, g.players[0].health,
                   g.players[0].origin[0], g.players[0].origin[1],
                   g.players[0].origin[2]);
            ok &= n == 1 && g.players[0].alive && g.players[0].health == 100;
            /* out_origins is indexed by CLIENT SLOT, not by "nth respawn":
             * leave client0 disconnected so only client1 respawns and verify
             * the origin lands at out[3..5]. */
            {
                int q;
                for (q = 0; q < 24; ++q) out[q] = -12345.0f;
                ol_game_init(&g, 0);
                g.respawn_delay_ms = 1000;
                ol_game_join(&g, 0, 0, NULL, 0.0f);
                ol_game_join(&g, 1, 1, NULL, 0.0f);
                ol_game_leave(&g, 0);
                ol_game_damage(&g, 1, 999, -1);
                n = ol_game_tick(&g, 1001, out);
                printf("[gametest] origin index: n=%d out[0]=%.0f out[3]=%.0f out[4]=%.0f out[5]=%.0f\n",
                       n, out[0], out[3], out[4], out[5]);
                ok &= n == 1 && out[0] == -12345.0f &&
                      out[3] != -12345.0f && out[4] != -12345.0f && out[5] != -12345.0f;
            }
            /* round time limit -> intermission -> next round */
            ol_game_init(&g, 0);
            ol_game_join(&g, 0, 0, NULL, 0.0f);
            g.time_limit_ms = 1000;
            n = ol_game_tick(&g, 1500, out);
            printf("[gametest] timelimit: state=%d n=%d\n", g.state, n);
            ok &= g.state == 2;
            n = ol_game_tick(&g, 1500 + g.intermission_ms + 1, out);
            printf("[gametest] round2: state=%d round=%d n=%d alive=%d\n",
                   g.state, g.round, n, g.players[0].alive);
            ok &= g.state == 1 && g.round == 2 && g.players[0].alive;
            /* score limit -> game over with winner */
            ol_game_init(&g, 0);
            ol_game_join(&g, 0, 0, NULL, 0.0f);
            ol_game_join(&g, 1, 1, NULL, 0.0f);
            g.score_limit = 1;
            ol_game_damage(&g, 0, 100, 1);
            printf("[gametest] scorelimit: state=%d winner=%d score1=%d\n",
                   g.state, g.winner_team, g.team_score[1]);
            ok &= g.state == 3 && g.winner_team == 1 && g.team_score[1] == 1;
            /* friendly fire must not score for the killer's own team */
            {
                int score0, kills0;
                ol_game_init(&g, 0);
                ol_game_join(&g, 0, 0, NULL, 0.0f);
                ol_game_join(&g, 1, 0, NULL, 0.0f);
                g.score_limit = 1;
                score0 = g.team_score[0];
                kills0 = g.players[0].kills;
                ol_game_damage(&g, 1, 100, 0);   /* team kill */
                printf("[gametest] friendly: state=%d score0=%d->%d kills=%d->%d\n",
                       g.state, score0, g.team_score[0], kills0, g.players[0].kills);
                ok &= g.state == 1 && g.team_score[0] == score0 &&
                      g.players[0].kills == kills0;
                ok &= g.players[1].deaths == 1;
            }
            /* game over -> optional new match after restart_ms */
            {
                ol_game_init(&g, 0);
                ol_game_join(&g, 0, 0, NULL, 0.0f);
                ol_game_join(&g, 1, 1, NULL, 0.0f);
                g.score_limit = 1;
                g.restart_ms = 1000;
                ol_game_damage(&g, 0, 100, 1);
                n = ol_game_tick(&g, 999, out);
                ok &= g.state == 3;
                n = ol_game_tick(&g, 1000, out);
                printf("[gametest] restart: state=%d round=%d score1=%d alive=%d n=%d\n",
                       g.state, g.round, g.team_score[1],
                       g.players[1].alive, n);
                ok &= g.state == 1 && g.round == 1 && g.team_score[1] == 0 &&
                      g.players[1].alive && g.winner_team == -1;
            }
            /* join during game over must not start the match; leave is clean */
            {
                ol_game_init(&g, 0);
                ol_game_join(&g, 0, 0, NULL, 0.0f);
                ol_game_join(&g, 1, 1, NULL, 0.0f);
                g.score_limit = 1;
                ol_game_damage(&g, 0, 100, 1);     /* game over (team 1 wins) */
                ol_game_join(&g, 2, 0, NULL, 0.0f); /* late join */
                ok &= g.state == 3;
                ol_game_leave(&g, 0);
                ok &= !g.players[0].connected;
                ok &= ol_game_damage(&g, 0, 100, 1) == 0;
            }
            printf("[gametest] %s\n", ok ? "PASS" : "FAIL");
            fflush(stdout);
            return ok ? 0 : 31;
        }
    }

    const char *logpath = getenv("OL_PROBE_LOG");
    if (!logpath || !*logpath) logpath = "probe.log";
    g_log = CreateFileA(logpath, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (g_log == INVALID_HANDLE_VALUE) {
        printf("[probe] cannot create '%s' err=%lu -- falling back to stdout\n", logpath, GetLastError());
        g_log = GetStdHandle(STD_OUTPUT_HANDLE);
        if (g_log == NULL || g_log == INVALID_HANDLE_VALUE) { printf("[probe] no stdout either\n"); return 11; }
    }
    dump_modules();

    stubs = (uint8_t *)VirtualAlloc(NULL, count * STUB_STRIDE,
                                    MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (!stubs) { printf("[probe] VirtualAlloc stubs failed: %lu\n", GetLastError()); return 12; }
    g_stub_page = stubs;
    g_stub_count = count;
    printf("[probe] stub page=%p (%u stubs)\n", (void *)stubs, count);

    if (!VirtualProtect((LPVOID)(uintptr_t)IAT_BEGIN, IAT_END - IAT_BEGIN,
                        PAGE_READWRITE, &old_prot)) {
        printf("[probe] VirtualProtect IAT failed: %lu\n", GetLastError());
        return 13;
    }

    for (i = 0; i < count; ++i) {
        uint8_t *s = stubs + i * STUB_STRIDE;
        int32_t rel;
        if (!iat[i]) continue;                 /* zero separator: leave it */
        /* push idx */
        s[0] = 0x68;
        *(uint32_t *)(s + 1) = i;
        /* call ol_probe_log */
        s[5] = 0xE8;
        rel = (int32_t)((uintptr_t)&ol_probe_log - (uintptr_t)(s + 10));
        *(int32_t *)(s + 6) = rel;
        /* add esp,4 */
        s[10] = 0x83; s[11] = 0xC4; s[12] = 0x04;
        if (is_dummy_slot(IAT_BEGIN + i * 4)) {
            /* mov eax, ol_dummy_fn */
            s[13] = 0xB8;
            *(uint32_t *)(s + 14) = (uint32_t)(uintptr_t)&ol_dummy_fn;
            s[18] = 0xC3;
            for (n = 19; n < STUB_STRIDE; ++n) s[n] = 0xCC;
        } else {
            /* xor eax,eax ; ret */
            s[13] = 0x33; s[14] = 0xC0;
            s[15] = 0xC3;
            for (n = 16; n < STUB_STRIDE; ++n) s[n] = 0xCC;
        }
        iat[i] = (uint32_t)(uintptr_t)s;
        ++bound;
    }
    VirtualProtect((LPVOID)(uintptr_t)IAT_BEGIN, IAT_END - IAT_BEGIN, old_prot, &old_prot);

    /* Overlay the already-identified APIs (ol_iat.c) on top of the stubs, so
     * the probe only logs the slots we do not know yet. */
    {
        int known = ol_iat_bind_all();
        int extra = ol_iat_bind_extra("iat_extra.txt");
        printf("[probe] known-API overlay: %s, extra=%d\n", known ? "partial" : "ok", extra);
        printf("[probe] slot 0xCA8318=%#010x 0xCA8210=%#010x\n",
               *(volatile uint32_t *)(uintptr_t)0x00CA8318u,
               *(volatile uint32_t *)(uintptr_t)0x00CA8210u);
    }
    /* Material free-list guard (see ol_material_free_guard): replace the
     * type-5 free callback entry with a host implementation that refuses
     * non-pool nodes instead of corrupting the material pool. */
    if (getenv("OL_SKIP_UI")) {
        uint8_t *mp = (uint8_t *)(uintptr_t)(ENGINE_BASE + 0x0009B250u);
        DWORD mold = 0;
        if (mp[0] == 0x55 && mp[1] == 0x8B && mp[2] == 0xEC &&
            VirtualProtect(mp, 5, PAGE_EXECUTE_READWRITE, &mold)) {
            int32_t rel = (int32_t)((uintptr_t)&ol_material_free_guard - (uintptr_t)(mp + 5));
            mp[0] = 0xE9;
            *(int32_t *)(mp + 1) = rel;
            VirtualProtect(mp, 5, mold, &mold);
            printf("[probe] 0x49B250 material free guard installed\n");
        }
    }
    if (!getenv("OL_MIN")) {
        install_msgbox_hooks();
        install_77c930_probe();
        install_printf_probe();
        install_db_probe();
        install_db_miss_null_patch();
        install_technique_null_tolerance();
        install_wndproc_probe();
        install_va_hook();
        install_ct_hook();
        install_gs_hook();
        install_gs_entry_hook();
        install_raise_hook();
        install_wnd_hooks();
        install_sleep_probe();
        install_trace_wrappers(stubs, count);
    }
    install_localization_probe();
    install_ifs_open_probe();
    install_frame_probe();
    install_calib_probe();
    /* The dump DB's configure_mp.csv load (0x4F9460: 0x49D3B0 then 0x49D3D0)
     * intermittently reports failure and calls Com_Error ("1146 %s" =
     * configure_mp.csv), which longjmps into Com_Init_Try_Block ->
     * WIN_INIT_ERROR -> exit 0.  Suppressing only the report is unsafe: when
     * the first lookup also returns 0 the function dereferences it at
     * 0x4F949C.  Its caller 0x4FB130 handles a 0 return gracefully
     * (`test al,al; je return`), so make the whole loader return 0.  The only
     * caller is 0x4FB143 in Com_Init's map-config step. */
    {
        uint8_t *p = (uint8_t *)(uintptr_t)0x004F9460u;
        DWORD o = 0;
        if (p[0] == 0x55 && p[1] == 0x8B && p[2] == 0xEC &&
            VirtualProtect(p, 7, PAGE_EXECUTE_READWRITE, &o)) {
            p[0] = 0x33; p[1] = 0xC0; p[2] = 0xC3;   /* xor eax,eax; ret */
            p[3] = 0x90; p[4] = 0x90; p[5] = 0x90; p[6] = 0x90;
            VirtualProtect(p, 7, o, &o);
            printf("[probe] configure_mp.csv loader stubbed to return 0 (0x4F9460)\n");
        }
    }
    /* 0x42CDC0 loads mp/playeranimtypes.txt each frame.  Force its load
     * branch and replace the DB read with host text (see ol_anim_fill). */
    {
        uint8_t *p = (uint8_t *)(uintptr_t)0x0042CE3Du;   /* 85 C0 74 04 */
        DWORD o = 0;
        if (p[0] == 0x85 && p[1] == 0xC0 && p[2] == 0x74 && p[3] == 0x04 &&
            VirtualProtect(p, 4, PAGE_EXECUTE_READWRITE, &o)) {
            p[0] = 0xEB; p[1] = 0x06; p[2] = 0x90; p[3] = 0x90;  /* jmp 0x42CE45 */
            VirtualProtect(p, 4, o, &o);
            printf("[probe] animtypes: DB status check bypassed\n");
        }
    }
    {
        uint8_t *q = (uint8_t *)(uintptr_t)0x0042CE4Du;   /* call 0x4A0060 */
        DWORD o = 0;
        if (q[0] == 0xE8 && VirtualProtect(q, 5, PAGE_EXECUTE_READWRITE, &o)) {
            int32_t rel = (int32_t)((uintptr_t)&ol_anim_fill -
                                    ((uintptr_t)0x0042CE4Du + 5));
            q[0] = 0xE8;
            q[1] = (uint8_t)(rel & 0xFF);
            q[2] = (uint8_t)((rel >> 8) & 0xFF);
            q[3] = (uint8_t)((rel >> 16) & 0xFF);
            q[4] = (uint8_t)((rel >> 24) & 0xFF);
            VirtualProtect(q, 5, o, &o);
            printf("[probe] animtypes: DB read replaced by host text (%u bytes)\n",
                   (unsigned)(sizeof(g_animtypes_text) - 1));
        }
    }
    /* 0x767FB0 reserves/commits an exactly-sized block, but its renderer/
     * image-upload callers address it as 64 KB tiles (see ol_zone_alloc64). */
    {
        uint8_t *p = (uint8_t *)(uintptr_t)0x00767FB0u;
        DWORD o = 0;
        if (p[0] == 0x55 && p[1] == 0x8B && p[2] == 0xEC && p[3] == 0x53 && p[4] == 0x8B &&
            VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &o)) {
            int32_t rel = (int32_t)((uintptr_t)&ol_zone_alloc64 -
                                    ((uintptr_t)0x00767FB0u + 5));
            p[0] = 0xE9;
            p[1] = (uint8_t)(rel & 0xFF);
            p[2] = (uint8_t)((rel >> 8) & 0xFF);
            p[3] = (uint8_t)((rel >> 16) & 0xFF);
            p[4] = (uint8_t)((rel >> 24) & 0xFF);
            VirtualProtect(p, 5, o, &o);
            printf("[probe] zone allocator 0x767FB0 rounded to 64KB\n");
        }
    }
    install_thread_sampler();
    printf("[probe] CS slots: enter=%#010x leave=%#010x exit=%#010x ct=%#010x\n",
           *(volatile uint32_t *)(uintptr_t)0x00CA819Cu,
           *(volatile uint32_t *)(uintptr_t)0x00CA8190u,
           *(volatile uint32_t *)(uintptr_t)0x00CA8318u,
           *(volatile uint32_t *)(uintptr_t)0x00CA81C0u);

    whex(bound, h1); wdec(bound, d1);
    n = 0;
    {
        const char *p = "[probe] bound "; while (*p) line[n++] = *p++;
        for (i = 0; d1[i]; ++i) line[n++] = d1[i];
        p = " stubs, calling engine CRT\r\n"; while (*p) line[n++] = *p++;
    }
    wfile(line, n);

    printf("[probe] bound %u stubs -> probe.log, calling 0x%X\n",
           bound, (unsigned)(ENGINE_BASE + RVA_WINMAIN_CRT));

    /* Everything that layers over the IAT must have run by now, including the
     * trace wrappers inside install_trace_wrappers().  Only here are the
     * host-implemented slots guaranteed to win; an earlier call is silently
     * overwritten by the wrappers, which is what made the VerQueryValueA
     * override ineffective. */
    {
        extern void ol_iat_install_host_slots(void);
        ol_iat_install_host_slots();
    }
    {
        extern void ol_null_d3d9_install(void);
        ol_null_d3d9_install();   /* intercept LoadLibraryA/GetProcAddress for d3d9.dll */
        /* Baked renderer scratch pointers: the snapshot froze several image
         * globals to the dumping process's heap VAs (e.g. 0x14F114A0 at
         * 0x1968AFC, written through by 0xBDA200).  Replace them with real
         * writable buffers so init can proceed. */
        {
            static const uint32_t scratch_ptrs[] = { 0x01968AFCu };
            size_t si;
            for (si = 0; si < sizeof(scratch_ptrs) / sizeof(scratch_ptrs[0]); ++si) {
                void *buf = VirtualAlloc(NULL, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
                if (buf) *(uint32_t *)(uintptr_t)scratch_ptrs[si] = (uint32_t)(uintptr_t)buf;
            }
        }
        /* 0x84ABB14 is a baked dump-heap pointer ("local client"/view object)
         * that no engine code initializes in our host.  SV-frame code
         * (0x6185D5: mov ecx,[0x84ABB14]; call 0xB9A0F0; mov edx,[eax+0x20])
         * dereferences it once the listen-server snapshot path runs, which is
         * the late 0x6185E4 crash.  With it zeroed the caller takes the
         * "no local client" branch. */
        *(volatile uint32_t *)(uintptr_t)0x084ABB14u = 0;
        *(volatile uint32_t *)(uintptr_t)0x084ABB08u = 0;
        /* Same dump-pointer family: 0x84ABA70/0x84ABA74 hold the DW logon
         * process heap pointers 0x397D3488/0x397D3700 in the image. */
        *(volatile uint32_t *)(uintptr_t)0x084ABA70u = 0;
        *(volatile uint32_t *)(uintptr_t)0x084ABA74u = 0;
    }
    install_createfile_probe();
    printf("[probe] final slots: verquery=%#010x exit=%#010x enter=%#010x\n",
           *(volatile uint32_t *)(uintptr_t)0x00CA84BCu,
           *(volatile uint32_t *)(uintptr_t)0x00CA8318u,
           *(volatile uint32_t *)(uintptr_t)0x00CA819Cu);
    apply_client_skips();
    if (ol_engine_env_prepare() != 0) return 14;
    if (ol_engine_make_executable() != 0) return 15;
    {
        extern int ol_engine_set_asset_path(void);
        extern int ol_engine_flatten_zone_prefix(void);
        if (ol_engine_set_asset_path() != 0) return 16;
        if (ol_engine_flatten_zone_prefix() != 0) return 17;
    }
    {
        _invalid_parameter_handler oldh;
        oldh = _set_invalid_parameter_handler(invalid_param_noop);
        printf("[probe] invalid-parameter handler installed (was %p)\n", (void *)oldh);
    }
    AddVectoredExceptionHandler(1, veh_first_chance);
    /* The engine's D3D9 bring-up (0xBE63AC) LoadLibraryA("d3d9.dll"), caches
     * Direct3DCreate9Ex (0x11C41EC), then FreeLibrary's the handle at 0xBE63CF
     * BEFORE calling the cached proc.  In the original client d3d9 is already
     * resident (refcount > 1) so FreeLibrary does not unload it; in this
     * standalone host we are the only loader, so FreeLibrary unloads d3d9 and
     * the cached proc address becomes unmapped -> execute fault at the call.
     * Hold a reference for the whole process so the engine's FreeLibrary is a
     * decrement, not an unload. */
    {
        HMODULE hd3d9 = LoadLibraryA("d3d9.dll");
        printf("[probe] preloaded d3d9.dll = %p (hold ref)\n", (void *)hd3d9);
    }
    fflush(stdout);

    /* The engine creates the render thread (body 0xBE23F0) early in Com_Init
     * and later blocks in 0xBEC9B0 ("wait renderer") until that thread sets
     * [0x10BA354] = 1.  A headless server never runs the renderer, so claim
     * the started state up front: the wait loop then falls through instead of
     * parking the main thread in Sleep(1) forever. */
    if (!getenv("OL_KEEPRENDER")) {
        *(volatile uint32_t *)(uintptr_t)0x010BA354u = 1;
        printf("[probe] render-wait flag 0x10BA354 := 1 (headless)\n");
    }
    if (!getenv("OL_NOWATCH_1968")) {
        DWORD wold = 0;
        if (VirtualProtect((LPVOID)(uintptr_t)0x01968000u, 0x1000, PAGE_READONLY, &wold)) {
            g_wp_armed = 1;
            printf("[probe] write-watch armed on 0x01968000..0x01969000\n");
        } else {
            printf("[probe] write-watch arm FAILED err=%lu\n", (unsigned long)GetLastError());
        }
    }
    if (g_wp_armed && getenv("OL_WATCH_TEST")) {
        printf("[probe] watch self-test: writing 0 to 0x019689C4 (expect a watch line)\n");
        fflush(stdout);
        *(volatile uint32_t *)(uintptr_t)0x019689C4u = 0;
        printf("[probe] watch self-test done\n");
        fflush(stdout);
    }

    if (getenv("OL_SVDRIVE")) {
        /* Waypoints for the listen-server chain.  Lengths are whole
         * instructions (verified): cmp byte[mem],0 = 7; prologues = 6/8. */
        install_copy_mark(0x000758D0u, 6);   /* frame wrapper entry */
        install_copy_mark(0x00217700u, 7);   /* SV_Map entry */
        install_copy_mark(0x002172E0u, 8);   /* SV_SpawnServer entry */
        install_copy_mark(0x00216F60u, 6);   /* SV_InitGameProgs entry */
        install_copy_mark(0x000EA390u, 6);   /* G_InitGame entry */
        install_copy_mark(0x000EC500u, 6);   /* spawn-entity loop entry */
        install_copy_mark(0x00217045u, 6);   /* mov edx,[0x77E1C98] before spawn */
        install_copy_mark(0x00217750u, 6);   /* SV_RunFrame entry */
        /* The entry hook at 0xC427F0 is NOT installed by OL_ZCOPY: replacing
         * this memmove changes boot behaviour (no SV_Map) even though the
         * overlap semantics are preserved here.  It stays behind the explicit
         * OL_ZCOPY_ENTRY diagnostic switch. */
        if (getenv("OL_ZCOPY") || getenv("OL_ZCOPY_SITES") ||
            getenv("OL_DXT_GATE")) install_zcopy_probe();
        if (getenv("OL_ZCOPY_ENTRY")) install_eng_memcpy_probe();
        if (!getenv("OL_NO_ZBUF")) install_zonebuf_patch();
        printf("[probe] OL_SVDRIVE: SV chain marks installed\n");
    }
    if (getenv("OL_SKIP_FRAME1")) {
        /* Suppress even the first Com_Frame call; ol_svdrive_setup() will be
         * run from the WinMain loop mark instead. */
        static const uint32_t nop_sites[2] = { 0x0077FA64u, 0x0077FA69u };
        int ni;
        for (ni = 0; ni < 2; ++ni) {
            uint8_t *p = (uint8_t *)(uintptr_t)nop_sites[ni];
            DWORD o = 0;
            if (VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &o)) {
                p[0] = p[1] = p[2] = p[3] = p[4] = 0x90;
                VirtualProtect(p, 5, o, &o);
            }
        }
        printf("[probe] OL_SKIP_FRAME1: Com_Frame call sites NOPed up front\n");
    }
    install_soundalias_wait();
    __try {
        ((void (__stdcall *)(void))(uintptr_t)(ENGINE_BASE + RVA_WINMAIN_CRT))();
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        EXCEPTION_POINTERS *ep = g_fault_copy.ExceptionRecord ? &g_fault_copy : NULL;
        uint32_t code;
        uint32_t at;
        char line[200], h1[12], h2[12];
        int m = 0;
        const char *p;
        if (!ep) {
            printf("[fault] exception reached the main handler without a captured context\n");
            return 3;
        }
        code = ep->ExceptionRecord->ExceptionCode;
        at = (uint32_t)(uintptr_t)ep->ExceptionRecord->ExceptionAddress;
        whex(code, h1); whex(at, h2);
        p = "[fault] code="; while (*p) line[m++] = *p++;
        for (n = 0; h1[n]; ++n) line[m++] = h1[n];
        p = " at="; while (*p) line[m++] = *p++;
        for (n = 0; h2[n]; ++n) line[m++] = h2[n];
        line[m++] = '\r'; line[m++] = '\n';
        wfile(line, m);
        log_fault_module(at);
        {
            char l2[200], h3[12], h4[12], h5[12];
            uint32_t info0 = 0, info1 = 0, ebp = 0;
            int q = 0;
            const char *p2;
            if (ep->ExceptionRecord->NumberParameters > 1) {
                info0 = (uint32_t)ep->ExceptionRecord->ExceptionInformation[0];
                info1 = (uint32_t)ep->ExceptionRecord->ExceptionInformation[1];
            }
            if (ep->ContextRecord) ebp = (uint32_t)ep->ContextRecord->Ebp;
            whex(info0, h3); whex(info1, h4); whex(ebp, h5);
            p2 = "[faultinfo] op="; while (*p2) l2[q++] = *p2++;
            for (n = 0; h3[n]; ++n) l2[q++] = h3[n];
            p2 = " access="; while (*p2) l2[q++] = *p2++;
            for (n = 0; h4[n]; ++n) l2[q++] = h4[n];
            p2 = " ebp="; while (*p2) l2[q++] = *p2++;
            for (n = 0; h5[n]; ++n) l2[q++] = h5[n];
            l2[q++] = '\r'; l2[q++] = '\n';
            wfile(l2, q);
            if (ep->ContextRecord) dump_stack_raw((uint32_t)ep->ContextRecord->Esp);
            __try {
                int i;
                for (i = 0; i < 20 && ebp > 0x10000u && !(ebp & 3u) && ebp < 0x7FFE0000u; ++i) {
                    uint32_t ra, nx;
                    if (!ol_ptr_readable(ebp, 8)) break;
                    ra = *(uint32_t *)(uintptr_t)(ebp + 4);
                    nx = *(uint32_t *)(uintptr_t)ebp;
                    int z = 0;
                    const char *p3 = "[faultstack] #";
                    char h6[12];
                    if (!ra) break;
                    while (*p3) l2[z++] = *p3++;
                    l2[z++] = (char)('0' + (i / 10) % 10);
                    l2[z++] = (char)('0' + i % 10);
                    p3 = " ra="; while (*p3) l2[z++] = *p3++;
                    whex(ra, h6);
                    for (n = 0; h6[n]; ++n) l2[z++] = h6[n];
                    l2[z++] = '\r'; l2[z++] = '\n';
                    wfile(l2, z);
                    ebp = nx;
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { (void)0; }
        }
        dump_ring();
        printf("[probe] fault code=%s at=%s\n", h1, h2);
    }

    /* Only reached if the engine returns.  Dump the dependency summary. */
    {
        uint32_t k;
        for (k = 0; k < g_distinct; ++k) {
            char out[160]; int m = 0;
            const char *p = "[used] slot ";
            while (*p) out[m++] = *p++;
            whex(g_seen_va[k], h1);
            for (i = 0; h1[i]; ++i) out[m++] = h1[i];
            p = " calls="; while (*p) out[m++] = *p++;
            wdec(g_seen_count[k], d1);
            for (i = 0; d1[i]; ++i) out[m++] = d1[i];
            p = " first_site="; while (*p) out[m++] = *p++;
            whex(g_seen_site[k], h1);
            for (i = 0; h1[i]; ++i) out[m++] = h1[i];
            out[m++] = '\r'; out[m++] = '\n';
            wfile(out, m);
        }
        printf("[probe] returned: calls=%u distinct=%u\n", g_calls, g_distinct);
    }
    return 0;
}
