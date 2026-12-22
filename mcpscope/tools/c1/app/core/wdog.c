/* Watchdog WDOG0 of the timer block (V3s datasheet 4.5.4.16-20; the firmware's reboot FUN_40067488/Sys_WatchdogReset). */
#include "hw.h"

#define WDOG_IRQ_EN  0x01C20CA0u
#define WDOG_IRQ_STA 0x01C20CA4u
#define WDOG_CTRL    0x01C20CB0u
#define WDOG_CFG     0x01C20CB4u
#define WDOG_MODE    0x01C20CB8u
#define WDOG_KEY     (0xA57u << 1)

static const u8 intv_s2[] = { 1, 2, 4, 6, 8, 10, 12, 16, 20, 24, 28, 32 };   /* half-seconds per interval code */

void wdog_enable(u32 seconds)
{
	u32 code = 0;
	while (code < 11 && intv_s2[code] < seconds * 2)
		code++;
	REG32(WDOG_IRQ_EN) = 0;
	REG32(WDOG_IRQ_STA) = 1;
	REG32(WDOG_CFG) = 1;                     /* reset the whole system */
	REG32(WDOG_MODE) = code << 4;
	REG32(WDOG_CTRL) = WDOG_KEY | 1;         /* restart the count */
	REG32(WDOG_MODE) = code << 4 | 1;
	REG32(WDOG_CTRL) = WDOG_KEY | 1;
}

void wdog_feed(void)
{
	REG32(WDOG_CTRL) = WDOG_KEY | 1;
}

void wdog_disable(void)
{
	REG32(WDOG_MODE) &= ~1u;
}

/* As the firmware: 0.5 s interval, whole system, enable; then wait. Dirty lines (crash record) go to DRAM first. */
void sys_reset(void)
{
	irq_off();
	fpga_gen_safe(1);                               /* generator output off before the stock firmware runs (T-044, rule 23) */
	dcache_clean_invalidate_all();
	REG32(WDOG_IRQ_EN) = 0;
	REG32(WDOG_CFG) = 1;
	REG32(WDOG_MODE) = 0;
	REG32(WDOG_CTRL) = WDOG_KEY | 1;
	REG32(WDOG_MODE) = 1;
	for (;;)
		;
}
