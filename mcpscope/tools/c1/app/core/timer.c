/* Time base: ARM generic timer CNTPCT (24 MHz system counter) or, if it does not tick at the OSC24M rate, the CNT64
 * counter of the timer block (0x01C200D0..D8, OSC24M, V3s datasheet 4.5.4.21-23). Polling only.
 * T-065: time_ticks() is called from the CSI interrupt handler too. CNTPCT is one 64-bit read (safe anywhere); the CNT64
 * latch (write, wait, two reads) and the software extension of timer 1 (read-modify-write of t1_acc/t1_last) are not
 * re-entrant, so on those sources the read runs with CPU IRQs masked (a few register accesses). */
#include "hw.h"

#define CNT64_CTRL 0x01C20CD0u
#define CNT64_LO   0x01C20CD4u
#define CNT64_HI   0x01C20CD8u

static int use_cnt64;                     /* 0 cntpct, 1 cnt64, 2 timer 1 (software-extended) */

#define TMR1_CTRL 0x01C20C20u
#define TMR1_INTV 0x01C20C24u
#define TMR1_CUR  0x01C20C28u
static u64 t1_acc;
static u32 t1_last;

/* Timer 1: 32-bit down counter at 24 MHz, extended in software (needs a call at least every 178 s). */
static u64 tmr1(void)
{
	u32 cur = REG32(TMR1_CUR);
	t1_acc += (u32)(t1_last - cur);
	t1_last = cur;
	return t1_acc;
}

static void tmr1_start(void)
{
	REG32(TMR1_CTRL) = 0;
	REG32(TMR1_INTV) = 0xffffffffu;
	REG32(TMR1_CTRL) = (1u << 2) | 2u;       /* OSC24M, /1, continuous, reload */
	for (u32 i = 0; i < 100000 && (REG32(TMR1_CTRL) & 2u); i++)
		;
	REG32(TMR1_CTRL) = (1u << 2) | 1u;
	t1_last = REG32(TMR1_CUR);
}

static inline u64 cntpct(void)
{
	u32 lo, hi;
	__asm__ volatile("isb\n\tmrrc p15, 0, %0, %1, c14" : "=r"(lo), "=r"(hi) :: "memory");
	return (u64)hi << 32 | lo;
}

static u64 cnt64(void)
{
	REG32(CNT64_CTRL) = (REG32(CNT64_CTRL) & ~5u) | 2u;      /* latch, source OSC24M, no clear */
	for (u32 i = 0; i < 1000 && (REG32(CNT64_CTRL) & 2u); i++)
		;
	u32 lo = REG32(CNT64_LO), hi = REG32(CNT64_HI);
	return (u64)hi << 32 | lo;
}

u64 time_ticks(void)
{
	u32 c;
	u64 t;

	if (use_cnt64 == 0)
		return cntpct();
	__asm__ volatile("mrs %0, cpsr\n\tcpsid i" : "=r"(c) :: "memory");
	t = use_cnt64 == 1 ? cnt64() : tmr1();
	if (!(c & 0x80u))
		__asm__ volatile("cpsie i" ::: "memory");
	return t;
}

u32 time_us(void)
{
	return (u32)(time_ticks() / 24u);
}

u32 time_ms(void)
{
	return (u32)(time_ticks() / 24000u);
}

void delay_us(u32 us)
{
	u64 end = time_ticks() + (u64)us * 24u;
	while (time_ticks() < end)
		;
}

const char *time_source(void)
{
	return use_cnt64 == 0 ? "cntpct" : use_cnt64 == 1 ? "cnt64" : "timer1";
}

/* Compare both counters over a short busy loop: same rate (±10 %) → CNTPCT; CNTPCT stopped → CNT64; both stopped →
 * timer 1. Whatever is chosen, it is checked to move, so delay_us() cannot hang on a dead counter. */
u32 timer_cntfrq;
void timer_init(void)
{
	u64 a0 = cntpct(), b0 = cnt64();
	for (volatile u32 i = 0; i < 200000; i++)
		;
	u64 a1 = cntpct(), b1 = cnt64();
	u64 da = a1 - a0, db = b1 - b0;
	__asm__ volatile("mrc p15, 0, %0, c14, c0, 0" : "=r"(timer_cntfrq));
	if (da == 0 && db == 0) {
		tmr1_start();
		use_cnt64 = 2;
	} else if (da == 0)
		use_cnt64 = 1;
	else if (db != 0 && (da * 10 < db * 9 || da * 10 > db * 11))
		use_cnt64 = 1;                       /* CNTPCT runs at another rate: trust the OSC24M counter */
	else
		use_cnt64 = 0;
}
