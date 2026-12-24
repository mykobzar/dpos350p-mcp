/* The internal disk at the card clock of the stock firmware.  sv_sd.c includes core/sdmmc.c unchanged and adds the clock:
 * build sv_sd.c INSTEAD of core/sdmmc.c.  Pins are set by sdmmc.c only: PF0..PF5 function 2 with pull-up. */
#ifndef SV_SD_H
#define SV_SD_H
#include "sdmmc.h"

int sv_sd_up(void);                             /* sdmmc_init() and the fastest clock that reads correctly; SDE_* */
u32 sv_sd_hz(void);                             /* 0 = not up */
/* As sdmmc_read()/sdmmc_write(); after an error the card is started again one clock step lower and the call is repeated,
 * down to 400 kHz.  An error at 400 kHz is returned; the card is up again after it if it can be. */
int sv_sd_read(u32 lba, u8 *buf, u32 n);
int sv_sd_write(u32 lba, const u8 *buf, u32 n);
/* One attempt; on an error the card is started again at the same clock.  For the disk check. */
int sv_sd_read_once(u32 lba, u8 *buf, u32 n);
int sv_sd_read_slow(u32 lba, u8 *buf, u32 n);   /* at 400 kHz, then back to the clock in use */
void sv_sd_down(void);
#endif
