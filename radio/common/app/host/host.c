/* RADIO, R4: check of the app logic on the PC (PC only: neither device nor network). Substitutes for core functions (time —
 * virtual, FPGA bus → model fake.c, CSI ring, ms5351, touch from the scenario, battery, frame buffer) and scenarios.
 * App sources (radio/, dsp/, fm/, ui/ui.c) are built as is; the core/ core is not (it is for the device).
 *   radio_host <scenario> <output folder> <recordings folder>
 * Scenarios: main — start, scan, select 101.3, UNMUTE, volume, pages MAIN/LIST/MEAS/DIAG, MUTE, UNMUTE, EXIT;
 *           batt — audio on, battery drops to 1/10 → after 30 s everything stops; reset — audio on, sys_reset (fault/watchdog:
 *           fpga_gen_safe); stock — stock FPGA design in the chip: not a single write. */
#define _GNU_SOURCE
#include <setjmp.h>
#include <stdarg.h>
#include <stdlib.h>
#include <sys/mman.h>
#include "fake.h"
#include "radio.h"
#include "fpga_bus.h"
#include "fpga_csi.h"
#include "ms5351.h"
#include "dsp.h"
#include "skew_cal.h"
#include "dabm.h"

uint64_t vt_ns;
static jmp_buf jb;
static FILE *lg;
static const char *outdir;
static int scen;
enum { S_MAIN, S_BATT, S_RESET, S_STOCK, S_MUT, S_SKEW, S_PCUNMUTE, S_PCMIX, S_CLKFAIL, S_SKEWINV, S_RANGESTRONG, S_CLKSTORM, S_DDCRETRY, S_DDCFAIL, S_B2, S_DAB, S_RETUNE, S_RANGELOST, S_F602, S_SCANON, S_ZEROJIT, S_ZEROSTEEP, S_HUM, S_HUMBIG, S_V5B, S_V5BGLITCH, S_REFPPM, S_OFFGRID, S_DABREF, S_RETUNE197, S_REF100, S_REF350, S_HOPS, S_STEPAWAY, S_MEASLOST };

void vt_advance(uint64_t ns) { vt_ns += ns; fake_run_to(vt_ns); }

/* ---------------------------------------------------------------- time, watchdog */
u64 time_ticks(void) { return vt_ns * 24 / 1000; }
u32 time_us(void) { return (u32)(vt_ns / 1000); }
u32 time_ms(void) { return (u32)(vt_ns / 1000000); }
void delay_us(u32 us) { vt_advance((uint64_t)us * 1000); }
static uint64_t wd_last, wd_gap;
void wdog_feed(void) { if (vt_ns - wd_last > wd_gap) wd_gap = vt_ns - wd_last; wd_last = vt_ns; }
void bc(u32 m) { (void)m; }
int ksnprintf(char *b, u32 n, const char *f, ...)
{
	va_list ap;
	va_start(ap, f);
	int r = vsnprintf(b, n, f, ap);
	va_end(ap);
	return r;
}

/* ---------------------------------------------------------------- screen */
static u16 *fbm;
static struct fb_info fbi;
const struct fb_info *fb_info(void) { return &fbi; }
void fb_fill(u32 x, u32 y, u32 w, u32 h, u16 c)
{
	for (u32 j = y; j < y + h && j < 600; j++)
		for (u32 i = x; i < x + w && i < 1022; i++) fbm[j * 1022 + i] = c;
}
void fb_text(u32 x, u32 y, const char *s, u16 fg, u16 bg) { (void)x; (void)y; (void)s; (void)fg; (void)bg; }
static void shot(const char *name)
{
	char p[512];
	snprintf(p, sizeof p, "%s/%s.rgb565", outdir, name);
	FILE *f = fopen(p, "wb");
	fwrite(fbm, 2, 1022 * 600, f);
	fclose(f);
	fprintf(lg, "%12.3f ms  SCREEN %s\n", vt_ns / 1e6, name);
	printf("  %8.3f s  screen %s\n", vt_ns / 1e9, name);
}

/* ---------------------------------------------------------------- battery, touch, DSP */
static u32 b_level = 8, b_seq;
static uint64_t b_t;
void batt_poll(void) { if (vt_ns - b_t >= 1000000000ull) { b_t = vt_ns; b_seq++; } }
u32 batt_mv(void) { return b_level ? 3500 + 70 * b_level : 3300; }
u32 batt_level(void) { return b_level; }
u32 batt_pct(void) { return b_level * 10; }
u32 batt_level_guard(void) { return b_level; }
u32 batt_seq(void) { return b_seq; }
void batt_set_load_ma(u32 ma) { (void)ma; }
static struct { int down, x, y; } tch;
static uint64_t t_touch;
int touch_poll(struct touch_pt *t)
{
	if (vt_ns - t_touch < 50000000ull) return 0;
	t_touch = vt_ns;
	t->down = (u8)tch.down; t->x = (u16)tch.x; t->y = (u16)tch.y; t->n = (u8)tch.down;
	return 1;
}
void dsp_fpu_enable(void) {}
int dsp_selftest(u32 *s) { *s = DSP_SELFTEST_EXPECT; return 1; }
u32 idle_percent(void) { return 80; }

/* cost on the A7 (estimates 🟡): FM frame ≈ 0.15 ms (≈ 125 million instructions/s at 850 frames/s — fm/c/README §7), filter computation
 * 150 ms, drawing portion — 20 ns per pixel */
void __real_fmg_feed(const s16 *iq, u32 n);
void __wrap_fmg_feed(const s16 *iq, u32 n) { __real_fmg_feed(iq, n); vt_advance(150000); }
int __real_fmg_init(u32 fs, u32 r2, u32 f);
int __wrap_fmg_init(u32 fs, u32 r2, u32 f) { return __real_fmg_init(fs, r2, f); }
/* R4-r-2 (review R4r-1): time of the full filter computation (fm_rx_init, 0.1–0.2 s on the A7) — a hook inside fmg_init: the former --wrap did not
 * see the call from fmg_retune (same file), and the model's 150 ms never fired */
void fmg_host_init_cost(void) { vt_advance(150000000ull); }
/* scenario hops: the receiver "sees" a carrier offset by +100 kHz on any channel — moving to the grid must stop at the 2nd */
void __real_fmg_status(struct fmg_status *st);
static int hops_fake;
void __wrap_fmg_status(struct fmg_status *st)
{
	__real_fmg_status(st);
	if (hops_fake) { st->carrier = 1; st->cn_db10 = 200; st->rds_sync = 0; st->f_off_hz = 100000; }
}
struct ui_sched;
int __real_ui_sched_step(struct ui_sched *s);
static int hum_msg_seen;                 /* V4 analysis: the "INPUT INTERFERENCE" line was on the screen */
static const char *rf_ui_msg_seen_hum(void) { return hum_msg_seen ? "INTERFERENCE" : ""; }
int __wrap_ui_sched_step(struct ui_sched *s)
{
	if (__builtin_strstr(rf_ui_msg_text(), "INPUT INTERFERENCE"))
		hum_msg_seen = 1;
	int r = __real_ui_sched_step(s);
	vt_advance(100000);                        /* portion ≤ 5 000 pixels × 20 ns */
	return r;
}

/* ---------------------------------------------------------------- FPGA bus */
static int admitted, csi_mode, pe1;
u8 fpga_sig[8];
int fpga_kind;
u8 fpga_why;
static void cost(uint64_t ns) { vt_advance(ns); }
int fpga_bus_acquire(void) { return 0; }
int fpga_bus_ok(void) { return 1; }
static void to_gpio(void)
{
	if (csi_mode) {
		if (pe1) { pe1 = 0; fake_pe1(0); }
		cost(7000);
		csi_mode = 0;
		fake_csi(0);
	}
}
void fpga_bus_gpio(void) { to_gpio(); }
void fpga_bus_csi(void)
{
	if (!admitted || csi_mode) return;
	cost(10000);
	csi_mode = 1;
	fake_csi(1);
}
void fpga_stream(int on)
{
	if (!csi_mode) return;
	if (on && !admitted) return;
	cost(1000);
	if (pe1 != on) { pe1 = on; fake_pe1(on); }
}
int fpga_bus_is_csi(void) { return csi_mode; }
void fpga_bus_admit(int on) { admitted = on; }
int fpga_bus_admitted(void) { return admitted; }
int fpga_id_read(u8 id[8])
{
	to_gpio();
	cost(60000);
	for (int i = 0; i < 8; i++) id[i] = scen == S_STOCK ? (u8)(i & 2 ? 0x5A : 0xA5) ^ 0x01 : (u8)(i & 2 ? 0x5A : 0xA5);
	if (scen == S_STOCK) { admitted = 0; return FID_STOCK; }
	u8 sig[7] = { 'S', '9', 0x10, 0xF6, 0x03, 0, 0 };   /* FPGA design 0xF603 (build number — bytes 3, 4 of the signature) */
	if (scen == S_F602)
		sig[4] = 0x02;                       /* FPGA design 0xF602: CH2 input is wrong (V4 analysis) — the app must refuse */
#ifdef RF_HOST_MUT_F602
	sig[4] = 0x02;                           /* mutant "as in V4": old FPGA design and old auto-range logic */
#endif
	u8 x = 0;
	for (int i = 0; i < 7; i++) { fpga_sig[i] = sig[i]; x ^= sig[i]; }
	fpga_sig[7] = x;
	fpga_kind = FPGA_KIND_FAMILY;
	return FID_FAMILY;
}
static int rd_ok(u16 a, u32 n) { return admitted || (a == 1 && n <= 8) || (a == 2 && n == 1); }
int fpga_r16(u16 a, u8 *d, u32 n)
{
	if (!rd_ok(a, n)) { __builtin_memset(d, 0, n); return -1; }
	to_gpio();
	cost((2 + n) * 3000ull);
	return fake_read(a, d, n);
}
static int wr(u16 a, const u8 *d, u32 n, int fast)
{
	if (!admitted) return -1;
	if ((a <= 3 && a + n > 3) || (a <= 0x6C && a + n > 0x6C) || (a <= 0x0BFF && a + n > 0x0B00)) return -1;
	to_gpio();
	cost(fast ? 6000 + n * 200ull : (2 + n) * 3000ull);
	return fake_write(a, d, n, fast);
}
int fpga_w16(u16 a, const u8 *d, u32 n) { return wr(a, d, n, 0); }
int fpga_w16_fast(u16 a, const u8 *d, u32 n) { return wr(a, d, n, 1); }

/* ---------------------------------------------------------------- ms5351 */
/* V1: the clock chip model gives the ACHIEVABLE frequency — the same ms5351_plan of the core (core/ms5351.c, built for the PC with
 * renamed write functions): 95 000 000 → 94 999 997.02 Hz (fs 949 999 970), as on the device. */
static u32 c0_hz, c1_hz;
static u64 c0_mhz;
static int c0_fail_at, c0_calls, c0_failed;
int ms5351_clk0_failed(void) { return c0_failed; }
int ms5351_set_clk0(u32 hz)
{
	if (hz < MS5351_CLK0_MIN || hz > MS5351_CLK0_MAX) return -1;
	if (c0_fail_at && ++c0_calls >= c0_fail_at) {   /* scenario clkfail: write without ACK, and 95 MHz too (−2, W-3) */
		cost(400000);
		c0_hz = 0;
		c0_mhz = 0;
		c0_failed = 1;
		fprintf(lg, "%12.3f ms  CLK0 write %u Hz: no ACK (model) -> state unknown (-2)\n", vt_ns / 1e6, hz);
		return -2;
	}
	{
		struct ms5351_plan pl;
		if (ms5351_plan(hz, &pl)) return -1;
		if (pl.actual_mhz > 95000000000ull)
			fake_viol("V5 CLK0 achieved %llu mHz above 0x0033 = 95 MHz (RF-11)", (unsigned long long)pl.actual_mhz);   /* review of F601 item 1 */
		cost(400000);                             /* I²C ≈ 0.4 ms */
		c0_hz = pl.actual_hz;
		c0_mhz = pl.actual_mhz;
	}
	fake_clk0(c0_hz);
	return 0;
}
u32 ms5351_clk0(void) { return c0_hz; }
u64 ms5351_clk0_mhz(void) { return c0_hz ? c0_mhz : 0; }
int ms5351_set_clk1(u32 hz)
{
	if (hz < MS5351_CLK1_MIN || hz > MS5351_CLK1_MAX) return -1;
	cost(400000);
	c1_hz = hz;
	fake_clk1(hz);
	return 0;
}
u32 ms5351_clk1(void) { return c1_hz; }

/* ---------------------------------------------------------------- CSI ring */
#define NRS 64
static u8 *rmem;
static int rs[NRS];                            /* 0 free, 1 ready, 2 taken */
static u32 rh, rt_take, rt_rel, rlost, ron;
int csi_ring_running(void) { return (int)ron; }
u32 csi_ring_slots_fit(u32 lines) { (void)lines; return 640; }
void csi_ring_set_rate(u32 b) { (void)b; }
void csi_ring_set_var(int v) { (void)v; }
int csi_ring_start(u32 lines, u32 nslots)
{
	if (lines != 1 || nslots != NRS) fake_viol("ring geometry %u lines %u slots", lines, nslots);
	for (int i = 0; i < NRS; i++) rs[i] = 0;
	rh = rt_take = rt_rel = 0;
	ron = 1;
	fake_ring(1);
	fpga_bus_csi();
	fpga_stream(1);
	return 0;
}
void csi_ring_stop(void)
{
	fpga_stream(0);
	ron = 0;
	fake_ring(0);
}
void csi_ring_poll(void) {}
int host_ring_push(const uint8_t *fr, uint32_t len)
{
	if (!ron || rs[rh % NRS]) { rlost++; return -1; }
	__builtin_memcpy(rmem + (rh % NRS) * 6144, fr, len);
	rs[rh % NRS] = 1;
	rh++;
	return 0;
}
int csi_ring_get(u32 *a, u32 *l, u32 *no)
{
	if (rt_take == rh || rs[rt_take % NRS] != 1) return 0;
	*a = (u32)(uintptr_t)(rmem + (rt_take % NRS) * 6144);
	*l = 6144;
	*no = rt_take;
	rs[rt_take % NRS] = 2;
	rt_take++;
	return 1;
}
void csi_ring_release(void)
{
	if (rt_rel == rt_take) { fake_viol("csi_ring_release without a taken frame"); return; }
	rs[rt_rel % NRS] = 0;
	rt_rel++;
}
void csi_ring_stat(struct csi_ring_stat *s) { __builtin_memset(s, 0, sizeof *s); s->lost = rlost; }

/* ---------------------------------------------------------------- output */
/* ---------------------------------------------------------------- link to the PC: model of link.c (LINK_TOUCH_GUARD = 0) */
#include "link.h"
static struct { int x, y, w, h; } lg_rect;
static struct { int x, y, ev; } pcq[64];
static u32 pc_h, pc_t, pc_refused, pc_dropped;
static int guarded(int x, int y) { return lg_rect.w && x >= lg_rect.x && x < lg_rect.x + lg_rect.w && y >= lg_rect.y && y < lg_rect.y + lg_rect.h; }
void __wrap_link_guard(u32 id, int x, int y, int w, int h) { if (!id) { lg_rect.x = x; lg_rect.y = y; lg_rect.w = w; lg_rect.h = h; } }
int __wrap_link_take_touch(int *x, int *y, int *ev)
{
	while (pc_t != pc_h) {                     /* as link.c: the guard is checked again on delivery — dropped */
		int i = pc_t++ % 64;
		if (guarded(pcq[i].x, pcq[i].y)) { pc_dropped++; continue; }
		*x = pcq[i].x; *y = pcq[i].y; *ev = pcq[i].ev | LINK_EV_REMOTE;
		fprintf(lg, "%12.3f ms  PC TOUCH %s %d,%d\n", vt_ns / 1e6, pcq[i].ev & LINK_EV_DOWN ? "down" : "up", *x, *y);
		return 1;
	}
	return 0;
}
static void pc_inject(int act, int x, int y)  /* TOUCH_INJECT: 1 press+release, 2 press, 3 release; guard — refusal */
{
	if (guarded(x, y)) { pc_refused++; fprintf(lg, "%12.3f ms  PC TOUCH refused (guard) act %d\n", vt_ns / 1e6, act); return; }
	if (act != 3) { pcq[pc_h % 64].x = x; pcq[pc_h % 64].y = y; pcq[pc_h % 64].ev = LINK_EV_DOWN; pc_h++; }
	if (act != 2) { pcq[pc_h % 64].x = x; pcq[pc_h % 64].y = y; pcq[pc_h % 64].ev = 0; pc_h++; }
}

NORETURN void sys_reset(void) { fpga_gen_safe(1); longjmp(jb, 2); }
NORETURN void power_off(void) { longjmp(jb, 3); }

/* ---------------------------------------------------------------- scenario */
enum { K_WAIT, K_PLAY, K_TAP, K_SHOT, K_TAPST, K_AUDON, K_GENSAFE, K_BATT, K_END, K_STOPPED, K_EXITCHK, K_SCANDONE, K_MUT, K_PC, K_PCREP, K_FDOWN, K_FUP, K_AUDST, K_ERRSTATE, K_DDCREF, K_DSCAN, K_DSEL, K_DPLAY, K_DDIAG, K_AUDBACK, K_MON, K_SNAPLOSE, K_HOLDCHK, K_TUNE };
struct step { int k; uint32_t a; int x, y; const char *s; };
#define BTN(i) K_TAP, 0, 7 + 112 * (i) + 56, 556
static const struct step SC_MAIN[] = {
	{ K_WAIT, 400, 0, 0, 0 }, { K_SHOT, 0, 0, 0, "fm_start" },
	{ K_WAIT, 1100, 0, 0, 0 }, { K_SHOT, 0, 0, 0, "fm_scan" },
	{ K_SCANDONE, 20000, 0, 0, 0 }, { K_WAIT, 800, 0, 0, 0 }, { K_SHOT, 0, 0, 0, "fm_list" },
	{ K_TAPST, 101300, 0, 0, 0 },              /* select 101.3 in the list → MAIN, audio OFF (RF-9) */
	{ K_PLAY, 5000, 0, 0, 0 }, { K_WAIT, 2500, 0, 0, 0 }, { K_SHOT, 0, 0, 0, "fm_main_tuned_muted" },
	{ BTN(8), 0 },                              /* UNMUTE */
	{ K_AUDON, 1000, 0, 0, 0 },
	{ BTN(7), 0 }, { BTN(7), 0 },               /* VOL + ×2 */
	{ K_WAIT, 17000, 0, 0, 0 }, { K_SHOT, 0, 0, 0, "fm_main" },
	{ BTN(4), 0 }, { K_WAIT, 1500, 0, 0, 0 }, { K_SHOT, 0, 0, 0, "fm_meas" },
	{ BTN(5), 0 }, { K_WAIT, 2500, 0, 0, 0 }, { K_TAP, 0, 71 + 300, 200, 0 }, { K_WAIT, 1200, 0, 0, 0 }, { K_SHOT, 0, 0, 0, "fm_diag" },
	{ BTN(0), 0 }, { K_WAIT, 1500, 0, 0, 0 }, { K_SHOT, 0, 0, 0, "fm_diag_band" },
	{ BTN(2), 0 }, { K_WAIT, 500, 0, 0, 0 },
	{ BTN(8), 0 }, { K_WAIT, 600, 0, 0, 0 },    /* MUTE: ramp-down and off */
	{ BTN(8), 0 }, { K_AUDON, 1000, 0, 0, 0 },  /* UNMUTE again */
	{ K_WAIT, 1000, 0, 0, 0 },
	{ BTN(3), 0 }, { K_WAIT, 1500, 0, 0, 0 }, { K_SHOT, 0, 0, 0, "fm_list_playing" },
	{ BTN(4), 0 }, { K_WAIT, 400, 0, 0, 0 },
	{ BTN(1), 0 }, { K_WAIT, 300, 0, 0, 0 }, { K_SHOT, 0, 0, 0, "fm_meas_sure" },
	{ BTN(1), 0 },                              /* SURE? → exit: audio ramp-down/off, stream stop; FPGA design is not stock → refusal (No. 133) */
	{ K_STOPPED, 2000, 0, 0, 0 }, { K_EXITCHK, 0, 0, 0, "EXIT" }, { K_WAIT, 1500, 0, 0, 0 }, { K_SHOT, 0, 0, 0, "fm_exit" },
	{ K_END, 0, 0, 0, 0 },
};
static const struct step SC_BATT[] = {
	{ K_SCANDONE, 20000, 0, 0, 0 }, { K_PLAY, 5000, 0, 0, 0 }, { K_WAIT, 500, 0, 0, 0 },
	{ BTN(4), 0 }, { BTN(2), 0 }, { BTN(8), 0 }, { K_AUDON, 1000, 0, 0, 0 }, { K_WAIT, 1000, 0, 0, 0 },
	{ K_BATT, 1, 0, 0, 0 },                     /* level 1/10: after 30 s batt_guard → radio_stop_all */
	{ K_STOPPED, 40000, 0, 0, 0 }, { K_EXITCHK, 0, 0, 0, "battery 1/10" }, { K_WAIT, 1000, 0, 0, 0 }, { K_SHOT, 0, 0, 0, "batt_stopped" },
	{ BTN(8), 0 }, { K_WAIT, 500, 0, 0, 0 },    /* UNMUTE after the stop — refusal */
	{ K_EXITCHK, 0, 0, 0, "UNMUTE after battery stop" },
	{ K_END, 0, 0, 0, 0 },
};
static const struct step SC_RESET[] = {
	{ K_SCANDONE, 20000, 0, 0, 0 }, { K_PLAY, 5000, 0, 0, 0 }, { K_WAIT, 500, 0, 0, 0 },
	{ BTN(2), 0 }, { BTN(8), 0 }, { K_AUDON, 1000, 0, 0, 0 }, { K_WAIT, 1500, 0, 0, 0 },
	{ K_GENSAFE, 0, 0, 0, 0 },                  /* sys_reset (fault → crash_handler, EXIT with the stock FPGA design) */
	{ K_END, 0, 0, 0, 0 },
};
static const struct step SC_STOCK[] = {
	{ K_WAIT, 3000, 0, 0, 0 }, { K_SHOT, 0, 0, 0, "stock_nodesign" }, { BTN(8), 0 }, { K_WAIT, 500, 0, 0, 0 }, { K_END, 0, 0, 0, 0 },
};
/* mutants: violations the model checks must catch (each by its own rule V1…V8) */
static const struct step SC_MUT[] = {
	{ K_SCANDONE, 20000, 0, 0, 0 }, { K_PLAY, 5000, 0, 0, 0 }, { K_WAIT, 500, 0, 0, 0 },
	{ K_MUT, 1, 0, 0, 0 }, { K_WAIT, 500, 0, 0, 0 },   /* V1: audio without an UNMUTE press (like "auto-enable after the scan"); 500 ms (was 300): by mutant 2
	                                                    *      the audio must be at full level (rule V3 — last 48 samples > 30 codes; at 300 ms after
	                                                    *      a series of auto-range snapshots — 28, at ≥ 500 — 62) */
	{ K_MUT, 2, 0, 0, 0 }, { K_WAIT, 100, 0, 0, 0 },   /* V3: 0x0900 = 0 in the middle of audio, without ramp-down */
	{ K_MUT, 3, 0, 0, 0 },                             /* V2: sample 4000 */
	{ K_MUT, 4, 0, 0, 0 },                             /* V6: write of the amplitude PWM 0x0316 */
	{ K_MUT, 8, 0, 0, 0 },                             /* V8: PE1 pause 4 ms while streaming */
	{ K_MUT, 7, 0, 0, 0 },                             /* V7: relay twice in a row */
	{ K_MUT, 5, 0, 0, 0 },                             /* V4: CLK1 while streaming */
	{ K_MUT, 6, 0, 0, 0 },                             /* V5: CLK0 during output */
	{ K_END, 0, 0, 0, 0 },
};
/* CH2 lanes with delay spread (σ ≈ 0.28 ns, as cal/test and the DDC study: +139 +328 −37 −430 ps on lines 4…7):
 * calibration must reduce the image (checked in main: before/after) */
static const struct step SC_SKEW[] = {
	{ K_SCANDONE, 30000, 0, 0, 0 }, { K_PLAY, 5000, 0, 0, 0 }, { K_WAIT, 500, 0, 0, 0 },
	{ BTN(5), 0 }, { K_WAIT, 18000, 0, 0, 0 }, { K_SHOT, 0, 0, 0, "skew_diag" },
	{ K_END, 0, 0, 0, 0 },
};
#define SLOT9 959, 556
/* R4 N-1, independent scenario: finger UNMUTE → wait → PC "press+release" on place 9 (MUTE, audio on — allowed) →
 * PC "press" on place 9 every 10 ms for 1.5 s (no release from the PC; the panel gives down = 0 every 50 ms). Before the fix: W 0900 01 without
 * a finger (V1); after — 0 enables from the PC. */
static const struct step SC_PCUNMUTE[] = {
	{ K_SCANDONE, 30000, 0, 0, 0 }, { K_PLAY, 5000, 0, 0, 0 }, { K_WAIT, 300, 0, 0, 0 },
	{ BTN(8), 0 }, { K_AUDON, 1000, 0, 0, 0 }, { K_WAIT, 3000, 0, 0, 0 },
	{ K_PC, 1, SLOT9, 0 },
	{ K_PCREP, 150, SLOT9, 0 },                      /* 150 × act 2 every 10 ms */
	{ K_WAIT, 1000, 0, 0, 0 }, { K_AUDST, AS_OFF, 0, 0, 0 },
	{ K_END, 0, 0, 0, 0 },
};
/* variants: a press from the PC in every audio state and mixed press/release panel ↔ PC */
static const struct step SC_PCMIX[] = {
	{ K_SCANDONE, 30000, 0, 0, 0 }, { K_PLAY, 5000, 0, 0, 0 }, { K_WAIT, 300, 0, 0, 0 },
	{ K_PC, 1, SLOT9, 0 }, { K_WAIT, 200, 0, 0, 0 }, { K_AUDST, AS_OFF, 0, 0, 0 },          /* OFF: PC — refused by the guard */
	{ K_FDOWN, 0, SLOT9, 0 }, { K_WAIT, 150, 0, 0, 0 }, { K_PC, 3, SLOT9, 0 },           /* finger pressed, PC "released" */
	{ K_WAIT, 300, 0, 0, 0 }, { K_AUDST, AS_OFF, 0, 0, 0 },                               /* — not executed */
	{ K_FUP, 0, SLOT9, 0 }, { K_AUDON, 1000, 0, 0, 0 },                                   /* finger released — audio (legitimate) */
	{ K_PC, 2, SLOT9, 0 }, { K_WAIT, 100, 0, 0, 0 },                                      /* ON: PC pressed and holds */
	{ BTN(8), 0 }, { K_WAIT, 400, 0, 0, 0 }, { K_AUDST, AS_OFF, 0, 0, 0 },              /* finger MUTE (tap) */
	{ K_WAIT, 1000, 0, 0, 0 }, { K_PC, 3, SLOT9, 0 }, { K_WAIT, 300, 0, 0, 0 },          /* PC released while OFF — guard/refusal */
	{ K_AUDST, AS_OFF, 0, 0, 0 },
	{ BTN(8), 0 }, { K_AUDON, 1000, 0, 0, 0 },                                            /* finger UNMUTE */
	{ BTN(8), 0 }, { K_PCREP, 30, SLOT9, 0 },                                             /* finger MUTE and the PC immediately presses during the ramp-down */
	{ K_WAIT, 500, 0, 0, 0 }, { K_PC, 3, SLOT9, 0 }, { K_WAIT, 300, 0, 0, 0 }, { K_AUDST, AS_OFF, 0, 0, 0 },
	{ BTN(8), 0 }, { K_PC, 1, SLOT9, 0 }, { K_WAIT, 50, 0, 0, 0 }, { K_PC, 1, SLOT9, 0 },  /* finger UNMUTE, PC tap in START/ON */
	{ K_WAIT, 1000, 0, 0, 0 },
	{ K_PC, 1, 7 + 112 * 7 + 56, 556, 0 }, { K_WAIT, 300, 0, 0, 0 },                      /* VOL + from the PC — allowed (Ch-R6) */
	{ K_END, 0, 0, 0, 0 },
};
/* review R4 N-2: the second CLK0 write (measurement at 875) without ACK and 95 MHz too → state unknown → stop, no stream */
static const struct step SC_CLKFAIL[] = {
	{ K_WAIT, 3000, 0, 0, 0 }, { K_ERRSTATE, 0, 0, 0, 0 }, { K_EXITCHK, 0, 0, 0, "CLK0 unknown" }, { K_SHOT, 0, 0, 0, "clkfail" },
	{ K_END, 0, 0, 0, 0 },
};
/* V1 item 4: strong antenna — auto range selection moves from 5 mV/div to 10 mV/div (no saturation), then normal operation */
static const struct step SC_RANGESTRONG[] = {
	{ K_SCANDONE, 30000, 0, 0, 0 }, { K_PLAY, 5000, 0, 0, 0 }, { BTN(5), 0 }, { K_WAIT, 19000, 0, 0, 0 }, { K_SHOT, 0, 0, 0, "range_strong_diag" },
	{ K_END, 0, 0, 0, 0 },
};
/* V1 items 1–2: mutant "as on the device" (comparison with the ACHIEVED fs) — without the clock change protection an endless loop; with protection — a stop
 * with a status word within ≤ 2 s and no more than a few changes */
static const struct step SC_CLKSTORM[] = {
	{ K_WAIT, 5000, 0, 0, 0 }, { K_ERRSTATE, 0, 0, 0, 0 }, { K_EXITCHK, 0, 0, 0, "clock storm" }, { K_END, 0, 0, 0, 0 },
};
/* review R4 P-3: START rejected 2 times (after the scan, when tuning to 101.3) — retries at 20/40 ms, then operation continues; and "always rejected" —
 * a stop with a reason word after 3 attempts (rather than a retry on every step without limit) */
static const struct step SC_DDCRETRY[] = {
	{ K_SCANDONE, 30000, 0, 0, 0 }, { K_PLAY, 5000, 0, 0, 0 }, { K_WAIT, 300, 0, 0, 0 }, { K_DDCREF, 2, 0, 0, 0 },
	{ K_TAPST, 101300, 0, 0, 0 }, { K_PLAY, 5000, 0, 0, 0 }, { K_WAIT, 2000, 0, 0, 0 }, { K_END, 0, 0, 0, 0 },
};
static const struct step SC_DDCFAIL[] = {
	{ K_SCANDONE, 30000, 0, 0, 0 }, { K_PLAY, 5000, 0, 0, 0 }, { K_WAIT, 300, 0, 0, 0 }, { K_DDCREF, 1000, 0, 0, 0 },
	{ K_TAPST, 101300, 0, 0, 0 }, { K_WAIT, 1500, 0, 0, 0 }, { K_ERRSTATE, 0, 0, 0, 0 }, { K_EXITCHK, 0, 0, 0, "DDC START refused" },
	{ K_END, 0, 0, 0, 0 },
};
/* V2 (device): antenna without stations, CH2 and lane offsets as on the device (default model), clocks by model time — start,
 * level measurement at 3 fs, lane calibration, scan. Required: the scan reached the end without a "change storm" (not ERROR), CLK0 changes no more often than
 * once per 0.5 s; CH2 range — by the signal (the most sensitive, offset removed); lane spurs on DIAG below −60 dBFS */
static const struct step SC_B2[] = {
	{ K_SCANDONE, 60000, 0, 0, 0 }, { K_WAIT, 1000, 0, 0, 0 }, { BTN(5), 0 }, { K_WAIT, 12000, 0, 0, 0 },
	{ K_SHOT, 0, 0, 0, "b2_diag" }, { K_END, 0, 0, 0, 0 },
};
/* DIAG: lane spurs fs_ch/8·k (k = 1…3) in the average spectrum — below −60 dBFS (before the V2 fix — about −45) */
static int raw_spur_ok(void)
{
	const struct rf_raw *r = rf_raw_last();
	int worst = -1000;
	if (!r || !r->fs_ch)
		return 0;
	for (int k = 1; k <= 3; k++) {
		int b = k * 2048 / 8;
		for (int d = -2; d <= 2; d++)
			if (r->db10[b + d] > worst)
				worst = r->db10[b + d];
	}
	printf("  DIAG: lane spurs fs_ch/8·k — largest %.1f dBFS (average of %u snapshots)\n", worst / 10.0, r->navg);
	return worst < -600;
}
/* R6: DAB+ mode via the real radio layer (rf_ctl rfd_*) and the FPGA model with a recording of block 7B (2.048 MS/s): FM scan → touch
 * of the "FM" field → DAB+ (scan 5A…13F) → DAB+ service from 7B → decoder audio → UNMUTE → DIAG (reception is interrupted for a snapshot, the message
 * line says so) → MAIN (the service again, by itself) → touch of "DAB+" → FM, 101.3 — PLAY */
static const struct step SC_DAB[] = {
	{ K_SCANDONE, 30000, 0, 0, 0 }, { K_WAIT, 500, 0, 0, 0 },
	{ K_TAP, 0, 30, 28, 0 }, { K_WAIT, 500, 0, 0, 0 }, { K_SHOT, 0, 0, 0, "dab_scan" },
	{ K_DSCAN, 240000, 0, 0, 0 }, { K_SHOT, 0, 0, 0, "dab_list" },
	{ K_DSEL, 0, 0, 0, 0 }, { K_DPLAY, 30000, 0, 0, 0 }, { K_WAIT, 3000, 0, 0, 0 }, { K_SHOT, 0, 0, 0, "dab_main_muted" },
	{ BTN(8), 0 }, { K_AUDON, 1000, 0, 0, 0 }, { K_WAIT, 3000, 0, 0, 0 }, { K_SHOT, 0, 0, 0, "dab_main" },
	{ BTN(4), 0 }, { K_WAIT, 1500, 0, 0, 0 }, { K_SHOT, 0, 0, 0, "dab_meas" },
	{ BTN(5), 0 }, { K_WAIT, 8000, 0, 0, 0 }, { K_DDIAG, 0, 0, 0, 0 }, { K_SHOT, 0, 0, 0, "dab_diag" },
	{ BTN(2), 0 }, { K_DPLAY, 30000, 0, 0, 0 }, { K_WAIT, 2000, 0, 0, 0 },
	{ K_MON, 1, 0, 0, 0 }, { BTN(1), 0 }, { K_WAIT, 300, 0, 0, 0 }, { K_AUDBACK, 10000, 0, 0, 0 }, { K_WAIT, 1000, 0, 0, 0 },
	{ K_SHOT, 0, 0, 0, "dab_next_service" }, { K_MON, 0, 0, 0, 0 },   /* RF-15: "SERV >" with the output on — output stays ON */
	{ K_TAP, 0, 30, 28, 0 }, { K_WAIT, 500, 0, 0, 0 },
	{ K_TAPST, 101300, 0, 0, 0 }, { K_PLAY, 8000, 0, 0, 0 }, { K_WAIT, 2000, 0, 0, 0 }, { K_SHOT, 0, 0, 0, "dab_back_fm" },
	{ K_END, 0, 0, 0, 0 },
};
static u32 dab_snaps0;
/* P-6 ("RF-15 + P-4", independent scenario r4rf15 ≈ 32.97 s): SCAN with audio on and an FM stream running — the bus must not
 * be held (PE1 pause ≤ 3 ms; model V8), no frames are lost; after the scan the audio is off (RF-9) */
static const struct step SC_SCANON[] = {
	{ K_SCANDONE, 30000, 0, 0, 0 }, { K_WAIT, 500, 0, 0, 0 }, { K_TAPST, 101300, 0, 0, 0 }, { K_PLAY, 5000, 0, 0, 0 },
	{ K_WAIT, 1500, 0, 0, 0 }, { BTN(8), 0 }, { K_AUDON, 1000, 0, 0, 0 }, { K_WAIT, 3000, 0, 0, 0 },
	{ BTN(3), 0 }, { K_WAIT, 300, 0, 0, 0 }, { BTN(0), 0 }, { K_WAIT, 500, 0, 0, 0 }, { K_SCANDONE, 30000, 0, 0, 0 },
	{ K_WAIT, 500, 0, 0, 0 }, { K_SHOT, 0, 0, 0, "scanon_list" }, { K_END, 0, 0, 0, 0 },
};
/* FPGA design 0xF602 (V4 analysis: CH2 input — places 4…7 of the word, half of the samples are CH1): the app REFUSES — NO DESIGN with a reason
 * word and not a single write to the FPGA design (it used to accept — review of F602) */
static const struct step SC_F602[] = {
	{ K_WAIT, 3000, 0, 0, 0 }, { K_SHOT, 0, 0, 0, "f602_nodesign" }, { BTN(8), 0 }, { K_WAIT, 500, 0, 0, 0 }, { K_END, 0, 0, 0, 0 },
};
/* V4 analysis: interference on the CH2 input (50 Hz + edges; model fake_set_hum) with empty air. hum — 0.9 V amplitude (≈ 1.8–2 V peak-to-peak):
 * a series of snapshots ≥ 24 ms centres every range at the middle of min/max, sensitive ones saturate from the interference → 500 mV/div (fits),
 * interference flag and peak-to-peak in mV. humbig — 3 V: does not fit even 500 mV/div — the range does NOT get coarser than 500 mV/div (the relays do not click up to
 * 20 V/div), interference flag "to the edge". Mutant RF_HOST_MUT_F602 (old logic + FPGA design 0xF602) must give a log as in V4. */
static const struct step SC_HUM[] = {
	{ K_SCANDONE, 60000, 0, 0, 0 }, { K_WAIT, 14500, 0, 0, 0 }, { K_SHOT, 0, 0, 0, "hum_main" }, { BTN(5), 0 }, { K_WAIT, 3000, 0, 0, 0 },
	{ K_SHOT, 0, 0, 0, "hum_diag" }, { K_END, 0, 0, 0, 0 },
};
/* RF-15: retuning with the output on (FM): 101.3 → 88.2 → 93.1 (a recording without a carrier for the receiver: C/N < 6 dB — silence, output
 * ON) → 101.3 via LIST. Monitor (every model step): the output is
 * logically ON all the time; the envelope (queue gain) changes no faster than a 20 ms ramp-down / 50 ms ramp-up; in the retuning silence
 * (≥ 60 ms after the end of the ramp-down) DAC = 0x2000 ± 2 — no noise, no garbage; after retuning the audio returns by itself */
static const struct step SC_RETUNE[] = {
	{ K_SCANDONE, 30000, 0, 0, 0 }, { K_WAIT, 800, 0, 0, 0 },
	{ K_TAPST, 101300, 0, 0, 0 }, { K_PLAY, 5000, 0, 0, 0 }, { K_WAIT, 1500, 0, 0, 0 },
	{ BTN(8), 0 }, { K_AUDON, 1000, 0, 0, 0 }, { K_WAIT, 2000, 0, 0, 0 }, { K_MON, 1, 0, 0, 0 },
	{ BTN(3), 0 }, { K_WAIT, 300, 0, 0, 0 }, { K_TAPST, 88200, 0, 0, 0 }, { K_AUDBACK, 5000, 0, 0, 0 }, { K_WAIT, 2000, 0, 0, 0 },
	{ BTN(3), 0 }, { K_WAIT, 300, 0, 0, 0 }, { K_TAPST, 93100, 0, 0, 0 }, { K_WAIT, 3000, 0, 0, 0 }, { K_HOLDCHK, 0, 0, 0, 0 },
	{ BTN(3), 0 }, { K_WAIT, 300, 0, 0, 0 }, { K_TAPST, 101300, 0, 0, 0 }, { K_AUDBACK, 5000, 0, 0, 0 }, { K_WAIT, 2000, 0, 0, 0 },
	{ K_SHOT, 0, 0, 0, "retune_main" }, { K_MON, 0, 0, 0, 0 }, { K_END, 0, 0, 0, 0 },
};
/* P-4: the first snapshot after each V/div change is lost — the estimate does not take the previous snapshot; strong antenna → range 10 (as rangestrong) */
static const struct step SC_RANGELOST[] = {
	{ K_SCANDONE, 40000, 0, 0, 0 }, { K_WAIT, 500, 0, 0, 0 }, { K_END, 0, 0, 0, 0 },
};
/* V6: device reference +197 ppm (station 101.3 MHz is seen at 101.280). refppm — the scan must give stations at their grid frequencies
 * (88.2 / 93.1 / 101.3), BOB reception with RDS — reference correction ≈ +197 ppm, then retuning: offset ≈ 0. offgrid — tuning to
 * the neighbouring channel 101.2: the app moves to 101.3 by itself (on the device it showed "101,20" with a +80 kHz offset) */
static const struct step SC_REFPPM[] = {
	{ K_SCANDONE, 30000, 0, 0, 0 }, { K_WAIT, 500, 0, 0, 0 }, { K_TAPST, 101300, 0, 0, 0 }, { K_PLAY, 5000, 0, 0, 0 }, { K_WAIT, 11000, 0, 0, 0 },
	{ BTN(3), 0 }, { K_WAIT, 300, 0, 0, 0 }, { K_TAPST, 93100, 0, 0, 0 }, { K_PLAY, 5000, 0, 0, 0 }, { K_WAIT, 1000, 0, 0, 0 },
	{ BTN(3), 0 }, { K_WAIT, 300, 0, 0, 0 }, { K_TAPST, 101300, 0, 0, 0 }, { K_PLAY, 5000, 0, 0, 0 }, { K_WAIT, 4000, 0, 0, 0 }, { BTN(4), 0 }, { K_WAIT, 1500, 0, 0, 0 },
	{ K_SHOT, 0, 0, 0, "refppm_meas" }, { K_END, 0, 0, 0, 0 },
};
/* R4-r-2 (review R4r-1): retuning with audio on AFTER the reference correction (model +197 ppm): 101.3 — audio, 10 s (correction
 * accepted), → 88.2 → 101.3 at the same fs: the output is not switched off, no PE1 pauses while streaming (RF-15 monitor, rule V8) */
static const struct step SC_RETUNE197[] = {
	{ K_SCANDONE, 30000, 0, 0, 0 }, { K_WAIT, 800, 0, 0, 0 },
	{ K_TAPST, 101300, 0, 0, 0 }, { K_PLAY, 5000, 0, 0, 0 }, { K_WAIT, 1500, 0, 0, 0 },
	{ BTN(8), 0 }, { K_AUDON, 1000, 0, 0, 0 }, { K_WAIT, 10000, 0, 0, 0 }, { K_MON, 1, 0, 0, 0 },
	{ BTN(3), 0 }, { K_WAIT, 300, 0, 0, 0 }, { K_TAPST, 88200, 0, 0, 0 }, { K_AUDBACK, 5000, 0, 0, 0 }, { K_WAIT, 2000, 0, 0, 0 },
	{ BTN(3), 0 }, { K_WAIT, 300, 0, 0, 0 }, { K_TAPST, 101300, 0, 0, 0 }, { K_AUDBACK, 5000, 0, 0, 0 }, { K_WAIT, 2000, 0, 0, 0 },
	{ K_MON, 0, 0, 0, 0 }, { K_END, 0, 0, 0, 0 },
};
/* moving to the grid — no more than 2 times per tuning (scenario hops: "carrier +100 kHz" on any channel) */
static const struct step SC_HOPS[] = {
	{ K_SCANDONE, 30000, 0, 0, 0 }, { K_WAIT, 500, 0, 0, 0 }, { K_TUNE, 95000, 0, 0, 0 }, { K_WAIT, 14000, 0, 0, 0 }, { K_END, 0, 0, 0, 0 },
};
static const struct step SC_OFFGRID[] = {
	{ K_SCANDONE, 30000, 0, 0, 0 }, { K_WAIT, 500, 0, 0, 0 }, { K_TUNE, 93100, 0, 0, 0 }, { K_WAIT, 2000, 0, 0, 0 },
	{ K_TUNE, 101200, 0, 0, 0 }, { K_WAIT, 9000, 0, 0, 0 }, { K_SHOT, 0, 0, 0, "offgrid_main" }, { K_END, 0, 0, 0, 0 },
};
/* R4-r-2 (review R4r-7): a step FROM the 101.3 station to the neighbouring channel 101.2 — moving to the grid does not bring it back (otherwise one could not
 * step past a strong station): after 8 s the tuning stays at 101.2 */
static const struct step SC_STEPAWAY[] = {
	{ K_SCANDONE, 30000, 0, 0, 0 }, { K_WAIT, 500, 0, 0, 0 }, { K_TUNE, 101300, 0, 0, 0 }, { K_WAIT, 2000, 0, 0, 0 },
	{ K_TUNE, 101200, 0, 0, 0 }, { K_WAIT, 8000, 0, 0, 0 }, { K_END, 0, 0, 0, 0 },
};
static int fails;
/* V4: app log (link ring) — into the scenario output as "LOG: …" lines; count of auto-range lines */
static unsigned log_ref, log_grid, log_dabens, log_reflim;
static unsigned log_rxok, log_lanecal, log_clipcoarse, log_laneclips;
static unsigned log_zero_inexact, log_range_chosen, log_zero_notconv, log_notconv_steps, log_ok50, log_3064, log_m64, log_m192, log_hum, log_scanfs, log_kept;
void __wrap_link_log(const char *s)
{
	printf("LOG: %s\n", s);
	if (__builtin_strstr(s, "zero not exact"))
		log_zero_inexact++;
	if (__builtin_strstr(s, "zero not converged")) {
		const char *q = __builtin_strstr(s, "after ");
		log_zero_notconv++;
		if (q && (unsigned)atoi(q + 6) > log_notconv_steps)
			log_notconv_steps = (unsigned)atoi(q + 6);   /* R4n-2: the largest number of steps before "not converged" */
	}
	if (__builtin_strstr(s, "range 50 mV: zero ok"))
		log_ok50++;
	if (__builtin_strstr(s, "range chosen"))
		log_range_chosen++;
	/* V4 analysis: signature of the V4 run — "clips 3064", mean code ×16 ≈ 1034 (64) and ≈ 3073 (192) */
	if (__builtin_strstr(s, "clips 3064"))
		log_3064++;
	{
		const char *q = __builtin_strstr(s, "mean x16 ");
		int m = q ? atoi(q + 9) : 0;
		if (q && !__builtin_strstr(s, "..") && m >= 1026 && m <= 1042)
			log_m64++;
		if (q && !__builtin_strstr(s, "..") && m >= 3066 && m <= 3082)
			log_m192++;
	}
	if (__builtin_strstr(s, "ref clock (") )
		log_ref++;
	if (__builtin_strstr(s, "outside the limit"))
		log_reflim++;
	if (__builtin_strstr(s, "-> grid"))
		log_grid++;
	if (__builtin_strstr(s, "dab scan:") && (__builtin_strstr(s, "ENSEMBLE") || __builtin_strstr(s, "ensemble (")))
		log_dabens++;
	if (__builtin_strstr(s, "rx set ok"))
		log_rxok++;
	if (__builtin_strstr(s, "lane cal:"))
		log_lanecal++;
	if (__builtin_strstr(s, "lane clips (rx glitches)"))
		log_laneclips++;
	{   /* V5b: "clipping -> coarser" (not interference) on ranges from 500 mV/div and coarser — signature of the V5b run */
		const char *q = __builtin_strstr(s, "range ");
		if (q && __builtin_strstr(s, "mV: clipping -> coarser") && atoi(q + 6) >= 500)
			log_clipcoarse++;
	}
	if (__builtin_strstr(s, "INPUT INTERFERENCE"))
		log_hum++;
	if (__builtin_strstr(s, "not going coarser"))
		log_kept++;
	if (__builtin_strstr(s, "scan: station") && __builtin_strstr(s, " fs "))
		log_scanfs++;
}
/* RF-15, scenario retune: 88.2 MHz — the plan gives a DIFFERENT fs (900) to test the path "clock change with the output on"
 * (0x0900 = 0 during the change; then ON again by the user's intent) */
u32 __real_fp2_best(u32 f_khz, u32 hw_khz, s32 cn_req_db10, u32 fs_cur, u32 fs_max, s16 *margin_db10, s16 *cni_db10, int *known);
u32 __wrap_fp2_best(u32 f_khz, u32 hw_khz, s32 cn_req_db10, u32 fs_cur, u32 fs_max, s16 *margin_db10, s16 *cni_db10, int *known)
{
	u32 r = __real_fp2_best(f_khz, hw_khz, cn_req_db10, fs_cur, fs_max, margin_db10, cni_db10, known);
	return scen == S_RETUNE && f_khz == 88200u && r ? 850000000u : r;   /* V5b: was 900 — there are no receive settings between 850 and 950 */
}
static int mon_on, mon_fail, mon_ret, mon_quiet_bad;
static u32 mon_g, mon_w, mon_quiet_t, mon_quiet_n;
static int32_t mon_quiet_max;
static void monitor(void)
{
	const struct rf_aud_status *a = rf_aud_st();
	if (!mon_on)
		return;
	if (rf_aud_is_off() && !mon_fail) {
		printf("FAIL: RF-15 — output switched off during retuning (%s)\n", rf_aud_why() ? rf_aud_why() : "");
		mon_fail = 1;
		fails++;
	}
	if (a->written != mon_w) {
		u32 dw = a->written - mon_w, up = dw * (32768u / 2400u + 1u) + 64u, dn = dw * (32768u / 960u + 1u) + 64u;
		if ((a->gain > mon_g && a->gain - mon_g > up) || (a->gain < mon_g && mon_g - a->gain > dn)) {
			if (!mon_fail)
				printf("FAIL: RF-15 — envelope jump %u → %u over %u samples\n", mon_g, a->gain, dw);
			mon_fail = 1;
			fails++;
		}
		mon_g = a->gain;
		mon_w = a->written;
	}
	if ((a->hold && a->gain == 0) || (a->state == AS_OFF && a->resume)) {
		if (!mon_quiet_t)
			mon_quiet_t = (u32)(vt_ns / 1000000u) | 1;
		else if ((u32)(vt_ns / 1000000u) - mon_quiet_t >= 60) {
			int32_t d = fake_dac() < 0 ? -fake_dac() : fake_dac();
			mon_quiet_n++;
			if (d > mon_quiet_max)
				mon_quiet_max = d;
			if (d > 2)
				mon_quiet_bad++;
		}
	} else
		mon_quiet_t = 0;
}
static const struct step *sc;
static int si, tap_ph;
static uint64_t st_t0;
static int fails;

static void tap_at(int x, int y, int on)
{
	tch.down = on; tch.x = x; tch.y = y;
	if (!on && x >= 903 && x < 1015 && y >= 524 && y < 588)
		fake_unmute_token();                  /* release on place 9 (MUTE/UNMUTE) — a user press */
}

static void next(void) { si++; tap_ph = 0; st_t0 = vt_ns; }

static void scen_tick(void)
{
	monitor();
	const struct step *s = &sc[si];
	uint64_t dt = vt_ns - st_t0;
	const struct rf_status *rs = rf_st();
	switch (s->k) {
	case K_WAIT: if (dt >= s->a * 1000000ull) next(); break;
	case K_SCANDONE:
		if (rs->state == RS_PLAY || rs->state == RS_TUNE || rs->state == RS_IDLE) {
			printf("  %8.3f s  scan finished: stations %u, clock changes %u\n", vt_ns / 1e9, rs->nst, rs->clk0_changes);
			for (u32 i = 0; i < rs->nst; i++)
				printf("             %3u.%u MHz  level %5.1f dBFS  C/N %5.1f dB\n", rs->st[i].f_khz / 1000,
				       rs->st[i].f_khz / 100 % 10, rs->st[i].level_db10 / 10.0, rs->st[i].snr_db10 / 10.0);
			next();
		} else if (dt > s->a * 1000000ull) { printf("FAIL: scan did not finish\n"); fails++; longjmp(jb, 4); }
		break;
	case K_PLAY:
		if (rs->state == RS_PLAY) next();
		else if (dt > s->a * 1000000ull) { printf("FAIL: no PLAY (%u %s)\n", rs->state, rs->why ? rs->why : ""); fails++; longjmp(jb, 4); }
		break;
	case K_AUDON:
		if (rf_aud_st()->state == AS_ON) { printf("  %8.3f s  audio on (volume %u %%)\n", vt_ns / 1e9, rf_aud_st()->vol_pct); next(); }
		else if (dt > s->a * 1000000ull) { printf("FAIL: audio did not turn on: %s\n", rf_aud_why() ? rf_aud_why() : "?"); fails++; next(); }
		break;
	case K_TUNE: rf_tune(s->a * 1000u); next(); break;   /* V6: tune to a frequency directly (outside the list) */
	case K_TAP: case K_TAPST: {
		int x = s->x, y = s->y;
		if (s->k == K_TAPST) {
			int i = rf_station_idx(s->a * 1000u);
			if (i < 0) { printf("FAIL: station %u kHz is not in the list\n", s->a); fails++; next(); break; }
			x = 7 + (i % 15) / 5 * 336 + 100;
			y = 76 + (i % 5) * 64 + 32;
		}
		if (tap_ph == 0) { tap_at(x, y, 1); tap_ph = 1; st_t0 = vt_ns; }
		else if (tap_ph == 1 && dt >= 120000000ull) { tap_at(x, y, 0); tap_ph = 2; st_t0 = vt_ns; }
		else if (tap_ph == 2 && dt >= 100000000ull) next();
		break;
	}
	case K_SHOT: shot(s->s); next(); break;
	case K_GENSAFE:
		printf("  %8.3f s  sys_reset (like a processor fault/watchdog: wdog.c → fpga_gen_safe(1))\n", vt_ns / 1e9);
		sys_reset();
	case K_BATT: b_level = s->a; printf("  %8.3f s  battery → %u/10\n", vt_ns / 1e9, s->a); next(); break;
	case K_STOPPED:
		if (rs->state == RS_STOPPED) { printf("  %8.3f s  stopped: %s\n", vt_ns / 1e9, rs->why); next(); }
		else if (dt > s->a * 1000000ull) { printf("FAIL: did not stop\n"); fails++; next(); }
		break;
	case K_EXITCHK: fake_exit_check(s->s); next(); break;
	case K_PC: pc_inject((int)s->a, s->x, s->y); next(); break;
	case K_PCREP:
		if (dt >= (uint64_t)tap_ph * 10000000ull) { pc_inject(2, s->x, s->y); tap_ph++; }
		if (tap_ph >= (int)s->a) next();
		break;
	case K_FDOWN: tap_at(s->x, s->y, 1); next(); break;
	case K_DDCREF: fake_set_start_refuse(s->a); next(); break;
	case K_FUP: tap_at(s->x, s->y, 0); next(); break;
	case K_AUDST:
		if (rf_aud_st()->state != s->a) { printf("FAIL: %.3f s: audio in state %u, expected %u\n", vt_ns / 1e9, rf_aud_st()->state, s->a); fails++; }
		next();
		break;
	case K_DSCAN: {
		const struct dabm_status *d = dabm_st();
		if (!rf_mode_is_dab()) { printf("FAIL: DAB mode did not turn on by touching the \"FM\" field\n"); fails++; longjmp(jb, 4); }
		if (d->scanned && d->state != DS_SCAN) {
			printf("  %8.3f s  DAB scan: ensembles %u, CLK0 changes during the scan %u\n", vt_ns / 1e9, d->nens, d->scan_clk0);
			for (u32 i = 0; i < d->nens; i++)
				printf("             block %u \"%s\", services %u\n", d->ens[i].blk, d->ens[i].label, d->ens[i].nsvc);
			if (!d->nens) { printf("FAIL: DAB — ensemble 7B not found\n"); fails++; longjmp(jb, 4); }
			next();
		} else if (dt > s->a * 1000000ull) { printf("FAIL: DAB scan did not finish\n"); fails++; longjmp(jb, 4); }
		break;
	}
	case K_DSEL: {
		const struct dabm_status *d = dabm_st();
		int e = 0, v = -1;
		for (u32 k = 0; k < d->ens[0].nsvc && v < 0; k++)
			if (d->ens[0].svc[k].dabplus)
				v = (int)k;
		if (v < 0 || dabm_select(e, v)) { printf("FAIL: DAB — no DAB+ service / selection rejected\n"); fails++; longjmp(jb, 4); }
		printf("  %8.3f s  DAB: selected \"%s\"\n", vt_ns / 1e9, d->ens[0].svc[v].label);
		dab_snaps0 = rs->dab_snaps;
		next();
		break;
	}
	case K_DPLAY:
		if (dabm_st()->state == DS_PLAY && dabm_st()->audio && rs->state == RS_PLAY) {
			printf("  %8.3f s  DAB: decoder audio present (AU %u), layer state PLAY\n", vt_ns / 1e9, dabm_st()->m.au_dec);
			next();
		} else if (dt > s->a * 1000000ull) { printf("FAIL: DAB no PLAY/audio (%u)\n", dabm_st()->state); fails++; longjmp(jb, 4); }
		break;
	case K_DDIAG:
		printf("  %8.3f s  DAB DIAG: snapshots %u, line: \"%s\"\n", vt_ns / 1e9, rs->dab_snaps - dab_snaps0, rf_ui_msg_text());
		if (rs->dab_snaps == dab_snaps0 || !__builtin_strstr(rf_ui_msg_text(), "DAB pauses")) {
			printf("FAIL: DAB DIAG — no snapshots or no message about the reception interruption\n");
			fails++;
		}
		next();
		break;
	case K_MON:
		if (s->a) {
			mon_on = 1;
			mon_g = rf_aud_st()->gain;
			mon_w = rf_aud_st()->written;
		} else {
			mon_on = 0;
			printf("  RF-15: in the retuning silence DAC max |%d| codes (samples %u, > 2 codes — %u); ON again after a clock change: %u times\n",
			       mon_quiet_max, mon_quiet_n, mon_quiet_bad, fake_auto_reenable());
			if (mon_quiet_bad) { printf("FAIL: RF-15 — noise/garbage in the retuning silence\n"); fails++; }
			if (!mon_quiet_n && scen == S_RETUNE) { printf("FAIL: RF-15 — retuning silence was not observed\n"); fails++; }
			mon_quiet_n = mon_quiet_bad = 0;
			mon_quiet_max = 0;
		}
		next();
		break;
	case K_HOLDCHK: {
		struct fmg_status f;
		fmg_status(&f);
		printf("  %8.3f s  RF-15: 93.1 MHz without a carrier (C/N %.1f dB) — output %s, silence %s\n", vt_ns / 1e9, f.cn_db10 / 10.0,
		       rf_aud_is_off() ? "OFF" : "ON", rf_aud_st()->hold ? "held" : "NO");
		if (rf_aud_is_off() || (!f.carrier && !rf_aud_st()->hold)) { printf("FAIL: RF-15 — without a carrier silence is needed while ON\n"); fails++; }
		next();
		break;
	}
	case K_AUDBACK:
		if (rs->state == RS_PLAY && rf_aud_st()->state == AS_ON && !rf_aud_st()->hold) {
			printf("  %8.3f s  RF-15: %u.%u MHz — audio again (fs %u.%u), the output was not switched off\n", vt_ns / 1e9, rs->f_hz / 1000000,
			       rs->f_hz / 100000 % 10, rs->fs_nom / 1000000, rs->fs_nom / 100000 % 10);
			mon_ret++;
			next();
		} else if (dt > s->a * 1000000ull) { struct fmg_status f; fmg_status(&f); printf("FAIL: RF-15 — audio did not return after retuning (%u hold %u, C/N %d, frames %u)\n", rf_aud_st()->state, rf_aud_st()->hold, f.cn_db10, f.frames); fails++; next(); }
		break;
	case K_ERRSTATE:
		printf("  %8.3f s  state %u: %s\n", vt_ns / 1e9, rs->state, rs->why ? rs->why : "");
		if (rs->state != RS_ERROR) { printf("FAIL: expected a stop with a clock error\n"); fails++; }
		next();
		break;
	case K_MUT: {
		static const u8 z[1] = { 0 }, big[2] = { 0xA0, 0x0F }, amp[2] = { 0x10, 0x0E };
		int v0 = fake_violations();
		switch (s->a) {
		case 1:
			if (rf_aud_unmute()) printf("  mutant 1: unmute refused: %s\n", rf_aud_why());
			while (rf_aud_st()->state == AS_START) { rf_st(); rf_step(time_ms()); vt_advance(1000000); }
			break;
		case 2:                          /* switch-off without ramp-down — at a moment when the audio is loud (rule V3: last 48 samples > 30
		                                  *  codes): wait for such a moment up to 2 s — otherwise the result depended on the position in the recording (V5b) */
			for (int t = 0; t < 2000 && fake_last_audio_peak() < 40; t++) { rf_st(); rf_step(time_ms()); vt_advance(1000000); }
			fpga_w16(R_AUD_CTL, z, 1);
			break;
		case 3: fpga_w16_fast(R_AUD_PORT, big, 2); break;
		case 4: fpga_w16(R_PWM_AMP, amp, 2); break;
		case 5: rf_bus_resume(); ms5351_set_clk1(192000); break;
		case 6: rf_bus_resume(); ms5351_set_clk0(90000000); ms5351_set_clk0(100000000); break;
		case 7: { u8 a = 10, b = 9; fpga_w16(R_CH2_VDIV, &a, 1); fpga_w16(R_CH2_VDIV, &b, 1); break; }
		case 8: { u8 x; rf_bus_resume(); vt_advance(1000000); fpga_r16(R_AUD_ST, &x, 1); vt_advance(4000000); rf_bus_resume(); break; }
		}
		printf("  mutant %u: violations caught %d\n", s->a, fake_violations() - v0);
		if (fake_violations() == v0) { printf("FAIL: mutant %u not caught\n", s->a); fails++; }
		next();
		break;
	}
	case K_END: longjmp(jb, 1);
	}
}

void core_idle(void)
{
	uint64_t t = vt_ns, nx = (vt_ns / 1000000ull + 1) * 1000000ull;
	vt_advance(nx - t);
	scen_tick();
}

int main(int argc, char **argv)
{
	if (argc < 4) { fprintf(stderr, "radio_host main|batt|reset|stock outdir recdir\n"); return 2; }
	scen = !__builtin_strcmp(argv[1], "batt") ? S_BATT : !__builtin_strcmp(argv[1], "reset") ? S_RESET :
	       !__builtin_strcmp(argv[1], "stock") ? S_STOCK : !__builtin_strcmp(argv[1], "mut") ? S_MUT : !__builtin_strcmp(argv[1], "skew") ? S_SKEW :
	       !__builtin_strcmp(argv[1], "pcunmute") ? S_PCUNMUTE : !__builtin_strcmp(argv[1], "pcmix") ? S_PCMIX :
	       !__builtin_strcmp(argv[1], "clkfail") ? S_CLKFAIL : !__builtin_strcmp(argv[1], "skewinv") ? S_SKEWINV :
	       !__builtin_strcmp(argv[1], "rangestrong") ? S_RANGESTRONG : !__builtin_strcmp(argv[1], "clkstorm") ? S_CLKSTORM :
	       !__builtin_strcmp(argv[1], "ddcretry") ? S_DDCRETRY : !__builtin_strcmp(argv[1], "ddcfail") ? S_DDCFAIL :
	       !__builtin_strcmp(argv[1], "b2") ? S_B2 : !__builtin_strcmp(argv[1], "dab") ? S_DAB :
	       !__builtin_strcmp(argv[1], "retune") ? S_RETUNE : !__builtin_strcmp(argv[1], "rangelost") ? S_RANGELOST :
	       !__builtin_strcmp(argv[1], "f602") ? S_F602 : !__builtin_strcmp(argv[1], "scanon") ? S_SCANON :
	       !__builtin_strcmp(argv[1], "zerojit") ? S_ZEROJIT :
	       !__builtin_strcmp(argv[1], "zerosteep") ? S_ZEROSTEEP : !__builtin_strcmp(argv[1], "hum") ? S_HUM :
	       !__builtin_strcmp(argv[1], "humbig") ? S_HUMBIG : !__builtin_strcmp(argv[1], "v5b") ? S_V5B :
	       !__builtin_strcmp(argv[1], "v5bglitch") ? S_V5BGLITCH : !__builtin_strcmp(argv[1], "refppm") ? S_REFPPM :
	       !__builtin_strcmp(argv[1], "offgrid") ? S_OFFGRID : !__builtin_strcmp(argv[1], "dabref") ? S_DABREF :
	       !__builtin_strcmp(argv[1], "retune197") ? S_RETUNE197 : !__builtin_strcmp(argv[1], "ref100") ? S_REF100 :
	       !__builtin_strcmp(argv[1], "ref350") ? S_REF350 : !__builtin_strcmp(argv[1], "hops") ? S_HOPS :
	       !__builtin_strcmp(argv[1], "stepaway") ? S_STEPAWAY : !__builtin_strcmp(argv[1], "measlost") ? S_MEASLOST : S_MAIN;
	sc = scen == S_BATT ? SC_BATT : scen == S_RESET ? SC_RESET : scen == S_STOCK ? SC_STOCK : scen == S_MUT ? SC_MUT : scen == S_SKEW || scen == S_SKEWINV ? SC_SKEW : scen == S_PCUNMUTE ? SC_PCUNMUTE :
	     scen == S_PCMIX ? SC_PCMIX : scen == S_CLKFAIL ? SC_CLKFAIL : scen == S_RANGESTRONG ? SC_RANGESTRONG :
	     scen == S_CLKSTORM ? SC_CLKSTORM : scen == S_DDCRETRY ? SC_DDCRETRY : scen == S_DDCFAIL ? SC_DDCFAIL : scen == S_B2 ? SC_B2 : scen == S_DAB || scen == S_DABREF ? SC_DAB : scen == S_REFPPM || scen == S_REF100 || scen == S_REF350 ? SC_REFPPM : scen == S_OFFGRID ? SC_OFFGRID : scen == S_RETUNE197 ? SC_RETUNE197 : scen == S_HOPS ? SC_HOPS : scen == S_STEPAWAY ? SC_STEPAWAY : scen == S_MEASLOST ? SC_RANGELOST : scen == S_RETUNE ? SC_RETUNE : scen == S_RANGELOST ? SC_RANGELOST : scen == S_F602 ? SC_F602 : scen == S_HUM || scen == S_HUMBIG || scen == S_V5B || scen == S_V5BGLITCH ? SC_HUM : scen == S_SCANON ? SC_SCANON : scen == S_ZEROJIT || scen == S_ZEROSTEEP ? SC_RANGELOST : SC_MAIN;
	outdir = argv[2];
	char p[512];
	snprintf(p, sizeof p, "%s/regwrites_%s.log", outdir, argv[1]);
	lg = fopen(p, "w");
	fprintf(lg, "# RADIO R4, PC check, scenario %s: every register write of the RADIO FPGA design (time is virtual)\n", argv[1]);
	rmem = mmap((void *)0x10000000, NRS * 6144, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
	fbm = mmap((void *)0x20000000, 1022 * 600 * 2 + 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
	if (rmem == MAP_FAILED || fbm == MAP_FAILED || (uintptr_t)rmem >> 32 || (uintptr_t)fbm >> 32) { fprintf(stderr, "mmap 32\n"); return 2; }
	fbi = (struct fb_info){ (u32)(uintptr_t)fbm, 1022, 600, 2044, FB_FMT_RGB565 };
	int nr = rec_load(argv[3]);
	printf("scenario %s: Pluto recordings %d (%s)\n", argv[1], nr, argv[3]);
	fake_set_caps35(0xCD);               /* 0xF602/0xF603: 0x0035 = 0xCD; before fake_init: the 0x0030 table is built there */
	if (scen == S_F602)
		fake_set_build(2);
#ifdef RF_HOST_MUT_F602
	fake_set_build(2);
#endif
	if (scen == S_HUM)
		fake_set_hum(900.0);
	if (scen == S_HUMBIG)
		fake_set_hum(3000.0);
	if (scen == S_REFPPM || scen == S_DABREF || scen == S_RETUNE197)
		fake_set_ref_ppm(197.0);         /* V6: device reference */
	if (scen == S_REF100)
		fake_set_ref_ppm(100.0);
	if (scen == S_REF350)
		fake_set_ref_ppm(350.0);
	hops_fake = scen == S_HOPS;
	if (scen == S_MEASLOST)
		fake_set_snap_lose(2);           /* R4-r-2: every second snapshot is lost (auto range, level measurement, calibration) — fs plan without a table */
	/* V5b analysis (on battery): interference ≈ 370 mV peak-to-peak, empty air. v5b — as on the device; v5bglitch — the same, but lane 6 glitches
	 * at any receive settings (if the cause of the glitches is other than the settings) — the range must still be chosen correctly */
	if (scen == S_V5B || scen == S_V5BGLITCH)
		fake_set_hum(187.0);             /* 187 mV sine + 10 % square: ≈ 370 mV peak-to-peak */
	if (scen == S_V5BGLITCH)
		fake_set_glitch_force(1);
	if (scen == S_HUM || scen == S_HUMBIG || scen == S_V5B || scen == S_V5BGLITCH)
		fake_set_quiet(1);
	fake_init(scen == S_STOCK ? FK_STOCK : FK_RADIO, lg);
	if (scen == S_SKEW || scen == S_SKEWINV) {
		static const double sk[8] = { 0, 0, 0, 0, 139, 328, -37, -430 };
		fake_set_skew(sk);
	}
	if (scen == S_SKEWINV)
		fake_set_invert(1);                            /* reversed step sign (as cal/test): FAILED "not converged" → rollback */
	if (scen == S_CLKFAIL)
		c0_fail_at = 2;
	if (scen == S_RANGESTRONG || scen == S_RANGELOST)
		fake_set_strong(1);
	if (scen == S_RANGELOST)
		fake_set_snap_lose(1);   /* the first snapshot after each V/div change is lost */
	if (scen == S_B2)
		fake_set_quiet(1);
	if (scen == S_ZEROJIT || scen == S_ZEROSTEEP)
		fake_set_zero_jitter(3.5);       /* step 9 codes, zero not in the middle: neighbours +3.5 and −5.5 — the best is unambiguous (R4n-2) */
	if (scen == S_ZEROSTEEP)
		fake_set_strong(100);            /* R4n-1: 100 mV — saturation on 5…20 mV/div (steep), selection of 50 mV/div (shallow) */       /* step 9 codes, zero in the middle: cannot get closer than 4.5 codes to 128 */
	double img_start = fake_image_dbc(101.3e6);
	int r = setjmp(jb);
	if (!r)
		app_main();
	const struct rf_status *rs = rf_st();
	printf("end (%s) at %.3f s of virtual time\n", r == 1 ? "scenario" : r == 2 ? "sys_reset" : r == 3 ? "power_off" : "error",
	       vt_ns / 1e9);
	if (r == 2) fake_exit_check("sys_reset (fpga_gen_safe)");
	if (scen == S_STOCK && fake_writes()) { printf("FAIL: writes to the stock FPGA design: %llu\n", (unsigned long long)fake_writes()); fails++; }
	if (scen == S_F602) {                /* V4 analysis: old FPGA design — refusal without writes */
		printf("  FPGA design 0xF602: state %u (%s), writes to the FPGA design %llu\n", rs->state, rs->why ? rs->why : "", (unsigned long long)fake_writes());
		if (rs->state != RS_NODESIGN || fake_writes()) { printf("FAIL: FPGA design 0xF602 must be rejected without writes (NO DESIGN)\n"); fails++; }
	}
	printf("app: frames %u, blocks lost %u, repeats %u, bad %u, foreign epoch %u, gaps (bit 6) %u; CSI ring losses %u; zero-filled %u samples\n",
	       rs->frames, rs->lost_blocks, rs->dup_frames, rs->bad_frames, rs->epoch_skip, rs->gap_flags, rlost, rs->gap_fill);
	printf("  CLK0 changes %u, CLK1 %u, snapshots %u; PE1 pause (app) max %u µs; watchdog: longest wdog_feed gap %.1f ms\n",
	       rs->clk0_changes, rs->clk1_sets, rs->snaps, rf_pause_max_us(), wd_gap / 1e6);
	printf("  audio: written %u samples, series %u, longest series %u µs, underruns %u, clamped %u\n", rf_aud_st()->written,
	       rf_aud_st()->bursts, rf_aud_st()->burst_max_us, rf_aud_st()->under, rf_aud_st()->clamped);
	printf("  lane calibration: runs %u, result %s %s; fplan2: mode %s, table %s, station forecast: C/(N+I) %.1f dB, RDS margin %.1f dB\n",
	       rs->cal_runs, rs->cal_word ? rs->cal_word : "--", rs->cal_why ? rs->cal_why : "", rs->plan_mode == FP2_CAL ? "cal" : "uncal",
	       rs->plan_meas ? "measured" : "empty (no measurement)", rs->plan_cni_db10 / 10.0, rs->plan_margin_db10 / 10.0);
	printf("  clock: fs nominal %u, achieved %u Hz (MS5351 ms5351_plan); CLK0 changes (model) %u; CH2 %u (V/div index)%s\n", rs->fs_nom,
	       rs->fs, fake_clk0_changes(), rs->vdiv, rs->range_clipped ? ", SATURATION" : "");
	if (scen != S_STOCK && scen != S_F602 && scen != S_CLKFAIL && scen != S_CLKSTORM) {
		if (rs->fs_nom == 950000000u && rs->fs == rs->fs_nom) { printf("FAIL: achieved fs = nominal 950 (wrong MS5351 model)\n"); fails++; }
		if (fake_clk0_changes() > 20) { printf("FAIL: CLK0 changes %u > 20\n", fake_clk0_changes()); fails++; }
		u32 want = scen == S_RANGESTRONG || scen == S_RANGELOST ? 10u : scen == S_ZEROSTEEP ? 8u : scen == S_HUM || scen == S_HUMBIG ? 5u :
		           scen == S_V5B || scen == S_V5BGLITCH ? 7u : 11u;
		if (scen == S_RANGELOST)
			printf("  P-4: snapshots lost by the model %u, counted by the app %u; CH2 %u, mean code %.1f\n", fake_snaps_lost(), rs->range_lost,
			       rs->vdiv, 128 + fake_ch2_dc());
		if (scen == S_RANGELOST && log_zero_notconv) {   /* V4: zero is reachable in this scenario — every range must converge */
			printf("FAIL: P-4 — centring did not converge %u times (estimate from a lost snapshot?)\n", log_zero_notconv);
			fails++;
		}
		if (scen == S_RANGELOST && (fake_ch2_dc() > 3.5 || fake_ch2_dc() < -3.5)) {
			printf("FAIL: P-4 — centring by a lost (previous) snapshot: mean code %.1f\n", 128 + fake_ch2_dc());
			fails++;
		}
		if (rs->vdiv != want) { printf("FAIL: CH2 range %u, expected %u\n", rs->vdiv, want); fails++; }
		if (!log_range_chosen) { printf("FAIL: no \"range chosen\" line in the log (V4)\n"); fails++; }
		if (scen == S_ZEROJIT) {
			double dc = fake_ch2_dc();
			printf("  V4 zerojit: \"zero not exact\" in the log %u times; CH2 %u, mean code %.1f\n", log_zero_inexact, rs->vdiv, 128 + dc);
			if (!log_zero_inexact) { printf("FAIL: zerojit — centring converged, the scenario checked nothing\n"); fails++; }
			/* R4n-2: neighbours +3.5 / −5.5 (± lane offsets) — at the best |deviation| ≤ 4; end by fork width — before the limit of 14 */
			if (dc > 4 || dc < -4) { printf("FAIL: zerojit — did not stay at the best PWM: mean code %.1f\n", 128 + dc); fails++; }
			printf("  V4 zerojit: \"not converged\" after at most %u steps (limit 14)\n", log_notconv_steps);
			if (log_notconv_steps >= 14) { printf("FAIL: zerojit — no end by fork width (%u steps)\n", log_notconv_steps); fails++; }
		}
		if (scen == S_HUM || scen == S_HUMBIG) {   /* V4 analysis */
			double dc = fake_ch2_dc();
			printf("  V4 interference: CH2 %u, mean code (without interference) %.1f, interference flag %u, peak-to-peak %u codes; in the log: \"not converged\" %u, "
			       "«INPUT INTERFERENCE» %u, «not going coarser» %u\n", rs->vdiv, 128 + dc, rs->ch2_hum, rs->ch2_swing_x16 / 16u, log_zero_notconv,
			       log_hum, log_kept);
			printf("  V4 log signature: \"clips 3064\" %u, mean code ≈ 64 (×16 ≈ 1034) %u, ≈ 192 (×16 ≈ 3073) %u\n", log_3064, log_m64, log_m192);
			if (log_3064 || log_m64 || log_m192) { printf("FAIL: interference — log as in V4 (half of the samples are not CH2: 3064 / 64 / 192)\n"); fails++; }
			if (!rs->ch2_hum || !log_hum) { printf("FAIL: input interference not recognised (no flag / log line)\n"); fails++; }
			if (dc > 12 || dc < -12) { printf("FAIL: interference — centring drifted: mean code %.1f\n", 128 + dc); fails++; }
			if (scen == S_HUM && (rs->range_clipped || rs->ch2_hum != 1 || rs->ch2_swing_x16 / 16u < 80 || rs->ch2_swing_x16 / 16u > 125)) {
				printf("FAIL: interference 0.9 V — at 500 mV/div expected: no saturation, peak-to-peak 80…125 codes\n"); fails++;
			}
			if (scen == S_HUMBIG && (!rs->range_clipped || !log_kept)) { printf("FAIL: interference 3 V — expected saturation at 500 mV/div and refusal to go coarser\n"); fails++; }
			if (!__builtin_strstr(rf_ui_msg_seen_hum(), "INTERFERENCE")) { printf("FAIL: interference — no \"INPUT INTERFERENCE\" line on the screen\n"); fails++; }
		}
		if (scen == S_V5B || scen == S_V5BGLITCH) {   /* V5b analysis */
			printf("  V5b: CH2 %u (expected 7 = 100 mV/div), interference %u, peak-to-peak %u codes; lane receive: flag %u, \"rx set ok\" %u; glitched "
			       "samples in snapshots (model) %u, snapshots with glitches (app) %u, \"lane clips\" lines %u; \"clipping -> coarser\" from 500 mV/div: %u\n",
			       rs->vdiv, rs->ch2_hum, rs->ch2_swing_x16 / 16u, rs->rx_set, log_rxok, fake_rx_glitches(), rs->rx_glitch, log_laneclips, log_clipcoarse);
			if (log_clipcoarse) { printf("FAIL: V5b — log as on the device: \"clipping -> coarser\" at 500 mV/div and coarser (receive glitches taken for overload)\n"); fails++; }
			if (rs->rx_set != 1 || !log_rxok) { printf("FAIL: V5b — lane receive settings not set\n"); fails++; }
			if (scen == S_V5B && (fake_rx_glitches() || rs->rx_glitch)) { printf("FAIL: V5b — glitched samples remain after the receive setup\n"); fails++; }
			if (scen == S_V5BGLITCH && (!fake_rx_glitches() || !rs->rx_glitch || !log_laneclips)) { printf("FAIL: V5b — lane 6 glitches not noticed/not logged per lane\n"); fails++; }
			if (!rs->ch2_hum || rs->range_clipped) { printf("FAIL: V5b — expected an interference flag and a range without saturation\n"); fails++; }
		}
		if (scen != S_CLKFAIL && scen != S_CLKSTORM && scen != S_MUT && scen != S_SKEWINV && (rs->rx_set != 1 || !log_rxok)) {   /* skewinv: reversed step sign — a refusal with line rollback is expected */
			printf("FAIL: lane receive settings not set (flag %u, \"rx set ok\" %u)\n", rs->rx_set, log_rxok); fails++;
		}
		if ((scen == S_MAIN || scen == S_SKEW) && !log_lanecal) { printf("FAIL: no lane calibration result in the log (\"lane cal:\")\n"); fails++; }
		if (scen == S_REFPPM) {      /* V6 */
			struct fmg_status f;
			fmg_status(&f);
			printf("  V6 reference: tuned %u kHz, carrier offset %d Hz, reference correction %d.%d ppm (model +197), \"ref clock\" lines %u; in the list: "
			       "88,2 %d, 93,1 %d, 101,3 %d, 101,2 %d\n", rs->f_hz / 1000u, f.f_off_hz, rs->ref_ppm10 / 10, rs->ref_ppm10 % 10, log_ref,
			       rf_station_idx(88200000u) >= 0, rf_station_idx(93100000u) >= 0, rf_station_idx(101300000u) >= 0, rf_station_idx(101200000u) >= 0);
			if (rf_station_idx(101300000u) < 0 || rf_station_idx(101200000u) >= 0 || rf_station_idx(88200000u) < 0 || rf_station_idx(93100000u) < 0) {
				printf("FAIL: V6 — stations are not at their grid frequencies\n"); fails++;
			}
			if (rs->ref_ppm10 < 1700 || rs->ref_ppm10 > 2250 || !log_ref) { printf("FAIL: V6 — reference correction not found (expected +197 ± 25 ppm)\n"); fails++; }
			if (rs->f_hz != 101300000u || f.f_off_hz > 5000 || f.f_off_hz < -5000) { printf("FAIL: V6 — after the reference correction the carrier offset did not go away (> 5 kHz)\n"); fails++; }
		}
		if (scen == S_REF100) {      /* R4r-5: without holding, the same offset is counted twice (107 → 155 → 128) */
			struct fmg_status f;
			fmg_status(&f);
			printf("  reference +100 ppm: correction %d.%d ppm, \"ref clock\" lines %u, carrier offset %d Hz\n", rs->ref_ppm10 / 10, rs->ref_ppm10 % 10, log_ref, f.f_off_hz);
			if (rs->ref_ppm10 < 880 || rs->ref_ppm10 > 1220 || log_ref != 1 || f.f_off_hz > 3000 || f.f_off_hz < -3000) {
				printf("FAIL: reference +100 ppm — expected one correction of +88…+122 ppm and an offset within 3 kHz\n"); fails++;
			}
		}
		if (scen == S_REF350) {      /* R4r-5: outside the ±250 ppm limit the correction is not accepted */
			printf("  reference +350 ppm: correction %d.%d ppm, \"ref clock\" lines %u, \"outside the limit\" %u\n", rs->ref_ppm10 / 10, rs->ref_ppm10 % 10, log_ref, log_reflim);
			if (rs->ref_ppm10 || log_ref || !log_reflim) { printf("FAIL: reference +350 ppm — an estimate outside the limit must not be accepted\n"); fails++; }
			if (log_reflim > 4) { printf("FAIL: reference +350 ppm — the \"outside the limit\" line repeats (%u): the log gets flooded\n", log_reflim); fails++; }
		}
		if (scen == S_HOPS) {
			printf("  grid moves: \"-> grid\" lines %u, tuned %u kHz (from 95000)\n", log_grid, rs->f_hz / 1000u);
			if (log_grid != 2 || rs->f_hz != 95200000u) { printf("FAIL: there must be exactly 2 grid moves (limit per tuning)\n"); fails++; }
		}
		if (scen == S_MEASLOST || scen == S_B2) {   /* R4-r-2: there is no default table — the measurement is incomplete/empty, the app must work */
			printf("  plan without a local table: table %s, state %u, stations %u, fs nominal %u, CLK0 changes %u\n", rs->plan_meas ? "measured" : "empty",
			       rs->state, rs->nst, rs->fs_nom, rs->clk0_changes);
			if (rs->state == RS_ERROR || !RF_FS_RX_OK(rs->fs_nom)) { printf("FAIL: without a level table — error or fs outside 800…850/950\n"); fails++; }
			if (scen == S_MEASLOST && rs->nst < 3) { printf("FAIL: measlost — stations not found (%u)\n", rs->nst); fails++; }
		}
		if (scen == S_STEPAWAY) {
			printf("  step from the station: tuned %u kHz (moved from 101300 to 101200), \"-> grid\" lines %u\n", rs->f_hz / 1000u, log_grid);
			if (rs->f_hz != 101200000u || log_grid) { printf("FAIL: step from the station — tuning returned to the station\n"); fails++; }
		}
		if (scen == S_RETUNE197) {
			printf("  retuning with audio after the reference correction: correction %d.%d ppm, \"ref clock\" lines %u\n", rs->ref_ppm10 / 10, rs->ref_ppm10 % 10, log_ref);
			if (!log_ref) { printf("FAIL: retune197 — reference correction not accepted before retuning (the scenario checked nothing)\n"); fails++; }
		}
		if (scen == S_OFFGRID) {
			printf("  V6 grid: tuned %u kHz (requested 101200), \"-> grid\" lines %u\n", rs->f_hz / 1000u, log_grid);
			if (rs->f_hz != 101300000u || !log_grid) { printf("FAIL: V6 — tuning did not move to the station channel (101.3)\n"); fails++; }
		}
		if (scen == S_DABREF) {
			printf("  V6 DAB+: \"dab scan: … ENSEMBLE\" lines %u, reference correction %d.%d ppm, \"ref clock\" lines %u\n", log_dabens, rs->ref_ppm10 / 10,
			       rs->ref_ppm10 % 10, log_ref);
			if (!log_dabens) { printf("FAIL: V6 — at reference +197 ppm the ensemble was not found\n"); fails++; }
			if (rs->ref_ppm10 < 1850 || rs->ref_ppm10 > 2090) { printf("FAIL: V6 — DAB+ reference correction is not +197 ± 12 ppm\n"); fails++; }
		}
		if (scen == S_MAIN && !log_scanfs) { printf("FAIL: no fs of the found stations in the scan log\n"); fails++; }
		if (scen == S_ZEROSTEEP) {   /* R4n-1: after the steep 5…20 mV/div the shallow 50 mV/div must centre precisely */
			printf("  R4n-1 zerosteep: CH2 %u, \"range 50 mV: zero ok\" %u, mean code %.1f\n", rs->vdiv, log_ok50, 128 + fake_ch2_dc());
			if (!log_ok50) { printf("FAIL: zerosteep — 50 mV/div not centred (slope of the steep range carried over?)\n"); fails++; }
		}
	}
	printf("  CLK0 changes: shortest interval %.0f ms, largest number in 2 s %u; CH2: position PWM %u (writes %u), mean code %.1f\n",
	       fake_clk0_min_gap_ms(), fake_clk0_max2s(), fake_pwm2(), fake_pwm2_writes(), 128 + fake_ch2_dc());
	if (scen != S_STOCK && scen != S_CLKFAIL && scen != S_CLKSTORM && scen != S_MUT && fake_clk0_changes() > 1 &&
	    (fake_clk0_max2s() > 4 || fake_clk0_min_gap_ms() < 500)) {
		printf("FAIL: CLK0 changes more often than once per 0.5 s (storm protection is only a safety net)\n");
		fails++;
	}
	if (scen == S_B2 && (rs->state == RS_ERROR || !raw_spur_ok())) {
		printf("FAIL: V2 — %s\n", rs->state == RS_ERROR ? (rs->why ? rs->why : "ERROR") : "lane spurs on DIAG not suppressed");
		fails++;
	}
	if (scen == S_SCANON) {
		printf("  P-6: after the scan the output is %s; blocks lost %u\n", rf_aud_is_off() ? "OFF (RF-9)" : "ON", rs->lost_blocks);
		if (!rf_aud_is_off()) { printf("FAIL: P-6 — after the scan the audio must be off (RF-9)\n"); fails++; }
	}
	if (scen == S_DDCRETRY || scen == S_DDCFAIL)
		printf("  START DDC: rejected by the model %u, counted by the app %u; state %u (%s)\n", fake_starts_refused(), rs->ddc_refusals,
		       rs->state, rs->why ? rs->why : "");
	if (scen == S_DDCRETRY && (rs->state != RS_PLAY || fake_starts_refused() != 2)) { printf("FAIL: no PLAY after 2 START refusals\n"); fails++; }
	if (scen == S_DDCFAIL && (fake_starts_refused() != 3 || rs->state != RS_ERROR)) { printf("FAIL: expected a stop exactly after 3 START attempts\n"); fails++; }
	if (scen == S_CLKSTORM && fake_clk0_changes() > 8) { printf("FAIL: CLK0 changes %u > 8 before the stop\n", fake_clk0_changes()); fails++; }
	if (scen == S_SKEWINV) {
		printf("  reversed step sign: result %s %s, line positions after: %s\n", rs->cal_word ? rs->cal_word : "--", rs->cal_why ? rs->cal_why : "",
		       fake_lanes_home() ? "home (rollback)" : "SHIFTED");
		if (rs->cal_status != 1 + SKC_ST_FAILED || !fake_lanes_home() || rs->plan_mode != FP2_UNCAL) {
			printf("FAIL: expected FAILED, line rollback and fplan2 uncal\n"); fails++;
		}
	}
	if (scen == S_PCUNMUTE || scen == S_PCMIX)
		printf("  touches from the PC: refused by the guard %u, dropped on delivery %u\n", pc_refused, pc_dropped);
	if (scen == S_SKEW) {
		double img_end = fake_image_dbc(101.3e6);
		printf("  image 101.3 MHz (model truth): before %.1f dBc, after %.1f dBc\n", img_start, img_end);
		if (!(img_end <= img_start - 10 && img_end <= -30)) { printf("FAIL: the image did not drop after calibration (need ≤ before − 10 and ≤ −30 dBc)\n"); fails++; }
		if (rs->cal_status != 1 + SKC_ST_OK || rs->plan_mode != FP2_CAL) { printf("FAIL: calibration not OK or fplan2 not in cal mode\n"); fails++; }
	}
	if (wd_gap > 1000000000ull) { printf("FAIL: wdog_feed less often than once per second\n"); fails++; }
	fake_report(stdout);
	fake_report(lg);
	fclose(lg);
	int bad = fails + (scen == S_MUT ? 0 : fake_violations());
	if (scen == S_MUT && !fails)
		printf("mutants: all caught (violations %d) — as it should be\n", fake_violations());
	printf("RESULT %s: %s\n", argv[1], bad ? "ERRORS FOUND" : "pass");
	return bad ? 1 : 0;
}
