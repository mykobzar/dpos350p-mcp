/* GIC-400: distributor 0x01C81000, CPU interface 0x01C82000 (the firmware's base 0x01C80000 + 0x1000/0x2000, FUN_40066b8c).
 * Stock IRQs found: timer0 50 (0x32), USB 103 (0x67), CSI 116 (0x74). irq_init() masks and clears all of them. */
#include "hw.h"
#include "fpga_csi.h"

#define GICD 0x01C81000u
#define GICC 0x01C82000u
#define GICD_CTLR      (GICD + 0x000)
#define GICD_TYPER     (GICD + 0x004)
#define GICD_ISENABLER (GICD + 0x100)
#define GICD_ICENABLER (GICD + 0x180)
#define GICD_ICPENDR   (GICD + 0x280)
#define GICD_ICACTIVER (GICD + 0x380)
#define GICD_ICFGR     (GICD + 0xC00)
#define GICD_IPRIORITY (GICD + 0x400)
#define GICD_ITARGETS  (GICD + 0x800)
#define GICC_CTLR      (GICC + 0x00)
#define GICC_PMR       (GICC + 0x04)
#define GICC_IAR       (GICC + 0x0C)
#define GICC_EOIR      (GICC + 0x10)

#define MAX_IRQ 160
static irq_fn handlers[MAX_IRQ];
static u32 n_lines;
u32 irq_unknown;                                /* interrupts with no handler (then disabled) */

void irq_init(void)
{
	u32 i;
	n_lines = ((REG32(GICD_TYPER) & 0x1f) + 1) * 32;
	if (n_lines > MAX_IRQ)
		n_lines = MAX_IRQ;
	for (i = 0; i < n_lines / 32; i++) {
		REG32(GICD_ICENABLER + 4 * i) = 0xffffffffu;
		REG32(GICD_ICPENDR + 4 * i) = 0xffffffffu;
		REG32(GICD_ICACTIVER + 4 * i) = 0xffffffffu;
	}
	for (i = 32; i < n_lines; i += 4) {
		REG32(GICD_IPRIORITY + i) = 0xa0a0a0a0u;
		REG32(GICD_ITARGETS + i) = 0x01010101u;
	}
	REG32(GICD_CTLR) = 1;
	REG32(GICC_PMR) = 0xf8;
	REG32(GICC_CTLR) = 1;
}

void irq_register(u32 id, irq_fn fn)
{
	if (id < MAX_IRQ)
		handlers[id] = fn;
}

void irq_enable(u32 id)
{
	if (id < n_lines)
		REG32(GICD_ISENABLER + 4 * (id / 32)) = 1u << (id % 32);
}

void irq_disable(u32 id)
{
	if (id < n_lines)
		REG32(GICD_ICENABLER + 4 * (id / 32)) = 1u << (id % 32);
}

void irq_dispatch(void)
{
	u32 iar = REG32(GICC_IAR), id = iar & 0x3ff;
	if (id >= 1020)
		return;                              /* spurious */
	if (id < MAX_IRQ && handlers[id])
		handlers[id]();
	else {
		irq_unknown++;
		irq_disable(id);
	}
	REG32(GICC_EOIR) = iar;
}

/* ---- T-065 (r9): the CSI ring's interrupt (fpga_csi.c). Line 116 as the stock firmware set it (csi_irq_setup 0x40066054 →
 * FUN_40066bd4: handler, enable; FUN_400669e0 wrote GICD_ICFGR = 0 for all SPIs = level-sensitive). CPU IRQs (CPSR.I) are
 * opened here and closed in csi_irq_detach: only while the ring runs. Lines enabled then: 116 and the 1 ms tick (50, idle.c,
 * its handler only clears the timer's pending bit); every other line is disabled (irq_init; an unknown one is disabled at
 * its first interrupt, irq_dispatch). */
#define IRQ_CSI 116u

u32 csi_irq_lock(void)
{
	u32 c;
	__asm__ volatile("mrs %0, cpsr\n\tcpsid i" : "=r"(c) :: "memory");
	return c;
}

void csi_irq_unlock(u32 c)
{
	if (!(c & 0x80u))                           /* I was clear before the lock */
		__asm__ volatile("cpsie i" ::: "memory");
}

/* P-9 Ts14: who needs CPSR.I open (hw.h IRQ_USER_*). Changed only with CPU IRQs masked. */
static u32 cpu_users;

int csi_irq_attach(void (*fn)(void))
{
	if (IRQ_CSI >= n_lines)
		return 0;                               /* (GICD_TYPER says fewer lines: no interrupt, the ring is polled) */
	irq_off();
	irq_register(IRQ_CSI, fn);
	REG32(GICD_ICFGR + 4 * (IRQ_CSI / 16)) &= ~(2u << 2 * (IRQ_CSI % 16));   /* level (as the stock firmware) */
	REG32(GICD_ICPENDR + 4 * (IRQ_CSI / 32)) = 1u << (IRQ_CSI % 32);
	irq_enable(IRQ_CSI);
	cpu_users |= IRQ_USER_CSI;
	irq_on();
	return 1;
}

void csi_irq_line_off(void)
{
	irq_disable(IRQ_CSI);
}

void csi_irq_detach(void)
{
	irq_off();                                  /* first: nothing can preempt from here (as before the ring) */
	cpu_users &= ~IRQ_USER_CSI;                 /* (USB, if it still has jobs, opens again at its next usb_poll) */
	irq_disable(IRQ_CSI);
	REG32(GICD_ICPENDR + 4 * (IRQ_CSI / 32)) = 1u << (IRQ_CSI % 32);
	__asm__ volatile("dsb" ::: "memory");       /* the distributor writes land before the CSI is stopped */
}

/* ---- P-9 Ts14: CPU IRQs for more than one user (hw.h). USB data jobs: the inner-DMA end (USB line 103, the same interrupt
 * the Allwinner BSP serves it in, sunxi_udc.c sunxi_udc_irq: DMA_INTS) starts the next job at once, whatever the main loop
 * is doing (ESP exchange ~1.5 ms, measured). */
u32 irq_lock(void)
{
	u32 c;
	__asm__ volatile("mrs %0, cpsr\n\tcpsid i" : "=r"(c) :: "memory");
	return c;
}

void irq_unlock(u32 c)
{
	if (!(c & IRQ_LOCK_WAS_MASKED))
		__asm__ volatile("cpsie i" ::: "memory");
}

int irq_cpu_is_open(void)
{
	u32 c;
	__asm__ volatile("mrs %0, cpsr" : "=r"(c));
	return !(c & 0x80u);
}

void irq_cpu_use(u32 user, int on)
{
	irq_off();
	if (on)
		cpu_users |= user;
	else
		cpu_users &= ~user;
	if (cpu_users)
		irq_on();
}

int irq_line_level(u32 id)
{
	if (id < 32 || id >= n_lines || id >= MAX_IRQ)
		return 0;
	irq_disable(id);
	REG32(GICD_ICFGR + 4 * (id / 16)) &= ~(2u << 2 * (id % 16));   /* level (the stock firmware: all SPIs, FUN_400669e0) */
	REG32(GICD_ICPENDR + 4 * (id / 32)) = 1u << (id % 32);
	return 1;
}
