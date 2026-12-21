#pragma once
#include <stdint.h>

/* One entry of the GSC VM opcode table, materialised from the generated
 * arrays in ol_gsc_opmap.inc (kept as two packed arrays there to stay inside
 * the merged tail's size budget). */
typedef struct {
    uint8_t  opcode;    /* bytecode opcode value                            */
    uint8_t  words;     /* 32-bit operand words after the opcode word;
                           0xFF = data-dependent (switch/jump tables)        */
    uint32_t handler;   /* interpreter handler VA in the 3.19 image         */
} ol_gsc_op_t;

/* Look up an opcode; NULL outside 0x02..0xF1. */
const ol_gsc_op_t *ol_gsc_op(uint32_t opcode);

/* Re-derive the map from the *loaded* image and compare with the generated
 * one.  Returns the number of mismatches (0 = map matches the binary). */
int ol_gsc_verify(void);

/* Static instruction decoder over raw bytecode words: number of 32-bit words
 * in one instruction, 0 = unknown opcode, -1 = truncated/variable width. */
int ol_gsc_decode(const uint32_t *code, int words_left);

/* Offline self-test (OL_GSC_TEST): verifies the live image against the map
 * and checks the decoder.  Returns the number of failures. */
int ol_gsc_selftest(void);
