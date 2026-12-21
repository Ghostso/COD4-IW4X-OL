/*
 * Custom PE entry point.
 *
 * The engine image lives inside this executable's own address space: the
 * .eng section (see eng_arena.c) is laid out at RVA 0x1000 and covers the
 * engine's 0x400000..0xE659000 range, while our code sits in .host right
 * after it.  The PE loader therefore reserves the engine range for us and
 * places the process heap elsewhere, which no user-mode trick could achieve
 * after the heap had been created.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

int mainCRTStartup(void);

void ol_start(void)
{
    ExitProcess((UINT)mainCRTStartup());
}
