/* SPI NOR of the device: erasing and writing the 13 calibration sectors, and nothing else.
 *
 * What keeps the boot code, the firmware and the settings out of reach:
 *  - a sector is named by its index 0..12 in a constant table inside nor_wr.c; no function here takes a flash address;
 *  - the address that goes out is checked again, against ranges written down independently of the table (nor_wr_permit);
 *  - no function takes an opcode.  Opcodes sent: 0x05 status, 0x9F code, 0x06 write enable, 0x20 erase 4 KB, 0x02 write page.
 *    There is no code for the status registers, for larger erases or for the whole chip;
 *  - before every erase and every page the chip must give the code of the W25Q16JV, be idle and confirm the write enable.
 * The stock firmware writes its own settings with the same commands (dpos350p/dpos_named.c, spi_flash_wren, spi_flash_erase4k,
 * spi_flash_page_prog).
 *
 * Every function opens the bus with nor_open() and closes it again, so the caller must not hold it.  Reading back is nor_read(). */
#ifndef SV_NOR_WR_H
#define SV_NOR_WR_H
#include "hw.h"

#define NOR_WR_SECTORS 13u
#define NOR_WR_SECTOR  4096u
#define NOR_WR_PAGE    256u
#define NOR_WR_PAGES   (NOR_WR_SECTOR / NOR_WR_PAGE)

enum {
	NWE_OK = 0,
	NWE_BUS = -1,                               /* nor_open() refused: nothing was sent, try later */
	NWE_ARG = -2,                               /* not one of the 13 sectors, or a bad page: nothing was sent */
	NWE_CHIP = -3,                              /* no answer, or not the chip on which writing is allowed: nothing was changed */
	NWE_BUSY = -4,                              /* the chip still works on an earlier command, or did not finish in time */
	NWE_ENABLE = -5,                            /* the chip did not accept the write enable: nothing was changed */
	NWE_XFER = -6                               /* the controller did not finish a transfer */
};

u32 nor_wr_addr(u32 sector);                    /* flash address of sector 0..12, ascending; 0 for any other index */
int nor_wr_chip(const u8 jedec[3]);             /* 1: writing is allowed on a chip with this code */
int nor_wr_erase(u32 sector);                   /* starts the erase and returns; then nor_wr_busy() until 0 */
int nor_wr_busy(void);                          /* 1 busy, 0 idle, <0 NWE_*; the time limit is the caller's */
int nor_wr_page(u32 sector, u32 page, const u8 *data /* NOR_WR_PAGE */);       /* waits for the end, at most 10 ms */

int nor_wr_permit(u32 addr, u32 n);             /* the second check, visible for the tests: 1 = all n bytes are calibration */
#endif
