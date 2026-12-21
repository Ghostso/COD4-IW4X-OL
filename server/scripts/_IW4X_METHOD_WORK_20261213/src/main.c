#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "ol_image.h"
#include "ol_iw4x_addr.h"
#include "ol_net_host.h"
#include "ol_battle_host.h"

#define CODOL_DEDI_VERSION "0.2.0-dev"
#define ENGINE_BASE 0x00400000u

/* Entry wiring (src/ol_boot.c, src/ol_iat.c) */
int ol_boot_static_check(void);
int ol_engine_boot(void);
int ol_iat_static_check(void);
int ol_probe_run(void);

typedef struct Anchor {
    const char *name;
    uint32_t    rva;
} Anchor;

/* RVAs verified against engine_319_clean.bin (unhooked function prologues). */
static const Anchor kAnchors[] = {
    { "Com_Frame",                 0x000FEA20 },
    { "G_InitGame",                0x000EA390 },
    { "G_SpawnEntitiesFromString", 0x000EBFB0 },
    { "PMoveSingle",               0x0001CB40 },
    { "AngleVectors",              0x000367890 },
    { "SV_LinkEntity",             0x0034EF10 },
    { "SV_Trace",                  0x0006E780 },
};

static void usage(void)
{
    printf("codol_dedi %s -- CODOL 3.19 dedicated server host\n", CODOL_DEDI_VERSION);
    printf("usage: codol_dedi [--selfcheck | --info | --bootcheck | --iatcheck | --probe | --boot | --server | --help]\n");
    printf("  --selfcheck  verify the embedded engine image (default)\n");
    printf("  --info       print engine PE facts only\n");
    printf("  --bootcheck  verify the entry chain and TLS directory (executes no engine code)\n");
    printf("  --boot       hand control to the engine CRT (EXPERIMENTAL: unbound IAT slots)\n");
    printf("  --server     run the dedicated server (headless defaults, persistent frame loop)\n");
    printf("               reads dedicated.cfg; +set <key> <value> / +map <map> override it\n");
    printf("  --probe      diagnostic boot with the caller's environment\n");
    printf("  --addrtest   verify the IW4X-style anchor book (no engine execution)\n");
    printf("  --nettest    run the plain-UDP loopback selftest (no engine execution)\n");
    printf("  --battletest run the battle outer-layer selftest (NAT/DTLS/KX/data frame)\n");
}

/* The engine resolves zones as main\<map>.ff relative to the current
 * directory, which must be the retail game body ("COD OL").  A double-click /
 * direct `codol_dedi --server` starts in the project root, so switch to the
 * sibling game body when it can be derived from the exe location
 * (<project>\build\bin -> ..\..\..\COD OL).  If it is not there (the exe was
 * copied elsewhere), leave the caller's cwd alone. */
static void chdir_to_game_body(void)
{
    char exe[MAX_PATH];
    char cand[MAX_PATH];
    char *s;
    DWORD n = GetModuleFileNameA(NULL, exe, (DWORD)sizeof(exe));
    if (n == 0 || n >= sizeof(exe)) return;
    s = strrchr(exe, '\\');
    if (!s) return;
    *s = 0;
    snprintf(cand, sizeof(cand), "%s\\..\\..\\..\\COD OL", exe);
    if (GetFileAttributesA(cand) != INVALID_FILE_ATTRIBUTES) {
        if (SetCurrentDirectoryA(cand))
            printf("  game dir   : %s\n", cand);
    }
}
static void set_env_default(const char *name, const char *val)
{
    /* The probe reads the environment through the CRT's getenv(), which is a
     * copy taken at startup: SetEnvironmentVariableA would not be visible.
     * _putenv_s updates both the CRT view and the process environment. */
    if (getenv(name)) return;
    _putenv_s(name, val);
}

static void set_server_defaults(void)
{
    static const char *kv[][2] = {
        { "OL_FIXA", "1" }, { "OL_NOMODAL", "1" }, { "OL_NO_TRACE", "1" },
        { "OL_SKIP_UI", "1" }, { "OL_SVDRIVE", "1" }, { "OL_NO_CFRAME", "1" },
        { "OL_SV_ZONE", "1" }, { "OL_SV_NOZONESET", "1" },
        { "OL_SV_ZONEQUEUE", "1" }, { "OL_SV_POKE", "1" },
        { "OL_SV_TICK", "1" }, { "OL_SV_STATE", "3" },
        { "OL_SV_FAKECLI", "1" }, { "OL_FAKE_DRIVE", "1" },
        { "OL_SV_MAIN", "1" }, { "OL_SV_CLIP", "1" },
        { "OL_SV_ZONE_NAME", "mp_firingrange" },
    };
    int i;
    for (i = 0; i < (int)(sizeof(kv) / sizeof(kv[0])); ++i)
        set_env_default(kv[i][0], kv[i][1]);
    if (!getenv("OL_PROBE_LOG")) {
        /* Put the log next to the exe (build\bin), never in the retail game
         * directory and not in %TEMP% (a restricted token can deny that). */
        char exe[MAX_PATH];
        DWORD n = GetModuleFileNameA(NULL, exe, (DWORD)sizeof(exe));
        if (n > 0 && n < sizeof(exe)) {
            char *s = strrchr(exe, '\\');
            if (s) {
                char path[MAX_PATH];
                *s = 0;
                snprintf(path, sizeof(path), "%s\\codol_server.log", exe);
                _putenv_s("OL_PROBE_LOG", path);
            }
        }
    }
}

/* The engine reports "Could not load localization.txt" through a modal
 * MessageBox when the current directory is not the game body.  Check it up
 * front and fail with a console message instead of a dialog. */
static int check_game_body(void)
{
    char cwd[MAX_PATH];
    DWORD n = GetCurrentDirectoryA((DWORD)sizeof(cwd), cwd);
    if (n == 0 || n >= sizeof(cwd)) return 0;
    if (GetFileAttributesA("localization.txt") == INVALID_FILE_ATTRIBUTES) {
        printf("[FATAL] localization.txt not found in the current directory\n");
        printf("        cwd: %s\n", cwd);
        printf("        The engine resolves it relative to the cwd.  Start the\n");
        printf("        server from the game body, e.g.:\n");
        printf("          cd \"<...>\\COD OL\" && codol_dedi --server\n");
        printf("        (run_server.ps1 does this automatically.)\n");
        return 0;
    }
    return 1;
}

static int truthy(const char *v)
{
    return v && *v && strcmp(v, "0") != 0 && _stricmp(v, "false") != 0;
}

/* Map a dedicated.cfg key (or "+set key value") onto the host environment.
 * set_env_default never overrides an existing variable: explicit environment
 * wins, and CLI +set is applied before the cfg file so it also wins. */
static void apply_server_setting(const char *key, const char *val, const char *exe_dir)
{
    char buf[MAX_PATH];
    if (!key || !val || !*key || !*val) return;
    if (!strcmp(key, "map") || !strcmp(key, "mapname") || !strcmp(key, "sv_map")) {
        set_env_default("OL_SV_ZONE_NAME", val);
    } else if (!strcmp(key, "live")) {
        if (truthy(val)) set_env_default("OL_LIVE", "1");
    } else if (!strcmp(key, "iips_cache")) {
        if (truthy(val)) set_env_default("OL_IIPS_CACHE", "1");
    } else if (!strcmp(key, "cmd_file")) {
        if (val[0] == '\\' || (val[0] && val[1] == ':'))
            snprintf(buf, sizeof(buf), "%s", val);
        else
            snprintf(buf, sizeof(buf), "%s\\..\\..\\%s", exe_dir, val);
        set_env_default("OL_PM_CMDFILE", buf);
    } else if (!strcmp(key, "cmd_key")) {
        set_env_default("OL_PM_KEY", val);
    } else if (!strcmp(key, "time_limit")) {
        set_env_default("OL_LIVE_TIMELIMIT", val);
    } else if (!strcmp(key, "score_limit")) {
        set_env_default("OL_LIVE_SCORELIMIT", val);
    } else if (!strcmp(key, "restart")) {
        set_env_default("OL_LIVE_RESTART", val);
    } else if (!strcmp(key, "clients")) {
        set_env_default("OL_LIVE_CLIENTS", val);
    } else if (!strcmp(key, "remap")) {
        set_env_default("OL_SV_REMAP", val);
    } else if (!strcmp(key, "remap_after")) {
        set_env_default("OL_SV_REMAP_AFTER_MS", val);
    } else if (!strcmp(key, "log")) {
        snprintf(buf, sizeof(buf), "%s\\%s.txt", exe_dir, val);
        set_env_default("OL_PROBE_LOG", buf);
    } else if (!strcmp(key, "net")) {
        if (truthy(val)) set_env_default("OL_NET", "1");
    } else if (!strcmp(key, "net_port")) {
        set_env_default("OL_NET_PORT", val);
    } else if (!strcmp(key, "net_gamestate")) {
        set_env_default("OL_NET_GAMESTATE", val);
    } else if (!strcmp(key, "security_key_file")) {
        set_env_default("OL_BATTLE_SEC_KEY_FILE", val);
    }
}

/* "<exe dir>\..\..\dedicated.cfg": key = value, '#' starts a comment at line
 * start or after whitespace (so values like logs/a#b.log survive). */
static void load_server_config(const char *exe_dir)
{
    char path[MAX_PATH], line[512];
    FILE *f;
    snprintf(path, sizeof(path), "%s\\..\\..\\dedicated.cfg", exe_dir);
    f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        char *p = line, *eq, *k, *v, *hash;
        size_t n;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p == '#' || *p == '\r' || *p == '\n' || !*p) continue;
        eq = strchr(p, '=');
        if (!eq) continue;
        *eq = 0;
        k = p;
        n = strlen(k);
        while (n && (k[n - 1] == ' ' || k[n - 1] == '\t')) k[--n] = 0;
        v = eq + 1;
        while (*v == ' ' || *v == '\t') ++v;
        for (hash = v; *hash; ++hash) {
            if (*hash == '#' &&
                (hash == v || hash[-1] == ' ' || hash[-1] == '\t')) break;
        }
        if (*hash == '#') *hash = 0;
        n = strlen(v);
        while (n && (v[n - 1] == ' ' || v[n - 1] == '\t' ||
                     v[n - 1] == '\r' || v[n - 1] == '\n')) v[--n] = 0;
        if (*k && *v) apply_server_setting(k, v, exe_dir);
    }
    fclose(f);
}

static void apply_cli_settings(int argc, char **argv, const char *exe_dir)
{
    int i;
    for (i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "+set") && i + 2 < argc) {
            apply_server_setting(argv[i + 1], argv[i + 2], exe_dir);
            i += 2;
        } else if (!strcmp(argv[i], "+map") && i + 1 < argc) {
            apply_server_setting("map", argv[i + 1], exe_dir);
            i += 1;
        }
    }
}

int main(int argc, char **argv)
{
    wchar_t exe_path[MAX_PATH * 2];
    char    exe_utf8[MAX_PATH * 4];
    OlPeInfo info;
    char    err[256];
    int     rc;
    int     mode = 0; /* 0 selfcheck, 1 info, 3 server */
    int     i;
    DWORD   len;
    void   *host_base;

    /* The probe intentionally crashes after logging; do not raise WER dialogs. */
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);


    for (i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--info")) mode = 1;
        else if (!strcmp(argv[i], "--server")) mode = 3;
        else if (!strcmp(argv[i], "--bootcheck")) mode = 4;
        else if (!strcmp(argv[i], "--boot")) mode = 5;
        else if (!strcmp(argv[i], "--iatcheck")) mode = 6;
        else if (!strcmp(argv[i], "--probe")) mode = 7;
        else if (!strcmp(argv[i], "--addrtest")) mode = 8;
        else if (!strcmp(argv[i], "--nettest")) mode = 9;
        else if (!strcmp(argv[i], "--battletest")) mode = 10;
        else if (!strcmp(argv[i], "--selfcheck")) mode = 0;
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) { usage(); return 0; }
        else if (argv[i][0] == '+') continue; /* engine-style +set/+map arguments */
        else continue;                        /* engine args follow +set, e.g. "dedicated 1" */
    }

    if (mode == 7 || mode == 3) {
        /* The engine image was dumped from a live client whose 0x2D28xxxx-
         * 0x2D7Cxxxx range was a loaded image; baked scratch pointers land
         * there.  Reserve/commit that range before the engine loads anything
         * so those writes hit host memory (cargoship map hit this). */
        uint32_t rbase = 0x2D000000u, rsize = 0x800000u;
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery((LPCVOID)(uintptr_t)rbase, &mbi, sizeof(mbi)) &&
            mbi.State == MEM_FREE) {
            void *m = VirtualAlloc((LPVOID)(uintptr_t)rbase, rsize,
                                   MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            printf("[host] baked-scratch reservation %p..%p -> %p\n",
                   (void *)(uintptr_t)rbase,
                   (void *)(uintptr_t)(rbase + rsize), m);
        }
    }

    len = GetModuleFileNameW(NULL, exe_path, (DWORD)(sizeof(exe_path) / sizeof(exe_path[0])));
    if (len == 0 || len >= sizeof(exe_path) / sizeof(exe_path[0])) {
        printf("[FATAL] cannot determine own path\n");
        return 1;
    }
    WideCharToMultiByte(CP_UTF8, 0, exe_path, -1, exe_utf8, (int)sizeof(exe_utf8), NULL, NULL);

    host_base = GetModuleHandleW(NULL);
    printf("codol_dedi %s\n", CODOL_DEDI_VERSION);
    printf("  host exe   : %s\n", exe_utf8);
    printf("  image base : %#010x\n", (unsigned)(uintptr_t)host_base);

    if ((uintptr_t)host_base != ENGINE_BASE) {
        printf("[FATAL] image is not loaded at %#010x (loader relocated it?)\n", ENGINE_BASE);
        return 8;
    }

    err[0] = 0;
    rc = ol_pe_info((const void *)(uintptr_t)ENGINE_BASE, 0x1000, &info, err, sizeof(err));
    if (rc != 0) {
        printf("[FATAL] cannot read the image header: %s\n", err);
        return 6;
    }
    printf("  engine     : machine=%#06x base=%#010x sizeof=%#010x entry=%#010x sections=%u\n",
           info.machine, info.image_base, info.size_of_image, info.entry_rva,
           (unsigned)info.section_count);
    for (i = 0; i < (int)info.section_count && i < 16; ++i) {
        printf("    [%d] %-8s rva=%#010x vsize=%#010x raw=%#010x\n",
               i, info.section_name[i], info.section_rva[i],
               info.section_vsize[i], info.section_rawsize[i]);
    }

    if (info.machine != 0x014c || info.image_base != ENGINE_BASE) {
        printf("[FATAL] unexpected image header (want i386 @ %#x)\n", ENGINE_BASE);
        return 7;
    }

    if (mode == 1) {
        printf("  result     : info only\n");
        return 0;
    }

    {
        const uint8_t *base = (const uint8_t *)(uintptr_t)ENGINE_BASE;
        int ok = 1;
        int n = (int)(sizeof(kAnchors) / sizeof(kAnchors[0]));
        printf("  anchors:\n");
        for (i = 0; i < n; ++i) {
            uint32_t rva = kAnchors[i].rva;
            char hex[64];
            int good;
            if (rva + 16 > info.size_of_image) {
                printf("    %-26s rva=%#010x OUT OF RANGE\n", kAnchors[i].name, rva);
                ok = 0;
                continue;
            }
            for (int k = 0; k < 16; ++k) snprintf(hex + k * 2, 3, "%02x", base[rva + k]);
            good = base[rva] == 0x55; /* push ebp */
            printf("    %-26s rva=%#010x %s %s\n", kAnchors[i].name, rva, hex,
                   good ? "OK" : "UNEXPECTED");
            if (!good) ok = 0;
        }
        if (!ok) {
            printf("[FATAL] anchor check failed\n");
            return 12;
        }
    }

    if (mode == 8) {
        int missing = ol_addrbook_init();
        int st = ol_addr_selftest();
        printf("  result     : addrbook missing=%d selftest=%d last=%s\n",
               missing, st, ol_addr_last_error());
        return missing ? 1 : (st ? 2 : 0);
    }
    if (mode == 9) {
        int nrc = ol_net_selftest();
        printf("  result     : nettest %s\n", nrc ? "FAIL" : "PASS");
        return nrc;
    }
    if (mode == 10) {
        int brc = ol_battle_selftest();
        printf("  result     : battletest %s\n", brc ? "FAIL" : "PASS");
        return brc;
    }
    if (mode == 4) {
        return ol_boot_static_check();
    }
    if (mode == 6) {
        int retail = ol_iat_static_check();
        printf("  result     : %d boot slot(s) still unbound\n", retail);
        return retail ? 1 : 0;
    }
    if (mode == 7) {
        printf("  result     : diagnostic boot with the caller's environment\n");
        return ol_probe_run();
    }
    if (mode == 5) {
        printf("  result     : handing control to the engine CRT (experimental)\n");
        return ol_engine_boot();
    }

    if (mode == 3) {
        char exe_dir[MAX_PATH];
        DWORD nd = GetModuleFileNameA(NULL, exe_dir, (DWORD)sizeof(exe_dir));
        char *sd;
        if (nd == 0 || nd >= sizeof(exe_dir)) exe_dir[0] = 0;
        sd = strrchr(exe_dir, '\\');
        if (sd) *sd = 0;
        chdir_to_game_body();
        if (!check_game_body()) return 9;
        /* CLI (+set / +map) first, then dedicated.cfg fills only what is still
         * unset, then the built-in headless defaults. */
        if (exe_dir[0]) apply_cli_settings(argc, argv, exe_dir);
        if (exe_dir[0]) load_server_config(exe_dir);
        printf("  result     : dedicated server (headless defaults)\n");
        printf("               map=%s (OL_SV_ZONE_NAME overrides)\n",
               getenv("OL_SV_ZONE_NAME") ? getenv("OL_SV_ZONE_NAME") : "mp_firingrange");
        set_server_defaults();
        /* The shipped streams are encoded with the documented default key. */
        if (getenv("OL_PM_CMDFILE") && !getenv("OL_PM_KEY"))
            set_env_default("OL_PM_KEY", "1234ABCD");
        printf("  cfg        : live=%s cmd_file=%s iips=%s\n",
               getenv("OL_LIVE") ? getenv("OL_LIVE") : "(unset)",
               getenv("OL_PM_CMDFILE") ? getenv("OL_PM_CMDFILE") : "(unset)",
               getenv("OL_IIPS_CACHE") ? getenv("OL_IIPS_CACHE") : "(unset)");
        return ol_probe_run();
    }

    printf("  result     : SELFCHECK OK (engine image present at %#010x)\n", ENGINE_BASE);
    return 0;
}
