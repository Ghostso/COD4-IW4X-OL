/* GSC script VM: static opcode map + live-image verification.
 *
 * The 3.19 image carries the script interpreter at 0xA41F70 (dispatch loop
 * head 0xA41FF0, opcode table 0xA435F4, opcodes 0x02..0xF1).  The map in
 * ol_gsc_opmap.inc is generated from the frozen image by
 * tools/gen_gsc_vm_map.py; this file re-derives it from the *loaded* image at
 * runtime and fails loudly if they disagree, so the map can never silently
 * drift from the binary the host is actually running.
 *
 * It also implements a static decoder: given a code position it returns the
 * instruction length (opcode word + operand words) using the generated table.
 * That is what a GSC disassembler/loader needs before it can ever execute a
 * script, and it is verifiable offline against compiled .gsc bytes. */
#include "ol_gsc.h"
#include <stdio.h>
#include <string.h>

#include "ol_gsc_opmap.inc"

static uint32_t gsc_fnv(const void *data, int len, uint32_t h)
{
    const unsigned char *p = (const unsigned char *)data;
    int i;
    for (i = 0; i < len; ++i) h = (h ^ p[i]) * 0x01000193u;
    return h;
}

const ol_gsc_op_t *ol_gsc_op(uint32_t opcode)
{
    static ol_gsc_op_t e;
    uint32_t i = opcode - OL_GSC_OP_FIRST;
    if (i >= OL_GSC_OP_COUNT) return 0;
    e.opcode = (uint8_t)opcode;
    e.words = ol_gsc_words[i];
    e.handler = OL_GSC_HANDLER_BASE + ol_gsc_hoff[i];
    return &e;
}

int ol_gsc_verify(void)
{
    const uint32_t *table = (const uint32_t *)(uintptr_t)OL_GSC_TABLE_VA;
    uint32_t th, hh = 0x811C9DC5u;
    uint32_t i;
    int fails = 0;

    /* Dispatch instruction: ff 24 8d <table> (jmp [ecx*4+table]). */
    {
        const unsigned char *d = (const unsigned char *)(uintptr_t)OL_GSC_DISPATCH_VA;
        if (!(d[0] == 0xFF && d[1] == 0x24 && d[2] == 0x8D &&
              *(const uint32_t *)(const void *)(d + 3) == OL_GSC_TABLE_VA)) {
            printf("[gsctest] dispatch 0x%08X is %02X %02X %02X, table ptr %08X (want %08X)\n",
                   (unsigned)OL_GSC_DISPATCH_VA, d[0], d[1], d[2],
                   *(const uint32_t *)(const void *)(d + 3),
                   (unsigned)OL_GSC_TABLE_VA);
            fails++;
        }
    }
    /* Every generated entry must still be what the live table holds. */
    for (i = 0; i < OL_GSC_OP_COUNT; ++i) {
        if (table[i] != OL_GSC_HANDLER_BASE + ol_gsc_hoff[i]) {
            printf("[gsctest] op 0x%02X table=%08X map=%08X\n",
                   (unsigned)(OL_GSC_OP_FIRST + i), table[i],
                   (unsigned)(OL_GSC_HANDLER_BASE + ol_gsc_hoff[i]));
            fails++;
            if (fails > 8) break;
        }
    }
    th = gsc_fnv(table, (int)(OL_GSC_OP_COUNT * 4), 0x811C9DC5u);
    if (th != OL_GSC_TABLE_HASH) {
        printf("[gsctest] table hash %08X != %08X\n", th,
               (unsigned)OL_GSC_TABLE_HASH);
        fails++;
    }
    for (i = 0; i < OL_GSC_OP_COUNT; ++i)
        hh = gsc_fnv((const void *)(uintptr_t)(OL_GSC_HANDLER_BASE + ol_gsc_hoff[i]),
                     8, hh);
    if (hh != OL_GSC_HANDLER_HASH) {
        printf("[gsctest] handler hash %08X != %08X\n", hh,
               (unsigned)OL_GSC_HANDLER_HASH);
        fails++;
    }
    return fails;
}

int ol_gsc_selftest(void)
{
    int fails = 0;
    const ol_gsc_op_t *op;
    static const struct { uint32_t op; int words; } expect[] = {
        { 0x02, 0 },   /* undefined push, no operand                      */
        { 0x03, 0 },   /* zero push, no operand                           */
        { 0x04, 1 },   /* byte literal                                    */
        { 0x08, 1 },   /* int literal                                     */
        { 0x0C, 1 },   /* vector literal                                  */
        { 0x40, 1 },   /* id -> 0xA06750: make/lookup object, push type 0xC */
        { 0x43, 3 },   /* call: 0xA41E30 -> 0x9F4A80 resolve, 0xA41CD0 call */
        { 0x4C, 2 },   /* wait: 2 operand words (seen in bytecode)        */
        { 0x58, 1 },   /* dectop                                          */
        { 0x5E, 1 },   /* jumponfalse: relative target                    */
        { 0x62, 1 },   /* jump                                            */
        { 0x80, 2 },   /* abort: 2 operand words                          */
        { 0xEF, 4 },   /* 16-byte switch table header (4 words)           */
    };
    unsigned i;

    fails += ol_gsc_verify();
    printf("[gsctest] opcodes=%d table_hash=%08X handler_hash=%08X\n",
           OL_GSC_OP_COUNT, (unsigned)OL_GSC_TABLE_HASH,
           (unsigned)OL_GSC_HANDLER_HASH);
    for (i = 0; i < sizeof(expect) / sizeof(expect[0]); ++i) {
        op = ol_gsc_op(expect[i].op);
        if (!op) {
            printf("[gsctest] op 0x%02X missing\n", expect[i].op);
            fails++;
            continue;
        }
        if (op->words != expect[i].words) {
            printf("[gsctest] op 0x%02X words=%d (want %d)\n",
                   expect[i].op, op->words, expect[i].words);
            fails++;
        }
    }
    /* Out-of-range opcodes are rejected (bytecode 0x00/0x01 never dispatch). */
    if (ol_gsc_op(0x00) || ol_gsc_op(0x01) || ol_gsc_op(0xF2)) {
        printf("[gsctest] out-of-range opcode accepted\n");
        fails++;
    }
    /* Every non-noop handler is inside the interpreter body. */
    for (i = 0; i < OL_GSC_OP_COUNT; ++i) {
        uint32_t h = OL_GSC_HANDLER_BASE + ol_gsc_hoff[i];
        if (h != 0xA41FF0u && (h < 0xA42015u || h > 0xA435B5u)) {
            printf("[gsctest] op 0x%02X handler %08X outside interpreter\n",
                   (unsigned)(OL_GSC_OP_FIRST + i), h);
            fails++;
        }
    }
    /* Static decode: a one-word opcode and a literal must consume the right
     * number of words; a truncated literal and a switch header must be
     * rejected rather than guessed. */
    {
        static const uint32_t sample[] = { 0x00000003u, 0x00000008u, 0x12345678u };
        static const uint32_t trunc[] = { 0x00000008u };
        if (ol_gsc_decode(sample, 3) != 1) {
            printf("[gsctest] decode sample len=%d\n", ol_gsc_decode(sample, 3));
            fails++;
        }
        if (ol_gsc_decode(sample + 1, 2) != 2) {
            printf("[gsctest] decode literal len=%d\n", ol_gsc_decode(sample + 1, 2));
            fails++;
        }
        if (ol_gsc_decode(trunc, 1) != -1) {
            printf("[gsctest] truncated literal accepted\n");
            fails++;
        }
        {
            /* 0x10 (GetLevel) has a data-dependent width; the decoder must
             * say so instead of walking past the operand. */
            static const uint32_t varop[] = { 0x00000010u, 0u };
            if (ol_gsc_decode(varop, 2) != -1) {
                printf("[gsctest] variable-width op decoded as fixed\n");
                fails++;
            }
        }
    }
    printf("[gsctest] %s (%d failures)\n", fails ? "FAIL" : "PASS", fails);
    return fails;
}

/* Decode one instruction: returns the number of 32-bit words it occupies,
 * 0 if the opcode is unknown, -1 if the instruction is truncated or its
 * width is data-dependent (switch tables). */
int ol_gsc_decode(const uint32_t *code, int words_left)
{
    uint32_t op;
    const ol_gsc_op_t *e;
    if (!code || words_left < 1) return -1;
    op = code[0] & 0xFF;
    e = ol_gsc_op(op);
    if (!e) return 0;
    if (e->words == 0xFF) return -1;
    if (1 + (int)e->words > words_left) return -1;
    return 1 + (int)e->words;
}
