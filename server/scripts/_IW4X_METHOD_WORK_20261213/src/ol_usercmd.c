#include "ol_usercmd.h"
#include <stdio.h>
#include <string.h>

typedef struct {
    const uint8_t *data;
    int  len;
    int  cursor;
    int  bit;
    int  truncated;
} mr_t;

static void mr_init(mr_t *r, const uint8_t *d, int n)
{
    memset(r, 0, sizeof(*r)); r->data = d; r->len = n;
}

static uint32_t mr_bits(mr_t *r, int n)
{
    uint32_t v = 0; int i;
    for (i = 0; i < n; i++) {
        if ((r->bit & 7) == 0) {
            if (r->cursor >= r->len) { r->truncated = 1; return v; }
            r->bit = r->cursor * 8;
            r->cursor++;
        }
        v |= (uint32_t)(((r->data[r->bit >> 3] >> (r->bit & 7)) & 1) << i);
        r->bit++;
    }
    return v;
}

static uint32_t mr_bytes(mr_t *r, int n)
{
    uint32_t v = 0; int i;
    if (r->cursor + n > r->len) { r->truncated = 1; return v; }
    for (i = 0; i < n; i++) { v |= (uint32_t)r->data[r->cursor] << (8 * i); r->cursor++; }
    return v;
}

static int mr_text(mr_t *r, char *out, int cap)
{
    int i = 0, c;
    for (;;) {
        c = (int)mr_bytes(r, 1);
        if (r->truncated) return 0;
        if (c == 0) { out[i] = 0; return 1; }
        if (c < 32 || c > 126) return 0;
        if (i < cap - 1) out[i++] = (char)c;
        else return 0;
    }
}

#define MR_MASK(w) ((w) >= 32 ? 0xFFFFFFFFu : ((1u << (w)) - 1u))

static uint32_t mr_delta(mr_t *r, uint32_t old, uint32_t key, int width, int aligned)
{
    uint32_t v;
    if (mr_bits(r, 1) == 0) return old;
    v = aligned ? mr_bytes(r, width / 8) : mr_bits(r, width);
    return (v ^ key) & MR_MASK(width);
}

int ol_usercmd_parse(const uint8_t *data, int len, uint32_t key,
                     const ol_ucmd_t *baseline, ol_ucmd_list_t *out)
{
    mr_t r;
    uint32_t opcode;
    int count, i;
    ol_ucmd_t old;

    if (!data || len <= 0 || !out) return 0;
    memset(out, 0, sizeof(*out));
    mr_init(&r, data, len);

    opcode = mr_bits(&r, 3);
    {
        int have_rseq = 0;
        uint32_t prev_rseq = 0;
        while (opcode == 2) {                   /* reliable command section */
            char tmp[1024];
            uint32_t rseq = mr_bytes(&r, 4);
            if (rseq == 0 || rseq > 1000000u) return 0;
            if (have_rseq && rseq != prev_rseq + 1u) return 0;
            if (!mr_text(&r, tmp, sizeof(tmp))) return 0;
            if (r.truncated) return 0;
            have_rseq = 1;
            prev_rseq = rseq;
            if (out->reliable_count < 8) {
                strncpy(out->reliable[out->reliable_count], tmp, 127);
                out->reliable[out->reliable_count][127] = 0;
                out->reliable_count++;
            }
            opcode = mr_bits(&r, 3);
        }
    }
    if (opcode != 0 && opcode != 1) return 0;

    count = (int)mr_bytes(&r, 1);
    if (count < 1 || count > OL_UCMD_MAX) return 0;

    if (baseline) old = *baseline;
    else memset(&old, 0, sizeof(old));

    for (i = 0; i < count; i++) {
        ol_ucmd_t c = old;
        if (mr_bits(&r, 1) != 0) c.time = (old.time + mr_bytes(&r, 1)) & 0xFFFFFFFFu;
        else                     c.time = mr_bytes(&r, 4);

        if ((mr_bits(&r, 1) ^ (key & 1)) == 0) {
            if (mr_bits(&r, 3) != 7) return 0;      /* idle terminator */
        } else {
            int full = ((mr_bits(&r, 1) ^ (key & 1)) != 0);
            uint32_t first_key = full ? key : (key ^ c.time);
            c.buttons = (old.buttons & ~1u) | (mr_bits(&r, 1) ^ (first_key & 1));
            c.pitch = (uint16_t)(mr_delta(&r, old.pitch, first_key, 16, 1) & 0xFFFF);
            c.yaw   = (uint16_t)(mr_delta(&r, old.yaw,   first_key, 16, 1) & 0xFFFF);
            {
                uint32_t oldmove = (uint32_t)((old.forwardmove > 0 ? 1u : 0u) |
                                              (old.forwardmove < 0 ? 2u : 0u) |
                                              (old.rightmove   > 0 ? 4u : 0u) |
                                              (old.rightmove   < 0 ? 8u : 0u));
                uint32_t mv = mr_delta(&r, oldmove, first_key, 4, 0) & 0xFu;
                c.forwardmove = (int8_t)((mv & 1u ? 1 : 0) - (mv & 2u ? 1 : 0));
                c.rightmove   = (int8_t)((mv & 4u ? 1 : 0) - (mv & 8u ? 1 : 0));
            }
            if (full) {
                uint32_t timed = (key ^ c.time);
                c.roll = (uint16_t)(mr_delta(&r, old.roll, timed, 16, 1) & 0xFFFF);
                c.buttons = ((c.buttons & 1u) |
                             ((mr_delta(&r, old.buttons >> 1, timed, 29, 0) << 1) & 0xFFFFFFFFu));
                c.weapon = (uint16_t)(mr_delta(&r, old.weapon, timed, 11, 0) & 0xFFFF);
                c.word24 = (uint16_t)(mr_delta(&r, old.word24, timed, 11, 0) & 0xFFFF);
                c.word22 = (uint16_t)(mr_delta(&r, old.word22, timed, 11, 0) & 0xFFFF);
                if (c.buttons & 0x20000u)
                    for (int j = 0; j < 3; j++)
                        c.extra[j] = (uint8_t)(mr_delta(&r, old.extra[j], timed, 8, 1) & 0xFF);
                if (c.buttons & 0x200000u)
                    for (int j = 3; j < 5; j++)
                        c.extra[j] = (uint8_t)(mr_delta(&r, old.extra[j], timed, 8, 1) & 0xFF);
                if (c.buttons & 4u) {
                    c.packed_angle = (uint16_t)(mr_delta(&r, old.packed_angle, timed, 16, 1) & 0xFFFF);
                    c.byte32 = (uint8_t)(mr_delta(&r, old.byte32, timed, 8, 0) & 0xFF);
                    c.word34 = (uint16_t)(mr_delta(&r, old.word34, timed, 11, 0) & 0xFFFF);
                }
            }
            if (mr_bits(&r, 3) != (uint32_t)(full ? 5 : 2)) return 0;
        }
        if (r.truncated) return 0;
        out->cmds[out->count++] = c;
        old = c;
    }
    return 1;
}

/* ---- conformance harness (mirrors tests/test_usercmd.c canonical form) ---- */

static int hexval(int ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

static int hexdecode(const char *s, unsigned char *out, int cap)
{
    int n = 0;
    while (s[0] && s[1]) {
        int hi = hexval((unsigned char)s[0]), lo = hexval((unsigned char)s[1]);
        if (hi < 0 || lo < 0) break;
        if (n >= cap) break;
        out[n++] = (unsigned char)((hi << 4) | lo);
        s += 2;
    }
    return n;
}

static void canonical(const ol_ucmd_list_t *l, char *out, int cap)
{
    int i, off = 0;
    out[0] = 0;
    if (l->count <= 0) { snprintf(out, cap, "REJECT"); return; }
    for (i = 0; i < l->count; i++) {
        const ol_ucmd_t *c = &l->cmds[i];
        off += snprintf(out + off, cap - off, "%sT%u,B%u,P%u,Y%u,R%u,W%u,A%u,H%u,X%u,K%u,F%d,S%d,B32%u,E%d,%d,%d,%d,%d",
                        i ? ";" : "",
                        (unsigned)c->time, (unsigned)c->buttons,
                        (unsigned)c->pitch, (unsigned)c->yaw, (unsigned)c->roll,
                        (unsigned)c->weapon, (unsigned)c->word22, (unsigned)c->word24,
                        (unsigned)c->word34, (unsigned)c->packed_angle,
                        (int)c->forwardmove, (int)c->rightmove, (unsigned)c->byte32,
                        c->extra[0], c->extra[1], c->extra[2], c->extra[3], c->extra[4]);
        if (off >= cap - 64) break;
    }
}

int ol_usercmd_selftest(const char *cases_path)
{
    char line[8192];
    FILE *fp = fopen(cases_path, "r");
    int total = 0, mismatch = 0;

    if (!fp) { printf("[ucselftest] cannot open '%s'\n", cases_path); return -1; }
    while (fgets(line, sizeof(line), fp)) {
        unsigned key;
        char bodyhex[8192], exp[4096];
        unsigned char body[2048];
        int blen;
        ol_ucmd_list_t list;
        char act[4096];

        if (line[0] == '\n' || line[0] == '\r' || line[0] == 0) continue;
        if (sscanf(line, "%x %8191s %4095s", &key, bodyhex, exp) != 3) continue;
        blen = hexdecode(bodyhex, body, (int)sizeof(body));
        memset(&list, 0, sizeof(list));
        if (!ol_usercmd_parse(body, blen, key, NULL, &list))
            snprintf(act, sizeof(act), "REJECT");
        else
            canonical(&list, act, sizeof(act));

        total++;
        if (strcmp(act, exp) != 0) {
            mismatch++;
            if (mismatch <= 5) {
                printf("[ucselftest] MISMATCH key=%08X blen=%d\n  exp=%s\n  act=%s\n",
                       key, blen, exp, act);
            }
        }
    }
    fclose(fp);
    printf("[ucselftest] %d cases, %d mismatch\n", total, mismatch);
    return mismatch;
}
