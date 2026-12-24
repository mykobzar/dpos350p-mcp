/* Card clock (sv_sd.h).  Evidence: dpos350p/dpos_named.c, the stock firmware after the card start, FUN_4006840c:
 *   card without block addressing (CCS = 0, "CARD_TYPE_SD_LOW", every card up to 2 GB):  FUN_4006797c(n, 50000000);
 *   card with block addressing (CCS = 1), after the high speed switch:                    FUN_4006797c(n, 25000000);
 *   then ACMD6 with 2 and BWDR = 1: a 4-bit bus.
 * The register values come from FUN_400677e4 with PLL_PERIPH0 = 600 MHz (FUN_400677a8 computes it from 0x01C20028):
 *   50 MHz: source PLL_PERIPH0, /1, /12, sample phase 4, output phase 3 -> 0x8140030B;
 *   25 MHz: source PLL_PERIPH0, /2, /12, sample phase 5, output phase 0 -> 0x8151000B.
 * FUN_4006797c: card clock off, module clock, divider of CKCR = 0, card clock on.  The same order is used here.
 * This app stays at 25 MHz for both types: the SD standard promises no more to a card that was not switched to high speed (CMD6),
 * and the stock firmware does not switch the first type.  We also write to this disk, so no use is made of its luck.
 * The bus stays 1 bit wide, as core/sdmmc.c drives it: edges are the same as on the 4-bit bus, no extra card command. */
#include "sdmmc.c"
#include "sv_sd.h"

#define PLL_PERIPH0  0x01C20028u                /* DS 4.3.5.6: 24 MHz * N * K / 2 */
#define SDCLK_25M    0x8151000Bu

enum { SP_400K, SP_25M };
static u32 speed, limit = SP_25M;               /* limit: lowered after errors, for the whole run */

static int pll_600(void)
{
	u32 v = RD(PLL_PERIPH0);

	return (v & 0x80000000u) && (v & 0x10000000u) && !(v & 0x02000000u) &&         /* on, locked, not bypassed */
	       (((v >> 8) & 31u) + 1) * (((v >> 4) & 3u) + 1) * 12u == 600u;
}

static int set_clock(u32 sp)
{
	int r;

	if ((r = wait_not_busy()))
		return r;
	WR(SD_CKCR, RD(SD_CKCR) & ~K_CCLK_ENB);
	if ((r = clk_update()))
		return r;
	WR(CCU_SD0CLK, SDCLK_25M);
	WR(SD_CKCR, (RD(SD_CKCR) & ~0xFFu) | K_CCLK_ENB);
	if ((r = clk_update()))
		return r;
	speed = sp;
	return SDE_OK;
}

int sv_sd_up(void)
{
	static u8 ref[512] ALIGNED(4), b[512] ALIGNED(4);
	u32 sp, k;
	int r;

	for (;;) {
		speed = SP_400K;
		if ((r = sdmmc_init()))
			return r;
		sp = limit;
		if (sp == SP_400K || !pll_600())
			return SDE_OK;
		if ((r = sdmmc_read(0, ref, 1)))
			return r;
		if (set_clock(sp) == SDE_OK) {          /* the same sector again, four times, must be the same */
			for (k = 0; k < 4; k++)
				if (sdmmc_read(0, b, 1) || memcmp(ref, b, 512))
					break;
			if (k == 4)
				return SDE_OK;
		}
		limit = sp - 1;
	}
}

u32 sv_sd_hz(void) { return !up ? 0 : speed == SP_25M ? 25000000u : 400000u; }

int sv_sd_read_once(u32 lba, u8 *buf, u32 n)
{
	int r = sdmmc_read(lba, buf, n);
	u32 e = last_err;

	if (r && r != SDE_RANGE) {
		if (sv_sd_up())
			up = 0;
		last_err = e;
	}
	return r;
}

int sv_sd_read_slow(u32 lba, u8 *buf, u32 n)
{
	u32 lim0 = limit, e;
	int r, r2;

	limit = SP_400K;
	if (!(r = sv_sd_up()))
		r = sdmmc_read(lba, buf, n);
	e = last_err;
	limit = lim0;
	r2 = sv_sd_up();
	last_err = e;
	return r ? r : r2;
}

static int again(u32 lba, u8 *buf, u32 n, int wr)
{
	int r;
	u32 e, lim0 = limit;

	while ((r = io(lba, buf, n, wr)) != SDE_OK && r != SDE_RANGE && r != SDE_NOINIT) {
		e = last_err;
		if (speed == SP_400K) {
			limit = lim0;                       /* it was not the clock */
			sv_sd_up();                         /* the card may hang in a data state: start it for the next call */
			last_err = e;
			return r;
		}
		limit = speed - 1;
		if ((r = sv_sd_up()))
			return r;
	}
	return r;
}

int sv_sd_read(u32 lba, u8 *buf, u32 n) { return again(lba, buf, n, 0); }
int sv_sd_write(u32 lba, const u8 *buf, u32 n) { return again(lba, (u8 *)(unsigned long)buf, n, 1); }

void sv_sd_down(void)
{
	sdmmc_end();
	speed = SP_400K;
}
