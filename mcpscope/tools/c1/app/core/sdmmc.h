/* Driver of the CPU's SD/MMC controller 0 (SDC0, pins PF0…PF5) for the device disk (SD-NAND) — F1.4-Z, Ch-015.
 * Only for writing the calibration file (caldisk.c). The simplest mode: 1-bit bus, 400 kHz clock from OSC24M, data through
 * the FIFO by the CPU (no DMA and no interrupts), one 512 B sector at a time. Register source — Allwinner V3s datasheet 1.0
 * (`dpos350p/dl/esp_e0/v3s/v3s_ds.txt`: SD/MMC 12322-13160, CCU 3631, 3799, 4880, PIO PF 11832-11960); card step order —
 * SD Physical Layer 2.0 (referenced by the datasheet, line 12367) and how the stock firmware brings the card up
 * (`dpos350p/dpos_named.c` FUN_40068918, 59270-59370: CMD0, CMD8 0x155, ACMD41, CMD2, CMD3, CMD9, CMD7, CMD16). */
#ifndef SDMMC_H
#define SDMMC_H
#include "hw.h"

enum { SDE_OK = 0, SDE_TIMEOUT = -1, SDE_RESP = -2, SDE_CARD = -3, SDE_DATA = -4, SDE_RANGE = -5, SDE_NOINIT = -6 };

int sdmmc_init(void);                                   /* pins, clocks, controller, card → in transfer state; SDE_* */
int sdmmc_read(u32 lba, u8 *buf, u32 n);                /* n sectors of 512 B; buf aligned to 4 */
int sdmmc_write(u32 lba, const u8 *buf, u32 n);         /* the same; after each sector — wait for "not busy" and CMD13 */
void sdmmc_end(void);                                   /* deselect the card (CMD7 0), as after each operation of the stock firmware */
u32 sdmmc_sectors(void);                                /* size from CSD, 0 — card not up */
u32 sdmmc_last_error(void);                             /* RINTSTS / card status of the last error (for the PC reply) */

#endif
