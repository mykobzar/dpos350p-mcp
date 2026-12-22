/* Common base for the bare-metal core (dpos350p/docs/41, 44). No calls into the stock firmware, ever.
 * All drivers include this file and use only what is declared here plus their own registers.
 * Hardware facts and evidence: fw/hw_state.md. */
#pragma once

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;
typedef signed int s32;

#define REG8(a)  (*(volatile u8 *)(a))
#define REG16(a) (*(volatile u16 *)(a))
#define REG32(a) (*(volatile u32 *)(a))

#define NORETURN __attribute__((noreturn))
#define WEAK     __attribute__((weak))
#define ALIGNED(n) __attribute__((aligned(n)))

/* Time: ARM generic timer CNTPCT, 24 MHz, set up by core/timer.c (falls back to the CNT64 counter of the timer block
 * if CNTPCT does not tick at 24 MHz; time_source() says which one is used). Busy-wait only, no IRQ needed. */
u64 time_ticks(void);                 /* raw 24 MHz counter */
u32 time_us(void);                    /* microseconds, wraps after ~71 min */
u32 time_ms(void);
void delay_us(u32 us);
const char *time_source(void);        /* "cntpct" or "cnt64" */

/* Cache maintenance for buffers shared with DMA engines (core/cache.c). Ranges are rounded out to 64-byte lines. */
void dcache_clean(const void *p, u32 len);      /* CPU writes → memory, before a device reads */
void dcache_invalidate(void *p, u32 len);       /* memory → CPU, after a device wrote */
void dcache_clean_invalidate(void *p, u32 len);
void dcache_clean_invalidate_all(void);         /* by set/way, all levels (L1 + L2) */
void icache_invalidate_all(void);

/* Status lines on the screen (core/fb.c): cheap text output, nothing else. 16x32 font, CON_COLS x CON_ROWS.
 * A line is redrawn only when its text or colour changed. */
#define CON_COLS 63
#define CON_ROWS 18
void con_line(int row, const char *s);          /* row 0..N, overwrites the line */
void con_printf(int row, const char *fmt, ...); /* minimal: %d %u %x %s %c, field width, '0' pad */
void con_color(int row, u16 fg, u16 bg);        /* RGB565 colours of a row (default white on near-black) */
int ksnprintf(char *buf, u32 size, const char *fmt, ...);

/* Framebuffer (core/fb.c). RGB565, 1022x600, stride 0x7fc; the scanned buffer address is read back from DE2. */
#define FB_FMT_RGB565 1
struct fb_info { u32 addr, width, height, stride, format; };
const struct fb_info *fb_info(void);
void fb_init(void);
void fb_set_scanout(u32 addr);                  /* point DE2 at another buffer (same geometry); not used by default */
#define CON_X0 7                                /* console origin and cell size (16x32 font) */
#define CON_Y0 12
#define CON_CW 16
#define CON_CH 32
void fb_fill(u32 x, u32 y, u32 w, u32 h, u16 c);
void fb_text(u32 x, u32 y, const char *s, u16 fg, u16 bg);   /* raw text at a pixel position */
#define RGB565(r, g, b) ((u16)((((r) & 0xf8) << 8) | (((g) & 0xfc) << 3) | ((b) >> 3)))

/* Interrupts (core/irq.c): GIC-400 at 0x01C81000/0x01C82000. Everything is masked after core start; drivers may poll. */
typedef void (*irq_fn)(void);
void irq_init(void);
void irq_register(u32 id, irq_fn fn);           /* id = GIC interrupt id (SPI n → 32 + n), e.g. timer0 50, USB 103, CSI 116 */
void irq_enable(u32 id);
void irq_disable(u32 id);
void irq_dispatch(void);                        /* IAR → handler → EOIR; also usable with CPSR.I masked (after WFI) */
static inline void irq_on(void)  { __asm__ volatile("cpsie i" ::: "memory"); }
static inline void irq_off(void) { __asm__ volatile("cpsid i" ::: "memory"); }
/* P-9 Ts14: CPU IRQs (CPSR.I) open while any user needs them: the CSI ring (csi_irq_attach … detach) or the USB data jobs
 * (usb_musb.c: the inner-DMA end starts the next job, line 103). irq_cpu_use(user, 1) opens, (user, 0) closes when no user
 * is left; csi_irq_detach and power-off/reset close regardless (as before; USB opens again at its next usb_poll). */
#define IRQ_USER_CSI 1u
#define IRQ_USER_USB 2u
void irq_cpu_use(u32 user, int on);
int  irq_cpu_is_open(void);
u32  irq_lock(void);                            /* mask CPU IRQs; returns the CPSR before (IRQ_LOCK_WAS_MASKED set: masked) */
void irq_unlock(u32 c);                         /* back to the state irq_lock saw */
#define IRQ_LOCK_WAS_MASKED 0x80u
int  irq_line_level(u32 id);                    /* line id: level-sensitive, pending cleared, disabled; 0 = no such line */

/* Idle (core/idle.c): WFI until the next 1 ms tick of timer 0 (GIC 50) or another enabled GIC line; CPSR.I stays
 * masked, the wake-up interrupt is dispatched by hand. Call it from the main loop only when nothing is pending. */
void core_idle(void);
u32 idle_percent(void);                         /* time spent in WFI over the last second, % */
u32 idle_wakes(void);
int idle_ok(void);                              /* 0: the tick self-test failed, core_idle() returns at once */
int esp_busy(void);                             /* ESP link has work now (stream, reply in flight, linger); weak 0 */

/* Watchdog WDOG0 (core/wdog.c). The core arms it with WDOG_DEFAULT_S at start; the main loop must call wdog_feed(). */
#define WDOG_DEFAULT_S 16
void wdog_enable(u32 seconds);                  /* rounded up to 0.5,1,2,3,4,5,6,8,10,12,14,16 s */
void wdog_feed(void);
void wdog_disable(void);
NORETURN void sys_reset(void);                  /* whole-system reset in ~0.5 s → stock firmware + launcher */

/* Battery (core/lradc.c): LRADC0, already set up by the stock firmware; averaged like the firmware (≥3 samples / 1 s). */
void batt_poll(void);                           /* call often (cheap); updates the values below about once a second */
u32 batt_mv(void);                              /* 0 until the first average */
u32 batt_level(void);                           /* 0..10 by charge %, every level, 60 s hysteresis (docs/64) */
void batt_guard(void);                          /* esp_link.c: stop streams at 1/10 (call from the app loop) */
int  batt_guard_state(void);                    /* 0 ok, 1 low (2/10), 2 streams stopped */
u32 batt_raw(void);                             /* last 6-bit LRADC code */
u32 batt_mv_comp(void);                         /* mV compensated for the load (≈ rest voltage), docs/64 */
u32 batt_pct(void);                             /* 0..100 by a Li-ion rest curve */
u32 batt_level_protect(void);                   /* the firmware's old rule (this second's mV, old table) */
u32 batt_level_guard(void);                     /* min(protect, level): what the protections use (docs/64) */
u32 batt_minutes(void);                         /* minutes left at the current rate; 0xFFFF unknown */
u32 batt_flags(void);                           /* BE_F_* (batt_calc.h) */
u32 batt_r_mohm(void);                          /* internal resistance estimate */
u32 batt_code_q8(void);                         /* average LRADC code ×256 */
void batt_set_load_ma(u32 ma);                  /* extra load over the idle app (ESP stream, fan): for compensation */
void batt_set_flags(u32 f);                     /* BE_F_CHARGING (QC flag) | BE_F_PC (USB host: no charging) */
u32 batt_seq(void);                             /* +1 per new 1 s average (to count consistent samples) */

/* Touch (core/touch.c): GT911 over bit-banged I2C on PG6 (SDA) / PG7 (SCL), address 0x5D; not reset, it is set up already. */
struct touch_pt { u16 x, y; u8 down; u8 n; };   /* n = points reported (first one returned) */
int touch_poll(struct touch_pt *t);             /* reads at most every 50 ms; returns 1 if the panel was read now */
u32 touch_errors(void);                         /* I2C NACK count */

/* Power (core/power.c). The power button is handled by the stock FPGA design itself (it drops the hold line);
 * the CPU does nothing. power_off() is the firmware's own sequence: FPGA register 0x03 = 1 (docs/36 §14 V). */
NORETURN void power_off(void);
int usb_quiesce(void);                          /* soft-disconnect + clocks off if the launcher left USB on; 1 = it was on */

/* Hooks provided by other parts (weak empty defaults in core/hooks.c). */
void usb_poll(void);
int usb_init(u32 init_flags);                   /* 0 ok; only on explicit request: the D+ pull-up breaks QC charging (docs/39) */
void usb_deinit(void);                          /* back to off (default: usb_quiesce) */
void esp_poll(void);
void fpga_gen_safe(int at_exit);                /* fpga_cmds.c: generator output off (T-044); at_exit = 1 from sys_reset */
void app_main(void);                            /* the application; core_start() calls it after init */

/* Memory (core/mem.c). After takeover all DRAM is ours; see fw/hw_state.md §Memory map. */
#define DRAM_LO      0x40000000u
#define DRAM_HI      0x44000000u
#define MEM_POOL0_LO 0x40100000u                /* below the stock framebuffer (old firmware data, dead now); = CSI capture buffer */
#define MEM_POOL0_HI 0x41F00000u
#define MEM_POOL1_LO 0x42F00000u                /* above the last stock CSI target 0x42df76d4 + 8 x 0x2134 */
#define MEM_POOL1_HI 0x43800000u
#define CRASH_ADDR   0x43FF0000u                /* crash record, survives a watchdog reset (not cleared by the firmware) */
void *mem_alloc(u32 size, u32 align);           /* bump allocator: own heap after BSS, then pool 1; 0 if none (pool 0 = capture buffer) */

struct crash_rec {
	u32 magic;                                  /* CRASH_MAGIC */
	u32 type;                                   /* 1 undef, 2 prefetch abort, 3 data abort, 4 swi, 5 fiq, 6 unknown irq */
	u32 r[13], sp, lr, pc, cpsr, dfsr, dfar, ifsr, ifar;
	u32 uptime_ms;
};
#define CRASH_MAGIC 0x48535243u                 /* "CRSH" */
const struct crash_rec *crash_last(void);       /* record left by the previous run (copied and cleared at start), or 0 */
extern u32 core_usb_was_on;                     /* usb_quiesce() result at start */

/* Diagnostics filled at start. */
extern u32 timer_cntfrq;                        /* CNTFRQ as left by boot code (not used for timing) */
extern u32 irq_unknown;                         /* interrupts without a handler (each then disabled) */
extern u32 mmu_diag[8];                        /* CP15 at entry: SCTLR ACTLR TTBCR TTBR0 DACR PRRR NMRR VBAR */
extern u32 fb_de_attr;                          /* DE2 UI layer attr read at start (0x0a01 = RGB565, on) */

/* Breadcrumbs (debug): last progress marks in DRAM that survive a watchdog reset; read them from the launcher with MEM_READ.
 * BC_ADDR: u32 magic 'BRCB', u32 count, u32 last[8] (ring), u32 uptime_ms of the last mark. */
#define BC_ADDR 0x43FF0100u
void bc(u32 mark);

/* Core version shown by apps. */
#define CORE_VERSION "core 0.1"

/* Test stream (docs/44): little-endian u32 words, counter +1 per word from 0. */
static inline void pattern_fill(u32 *w, u32 n, u32 *next)
{
	u32 c = *next;
	for (u32 i = 0; i < n; i++)
		w[i] = c++;
	*next = c;
}

/* Freestanding helpers (core/lib.c). */
void *memset(void *d, int c, unsigned int n);
void *memcpy(void *d, const void *s, unsigned int n);
int memcmp(const void *a, const void *b, unsigned int n);
unsigned int strlen(const char *s);
