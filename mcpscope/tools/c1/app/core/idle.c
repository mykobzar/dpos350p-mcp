/* Idle: sleep in WFI until the next 1 ms tick (or any enabled GIC line) when the app has nothing to do.
 * Tick source: timer 0 of the timer block — the same timer and GIC line the firmware used for its 1 ms tick (OSC24M,
 * interval 24000, continuous: FUN_40042b60(0,1000,1); GIC id 50: FUN_40042c94). CPSR.I stays masked: WFI wakes on a
 * pending IRQ even when it is masked in the CPU (ARMv7-A, WFI wake-up events), then we dispatch it by hand
 * (irq_dispatch reads IAR, runs the handler, writes EOIR). So no interrupt preempts the main loop — except while the CSI
 * ring runs (T-065, fpga_csi.c) or USB data jobs wait (P-9 Ts14, usb_musb.c usb_isr): then CPSR.I is clear, the wake-up
 * interrupt is taken through the vector (exc_irq) and nothing is dispatched by hand here. */
#include "hw.h"

#define TMR_IRQ_EN   0x01C20C00u
#define TMR_IRQ_STA  0x01C20C04u
#define TMR0_CTRL    0x01C20C10u
#define TMR0_INTV    0x01C20C14u
#define IRQ_TIMER0   50u

static int inited, ok;      /* ok = the tick reached the GIC in the self-test; else never WFI (busy loop as before) */
#define GICD_ISPENDR1 0x01C81204u           /* ids 32..63: bit 18 = id 50 */
static u64 slept, t_win, slept_win;
static u32 pct, wakes;

static int cpu_irq_open(void)
{
	u32 c;
	__asm__ volatile("mrs %0, cpsr" : "=r"(c));
	return !(c & 0x80u);
}

static void tick0(void)
{
	REG32(TMR_IRQ_STA) = 1;                 /* write 1 to clear the pending bit of timer 0 */
}

static void idle_init(void)
{
	u32 c;

	__asm__ volatile("mrs %0, cpsr\n\tcpsid i" : "=r"(c) :: "memory");   /* the self-test sees the pending bit only masked */
	REG32(TMR_IRQ_EN) &= ~1u;
	REG32(TMR0_CTRL) = 0;
	REG32(TMR0_INTV) = 24000;               /* 1 ms at 24 MHz */
	REG32(TMR0_CTRL) = (1u << 2) | 2u;      /* OSC24M, /1, continuous, reload */
	for (u32 i = 0; i < 100000 && (REG32(TMR0_CTRL) & 2u); i++)
		;
	REG32(TMR0_CTRL) = (1u << 2) | 1u;
	REG32(TMR_IRQ_STA) = 1;
	irq_register(IRQ_TIMER0, tick0);
	irq_enable(IRQ_TIMER0);
	REG32(TMR_IRQ_EN) |= 1u;
	/* self-test: within 3 ms the tick must show up as pending at the GIC, else WFI could sleep forever */
	for (u32 t0 = time_us(); time_us() - t0 < 3000;)
		if (REG32(GICD_ISPENDR1) & (1u << (IRQ_TIMER0 - 32))) {
			ok = 1;
			break;
		}
	if (ok)
		irq_dispatch();
	else {
		irq_disable(IRQ_TIMER0);
		REG32(TMR_IRQ_EN) &= ~1u;
	}
	t_win = time_ticks();
	inited = 1;
	if (!(c & 0x80u))
		__asm__ volatile("cpsie i" ::: "memory");
}

void core_idle(void)
{
	if (!inited)
		idle_init();
	if (!ok)
		return;
	u64 a = time_ticks();
	__asm__ volatile("dsb\n\twfi" ::: "memory");
	u64 b = time_ticks();
	if (!cpu_irq_open())
		irq_dispatch();                     /* acknowledge what woke us (timer 0 or another enabled line); with CPU
		                                       IRQs open (CSI ring) the vector has taken it already */
	wakes++;
	slept += b - a;
	slept_win += b - a;
	if (b - t_win >= 24000000u) {           /* percentage over the last second */
		pct = (u32)(slept_win * 100u / (b - t_win));
		slept_win = 0;
		t_win = b;
	}
}

u32 idle_percent(void)
{
	if (inited && time_ticks() - t_win > 48000000u)
		return 0;                       /* not called for over 2 s: the loop is busy */
	return pct;
}

u32 idle_wakes(void) { return wakes; }
int idle_ok(void) { return ok; }
