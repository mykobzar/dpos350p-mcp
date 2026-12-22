/* Core start: called once from start.S (IRQ/FIQ masked, own stacks, own VBAR, BSS cleared). Order and reasons: hw_state.md. */
#include "hw.h"
#include "bootinfo.h"
#include "fpga_bus.h"

void mmu_init(void);
void timer_init(void);

#define TMR_IRQ_EN  0x01C20C00u
#define TMR_IRQ_STA 0x01C20C04u

static struct crash_rec last_crash;
static int have_crash;

const struct crash_rec *crash_last(void) { return have_crash ? &last_crash : 0; }

void core_start(void)
{
	/* 0. watchdog first: whatever hangs from here on ends in a reset to the stock firmware within 16 s */
	((volatile u32 *)BC_ADDR)[0] = 0;               /* new run: fresh breadcrumbs */
	bc(0x100);
	wdog_enable(WDOG_DEFAULT_S);
	bc(0x101);
	/* 1. silence the stock interrupt sources (they are masked in the CPU already): timer 0 1 ms tick, GIC */
	REG32(TMR_IRQ_EN) &= ~1u;
	REG32(TMR_IRQ_STA) = 1;
	irq_init();
	bc(0x102);
	/* 2. own MMU table and caches */
	mmu_init();
	bc(0x103);
	/* 3. time base */
	timer_init();
	bc(0x104);
	/* 3a. C1: the first access to port E is P-E5 (port E rules), before any other; the loader left the bus idle (P-E4), but
	 * the app does not rely on that. Needs a time base (5 us pauses), hence after timer_init. */
	fpga_bus_acquire();
	bc(0x107);
	/* 4. previous crash record */
	volatile struct crash_rec *cr = (volatile struct crash_rec *)CRASH_ADDR;
	if (cr->magic == CRASH_MAGIC) {
		memcpy(&last_crash, (const void *)cr, sizeof last_crash);
		have_crash = 1;
		cr->magic = 0;
	}
	/* 5. boot information from the launcher (docs/57): before anything is allocated (pool 1 must stop below it) */
	bootinfo_init();
	bc(0x10A);
	/* 6. USB off (QC charging, docs/39), display */
	core_usb_was_on = (u32)usb_quiesce();
	bc(0x105);
	fb_init();
	bc(0x106);
	app_main();
	sys_reset();
}

/* All CPU faults end here (start.S): record → screen → reset after 8 s. frame = r0..r12, pc. */
static const char *const fault_name[] = { "?", "undefined", "prefetch abort", "data abort", "swi", "fiq", "irq?", "reset vec" };

void crash_handler(u32 type, u32 *frame)
{
	static int busy;
	if (busy)
		sys_reset();                                 /* fault while handling a fault */
	busy = 1;
	volatile struct crash_rec *cr = (volatile struct crash_rec *)CRASH_ADDR;
	u32 spsr, sp = 0, lr = 0, dfsr, dfar, ifsr, ifar;
	__asm__ volatile("mrs %0, spsr" : "=r"(spsr));
	switch (spsr & 0x1f) {
	case 0x13: __asm__ volatile("mrs %0, SP_svc\n\tmrs %1, LR_svc" : "=r"(sp), "=r"(lr)); break;
	case 0x12: __asm__ volatile("mrs %0, SP_irq\n\tmrs %1, LR_irq" : "=r"(sp), "=r"(lr)); break;
	case 0x1f: __asm__ volatile("mrs %0, SP_usr\n\tmrs %1, LR_usr" : "=r"(sp), "=r"(lr)); break;
	}
	__asm__ volatile("mrc p15, 0, %0, c5, c0, 0\n\tmrc p15, 0, %1, c6, c0, 0\n\t"
			 "mrc p15, 0, %2, c5, c0, 1\n\tmrc p15, 0, %3, c6, c0, 2"
			 : "=r"(dfsr), "=r"(dfar), "=r"(ifsr), "=r"(ifar));
	cr->type = type;
	for (int i = 0; i < 13; i++)
		cr->r[i] = frame[i];
	cr->pc = frame[13];
	cr->sp = sp; cr->lr = lr; cr->cpsr = spsr;
	cr->dfsr = dfsr; cr->dfar = dfar; cr->ifsr = ifsr; cr->ifar = ifar;
	cr->uptime_ms = time_ms();
	cr->magic = CRASH_MAGIC;
	dcache_clean((const void *)CRASH_ADDR, sizeof *cr);
	u16 red = RGB565(160, 20, 20), white = RGB565(255, 255, 255);
	for (int r = 0; r < 6; r++)
		con_color(r, white, red);
	con_printf(0, "CRASH: %s", fault_name[type < 8 ? type : 0]);
	con_printf(1, "pc %08x lr %08x sp %08x psr %08x", cr->pc, lr, sp, spsr);
	con_printf(2, "dfsr %08x dfar %08x ifsr %08x", dfsr, dfar, ifsr);
	con_printf(3, "r0 %08x r1 %08x r2 %08x r3 %08x", frame[0], frame[1], frame[2], frame[3]);
	con_printf(4, "uptime %u ms. Reset in 8 s.", cr->uptime_ms);
	con_line(5, "");
	for (u32 t0 = time_ms(), i = 0; time_ms() - t0 < 8000 && i < 400000000u; i++)
		;                                            /* not fed: the watchdog resets anyway if time stands still */
	sys_reset();
}
