// ol_iw4x_addr.c
/*
 * ol_iw4x_addr.c -- CODOL 3.19 anchor book (see ol_iw4x_addr.h).
 *
 * Evidence policy:
 *   VERIFIED   -- byte-level proof exists in this repo's sources
 *                 (src/main.c anchor table, src/ol_boot.c static checks
 *                 against engine_319_clean.bin); the optional prologue
 *                 bytes are exactly those checks.
 *   RUNTIME    -- address observed executing in probe sessions
 *                 (HANDOFF_FOR_NEXT_AGENT.md); no pinned prologue yet.
 *   UNVERIFIED -- va==0: not located, or proven absent in this build.
 * This file must never contain an IW4X VA (0x44ADD0 / 0x460480 /
 * 0x4D1600 ...); the IW4X client tree is reference-only.
 */
#include <stdint.h>
#include <string.h>
#include "ol_iw4x_addr.h"

#define OL_ENGINE_BASE 0x00400000u

typedef struct {
    const char   *name;
    uint32_t      va;
    uint8_t       conv;
    uint8_t       state;
    uint8_t       required;
    uint8_t       prologue_len;
    const uint8_t *prologue;
} ol_addr_ent_t;

/* Prologue bytes from src/main.c and src/ol_boot.c static checks. */
static const uint8_t kP55[]    = { 0x55 };        /* push ebp          */
static const uint8_t kP55_8B[] = { 0x55, 0x8B };  /* push ebp; mov ... */
static const uint8_t kP6A58[]  = { 0x6A, 0x58 };  /* push 0x58         */
static const uint8_t kPE8[]    = { 0xE8 };        /* call ...          */
static const uint8_t kP8B[]    = { 0x8B };        /* mov ...           */

static const ol_addr_ent_t kAddrBook[] = {
    /* ---- entry chain (VERIFIED, src/ol_boot.c) ---- */
    { "WinMain",             0x0077EE40, OL_CONV_STDCALL, OL_ADDR_VERIFIED, 1, 1, kP55 },
    { "WinMainCRTStartup",   0x00C427DB, OL_CONV_STDCALL, OL_ADDR_VERIFIED, 0, 1, kPE8 },
    { "TmainCRTStartup",     0x00C4266E, OL_CONV_CDECL,   OL_ADDR_VERIFIED, 0, 2, kP6A58 },
    { "SecurityInitCookie",  0x00C527BB, OL_CONV_CDECL,   OL_ADDR_VERIFIED, 0, 1, kP8B },
    { "Com_Init_Try_Block",  0x004FD9B0, OL_CONV_CDECL,   OL_ADDR_VERIFIED, 1, 1, kP55 },
    { "Com_Init",            0x004FCEE0, OL_CONV_CDECL,   OL_ADDR_VERIFIED, 1, 1, kP55 },
    { "Com_Frame",           0x004FEA20, OL_CONV_CDECL,   OL_ADDR_VERIFIED, 1, 2, kP55_8B },

    /* ---- server (RUNTIME, HANDOFF 4.13/4.14/12.59/12.60) ---- */
    { "SV_Init",             0x00616A20, OL_CONV_UNKNOWN, OL_ADDR_RUNTIME,  1, 0, 0 },
    { "SV_Map",              0x00617700, OL_CONV_UNKNOWN, OL_ADDR_RUNTIME,  1, 0, 0 },
    { "SV_RunFrame",         0x00617750, OL_CONV_UNKNOWN, OL_ADDR_RUNTIME,  1, 0, 0 },
    { "SV_Shutdown",         0x006175C0, OL_CONV_THISCALL_EDI, OL_ADDR_RUNTIME, 1, 0, 0 },
    { "SV_SpawnServer",      0x006172E0, OL_CONV_UNKNOWN, OL_ADDR_RUNTIME,  0, 0, 0 },
    { "SV_InitGameProgs",    0x00616F60, OL_CONV_UNKNOWN, OL_ADDR_RUNTIME,  0, 0, 0 },
    { "G_InitGame",          0x004EA390, OL_CONV_CDECL,   OL_ADDR_VERIFIED, 1, 1, kP55 },
    { "G_Shutdown",          0x004EA7D0, OL_CONV_UNKNOWN, OL_ADDR_RUNTIME,  0, 0, 0 },
    { "G_SpawnEntitiesFromString", 0x004EBFB0, OL_CONV_CDECL, OL_ADDR_VERIFIED, 0, 1, kP55 },

    /* ---- movement / collision ---- */
    { "PMoveSingle",         0x0041CB40, OL_CONV_UNKNOWN, OL_ADDR_VERIFIED, 1, 1, kP55 },
    { "AngleVectors",        0x00767890, OL_CONV_CDECL,   OL_ADDR_VERIFIED, 1, 1, kP55 },
    { "SV_LinkEntity",       0x0074EF10, OL_CONV_UNKNOWN, OL_ADDR_VERIFIED, 0, 1, kP55 },
    { "SV_Trace",            0x0046E780, OL_CONV_UNKNOWN, OL_ADDR_VERIFIED, 1, 1, kP55 },
    { "CM_LoadMap",          0x00662D90, OL_CONV_THISCALL_ECX, OL_ADDR_RUNTIME, 1, 0, 0 },

    /* ---- GSC VM (static map, HANDOFF 12.67) ---- */
    { "GSC_VM_Interpret",    0x00A41F70, OL_CONV_UNKNOWN, OL_ADDR_RUNTIME,  0, 0, 0 },
    { "GSC_VM_Fetch",        0x00A41FF0, OL_CONV_UNKNOWN, OL_ADDR_RUNTIME,  0, 0, 0 },
    { "GSC_VM_Dispatch",     0x00A4200E, OL_CONV_UNKNOWN, OL_ADDR_RUNTIME,  0, 0, 0 },
    { "GSC_VM_JumpTable",    0x00A435F4, OL_CONV_DATA,    OL_ADDR_RUNTIME,  0, 0, 0 },

    /* ---- xasset / DB find ---- */
    { "DB_HashName",         0x0049C870, OL_CONV_THISCALL_ECX, OL_ADDR_RUNTIME, 1, 0, 0 },
    { "DB_LoadXAsset",       0x0049D3B0, OL_CONV_CDECL,   OL_ADDR_RUNTIME,  1, 0, 0 },
    { "DB_FindXAsset",       0x0049D3D0, OL_CONV_CDECL,   OL_ADDR_RUNTIME,  1, 0, 0 },
    { "Zone_Open",           0x0049ED40, OL_CONV_CDECL,   OL_ADDR_RUNTIME,  0, 0, 0 },
    { "Zone_Finalize",       0x0049F4D0, OL_CONV_CDECL,   OL_ADDR_RUNTIME,  0, 0, 0 },
    { "Zone_IsLoaded",       0x0049F180, OL_CONV_CDECL,   OL_ADDR_RUNTIME,  0, 0, 0 },

    /* ---- error / system paths ---- */
    { "Com_Error",           0x004F82E0, OL_CONV_CDECL,   OL_ADDR_RUNTIME,  0, 0, 0 },
    { "Sys_Error",           0x0077C930, OL_CONV_CDECL,   OL_ADDR_RUNTIME,  0, 0, 0 },
    { "ZonePrefix_Fn",       0x0077B3B0, OL_CONV_CDECL,   OL_ADDR_RUNTIME,  0, 0, 0 },

    /* ---- IAT block (src/ol_iat.c) ---- */
    { "IAT_Begin",           0x00CA8000, OL_CONV_DATA,    OL_ADDR_VERIFIED, 1, 0, 0 },
    { "IAT_WriteEnd",        0x00CA8764, OL_CONV_DATA,    OL_ADDR_VERIFIED, 1, 0, 0 },
    { "XC_A_InitTable",      0x00CA8768, OL_CONV_DATA,    OL_ADDR_VERIFIED, 0, 0, 0 },

    /* ---- engine globals (data) ---- */
    { "TLS_Index",           0x0196930C, OL_CONV_DATA,    OL_ADDR_VERIFIED, 1, 0, 0 },
    { "SecurityCookie",      0x00E3F240, OL_CONV_DATA,    OL_ADDR_VERIFIED, 0, 0, 0 },
    { "LauncherSrcTgp",      0x0849413B, OL_CONV_DATA,    OL_ADDR_VERIFIED, 1, 0, 0 },
    { "SV_Object",           0x0C7341D8u, OL_CONV_DATA,   OL_ADDR_RUNTIME,  0, 0, 0 },

    /* ---- proven absent in this 3.19 build: UNVERIFIED, va==0 ---- */
    { "G_RunFrame",          0x00000000, OL_CONV_UNKNOWN, OL_ADDR_UNVERIFIED, 0, 0, 0 }, /* UNVERIFIED: no such engine entry */
    { "SV_Netchan_Transmit", 0x00000000, OL_CONV_UNKNOWN, OL_ADDR_UNVERIFIED, 0, 0, 0 }, /* UNVERIFIED: client build only */
    { "Dvar_Dedicated",      0x00000000, OL_CONV_UNKNOWN, OL_ADDR_UNVERIFIED, 0, 0, 0 }  /* UNVERIFIED: dvar absent */
};

#define OL_ADDR_COUNT (sizeof(kAddrBook) / sizeof(kAddrBook[0]))

static char g_last_error[96] = "no error";
static int  g_ready;

static void set_err(const char *msg)
{
    size_t i = 0;
    while (msg && msg[i] && i + 1 < sizeof(g_last_error)) {
        g_last_error[i] = msg[i];
        ++i;
    }
    g_last_error[i] = '\0';
}

int ol_addrbook_init(void)
{
    size_t i;
    int missing = 0;
    int can_check = 0;

    g_ready = 0;
    if (*(const uint16_t *)(uintptr_t)OL_ENGINE_BASE == 0x5A4Du)
        can_check = 1; /* engine image mapped at the fixed base */
    for (i = 0; i < OL_ADDR_COUNT; ++i) {
        const ol_addr_ent_t *e = &kAddrBook[i];
        if (e->required && e->va == 0) {
            ++missing;
            continue;
        }
        if (can_check && e->va != 0 && e->prologue_len && e->prologue) {
            const uint8_t *p = (const uint8_t *)(uintptr_t)e->va;
            uint32_t k;
            for (k = 0; k < e->prologue_len; ++k) {
                if (p[k] != e->prologue[k]) {
                    /* Optional entries may legitimately differ (thunk/relocation);
                     * only a required mismatch blocks the book. */
                    if (e->required) { ++missing; }
                    break;
                }
            }
        }
    }
    g_ready = (missing == 0);
    set_err(missing ? "anchor book incomplete" : "no error");
    return missing;
}

int ol_addrbook_ready(void)
{
    return g_ready;
}

uint32_t ol_addr_lookup(const char *name)
{
    size_t i;
    if (!name) { set_err("name is NULL"); return 0; }
    for (i = 0; i < OL_ADDR_COUNT; ++i) {
        if (strcmp(kAddrBook[i].name, name) != 0) continue;
        if (kAddrBook[i].va == 0) set_err("anchor not located");
        else set_err("no error");
        return kAddrBook[i].va;
    }
    set_err("unknown anchor name");
    return 0;
}

const char *ol_addr_last_error(void)
{
    return g_last_error;
}

int ol_addr_selftest(void)
{
    size_t i, j;
    int fails = 0;
    for (i = 0; i < OL_ADDR_COUNT; ++i) {
        if (!kAddrBook[i].name) { ++fails; continue; }
        for (j = i + 1; j < OL_ADDR_COUNT; ++j)
            if (strcmp(kAddrBook[i].name, kAddrBook[j].name) == 0) ++fails;
        if (ol_addr_lookup(kAddrBook[i].name) != kAddrBook[i].va) ++fails;
    }
    if (ol_addr_lookup("__ol_no_such_anchor__") != 0) ++fails;
    return fails;
}
