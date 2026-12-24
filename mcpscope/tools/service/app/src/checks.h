/* Checks of "Check all", one small step at a time.  Battery is not here (main.c).
 *
 * Use: ck_init() once; ck_start(id), then ck_step() from the main loop until it returns 0, then ck_result(id).
 * One check at a time.  A step takes at most 50 ms; the exceptions: the disk start, a dying sector.
 * Every check leaves its hardware closed after each step, or after ck_abort().  Nothing here writes the flash or the disk.
 * No mem_alloc() while CK_MEMORY runs: free memory is being overwritten.  Allocate all buffers with mem_alloc() or keep them
 * in .bss; memory taken in any other way is not known to the memory check. */
#ifndef SV_CHECKS_H
#define SV_CHECKS_H
#include "hw.h"
#include "nor.h"

enum { CK_FIRMWARE, CK_CAL, CK_DISK, CK_MEMORY, CK_FPGA, CK_WIFI, CK_N };
enum { CKR_NONE, CKR_RUN, CKR_OK, CKR_FAIL, CKR_ABSENT };        /* the same values as RS_* of service_ui.h */

#define CK_IMAGE_BYTES 0x200000u                /* the stock layout: 2 MB */

struct ck_result { u8 res; char why[80]; };     /* why: short ASCII text for the report, "" if there is nothing to say */

/* Firmware area found by the last CK_FIRMWARE. found = 0: no place in the flash carries a matching checksum. */
struct ck_fw { u32 found, start, end; u32 sum[9]; };    /* [start, end) is covered, the nine words (big-endian) follow at end */

int  ck_init(u8 *image, u32 cap);               /* image: aligned to 4, cap >= CK_IMAGE_BYTES; 0 ok, -1 refused */
int  ck_start(int id);                          /* 0 ok; -1: another check is running, no ck_init() or bad id */
int  ck_step(u32 *done, u32 *total);            /* 1 more, 0 finished or nothing is running; units differ per check */
void ck_abort(void);                            /* stop the running check, its result becomes CKR_NONE */
const struct ck_result *ck_result(int id);
const struct ck_fw *ck_firmware(void);
const u8 *ck_image(u32 *n);                     /* flash image of the last CK_FIRMWARE if both reads were equal, else 0 */
const char *ck_wifi_version(void);              /* "" = no module, or its firmware does not tell */

#endif
