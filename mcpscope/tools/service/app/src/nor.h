/* SPI NOR of the device: READING ONLY.
 *
 * The opcodes 0x03, 0x05, 0x5A, 0x9F are constants inside nor.c; no function takes an opcode, and there is no code that
 * could send another one.  SPI0 (PC0..PC3) is shared with the ESP module, which listens while the flash chip select is high:
 *  - nor_open() refuses while a transfer runs, while the chip select is low, or while the module may still drive MISO;
 *  - whoever sends the module a frame with a reply calls nor_bus_hold() before it (see there);
 *  - nor_close() puts the controller back as nor_open() found it, chip select high, so spi_esp.c continues unaware.
 * Do not call spi_esp_*() between nor_open() and nor_close(). */
#ifndef SV_NOR_H
#define SV_NOR_H
#include "hw.h"

#define NOR_MAX_BYTES 0x1000000u                /* reach of a 3-byte address */

struct nor_info {
	u8 jedec[3];
	u32 sfdp_bytes, jedec_bytes, wrap_bytes;    /* size from each source, 0 = not known */
	u32 bytes;                                  /* how much to copy, at most NOR_MAX_BYTES; 0 only if silent */
	u8 undetermined;                            /* the chip gives no usable size: everything reachable is copied */
	u8 incomplete;                              /* the chip is larger than NOR_MAX_BYTES */
	u8 silent;                                  /* no answer: no code, no table, only FF or only 00 */
};

int  nor_open(void);                            /* 0 ok; -1 bus busy, not idle or not set up; -2 module window (nor_bus_hold) */
void nor_close(void);
int  nor_probe(struct nor_info *i);             /* 0 ok (also for a silent chip), <0 transfer error; about 20 ms */
int  nor_read(u32 addr, u8 *dst, u32 n);        /* 0 ok, <0 error; blocks: 64 KB take about 21 ms */

/* Module reply window: MISO belongs to the module for up to NOR_WINDOW_MS after an unanswered frame (the loader's rule S-7:
 * 3000 + 25 ms, mcpscope/loader/src/ldr_esp.c), and for NOR_CLOSING_MS after a reply was read whole.  nor_open() returns -2
 * until then.  A later call replaces the earlier one. */
#define NOR_WINDOW_MS  3025u
#define NOR_CLOSING_MS 25u
void nor_bus_hold(u32 ms);
#endif
