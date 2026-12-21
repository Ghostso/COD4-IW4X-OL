// ol_iw4x_addr.h
/*
 * ol_iw4x_addr.h -- CODOL 3.19 engine anchor book (address book /
 * interface surface).  Single source of truth for every engine address
 * the host may call or patch.  All entries are runtime VAs of the 3.19
 * engine merged into codol_dedi.exe (ImageBase 0x00400000, no ASLR).
 * This module never contains IW4X VAs: the IW4X client tree is
 * reference-only.
 *
 * Pure C (MSVC C89/C99), no dynamic allocation, no external deps.
 */
#ifndef OL_IW4X_ADDR_H
#define OL_IW4X_ADDR_H

#include <stdint.h>

/* Calling conventions / operand kinds used by book entries. */
#define OL_CONV_UNKNOWN      0u  /* convention not pinned down yet    */
#define OL_CONV_CDECL        1u  /* cdecl, caller cleans the stack    */
#define OL_CONV_STDCALL      2u  /* stdcall, callee cleans the stack  */
#define OL_CONV_THISCALL_ECX 3u  /* this in ECX (e.g. CM_LoadMap)     */
#define OL_CONV_THISCALL_EDI 4u  /* this in EDI + 1 stack arg, ret 4  */
#define OL_CONV_DATA         5u  /* not code: global / table / block  */

/* Entry states. */
#define OL_ADDR_UNVERIFIED   0u  /* va==0 or no byte-level evidence   */
#define OL_ADDR_VERIFIED     1u  /* prologue bytes verified in source */
#define OL_ADDR_RUNTIME      2u  /* observed executing at runtime     */

/* Initialise the book.  Returns 0 when every required anchor has a
 * non-zero VA and every byte-verified prologue matched the loaded
 * image; otherwise returns the number of missing/mismatched entries. */
int ol_addrbook_init(void);

/* 1 after a successful ol_addrbook_init(), else 0. */
int ol_addrbook_ready(void);

/* Return the VA of an anchor by name.  Returns 0 (and sets the
 * last-error text) when the name is unknown, or when the anchor is
 * known but not located yet. */
uint32_t ol_addr_lookup(const char *name);

/* Human readable last error (never NULL). */
const char *ol_addr_last_error(void);

/* Consistency self-test: 0 = pass, non-zero = failure count. */
int ol_addr_selftest(void);

#endif /* OL_IW4X_ADDR_H */
