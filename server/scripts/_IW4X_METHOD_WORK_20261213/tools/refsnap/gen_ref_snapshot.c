/* Golden generator: runs the FROZEN reference snapshot encoder
 * (tools/refsnap/snapshot.c, copied verbatim from
 * CODOL_SERVER_319_20261021/src/battle/snapshot.c) on fixed inputs and writes
 * the frames to <outdir>.  tools/gen_snapshot_golden.py packs them into
 * src/ol_snapshot_ref_golden.inc for the host self-test.
 *
 * The current working directory must not contain snap_*.txt / snapv*.bin /
 * snap_blob.bin / pm_normal.flag overrides (the generator uses a fresh dir).
 */
#include "codol_snapshot.h"
#include <stdio.h>
#include <string.h>

static int build_case(const char *outdir, const char *name,
                      uint32_t server_time, int first,
                      const codol_snap_entity_t *ents, int ent_count)
{
    codol_snap_equip_t eq;
    uint8_t buf[512];
    int n;
    char path[512];
    FILE *f;

    codol_snap_equip_default(&eq);
    n = codol_snapshot_build(buf, (int)sizeof(buf), 0,
                             server_time, server_time, first != 0,
                             48.0f, -572.0f, -116.0f, 0, 0, 0,
                             0.0f, 0.0f, 0.0f, false, false, true, 0,
                             NULL, NULL, &eq, ents, ent_count);
    if (n <= 0) {
        fprintf(stderr, "build %s failed (%d)\n", name, n);
        return 1;
    }
    sprintf(path, "%s\\%s", outdir, name);
    f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "open %s failed\n", path); return 1; }
    fwrite(buf, 1, (size_t)n, f);
    fclose(f);
    printf("%s %d bytes\n", name, n);
    return 0;
}

int main(int argc, char **argv)
{
    static uint8_t raw[280];
    codol_snap_entity_t ent;
    const char *dir = (argc > 1) ? argv[1] : ".";

    if (build_case(dir, "snap_ref_first.bin", 1000, 1, NULL, 0)) return 1;
    if (build_case(dir, "snap_ref_later.bin", 2000, 0, NULL, 0)) return 1;

    memset(raw, 0, sizeof(raw));
    raw[4] = 0;                                  /* eType 0 */
    *(float *)(void *)(raw + 24) = 100.0f;
    *(float *)(void *)(raw + 28) = 200.0f;
    *(float *)(void *)(raw + 32) = 30.0f;
    *(uint32_t *)(void *)(raw + 132) = 2046u;    /* groundEntityNum */
    memset(&ent, 0, sizeof(ent));
    ent.number = 1;
    ent.type = 0;
    ent.x = 100.0f; ent.y = 200.0f; ent.z = 30.0f;
    ent.raw = raw;
    ent.raw_len = (int)sizeof(raw);
    if (build_case(dir, "snap_ref_ent0.bin", 1000, 1, &ent, 1)) return 1;
    return 0;
}
