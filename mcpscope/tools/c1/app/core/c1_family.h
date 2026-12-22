/* Builds of the mcpscope FPGA design family allowed by the test app ("The list of allowed family builds in the core
 * and on the PC is extended; each build gets a line in APP.INF (design.<KIND>)").
 * One line — one build: X(16-bit build number — bytes 3, 4 of signature 0x006C, most significant first).
 *
 * F1 (task F1-B): the line of the BASE FPGA design (kind 1, 0x0031 = 1). Its build number is set by F1-A (USERCODE of the build that
 * passed the "pins" gate), so it is not written here as a number but comes as the build flag -DC1_BASE_BUILD=0xNNNN: build.py takes
 * it from the FPGA design gate record (--design FILE --design-gate RECORD: USERCODE of that file checksum) and puts the same file into the folder
 * with the line design.BASE in APP.INF. Without a design (build without --design) there is no line: the list is empty, FPGA_ARM allows nothing and
 * the app does not write FPGA registers — as in S1. The PC bus model adds its own build with the flag C1_FAMILY_MODEL. */
#pragma once

#ifdef C1_BASE_BUILD
#define C1_FAMILY(X)            X(C1_BASE_BUILD)        /* BASE (kind 1), F1 */
#else
#define C1_FAMILY(X)            /* empty: build without the BASE FPGA design */
#endif

#ifdef C1_FAMILY_MODEL
#define C1_FAMILY_ALL(X) C1_FAMILY(X) X(C1_FAMILY_MODEL)
#else
#define C1_FAMILY_ALL(X) C1_FAMILY(X)
#endif

#define C1_MAPS { 0x10 }        /* versions of the common map 0x0000 ("one for now — 0x10"); the same in fpga_bus.c */
