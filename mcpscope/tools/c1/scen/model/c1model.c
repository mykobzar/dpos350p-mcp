/* PC bus model for the C1 test app (S1 D2 "register exchange from the processor side — a bus model on the PC with
 * an FPGA design model per this specification"). Pattern — fw/tools/fpga_bus_host/main.c (own copy per task C1-B): the real
 * app files (fpga_bus.c, fpga_cmds.c, c1_cmds.c, proto.c from mcpscope/tools/c1/app/core) are built for x86-64;
 * the PIO page 0x01C20000 is closed (PROT_NONE), every access is trapped (SIGSEGV → single step → SIGTRAP), the model decodes
 * the strobes like the FPGA design and drives D on reads.
 *
 * There are two FPGA design models:
 *   FAMILY (S1 A2, A4, A4.1–A4.3, A5, A6, A8.3; service part — per the S1 tables, where a table is silent — per scope9
 *     s9_bus.v / s9_svc.v): address — the last two address bytes; one address byte after a data byte — 0x00XX; auto-increment
 *     after a data byte, except ports 0x0001, 0x0024, 0x006C, 0x0103, 0x0104; port byte count — first on any
 *     address byte; PE1 falling — the address is forgotten; 0x0003 = 0xA5 — power off; multi-byte 0x0A02/03 — on the high byte;
 *     0x0025/26 and 0x0A32/33 — the high byte is latched by reading the low one; 0x0104 with bit 3 — PCLK step (bit 7 = later),
 *     position — 0x0120; output: counter (0x0A00 bit 1) — consecutive bytes, outside the PCLK window — faults; stream — pattern.
 *     What S1 does not define and the model chose (named in the C1-B report): the byte pattern of the test counter (consecutive, like st_wc
 *     scope9), the PCLK window (default 40…88), a fault outside the window (every 97th byte), the stream pattern (k ^ (k >> 8) ^ frame).
 *   STOCK (old exchange: one address byte, the last one counts; S1 A2.4 "the stock design takes the last of two address
 *     bytes" — 🟡, finding No. 18): 0x01 → A5 A5 5A 5A 5A 5A 5A 5A (as the loader expects, fpga_id.c:42-50), 0x02 — charging
 *     flag, 0x03 bit 0 — power off. Every write to it is counted (we expect 0).
 *
 * Cross-check with the C1-A model (C1-C merge, finding No. 144): if the environment sets C1_EXT_SVC="FD_OUT,FD_IN", for the
 * FAMILY design every strobe and PE1 falling edge are also passed to the external model (scen/svc_bridge.py → sim/svcmodel.py Svc + ref/s1ref.py
 * BusState), the read byte on D is taken from its reply, and the own fam_read is computed in parallel; read mismatches go to the log
 * (control 10). Without the variable the behaviour is as before.
 *
 * F1 (task F1-B): values after loading per S1 A11 (0x0A30/31 = 6 250, channel input, 0x0101 = 2, etc.; No. 152 item 6),
 * 0x0040 per A4.3 from the state (clocks, output, inhibit, charging; No. 152 item 1), 0x0041 — number of clock starts, 0x0B01 — byte 6
 * of the signature, 0x0B03 — inputs {171, 170, 42, 5} (Pwr-7; No. 152 item 2), lane order 0x0108…0x010F (A6, set by the build), generator
 * 0x0900/0x0901 (A9), frame header A8.4 in stream frames with 0x0A07 bit 0, the clock chip at the function level
 * ms5351_set_clk0/… (the real ms5351.c — core code that ran on the device; its I2C is not modelled on the PC): a clock change —
 * clocks not locked for 5 ms, then a start (0x0041 + 1); "start does not happen" — by control. Processor-side violations
 * the model counts: a clock change with output enabled or above 0x0033; a strobe shorter than 1 µs without locked clocks
 * (S1 A10); a write to 0x0900 other than 0/1; 0x01 to 0x0003 is counted separately (F1 step (5)), only 0xA5 powers off.
 *
 * Pin trace for RTL (F1-S, "design and bench link"): if the environment sets C1_PIN_TRACE=FILE, from every start
 * of the app (control 4) the port E trace is written to the file in the tools/f1/ldr_trace.py format — "P t pe_out pe_lvl pull0 pull2 pull3
 * D_out D_lvl" on every pin change (t — ns from start; simultaneous changes are spread by 10 ns), "R t expect" on every
 * read of the port data register (expect = model byte on D, −1 — do not compare: the design does not drive D, there was no read, the strobe is still
 * low or less than 500 ns passed since the read strobe edge, clock lock in progress), "C t hz" — ADC clock change (ms5351_set_clk0; in
 * the model time moves by 3 µs), "K t rows kind" — frame capture (PE1 = 1 already set; the RTL bench waits for the end of the frame and
 * shifts later times), "H t hold" — by control 15 (the bench checks pin 6). Clock lock in the model — C1_CLK_LOCK_NS (default 5 ms). Initial port state with
 * the trace — as the loader leaves it (P-E4: PE0…PE3 outputs, PE0 = 1, D inputs). Without the variable the behaviour is as before.
 *
 * Exchange with Python (scen/model.py): stdin/stdout, frames "u8 code, u32 length, data"; code 1 — protocol bytes (S2) into
 * proto.c parsing, reply — emitted frames; code 2 — model control (model.py: CTL_*); reply — u32 length + data. */
#define _GNU_SOURCE
#include <math.h>
#include <signal.h>
#include <string.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>
#include "hw.h"
#include "proto.h"
#include "fpga_bus.h"
#include "fpga_cmds.h"
#include "fpga_csi.h"
#include "c1_cmds.h"
#include "rxcal.h"
#include "lanecal.h"
#include "chan.h"
#include "design.h"
#include "cal.h"
#include "bootinfo.h"
#include "series.h"
#include "owner.h"
#include "stream.h"
#include "usb_musb.h"
#include "series_mem.h"
#include "spi_esp.h"
#include "trig_fast.h"

#define PAGE   0x01C20000UL
#define PE_CFG1 0x01C20894u
#define PE_DAT  0x01C208A0u

/* ---- model time ---- */
static u64 now_ns;
void delay_us(u32 us) { now_ns += (u64)us * 1000u; }
void model_delay_ns(u32 ns) { now_ns += ns; }
u32 time_us(void) { now_ns += 1000; return (u32)(now_ns / 1000u); }
u32 time_ms(void) { now_ns += 1000; return (u32)(now_ns / 1000000u); }
static void swap_on_feed(void);
void wdog_feed(void) { swap_on_feed(); }   /* P-8 B1 return: ctl 72 — design change while waiting (the wait feeds the watchdog) */
static int batt_g;                  /* P-9 B1a: control 83 — battery protection state (2 — streams stopped, 1/10) */
int batt_guard_state(void) { return batt_g; }
int ksnprintf(char *buf, u32 size, const char *fmt, ...)
{
	va_list ap;
	int n;
	va_start(ap, fmt);
	n = vsnprintf(buf, size, fmt, ap);
	va_end(ap);
	return n < 0 ? 0 : (n >= (int)size ? (int)size - 1 : n);
}
static struct fb_info fbi = { 0x41fb8fe8u, 1022, 600, 0x7fc, 1 };
const struct fb_info *fb_info(void) { return &fbi; }
/* modules absent from the model: "not busy" replies (like c1_stubs.c in the device build) */
int p2_recording(void) { return 0; }
int p2_has_record(void) { return 0; }
int esp_pattern_running(void) { return 0; }
int owner_take_cmd(int w, u32 what, u32 lo, u32 hi, int (*alive)(void), struct cmd_result *r) { (void)w; (void)what; (void)lo; (void)hi; (void)alive; (void)r; return 0; }
int owner_check_cmd(int w, u32 what, u32 lo, u32 hi, struct cmd_result *r) { (void)w; (void)what; (void)lo; (void)hi; (void)r; return 0; }
int owner_regs_ok(void) { return 1; }
int owner_acq_idle(void) { return 1; }
int spi_esp_frame4(u32 seq, const u32 *pre, u32 npre, const u32 *data, u32 nd) { (void)seq; (void)pre; (void)npre; (void)data; (void)nd; return 0; }
void spi_esp_cs_pulse(u32 g) { (void)g; }
/* P-10 Z1: the model's ESP module — kind 6 frames (DPS2 blocks back to back) accumulate in wifi_buf; credit without limit; frames from the drop list —
 * "lost over the air" (sending succeeded, the PC did not receive them). */
static u8 *wifi_buf;
static u32 wifi_n, wifi_cap, wifi_frames, wifi_drop[64], wifi_ndrop;
int spi_esp_flow_init(struct spi_esp_flow *f, u32 g) { (void)g; memset(f, 0, sizeof *f); f->on = 1; f->cap = 8; return 1; }
int spi_esp_flow_wait(struct spi_esp_flow *f, u32 s, u32 g, u32 b) { (void)f; (void)s; (void)g; (void)b; return 1; }
int spi_esp_frame_segs(u32 type, u32 seq, const struct spi_esp_seg *seg, u32 nseg)
{
	u32 n = 0, k, drop = 0;
	for (k = 0; k < nseg; k++)
		n += seg[k].words * 4;
	if (type != 6 || n > SPI_ESP_MAXDATA)
		return -1;
	for (k = 0; k < wifi_ndrop; k++)
		drop |= wifi_drop[k] == wifi_frames;
	wifi_frames++;
	(void)seq;
	if (drop)
		return 0;
	if (wifi_n + n > wifi_cap) {
		wifi_cap = (wifi_n + n) * 2 + (1u << 20);
		wifi_buf = realloc(wifi_buf, wifi_cap);
	}
	for (k = 0; k < nseg; k++) {
		memcpy(wifi_buf + wifi_n, seg[k].p, seg[k].words * 4);
		wifi_n += seg[k].words * 4;
	}
	return 0;
}
u32 spi_esp_hz(void) { return 40000000u; }

/* ---- FPGA design model ---- */
enum { D_NONE = 0, D_STOCK = 1, D_FAMILY = 2 };
static int design = D_FAMILY;
static u32 build = 0xC401, mapv = 0x10;
static u8 caps[16] = { 1, 1, 1, 100, 0x19, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0 };
static u8 regs[0x10000];
static u32 addr, last_cmd, id_n, sig_n, cnt24, cnt24_hi, frames, frames_hi, lines, lines_lo, pclk = 0, win_lo = 40, win_hi = 88;
static u32 off_req, lock, charge, strobes, n_wr, stock_wr, family_bad_wr, pe1_prev, ring_c0, emitted;
static u8 last24;
static u32 w0003_01, gen_wr, clk_hz, clk_sets, clk_bad, launches = 1, clk_pending, clk_never, fast_strobes, fast_bad;
static u64 clk_ready, fall_ns;
static u32 gen_last, gen_got_last, gen_loaded, clk1_hz, clk1_sets, form_wr;
#include "c1_sine.h"
static u16 form_ram[C1_SINE_N];                    /* F2-O: generator waveform (A9) — which one is loaded: 1 — sine c1_sine, 3 — form K3 */
static u32 gen_kind;
static u64 sine_ts, relay_ns;
static u32 relay_n, relay_bad;
static const u32 vdiv_mv[12] = { 20000, 10000, 5000, 2000, 1000, 500, 200, 100, 50, 20, 10, 5 };
static int lane_off[8];                                     /* lane shift, 0.1 sample (control 16) */
static u8 early_acts;                                       /* F1.4-R: 0x0130 bits that act on the lane stream 0x0A01 (control 42). On BASE 0xF104 — none: mcb_out takes r0 before mcb_word, and w128 is not used anywhere (osnova.v: .w128()) */
static int lane_w[8][3];                                   /* F1.4-R: lane word boundary — whole PCLK words (8 samples) at 850, 950, 1000 (control 41); −1 — one word late */
/* F1.3-A: data delay line of an ADC lane (port 0x0103, position 0x0110+L): 0…127, step — lsign · lstep_ps ps per lane time
 * sample; lsign = −1 — "later" (bit 7) = larger data delay → the signal sampling point earlier (UG289), +1 — the reverse, 0 — no line.
 * NOTE (No. 240, analysis 2): this assumption is wrong — the data line moves the LATCH instant of a ready code, not the ADC sampling; the sine
 * phase does not depend on it. Kept only for the lane_sign scenario (a wrong measure, not removed). The correct model is below: lline/lb_*. */
static u8 lpos[8] = { 64, 64, 64, 64, 64, 64, 64, 64 }, lpos0[8] = { 64, 64, 64, 64, 64, 64, 64, 64 };
static int lsign = -1, lstep_ps = 30, lstuck, lport_wr;
/* F1.3-G (analysis 2): the REAL data line delay lline (0…127) separate from the counter lpos (register 0x0110+L). A counter step that
 * actually moved the counter moves the line by ldsign: +1 — "later" increases the delay (after the design fix, UG289), −1 — design
 * F1.2: "later" decreases (SETN inverted), at the lower stop the line stays; a step at the counter edge gives no pulse. A lane at the latch
 * boundary (lb_w[L] > 0): with line < lb_w the share of faulty samples is lb_pct·(lb_w − line)/lb_w percent (code ^ 0x10). */
static u8 lline[8] = { 64, 64, 64, 64, 64, 64, 64, 64 }, lb_w[8], lb_pct[8];
/* F1.4-E: latch fault bands per edge (0x0100 lane bit): with the real line lline in [rb_lo, rb_hi] of edge e, rb_pct % of
 * samples are faulty (code ^ 0x40 — a mix of bits: second difference ≥ 64). rb_pct 0 — no band. Control 25. */
static u8 rb_lo[8][2], rb_hi[8][2], rb_pct[8][2];
static u8 rw_lo[8][2], rw_hi[8][2];                  /* F2-Zh: weak zone — share in 1/1000 (below the band threshold, but visible to the check); control 43 */
static u16 rw_pm[8][2];
/* F2-U7: exact fault count: with the real line in [rc_lo, rc_hi] of edge e — rc_per faults per frame (sample ± 24: one second difference
 * 48 > 32, neighbours 24 — not a fault), in rc_fr consecutive frames (the count decreases; 255 — always). rc_per bit 7 (F2-U7b) — "receive" kind faults:
 * up to rc_per & 0x7F per frame on rising crossings through 128 (new value without bit 7). Control 49. */
static u8 rc_lo[8][2], rc_hi[8][2], rc_fr[8][2], rc_per[8][2];
static u32 rc_clk_lo[8], rc_clk_hi[8];                   /* P-3b: lane receive errors (49) and fault bands (36) only with the ADC clock in [lo, hi] Hz (0/0 — at any); control 68 */
/* F2-U7c: a lane code hole (missing ADC codes): a true code in [hz_lo, hz_hi] is output as the nearest edge (hz_lo − 1 or hz_hi + 1);
 * 0/0 — no hole. Control 50. With rc_per bit 6 — an "ADC" event (like F2-U5 rx44): a sample with a true code in the middle of the hole
 * is output as code ^ 0x20 (not explained by a receive error), up to rc_per & 0x3F per frame. */
static u8 hz_lo[8], hz_hi[8];
static int ldsign = -1;   /* lstuck: 1 — "earlier" steps have no effect; 2 — no steps have any effect */
/* F2-O (Ch-013 K3): the lane CLOCK delay line (port 0x0104 without bit 3, read 0x0118+n). cpos — counter, creal — the real delay
 * (steps); at reset — CLK_DLY of FAST build 0xF2E6 (fast.v: lanes 0…7 = 78 84 84 79 77 74 72 62). The lane sampling time is shifted by
 * cskew_ps (per-unit spread, control 44) + (creal − cpos0)·cstep_ps; a "later" step (bit 7) changes creal by csign (+1 — UG289:
 * larger delay; −1 — "wrong-direction step" mutant); cstuck — lanes where the step moves the counter but not the delay. The data fault band
 * moves with the clock one to one (Ch-013 K4): the effective data line is lline + (creal − cpos0). Control 45: sign, ps per step,
 * cstuck, lane stream noise (± 1/10 code, uniform before rounding). The same shift applies to FAST frame places (fsig): place k = lane lane_order[k]. */
static u8 cpos[8] = { 78, 84, 84, 79, 77, 74, 72, 62 }, creal[8] = { 78, 84, 84, 79, 77, 74, 72, 62 };
static u8 cpos0[8] = { 78, 84, 84, 79, 77, 74, 72, 62 };   /* design CLK_DLY (default FAST 0xF2E6, fast.v); control 46 — another one */
static int cskew_ps[8], csign = 1, cstep_ps = 29, ln_noise;
/* F2-O3 (device F2-O): lf_urad — lane phase on tone 1 only (1.12 MHz), µrad (control 47): on the device lane 7
 * at 1.12 MHz is "later" by ≈ 0.2 sample than at 21.9 MHz (f2_lanes after K3; not the estimator, not the band: the tone amplitude ratio
 * per lane is the same ±0.7 %) — a phase, not a sampling time. g_off_c — generator shift relative to the frame mark, 1/100 sample (the device
 * has its own and it changes when the waveform is loaded), t2_gain_m — gain of the measuring tone through the generator filter, ‰ (device: 0.39);
 * control 48. */
static int lf_urad[8], g_off_c, t2_gain_m = 1000;
static u8 cstuck;
static double lane_dt(u32 lane, double fs)       /* lane sampling time shift, ADC samples */
{
	return ((double)cskew_ps[lane & 7] + ((int)creal[lane & 7] - (int)cpos0[lane & 7]) * (double)cstep_ps) * 1e-12 * fs;
}
static int line_eff(u32 lane) { return (int)lline[lane] + ((int)creal[lane] - (int)cpos0[lane]); }
static double sine_amp = 52.0;                              /* sine amplitude, codes per 100 mV/div (52 — from the F1 calculation, probe 1X) */   /* F1-S return 1: generator waveform (mcb_gen) */
int ms5351_set_clk1(u32 hz) { if (hz < 2500u || hz > 125000000u) return -1; clk1_hz = hz; clk1_sets++; return 0; }
u32 ms5351_clk1(void) { return clk1_hz; }
/* ---- pin trace for RTL (C1_PIN_TRACE) ---- */
static FILE *tr;
static u32 rd_addr;
static const char *tr_path;
static u64 tr_t0, tr_last, clk_lock_ns = 5000000ull, rd_rise_ns, btn_arm_ns;
static int rd_pend;
static int64_t tr_off;
static u64 tr_gap_max;
static int tr_rd_seen;
static u32 tr_pins[7], tr_have;
static u64 tr_now(void) { return (u64)((int64_t)(now_ns - tr_t0) + tr_off); }
/* trace time: model time + accumulated shift — spreading simultaneous events (gap) does not eat pauses; pauses longer than
 * C1_TRACE_GAP_MAX (0.3 s waits "0x01 test", "Power off") are compressed to it — pins do not change during a pause, no exchange */
static FILE *tra;
static u64 tr_t(u64 gap)
{
	u64 t = tr_now();
	if (tr_have && tr_gap_max && t > tr_last + tr_gap_max) {
		if (tra)
			fprintf(tra, "# squeezed %llu %llu\n", (unsigned long long)tr_last, (unsigned long long)(t - tr_last));
		tr_off -= (int64_t)(t - tr_last - tr_gap_max);
		t = tr_last + tr_gap_max;
	}
	if (tr_have && t < tr_last + gap) {
		tr_off += (int64_t)(tr_last + gap - t);
		t = tr_last + gap;
	}
	tr_last = t;
	return t;
}
static u8 lane_order[8] = { 0, 4, 1, 5, 2, 6, 3, 7 };    /* model: lane order of the build (A6 0x0108…, read-only) */
/* F2-T: ADC lane zeros and gains by lane NUMBER (as on the device: a property of the lane, not of the place) — in the lane stream 0x0A01 and in the FAST frame
 * (place n mod 8 → lane lane_order): y = 128 + (x − 128)·(1 + ln_gppm/10⁶) + ln_off/16 (control 46); after loading 0 and 0.
 * FAST comparator thresholds per place (fst_trig.v, S1 B5, Ch-019): 0x0460 + 2s — +0 threshold, +1 bit 0 "256"; s = 0…7 "above" of place s,
 * 8…15 "below" of place s − 8; after loading "above" 256, "below" 0. The design does not correct the frame (correction is on the PC). */
static int ln_off16[8], ln_gppm[8], ln_drift16, ln_drift_bus = -1; static u32 ln_dn;   /* lane zero drift: 1/16 code per frame (CTL 48) */
static u16 f_th[16] = { 256, 256, 256, 256, 256, 256, 256, 256 };
static double ln_err(double y, u32 lane) { return 128.0 + (y - 128.0) * (1.0 + ln_gppm[lane & 7] * 1e-6) + ln_off16[lane & 7] / 16.0; }

/* ---- clock chip at the level of ms5351.c functions (S1 A6, A10) ---- */
/* F1.1-B (F1 analysis): "lock chatter" — after the first start the lock is lost jit_n more times for jit_ns and returns
 * after jit_ns (every return is a new start, 0x0041 + 1; on the device: three starts per clock change); with jit_garble, while
 * the clocks are not locked, exchange with 0x0001/0x006C is broken (A2.3): 0x0001 returns 0x07 and bytes of another parse, 0x006C — 0x00
 * (like `last_id` = 07 a5 a5 5a … on the device). Control 18; off by default — behaviour as before. */
static u32 jit_n, jit_left, jit_garble, cut_after_clk, cut_n, cut_cur;   /* cut_*: control 19 — the next N identifications after a clock change are broken */
static u64 jit_ns, jit_drop;
static void clk_tick(void)
{
	for (;;) {
		if (clk_pending && now_ns >= clk_ready) {
			clk_pending = 0;
			launches++;                             /* common start of the lane clocks done (A4.3 bit 1, 0x0041) */
			if (jit_left) {
				jit_left--;
				jit_drop = clk_ready + jit_ns;
			}
			continue;
		}
		if (!clk_pending && jit_drop && now_ns >= jit_drop) {
			clk_pending = 1;                        /* the lock is lost again */
			clk_ready = jit_drop + jit_ns;
			jit_drop = 0;
			continue;
		}
		break;
	}
}
static u32 safe95_m, plan_m;   /* plan_m: CLK0 — the reachable plan frequency, as on the device (95 MHz → 94 999 997 Hz) */
static int clocks_ok(void) { clk_tick(); return design == D_FAMILY && !clk_pending && !clk_never; }
static int xchg_cut(void) { clk_tick(); return cut_cur || (jit_garble && (clk_pending || clk_never)); }
int ms5351_set_clk0(u32 hz)
{
	if (hz < 80000000u || hz > 100000000u)
		return -1;
	clk_sets++;
	if ((regs[0x0A00] & 1) || hz > (u32)caps[3] * 1000000u)
		clk_bad++;                                  /* safety rule 10, S1 A6: only without output and not above 0x0033 */
	clk_hz = safe95_m ? 95000000u : hz;
	if (plan_m && clk_hz == 95000000u)
		clk_hz = 94999997u;                         /* F1.4-L: like the device MS5351M at 950 MSa/s */
	clk_pending = !clk_never;
	if (tr) {
		fprintf(tr, "C %llu %u\n", (unsigned long long)tr_t(10), hz);
		now_ns += 3000u;                            /* for the RTL bench: the clock was lost and a new one came (MS5351M replacement) */
	}
	clk_ready = now_ns + clk_lock_ns;               /* model: clock lock (default 5 ms; C1_CLK_LOCK_NS) */
	jit_left = jit_n;
	jit_drop = 0;
	cut_n = cut_after_clk;
	cut_after_clk = 0;
	return safe95_m ? -3 : 0;
}
u32 ms5351_clk0(void) { return clk_hz; }
u32 ms5351_nacks(void) { return 0; }
int ms5351_clk0_failed(void) { return 0; }
static void after_load(void)                        /* S1 A11 */
{
	static const u16 pwm[4] = { 1400, 1400, 2600, 3600 };
	memset(regs, 0, sizeof regs);
	regs[0x0101] = 2;                               /* duty cycle 3/5 */
	memcpy(cpos, cpos0, 8);                         /* F2-O: lane clocks after loading — CLK_DLY of the build (S1: "from the build") */
	memcpy(creal, cpos0, 8);
	regs[0x0308] = 1;
	regs[0x0309] = 1;
	for (int i = 0; i < 4; i++) {
		regs[0x0310 + 2 * i] = (u8)pwm[i];
		regs[0x0311 + 2 * i] = (u8)(pwm[i] >> 8);
	}
	regs[0x0A30] = (u8)6250;
	regs[0x0A31] = (u8)(6250 >> 8);
	regs[0x0A2E] = (u8)1000;                        /* F2-I (Ch-016, V-2): request limit after loading — 1 000 × 65 536 SCLK cycles */
	regs[0x0A2F] = (u8)(1000 >> 8);
	for (int i = 0; i < 8; i++) {
		regs[0x0108 + i] = lane_order[i];
		f_th[i] = 256;                              /* F2-T: place thresholds after the design is loaded */
		f_th[8 + i] = 0;
	}
	launches = 1;
	clk_pending = 0;
	gen_last = gen_got_last = gen_loaded = 0;
}
#define WLOG_N 32768u                          /* F1.4-E: applying the calibration after TB_SET adds writes (was 4096) */
static struct { u16 a; u8 v; } wlog[WLOG_N];
static u8 sig[8];

static int btn_armed(void)          /* Pwr-3 (C1_BTN_ARM_NS, only with the trace): button released ≥ 2^19 cycles — arm (bit 1 of byte 6) */
{
	return btn_arm_ns && !lock && tr_now() >= btn_arm_ns;    /* trace time = RTL time */
}
static void mk_sig(void)
{
	u8 x = 0;
	sig[0] = 'S'; sig[1] = '9'; sig[2] = (u8)mapv; sig[3] = (u8)(build >> 8); sig[4] = (u8)build; sig[5] = 0;
	sig[6] = (u8)(lock ? 4 : 0) | (u8)(charge ? 0x10 : 0) | (u8)(btn_armed() ? 2 : 0);
	for (int i = 0; i < 7; i++)
		x ^= sig[i];
	sig[7] = x;
}
static void mk_caps(void)
{
	u8 x = 0;
	for (int i = 0; i < 15; i++)
		x ^= caps[i];
	caps[15] = x;
}
static int port(u32 a) { return a == 0x0001 || a == 0x0024 || a == 0x006C || a == 0x0103 || a == 0x0104; }

/* ---- F2 (processor side): model of the FAST-specific part (S1 B3, B3a modes 1–5, B4, B5 edge, A8.4), when caps[1] = 2.
 * Rules — as the reference tools/f2/ref_blk.py (Model): event — the first word x ≥ A + pre with an edge (comparator with hysteresis
 * over samples in time order, the first edge of a word — sample number); "auto" — word A + pre + wait, if there was no edge before it
 * (inclusive) (flag 2); manual start 0x0438 — event in the current word, not earlier than A + pre (flag 1); A — arm word
 * + 3 (ARM_LAT); a segment is ready at word max(x + post, x + 6) + 2; frame — input words [x − pre, x + post].
 * What the reference lacks and the model chose (does not affect cross-check accuracy — the PC checks the frame against itself): the input signal —
 * a sine (control 38: kind 0 sine / 1 constant, amplitude in codes per 100 mV/div — scaled by CH1 V/div 0x0300, like the
 * stream sine; noise, period in 1/1000 sample); comparator state — from
 * 64 words before A + pre; time — count of input words from now_ns at clock clk_hz (95 MHz if not set) × 10 / 16.
 * Fault for the parse test (control 39): 1 — byte 12 of the emitted header corrupted (row 0x0640 intact).
 * F2-I (Ch-016): V-2 — a request (0x0A20 bit 0) waits for a segment write no longer than the limit 0x0A2E/2F × 65 536 SCLK cycles from the
 * request write; when it expires — withdrawn, 0x0A26 bit 2, nothing on the bus; 0x0A20 read bit 1 — the request is waiting. V-1 (event skips on re-arm
 * 0x0601) the model does not track, 0x0650 reads 0.
 * F2-R (Ch-017): re-arm after upload (0x0601 bit 0; upload on a request or without, 0x0A2B bit 0); mode 6 — 0x0654/55: a write —
 * N and the remainder (F2-R2: counted from this point, 0 — no limit right away), arm by command — remainder = N, a written frame — remainder − 1, after the N-th — series ready and bit 4 of 0x0610, no re-arm;
 * mode 7 — events in one chain (e_*): own edge (first in a word) or manual start, after an event in word w the next one — no earlier than
 * w + max(H + 1, 12) (H = 0x0430…0x0433; 0 — w + 1); 0x0440…0x044F — event count and the last event (snapshots on reading 0x0440,
 * 0x0448). The model scans samples lazily: from arming (A + pre − 64) and on reading 0x0440/0x0448 — no farther than E_CAPW words back;
 * a write to 0x0400 or 0x0430…0x0433 starts the scan from the current word (F2-R2: a write to 0x0430…33 cancels the hold-off — the same in the design). A skipped stretch is not counted in 0x0440 (on the device it is):
 * scenarios count by the difference of two reads made back to back (no farther than E_CAPW words). */
static int fs_wx[8];     /* Sh4: extra whole words of a place in the FAST FRAME of a lane (control 67) — the lane stream does not see them (the word is assembled wrongly) */
static u32 fs_follow;   /* Sh4: 1 — the FAST signal = the stream generator sine: the same frequency and lane word (lane_w, bit 0x0130 acts on the word — as in FAST) */
static u32 fs_kind, fs_amp = 100, fs_noise = 2, fs_per_m = 1000370, ff_fault;
static u32 ev_stuck;   /* F2-T4: this many next reads of 0x0400 show bit 0 = 1 (readback failure — event restore test) */
static int fs_loff[8];   /* F2-R4: ADC lane offset (sample n — lane n mod 8), codes; on the device the lane zero spread is 14–20 codes */
static u64 fA, fx, fscan, fcount;
static u32 f_nrem; static int f_ncnt, f_cstop, f_unl;              /* F2-R: mode 6, frame uploaded */
static u64 e_w, e_nok, e_fpw, e_last, e_last_s; static u32 e_cnt, e_cnt_s; static int e_st, e_fp, e_lfo, e_lfo_s;
#define E_CAPW 400000ull
static u64 f_was_up;   /* 0x0A26 bit 1 "an upload happened": since the design was loaded, arming does not clear it (S1 B4 "sim."; scope9/blk/frm_csi.v:56; fst_frm.v `was`) */
static int f_armed, f_have, f_done, f_stopped, f_fa, f_fo, f_sst, f_scan_on, f_auto;
static u32 f_idx, f_pre, f_post, f_aw, f_no, f_upl, f_given, f_pads;
static u64 f_req_ns;                        /* F2-I: request write time */
static int f_rov;                           /* F2-I: 0x0A26 bit 2 — request withdrawn by the limit */
static u8 swap_pend[4];                        /* P-8 B1 return: [0] = 1 — change the design at the next wdog_feed */
static void swap_on_feed(void)
{
	if (swap_pend[0]) {
		swap_pend[0] = 0;
		design = swap_pend[1];
		build = swap_pend[2] | (u32)swap_pend[3] << 8;
	}
}
static int fast_design(void) { return design == D_FAMILY && caps[1] == 2; }
static u64 f_now(void) { return now_ns * ((clk_hz ? clk_hz : 95000000u) / 100000u) / 16000u; }   /* input words */
static u32 r16m(u32 a) { return regs[a] | (u32)regs[a + 1] << 8; }
static u64 f_lim_ns(void)                   /* F2-I: request limit, ns: unit 65 536 SCLK cycles, SCLK = clock × 10 / 16 */
{
	return (u64)r16m(0x0A2E) * 65536ull * 16000ull / ((clk_hz ? clk_hz : 95000000u) / 100000u);
}
static void f_req_expire(void)              /* F2-I: a request that did not start uploading within the limit is withdrawn */
{
	if ((regs[0x0A20] & 1) && now_ns > f_req_ns + f_lim_ns()) {
		regs[0x0A20] &= (u8)~1u;
		f_rov = 1;
	}
}
static double f_amp(void)                   /* sine span at CH1 V/div (0x0300): fs_amp — at 100 mV/div (index 7), like sine_amp */
{
	return (regs[0x0900] & 1) ? fs_amp * 100.0 / vdiv_mv[regs[0x0300] % 12] : 0.0;   /* generator output off — no sine */
}
static u8 fsig(u64 n)
{
	u32 h = (u32)n * 2654435761u ^ (u32)(n >> 32) * 40503u;
	int nz;
	double y;
	h ^= h >> 15; h *= 2246822519u; h ^= h >> 13;
	nz = fs_noise ? (int)(h % (2 * fs_noise + 1)) - (int)fs_noise : 0;
	{
		u32 ln = lane_order[n & 7];
		double t = (double)(n % 100000000ull) + lane_dt(ln, (clk_hz ? clk_hz : 95000000u) * 10.0), w1 = 2.0 * M_PI * 1000.0 / fs_per_m;
		if (fs_kind == 1)
			y = 120.0;
		else if (fs_kind == 2)                   /* F2-O3: form K3 — tone 1 (period fs_per_m) and the measuring tone ×449/23, shares 1000/2000 of 3000 */
			y = 128.0 + f_amp() / 3.0 * sin(w1 * t + lf_urad[ln] * 1e-6) +
			    f_amp() * 2.0 / 3.0 * t2_gain_m / 1000.0 * sin(w1 * (double)C1_SINE3_K2 / C1_SINE3_K1 * t);
		else {
			if (fs_follow && clk1_hz) {
				u32 ri = clk_hz && clk_hz < 92500000u ? 0u : clk_hz && clk_hz < 97500000u ? 1u : 2u;
				w1 = 2.0 * M_PI * (clk1_hz * 23.0 / 2048.0) / ((clk_hz ? clk_hz : 95000000u) * 10.0);
				t += 8.0 * (lane_w[ln][ri] + (regs[0x0130] >> ln & 1) + fs_wx[ln]);
			}
			y = 128.0 + f_amp() * sin(w1 * t + lf_urad[ln] * 1e-6);
		}
		y = ln_err(y, ln);                      /* F2-T: lane zeros and gains (lane of place n mod 8) */
	}
	y += nz + fs_loff[n & 7];   /* F2-R4: lane zero offset (place in time n mod 8, as measured on the device) */
	return (u8)(y < 0 ? 0 : y > 255 ? 255 : lround(y));
}
static int f_trig_ok(void)
{
	return (regs[0x0400] & 1) && !((regs[0x0400] >> 4) & 3) && regs[0x0410] == 0 && !(regs[0x0411] & 0x20);
}
static int f_edges_possible(void)          /* with this signal an edge happens at all (otherwise do not scan the words) */
{
	int a = f_amp() > 200 ? 200 : (int)f_amp() + 1, m = 0;
	for (int q = 0; q < 8; q++)
		m = abs(fs_loff[q]) > m ? abs(fs_loff[q]) : m;
	a += m;
	int lo = fs_kind == 1 ? 120 - (int)fs_noise : 128 - a - (int)fs_noise - 1;
	int hi = fs_kind == 1 ? 120 + (int)fs_noise : 128 + a + (int)fs_noise + 1;
	int lvl = 256, lw = 0;                  /* F2-T: place thresholds — the lowest "above" and the highest "below" */
	for (int q = 0; q < 8; q++) {
		lvl = f_th[q] < lvl ? f_th[q] : lvl;
		lw = f_th[8 + q] > lw ? f_th[8 + q] : lw;
	}
	return lvl < 256 && hi >= lvl && lo < lw;
}
static int f_st(u8 v, u32 p, int prev)      /* F2-T: comparator of place p (trig_cmpp.v) */
{
	return f_th[p] < 256 && v >= f_th[p] ? 1 : f_th[8 + p] >= 256 || v < f_th[8 + p] ? 0 : prev;
}
static void f_set(u64 x, u32 idx, int fa, int fo)
{
	fx = x; f_idx = idx; f_fa = fa; f_fo = fo; f_have = 1;
}
/* ---- F2-R: events in one chain (mode 7) */
static u32 e_hold(void) { return regs[0x0430] | (u32)regs[0x0431] << 8 | (u32)regs[0x0432] << 16 | (u32)regs[0x0433] << 24; }
static void e_jump(u64 w)                   /* scan — from word w: comparator state from the sample, no hold-off */
{
	e_w = w;
	e_st = f_th[0] < 256 && fsig(w * 16) >= f_th[0];
	e_nok = 0;
}
static void e_event(u64 w, u32 idx, int fo)
{
	u32 h = e_hold();
	e_cnt++;
	e_last = w * 16 + idx;
	e_lfo = fo;
	e_nok = w + (h ? (h + 1 > 12 ? (u64)h + 1 : 12) : 1);
	if (f_armed && !f_have && w >= fA + f_pre && (!f_auto || w <= fA + f_pre + f_aw))
		f_set(w, idx, 0, fo);
}
static void e_advance(u64 to)               /* words [e_w, to): own edge (first in a word) or manual start, with hold-off */
{
	int trig = f_trig_ok() && f_edges_possible();
	int esel = (regs[0x0411] >> 1) & 3;

	while (e_w < to) {
		int own = 0;
		u32 idx = 0;
		if (!trig) {                        /* no edges: only manual start */
			u64 k = e_fpw > e_nok ? e_fpw : e_nok;
			if (k < e_w)
				k = e_w;
			if (e_fp && k < to) {
				e_fp = 0;
				e_event(k, 0, 1);
				e_w = k + 1;
				continue;
			}
			e_w = to;
			break;
		}
		for (u32 i = 0; i < 16; i++) {
			u8 v = fsig(e_w * 16 + i);
			int st = f_st(v, i & 7, e_st);
			int e = esel == 0 ? (st && !e_st) : esel == 1 ? (!st && e_st) : (st != e_st);
			e_st = st;
			if (e && !own) {
				own = 1;
				idx = i;
			}
		}
		if (e_w >= e_nok) {
			if (own)
				e_event(e_w, idx, 0);
			else if (e_fp && e_w >= e_fpw) {
				e_fp = 0;
				e_event(e_w, 0, 1);
			}
		}
		e_w++;
	}
}
static void e_upto(u64 to, u64 from)        /* advance up to word to; start no earlier than from (the skipped part does not count) */
{
	if (e_w < from)
		e_jump(from);
	e_advance(to);
}
static void f_arm(int cmd)                  /* arm by command (0x0600 bit 0) or re-arm after upload (0x0601 bit 0) */
{
	fA = f_now() + (cmd ? 3 : 2);
	f_pre = r16m(0x0606); f_post = r16m(0x0608);
	f_aw = regs[0x060C] | (u32)regs[0x060D] << 8 | (u32)regs[0x060E] << 16 | (u32)regs[0x060F] << 24;
	if (cmd) {
		f_auto = (regs[0x0600] >> 1) & 1;
		f_nrem = r16m(0x0654);
		f_ncnt = f_nrem != 0;
		f_cstop = 0;
	}
	f_armed = 1; f_have = f_done = f_stopped = f_unl = 0; f_upl = 0;   /* 0x0A26 bit 1 is not cleared by arming (F2-K) */
	f_scan_on = 1;
}
static void f_update(void)                 /* advance the design to the current word */
{
	u64 w = f_now(), to;

	if (!f_armed)
		return;
	if (!f_have && f_scan_on) {
		to = w > 5 ? w - 5 : 0;                                         /* trigger writes go with delay TLAT = 6 */
		if (f_auto && to > fA + f_pre + f_aw + 1)
			to = fA + f_pre + f_aw + 1;
		e_upto(to, fA + f_pre > 64 ? fA + f_pre - 64 : 0);
	}
	if (!f_have && f_auto && w >= fA + f_pre + f_aw + 6)
		f_set(fA + f_pre + f_aw, 0, 1, 0);
	if (f_have && !f_done && w >= fx + (f_post > 6 ? f_post : 6) + 2) {
		f_done = 1;
		f_no = (u32)(fcount++ & 0xFFFF);
		if (f_ncnt && !--f_nrem) {                                     /* F2-R, mode 6: the N-th frame */
			f_cstop = 1;
			f_ncnt = 0;
		}
	}
}
static void f_hdr(u8 *b)
{
	u64 ts = (fx - f_pre) & 0xFFFFFFFFFFull;
	u8 x = 0;
	b[0] = 0x46; b[1] = 0x23; b[2] = 0x13; b[3] = (u8)((f_fa ? 4 : 0) | (f_fo ? 2 : 0));
	b[4] = (u8)f_no; b[5] = (u8)(f_no >> 8);
	for (int i = 0; i < 5; i++)
		b[6 + i] = (u8)(ts >> (8 * i));
	b[11] = (u8)f_idx; b[12] = (u8)f_pre; b[13] = (u8)(f_pre >> 8); b[14] = 0;
	for (int i = 0; i < 15; i++)
		x ^= b[i];
	b[15] = x;
}
static int fast_read(u32 a, u8 *v)          /* → 1 if the address is in the FAST-specific part */
{
	u8 h[16];
	if (!fast_design() || !((a >= 0x0400 && a <= 0x06FF) || (a >= 0x0A20 && a <= 0x0A2F)))
		return 0;
	if (a == 0x0400 && ev_stuck) {
		ev_stuck--;
		*v = (u8)(regs[a] | 1);
		return 1;
	}
	f_update();
	f_req_expire();
	if (a >= 0x0460 && a <= 0x047F) {           /* F2-T: place thresholds — what was written */
		u32 k = (a - 0x0460) >> 1;
		*v = a & 1 ? (u8)(f_th[k] >> 8 & 1) : (u8)f_th[k];
		return 1;
	}
	switch (a) {
	case 0x0610: *v = (u8)((f_armed && !f_done ? 1 : 0) | (f_done ? 2 : 0) | (f_have && !f_fa && !f_fo ? 4 : 0) | (f_stopped || f_cstop ? 0x10 : 0)); return 1;
	case 0x0654: *v = (u8)f_nrem; return 1;
	case 0x0655: *v = (u8)(f_nrem >> 8); return 1;
	case 0x0440: case 0x0448: {                 /* F2-R: snapshot of the event count / last event (writes — with a 6-word delay) */
		u64 w = f_now(), to = w > 5 ? w - 5 : 0;
		e_upto(to, to > E_CAPW ? to - E_CAPW : 0);
		if (a == 0x0440)
			e_cnt_s = e_cnt;
		else {
			e_last_s = e_last;
			e_lfo_s = e_lfo;
		}
		*v = a == 0x0440 ? (u8)e_cnt_s : 0;
		return 1;
	}
	case 0x0441: case 0x0442: case 0x0443: *v = (u8)(e_cnt_s >> (8 * (a - 0x0440))); return 1;
	case 0x0449: case 0x044A: case 0x044B: case 0x044C: case 0x044D: case 0x044E:
		*v = (u8)(e_last_s >> (8 * (a - 0x0449))); return 1;
	case 0x044F: *v = (u8)((regs[0x0410] == 0 && !((regs[0x0400] >> 4) & 3) && !(regs[0x0411] & 0x20) ? 0 : 0x80) | (e_lfo_s ? 2 : 0)); return 1;
	case 0x0450: *v = 5; return 1;                 /* F2-T: bit 2 — per-place thresholds */
	case 0x0612: *v = (u8)f_done; return 1;
	case 0x0618: *v = (u8)3072; return 1;
	case 0x0619: *v = (u8)(3072 >> 8); return 1;
	case 0x061A: *v = 1; return 1;
	case 0x0652: *v = 8; return 1;
	case 0x0A20: *v = (u8)(regs[0x0A20] & 1 ? 2 : 0); return 1;
	case 0x0A26: *v = (u8)((f_rov ? 4 : 0) | (f_was_up ? 2 : 0)); return 1;
	case 0x0A27: *v = (u8)f_given; return 1;
	case 0x0A28: *v = (u8)(f_given >> 8); return 1;
	case 0x0A29: *v = (u8)f_pads; return 1;
	case 0x0A2A: *v = (u8)(f_pads >> 8); return 1;
	case 0x0A2C: *v = (u8)f_upl; return 1;
	case 0x0A2D: *v = (u8)(f_upl >> 8); return 1;
	}
	if (a >= 0x0640 && a <= 0x064F) {
		memset(h, 0, sizeof h);
		if (f_done && !regs[0x0620])
			f_hdr(h);
		*v = h[a - 0x0640];
		return 1;
	}
	if (a == 0x0438 || (a >= 0x0440 && a <= 0x045F) || (a >= 0x0611 && a <= 0x063F) || (a >= 0x0650 && a <= 0x06FF))
		*v = 0;
	else
		*v = regs[a];
	return 1;
}
static void fast_write(u32 a, u8 v)
{
	if (!fast_design())
		return;
	f_update();
	f_req_expire();
	if (a == 0x0A20) {                          /* F2-I: request — with its write time */
		if (v & 1) {
			regs[a] = 1;
			f_req_ns = now_ns;
			f_rov = 0;
		}
		return;
	}
	if (a == 0x0438) {                          /* the start waits from word − 3 (an armed design — no earlier than A + pre, as before) */
		u64 w = f_now(), k = w > 3 ? w - 3 : 0;
		if (f_armed && !f_have && k < fA + f_pre)
			k = fA + f_pre;
		if (!e_fp || k < e_fpw)
			e_fpw = k;
		e_fp = 1;
		f_update();
		return;
	}
	if (a >= 0x0460 && a <= 0x047F) {           /* F2-T: place thresholds */
		u32 k = (a - 0x0460) >> 1;
		f_th[k] = a & 1 ? (u16)((f_th[k] & 0xFF) | (v & 1) << 8) : (u16)((f_th[k] & 0x100) | v);
		e_jump(f_now());
		return;
	}
	if (a == 0x0400 || (a >= 0x0430 && a <= 0x0433) || a == 0x0410 || a == 0x0411 || a == 0x0414 || a == 0x0416) {
		regs[a] = v;                            /* F2-R: event setup changed — scan from the current word */
		e_jump(f_now());
		return;
	}
	if (a == 0x0654 || a == 0x0655) {           /* F2-R, mode 6: a write also sets the remainder; F2-R2: counting — only with N ≠ 0 */
		f_update();
		regs[a] = v;
		f_nrem = r16m(0x0654);
		f_ncnt = f_nrem != 0;
		return;
	}
	if (a == 0x0600) {
		regs[a] = v & 2;
		if (v & 1)
			f_arm(1);
		if ((v & 4) && f_armed && !f_done) {
			f_armed = 0; f_stopped = 1;
		}
		return;
	}
	regs[a] = v;
}
/* Upload (B4): request, segment ready, PE1 = 1, output enabled with source "frame" → header, L words, padding. */
static int fast_unload(u8 *b, u32 len)
{
	u32 L, i;
	f_update();
	if (!((regs[0x0A20] & 1) || (regs[0x0A2B] & 1)) || !f_done || f_unl)
		return -1;
	L = f_pre + f_post + 1;
	if (16u * (L + 1) > len)
		return -1;
	f_hdr(b);
	for (i = 0; i < 16u * L; i++)
		b[16 + i] = fsig((fx - f_pre) * 16 + i);
	memset(b + 16 * (L + 1), 0, len - 16 * (L + 1));
	if (ff_fault == 1)
		b[12] ^= 0x01;
	regs[0x0A20] = 0;
	f_given = L;
	f_pads = len / 16 - 1 - L;
	f_upl++;
	f_was_up = 1;
	f_unl = 1;
	if ((regs[0x0601] & 1) && !f_cstop) {       /* F2-R: re-arm after upload (not after the N-th frame of mode 6) */
		u32 upl = f_upl;
		f_arm(0);
		f_upl = upl;
	}
	return 0;
}

static u8 fam_read(u32 a)
{
	u8 fv;
	if (fast_read(a, &fv))                          /* F2: FAST-specific part */
		return fv;
	switch (a) {
	case 0x0000: return (u8)mapv;
	case 0x0001:
		if (!id_n) {                                /* start of identification (port byte count reset by an address byte) */
			cut_cur = cut_n != 0;
			if (cut_n)
				cut_n--;
		}
		if (xchg_cut())                             /* F1.1-B: broken exchange (A2.3) — first byte 0x07, then as another parse */
			return id_n++ ? ((id_n & 2) ? 0xA5 : 0x5A) : 0x07;
		return (id_n++ & 2) ? 0x5A : 0xA5;
	case 0x0002: return (u8)(charge & 1);
	case 0x0010: return (u8)build;
	case 0x0011: return (u8)(build >> 8);
	case 0x0018: return 0x28;
	case 0x0019: return 0x11;
	case 0x001A: return 0x26;
	case 0x001B: return 0x20;
	case 0x0024: return last24;
	case 0x0025: cnt24_hi = cnt24 >> 8; return (u8)cnt24;
	case 0x0026: return (u8)cnt24_hi;
	case 0x0040: {                                  /* A4.3 from the model state (No. 152 item 1) */
		int ok = clocks_ok();
		return (u8)((ok ? 3 : 0) | (regs[0x0A00] & 1 ? 4 : 0) | (btn_armed() ? 0x10 : 0) | (lock ? 0x20 : 0) | (charge & 1 ? 0x40 : 0));
	}
	case 0x0041: clk_tick(); return (u8)(launches & 0x0F);
	case 0x0901: return (u8)((regs[0x0900] & 1) | (gen_loaded ? 2 : 0));   /* output; waveform loaded (F1-S return 1: like mcb_gen) */
	case 0x0B01: mk_sig(); return sig[6];           /* Pwr-7: like byte 6 of the signature (No. 152 item 2) */
	case 0x0B03: return (u8)(charge & 1);           /* inputs {171, 170, 42, 5}: the model has only pin 5 */
	case 0x006C:
		if (xchg_cut()) {
			sig_n++;
			return 0;
		}
		mk_sig();
		return sig[sig_n++ & 7];
	case 0x0A02: return (u8)lines;
	case 0x0A03: return (u8)(lines >> 8);
	case 0x0A32: frames_hi = frames >> 8; return (u8)frames;
	case 0x0A33: return (u8)frames_hi;
	case 0x0106: return 0;
	case 0x0120: return (u8)pclk;
	case 0x0118: case 0x0119: case 0x011A: case 0x011B: case 0x011C: case 0x011D: case 0x011E: case 0x011F:
		return cpos[a - 0x0118];                    /* F2-O: lane clock line position */
	case 0x0110: case 0x0111: case 0x0112: case 0x0113: case 0x0114: case 0x0115: case 0x0116: case 0x0117:
		return lpos[a - 0x0110];                    /* F1.3-A: lane line position */
	}
	if (a >= 0x0030 && a <= 0x003F)
		return caps[a - 0x30];
	if ((a >= 0x0020 && a <= 0x0023) || a == 0x0A00 || a == 0x0A07 || a == 0x0A30 || a == 0x0A31 || (a >= 0x0100 && a <= 0x0102) ||
	    a == 0x0107 || a == 0x0130 || (a >= 0x0108 && a <= 0x010F) || (a >= 0x0300 && a <= 0x0317) ||
	    a == 0x0900)
		return regs[a];
	return 0;                                       /* no register — 0x00 (S1 A2.4) */
}

/* P-8 B1: an input relay write is allowed per S1 A7 (values) and A4.2 (CH2 — with 0x0034 bit 5). Otherwise — a "foreign write". */
static int ana_relay_ok(u32 a, u8 v)
{
	u32 ch2 = (caps[4] & 0x20) != 0;
	if (a == 0x0300 || (a == 0x0304 && ch2))
		return v <= 11;
	if (a == 0x0301 || (a == 0x0305 && ch2))
		return v <= 2;
	if (a == 0x0302 || (a == 0x0306 && ch2))
		return v <= 1;
	return 0;
}

static void fam_write(u32 a, u8 v)
{
	if (a >= 0x1000 && a <= 0x1FFF) {               /* waveform (A9): a sample is applied on the high byte; "loaded" — on the sample at the last address */
		u32 i = ((a - 0x1000) >> 1) & (C1_SINE_N - 1);
		form_wr++;
		form_ram[i] = (a & 1) ? (u16)((form_ram[i] & 0xFF) | v << 8) : (u16)((form_ram[i] & 0xFF00) | v);
		if ((a & 1) && gen_got_last && ((a - 0x1000) >> 1) == gen_last) {
			gen_loaded = 1;
			gen_kind = !memcmp(form_ram, c1_sine3, sizeof form_ram) ? 3u : 1u;
		}
		return;
	}
	if (ana_relay_ok(a, v)) {   /* S1 A7: relays V/div (0…11), bandwidth (0…2), coupling (0/1); CH2 — with 0x0034 bit 5. Safety rule 11 — no more than 5 times/s on the device */
		if (relay_n && now_ns - relay_ns < 200000000ull)
			relay_bad++;
		relay_n++;
		relay_ns = now_ns;
		regs[a] = v;
		return;
	}
	if ((a == 0x0312 || a == 0x0313) && (caps[4] & 0x20)) {   /* CH2 position (S1 A7) — only for a design with a second channel */
		regs[a] = v;
		return;
	}
	if ((a == 0x0003 && v != 0x01 && v != 0xA5) || a == 0x006C || (a >= 0x0B00 && a <= 0x0BFF) || (a >= 0x0300 && a <= 0x03FF && a != 0x0310 && a != 0x0311) ||
	    (a >= 0x0900 && a <= 0x09FF && !(a == 0x0900 && v <= 1) && a != 0x0902 && a != 0x0903))   /* 0x0902/03, waveform — GEN_SINE */
		family_bad_wr++;                            /* the app does not write here except through the power procedure (S1 A5; c1_writable) */
	if (fast_design() && ((a >= 0x0400 && a <= 0x06FF) || (a >= 0x0A20 && a <= 0x0A2F))) {
		fast_write(a, v);                           /* F2: FAST-specific part */
		return;
	}
	switch (a) {
	case 0x0003:
		if (v == 0xA5)
			off_req = 1;
		else if (v == 0x01)
			w0003_01++;                             /* F1 step (5): 0x01 does not power off (Pwr-5) */
		return;
	case 0x0900: gen_wr++; regs[a] = v & 1; return;
	case 0x0902: regs[a] = v; return;
	case 0x0903: regs[a] = v; gen_last = (regs[0x0902] | (u32)v << 8) & 0x7FF; gen_got_last = 1; gen_loaded = 0; return;
	case 0x006C: lock = v & 1; return;
	case 0x0024: last24 = v; cnt24++; return;
	case 0x0025: cnt24 = 0; return;
	case 0x0A00:
		if ((v & 1) && !(regs[a] & 1))
			frames = 0;                             /* "frames since output enabled" (A8.3 0x0A32) */
		regs[a] = v;
		return;
	case 0x0A02: lines_lo = v; return;
	case 0x0A03: lines = (lines_lo | (u32)v << 8) & 0x1fff; return;   /* on the high byte (A2.2, A8.3) */
	case 0x0103: {                                  /* F1.3-A: lane data line step {bit 7 — later; bits 2…0 — lane} */
		u32 l = v & 7;
		lport_wr++;
		if (lstuck == 2)
			return;
		if (v & 0x80) {
			if (lpos[l] < 127) {
				lpos[l]++;
				lline[l] = (u8)(lline[l] + ldsign < 0 ? 0 : lline[l] + ldsign > 127 ? 127 : lline[l] + ldsign);
			}
		} else if (lpos[l] && lstuck != 1) {
			lpos[l]--;
			lline[l] = (u8)(lline[l] - ldsign < 0 ? 0 : lline[l] - ldsign > 127 ? 127 : lline[l] - ldsign);
		}
		return;
	}
	case 0x0104:
		if (v & 8) {
			if (v & 0x80) { if (pclk < 127) pclk++; }
			else if (pclk)
				pclk--;
		} else {                                    /* F2-O: lane clock step v & 7 (at the edge 0/127 there is no step — like mcb_rx.v at_edge) */
			u32 l = v & 7;
			int st = !(cstuck >> l & 1);
			if (v & 0x80) {
				if (cpos[l] < 127) {
					cpos[l]++;
					if (st)
						creal[l] = (u8)(creal[l] + csign < 0 ? 0 : creal[l] + csign > 127 ? 127 : creal[l] + csign);
				}
			} else if (cpos[l]) {
				cpos[l]--;
				if (st)
					creal[l] = (u8)(creal[l] - csign < 0 ? 0 : creal[l] - csign > 127 ? 127 : creal[l] - csign);
			}
		}
		return;
	}
	if ((a >= 0x0020 && a <= 0x0023) || a == 0x0310 || a == 0x0311 || a == 0x0A01 || a == 0x0A07 || a == 0x0A30 || a == 0x0A31 || (a >= 0x0100 && a <= 0x0102) || a == 0x0107 ||
	    a == 0x0130)
		regs[a] = v;
}

static u8 rdv = 0xFF;
static u8 bi_blk[512];                          /* F1.4-D: loader block (bootinfo_abi.h): flags +44, length +128, CRC +132 */

/* P-8 B3: design_env.c on the device; here — the loader block (bi_blk, control 25) and substitution of the calibration info (control 70) */
static struct design_env env_ov;                    /* calibration, rx — from control 70 */
static int env_ov_set;                              /* 0 — the calibration file state is taken from the real cal.c (control 74 → c1_cal_boot_load) */
u32 c1_tb_ksps(void);
static u32 get32(const u8 *q);
void c1_design_env_dev(struct design_env *e);      /* the real design_env.c (a copy under another name, see model.py) */
const struct bootinfo *bootinfo(void) { return 0; }   /* the model has no loader block for design_env.c: the image — below from bi_blk, the file — cal.c */
void c1_design_env(struct design_env *e)
{
	u32 uc;
	if (env_ov_set)
		*e = env_ov;
	else
		c1_design_env_dev(e);                       /* P-8-fix N-2: calibration file (cal.c) and rates — by the real device code */
	e->rate_ksps = c1_tb_ksps();
	e->img_loaded = 0;
	if (get32(bi_blk + 4) == 1u && get32(bi_blk + 8) == 512u && proto_crc32(bi_blk + 16, 512u - 16u) == get32(bi_blk + 12) &&
	    (get32(bi_blk + 44) & 1) && get32(bi_blk + 128)) {
		uc = get32(bi_blk + 120);
		e->img_loaded = 1;
		e->img_build = (uc & 0xffffu) ? (uc & 0xffffu) : ((uc >> 24) | ((uc >> 8) & 0xff00u));
		e->img_len = get32(bi_blk + 128);
		e->img_crc = get32(bi_blk + 132);
	}
}

/* ---- external model (C1_EXT_SVC): frame "u8 kind A/W/R/F, u8 byte, u64 time ns" → reply one byte (for R — the byte on D) */
static int ext_out = -1, ext_in = -1;
static u32 ext_n, ext_nmis;
static struct { u16 a; u8 mine, ext; } ext_mis[1024];
static u8 ext_op(u8 op, u8 b)
{
	u8 m[10], r = 0;
	m[0] = op; m[1] = b;
	memcpy(m + 2, &now_ns, 8);
	if (write(ext_out, m, 10) != 10 || read(ext_in, &r, 1) != 1)
		_exit(4);
	ext_n++;
	return r;
}

static void strobe_decode(u32 now)
{
	u8 d = (u8)(now >> 8), ext_r = 0;
	int c = !!(now & 8), w = !!(now & 4);

	strobes++;
	if (design == D_NONE)
		return;
	if (design == D_STOCK) {
		if (c && w) {
			addr = d;                               /* old exchange: the last address byte */
			id_n = 0;
		} else if (w) {
			if (n_wr < WLOG_N) { wlog[n_wr].a = (u16)addr; wlog[n_wr].v = d; }
			n_wr++;
			stock_wr++;
			if (addr == 0x03 && (d & 1))
				off_req = 1;
		} else
			rdv = addr == 0x01 ? (id_n++ < 2 ? 0xA5 : 0x5A) : addr == 0x02 ? (u8)(charge & 1) : 0;
		return;
	}
	if (ext_out >= 0)
		ext_r = ext_op(c && w ? 'A' : w ? 'W' : c ? 'X' : 'R', d);
	tr_rd_seen = !c && !w;
	if (!c && !w) {
		rd_rise_ns = now_ns;
		clk_tick();
		rd_pend = clk_pending;                      /* byte taken during clock lock — do not compare */
	}
	if (c && w) {
		addr = last_cmd ? ((addr << 8) | d) & 0xFFFF : d;
		last_cmd = 1;
		id_n = sig_n = 0;                           /* port byte count — first on any address byte (A2.2) */
	} else if (w) {
		if (addr >= 0x1000 && addr <= 0x1FFF) {       /* generator waveform — not logged in the write log (4 096 bytes), counted in form_wr */
			fam_write(addr, d);
			last_cmd = 0;
			addr = (addr + 1) & 0xFFFF;
			return;
		}
		if (n_wr < WLOG_N) { wlog[n_wr].a = (u16)addr; wlog[n_wr].v = d; }
		n_wr++;
		fam_write(addr, d);
		last_cmd = 0;
		if (!port(addr))
			addr = (addr + 1) & 0xFFFF;
	} else if (!c) {
		rd_addr = addr;
		rdv = fam_read(addr);
		if (ext_out >= 0) {
			if (rdv != ext_r) {
				if (ext_nmis < 1024) { ext_mis[ext_nmis].a = (u16)addr; ext_mis[ext_nmis].mine = rdv; ext_mis[ext_nmis].ext = ext_r; }
				ext_nmis++;
			}
			rdv = ext_r;                            /* on D — the external model's byte */
		}
		last_cmd = 0;
		if (!port(addr))
			addr = (addr + 1) & 0xFFFF;
	}
	/* PE3 = 1, PE2 = 0 — a forbidden combination (A1.1): the design does not respond; the port E test catches this separately */
}

static volatile u32 *page;
static u32 prev;
static void drive(void)              /* the design drives D when PE1 = PE2 = PE3 = 0 and the processor D is an input */
{
	u32 d = page[(PE_DAT & 0xFFF) / 4];
	if (design != D_NONE && page[(PE_CFG1 & 0xFFF) / 4] == 0 && !(d & 0xE))
		page[(PE_DAT & 0xFFF) / 4] = (d & ~0xFF00u) | (u32)rdv << 8;
	else if (design == D_NONE && page[(PE_CFG1 & 0xFFF) / 4] == 0)
		page[(PE_DAT & 0xFFF) / 4] = d | 0xFF00u;   /* no design: nobody drives the lines — FPGA pull-ups (S0 §3.1) */
}
static void on_change(u32 was, u32 now)
{
	if ((was & 2) && !(now & 2)) {
		tr_rd_seen = 0;
		last_cmd = 0;                               /* PE1 falling: a started address is forgotten (A2.1) */
		if (ext_out >= 0 && design == D_FAMILY)
			ext_op('F', 0);
	}
	if ((was & 1) && !(now & 1) && !(now & 2))
		fall_ns = now_ns;
	if (!(was & 1) && (now & 1) && !(now & 2)) {
		if (now_ns - fall_ns < 1000u) {             /* short strobe: only with locked clocks (S1 A10) */
			fast_strobes++;
			if (!clocks_ok())
				fast_bad++;
		}
		strobe_decode(now);
	}
	pe1_prev = now & 2;
}
static void tr_pins_now(u32 *o)
{
	u32 c0 = page[0x890 / 4], c1 = page[0x894 / 4], d = page[(PE_DAT & 0xFFF) / 4], pu = page[0x8AC / 4];
	u32 drv = 0, dd = 0;
	for (int p = 0; p < 4; p++)
		if (((c0 >> (4 * p)) & 0xF) == 1)
			drv |= 1u << p;
	for (int i = 0; i < 8; i++)
		if (((c1 >> (4 * i)) & 0xF) == 1)
			dd |= 1u << i;
	o[0] = drv; o[1] = d & drv & 0xF;
	o[2] = pu & 3; o[3] = (pu >> 4) & 3; o[4] = (pu >> 6) & 3;      /* 1 up, 2 down (like PE_PUL0) */
	o[5] = dd; o[6] = (d >> 8) & dd;
}
static void tr_p(void)
{
	u32 o[7];
	tr_pins_now(o);
	if (tr_have && !memcmp(o, tr_pins, sizeof o))
		return;
	fprintf(tr, "P %llu %u %u %u %u %u %u %u\n", (unsigned long long)tr_t(10), o[0], o[1], o[2], o[3], o[4], o[5], o[6]);
	memcpy(tr_pins, o, sizeof o);
	tr_have = 1;
}
static void tr_r(void)
{
	u32 d = page[(PE_DAT & 0xFFF) / 4];
	int e = -1;
	clk_tick();
	if (design == D_FAMILY && page[(PE_CFG1 & 0xFFF) / 4] == 0 && !(d & 0xE) && (d & 1) && tr_rd_seen &&
	    now_ns - rd_rise_ns >= 500u && !clk_pending && !rd_pend)
		e = rdv;
	if (e >= 0 && btn_arm_ns && (rd_addr == 0x0040 || rd_addr == 0x006C || rd_addr == 0x0B01)) {
		u64 t = tr_now();                           /* around the button arm (±300 µs) — do not compare */
		if (t + 300000u > btn_arm_ns && t < btn_arm_ns + 300000u)
			e = -1;
	}
	fprintf(tr, "R %llu %d\n", (unsigned long long)tr_t(0), e);
	if (tra && e >= 0)
		fprintf(tra, "%llu 0x%04X\n", (unsigned long long)tr_last, rd_addr);   /* for humans: read address (DIR/…txt.adr) */
}
static void tr_begin(void)
{
	if (!tr_path)
		return;
	if (tr)
		fclose(tr);
	tr = fopen(tr_path, "w");
	if (!tr)
		_exit(5);
	{
		char an[1024];
		snprintf(an, sizeof an, "%s.adr", tr_path);
		if (tra)
			fclose(tra);
		tra = fopen(an, "w");
	}
	tr_t0 = now_ns;
	tr_off = 0;
	tr_rd_seen = 0;                                 /* S1 does not define the byte on D before the first read */
	tr_have = 0;
	tr_last = 0;
	tr_p();
}
static void segv(int s, siginfo_t *si, void *ucv)
{
	(void)s;
	mprotect((void *)PAGE, 4096, PROT_READ | PROT_WRITE);
	drive();
	if (tr && (uintptr_t)si->si_addr == PE_DAT && !(((ucontext_t *)ucv)->uc_mcontext.gregs[REG_ERR] & 2))
		tr_r();                                     /* read of the port data register (page fault error code: bit 1 = write) */
	prev = page[(PE_DAT & 0xFFF) / 4];
	((ucontext_t *)ucv)->uc_mcontext.gregs[REG_EFL] |= 0x100;
}
static void trap(int s, siginfo_t *si, void *ucv)
{
	(void)s; (void)si;
	u32 now = page[(PE_DAT & 0xFFF) / 4];
	if (now != prev)
		on_change(prev, now);
	prev = now;
	drive();
	if (tr)
		tr_p();
	((ucontext_t *)ucv)->uc_mcontext.gregs[REG_EFL] &= ~0x100;
	mprotect((void *)PAGE, 4096, PROT_NONE);
}
static u32 pe_dat(void)
{
	u32 v;
	mprotect((void *)PAGE, 4096, PROT_READ);
	v = page[(PE_DAT & 0xFFF) / 4];
	mprotect((void *)PAGE, 4096, PROT_NONE);
	return v;
}

/* ---- capture of one frame (instead of fpga_csi.c: there is no CSI controller on the PC). Bus order — as in fpga_csi.c capture:
 * fpga_bus_csi → PE1 = 1 → frame → fpga_bus_gpio (P-E3 — in the real fpga_bus.c). Without PE1 = 1 — timeout (err 1). */
int csi_capture(void *dst, u32 nlines, u32 timeout_ms, struct csi_result *res)
{
	u8 *b = dst;
	u32 len = nlines * CSI_LINE, k, src = (regs[0x0A00] >> 2) & 3;

	(void)timeout_ms;
	memset(res, 0, sizeof *res);
	res->addr = (u32)(uintptr_t)dst;
	res->lines = nlines;
	res->len = len;
	fpga_bus_csi();
	fpga_stream(1);
	if (!(pe_dat() & 2) || design != D_FAMILY || !(regs[0x0A00] & 1) || lines != nlines) {
		res->err = 1;                               /* PCLK did not come: no output or not that many rows */
		fpga_bus_gpio();
		return 1;
	}
	if (tr)
		fprintf(tr, "K %llu %u %u\n", (unsigned long long)tr_t(10), nlines, regs[0x0A00]);
	sine_ts = now_ns * ((clk_hz ? clk_hz : 95000000u) / 100000u) / 16000u;   /* input word count: fs/16 = clock·10/16 */
	if (src == 1) {                                 /* F2: FAST frame (B4) — without a request or a ready segment there is no PCLK */
		if (fast_design() && !(regs[0x0A20] & 1) && (regs[0x0A2B] & 1) && f_armed) {   /* F2-R: without a request — wait for a ready frame */
			u64 t_end = now_ns + (u64)(timeout_ms ? timeout_ms : 3000u) * 1000000ull;
			for (f_update(); (!f_done || f_unl) && now_ns < t_end; f_update())
				now_ns += 50000u;
		}
		if (fast_design() && (regs[0x0A20] & 1)) {  /* F2-I (V-2): the request waits for a segment — no longer than the limit and the capture wait */
			u64 t_end = now_ns + (u64)(timeout_ms ? timeout_ms : 3000u) * 1000000ull;
			for (f_update(), f_req_expire(); (regs[0x0A20] & 1) && !f_done && now_ns < t_end; f_update(), f_req_expire())
				now_ns += 50000u;
			if (!(regs[0x0A20] & 1) || !f_done)
				now_ns = t_end > now_ns ? t_end : now_ns;      /* no frame: the capture waits until its own limit */
		}
		if (!fast_design() || (regs[0x0A00] & 2) || fast_unload(b, len)) {
			res->err = 1;
			fpga_bus_gpio();
			return 1;
		}
		frames++;
		emitted++;
		res->ticks = len / 119;
		res->int_sta = 2;
		fpga_bus_gpio();
		return 0;
	}
	u32 rc_hit = 0, rc_cnt = 0, rc_last = 0;                 /* F2-U7: frame with counted faults (rc_fr decreases after a frame; 255 — not counted) */
	for (k = 0; k < len; k++) {
		u8 v;
		if (regs[0x0A00] & 2) {
			v = (u8)(ring_c0 + k);
			if ((pclk < win_lo || pclk > win_hi) && k % 97 == 50)
				v ^= 0x10;                          /* outside the PCLK window — fault */
		} else if (src == 0 && (regs[0x0900] & 1) && gen_loaded && clk1_hz) {
			/* F1-S return 1 (Ch-010): generator sine on CH1 — sample of lane L = regs[0x0A01] data number j: time
			 * (ts·16 + 8·j + lane place in the 0x0108 order + lane shift) / fs; ts — header timestamp (input word count) */
			u32 lane = regs[0x0A01] & 7, slot = 0, j = k >= 16 ? k - 16 : 0;
			double fs = (clk_hz ? clk_hz : 95000000u) * 10.0, f = clk1_hz * 23.0 / 2048.0;
			for (u32 q = 0; q < 8; q++)
				if (lane_order[q] == lane)
					slot = q;
			u32 ri = clk_hz && clk_hz < 92500000u ? 0u : clk_hz && clk_hz < 97500000u ? 1u : 2u;   /* 850 / 950 / 1000 */
			double t = (double)sine_ts * 16.0 + 8.0 * j + slot + lane_off[lane] / 10.0 +
			           8.0 * (lane_w[lane][ri] + ((regs[0x0130] & early_acts) >> lane & 1)) +   /* bit 0x0130 (if it acts on the stream): a word earlier — δ + 8 (mcb_word.v: ep ? r1 : r2) */
			           lsign * ((int)lpos[lane] - (int)lpos0[lane]) * lstep_ps * 1e-12 * fs +   /* F1.3-A: lane line */
			           lane_dt(lane, fs);                                          /* F2-O: lane clock (0x0104) and per-unit spread */
			/* amplitude in codes: sine_amp — at 100 mV/div (index 7), scaled by CH1 V/div (0x0300); 8-bit ADC — clamped to 0…255 */
			double amp = sine_amp * 100.0 / vdiv_mv[regs[0x0300] % 12], ph1 = lf_urad[lane] * 1e-6, y;
			t += g_off_c / 100.0;                                /* F2-O3: generator shift from the mark */
			y = 128.0 + amp * sin(2.0 * M_PI * f / fs * t + ph1);
			if (gen_kind == 3) {                                 /* F2-O: form K3 — two tones; DAC images with zero-order hold (m·CLK1 ± f,
			                                                        amplitude f/f′ of the tone) and harmonics 2, 3 of the measuring tone (2 % and 1 %) */
				double f1 = clk1_hz * (double)C1_SINE3_K1 / 2048.0, f2 = clk1_hz * (double)C1_SINE3_K2 / 2048.0, c = clk1_hz;
				double a1 = amp * C1_SINE3_A1 / C1_SINE_DEV, a2 = amp * C1_SINE3_A2 / C1_SINE_DEV * t2_gain_m / 1000.0, w = 2.0 * M_PI * t / fs;
				y = 128.0 + a1 * sin(w * f1 + ph1) + a2 * sin(w * f2) + 0.02 * a2 * sin(2.0 * w * f2 + 1.0) + 0.01 * a2 * sin(3.0 * w * f2 + 2.0);
				for (int m = 1; m <= 2; m++) {
					y += a2 * f2 / (m * c - f2) * sin(w * (m * c - f2) + M_PI) + a2 * f2 / (m * c + f2) * sin(w * (m * c + f2));
					y += a1 * f1 / (m * c - f1) * sin(w * (m * c - f1) + M_PI) + a1 * f1 / (m * c + f1) * sin(w * (m * c + f1));
				}
			}
			y = ln_err(y, lane);                                 /* F2-T: lane zeros and gains — the lane stream is raw */
			if ((int)lane == ln_drift_bus)
				y += ln_drift16 * (double)ln_dn / 16.0;          /* F2-T: lane zero drift from frame to frame (LANECAL check) */
			if (ln_noise && k >= 16) {                           /* F2-O: lane stream noise, ± ln_noise/10 codes (before rounding) */
				u32 h = (u32)k + (u32)emitted * 0x9E3779B1u + (u32)lane * 0x85EBCA77u;   /* murmur3 fmix32; emitted — not reset
				                                                                               (frames is zeroed on every output enable) */
				h ^= h >> 16; h *= 0x85EBCA6Bu; h ^= h >> 13; h *= 0xC2B2AE35u; h ^= h >> 16;
				y += ((double)(h % 2001u) - 1000.0) / 10000.0 * ln_noise;   /* uniform, continuous: blurs the 8-bit quantization */
			}
			v = (u8)(y < 0 ? 0 : y > 255 ? 255 : lround(y));
			{                                                    /* F1.4-E: fault band of the selected edge */
				u32 ed = (regs[0x0100] >> lane) & 1;
				if (rb_pct[lane][ed] && k >= 16 && (!rc_clk_hi[lane] || (clk_hz >= rc_clk_lo[lane] && clk_hz <= rc_clk_hi[lane])) && line_eff(lane) >= rb_lo[lane][ed] && line_eff(lane) <= rb_hi[lane][ed]) {
					u32 h = (u32)k * 2246822519u ^ (u32)frames * 2654435761u ^ (u32)lane * 97u;
					h ^= h >> 13; h *= 3266489917u; h ^= h >> 16;
					if (h % 100u < rb_pct[lane][ed])
						v ^= 0x40;
				}
			}
			u32 ew = (regs[0x0100] >> lane) & 1;
			if (rw_pm[lane][ew] && k >= 16 && line_eff(lane) >= rw_lo[lane][ew] && line_eff(lane) <= rw_hi[lane][ew]) {   /* F2-Zh */
				u32 h = (u32)k * 2246822519u ^ (u32)frames * 2654435761u ^ (u32)lane * 131u;
				h ^= h >> 13; h *= 3266489917u; h ^= h >> 16;
				if (h % 1000u < rw_pm[lane][ew])
					v ^= 0x40;
			}
			u8 vt = v;                                           /* F2-U7c: true code (before the hole) — for the "ADC" event */
			if (hz_hi[lane] && v >= hz_lo[lane] && v <= hz_hi[lane])   /* hole: the nearest edge (middle — down) */
				v = (u8)(v - hz_lo[lane] < hz_hi[lane] - v ? hz_lo[lane] - 1 : hz_hi[lane] + 1);
			{                                                    /* F2-U7: exact fault count */
				u32 ec = (regs[0x0100] >> lane) & 1;
				if (rc_fr[lane][ec] && (!rc_clk_hi[lane] || (clk_hz >= rc_clk_lo[lane] && clk_hz <= rc_clk_hi[lane])) &&
				    line_eff(lane) >= rc_lo[lane][ec] && line_eff(lane) <= rc_hi[lane][ec]) {
					if (rc_per[lane][ec] & 0x40) {           /* F2-U7c: "ADC" event in the middle of the hole */
						if (hz_hi[lane] && vt == (u8)((hz_lo[lane] + hz_hi[lane]) / 2) && rc_last + 1 != k &&
						    rc_cnt < (rc_per[lane][ec] & 0x3Fu)) {
							v = vt ^ 0x20;
							rc_last = k;
							rc_cnt++;
							rc_hit = 1;
						}
					} else if (rc_per[lane][ec] & 0x80) {           /* F2-U7b: "receive" kind — on a rise through 128 the high bit of the
					                                            old value (0) and the low bits of the new one are latched: 125 → 3 → 137 (E = 0x80 ⊆ T) */
						if (k > 16 && rc_last + 1 != k && b[k - 1] < 128 && v >= 128 && rc_cnt < (rc_per[lane][ec] & 0x7Fu)) {
							v &= 0x7F;                       /* the next sample is compared not with the corrupted one (rc_last) */
							rc_last = k;
							rc_cnt++;
							rc_hit = 1;
						}
					} else if (rc_per[lane][ec] && k >= 116 && (k - 116) % 37u == 0 && (k - 116) / 37u < rc_per[lane][ec]) {
						v = (u8)(v < 128 ? v + 24 : v - 24);
						rc_hit = 1;
					}
				}
			}
			if (lb_w[lane] && lline[lane] < lb_w[lane]) {        /* F1.3-G: lane at the latch boundary — faulty samples */
				u32 h = (u32)k * 2654435761u ^ (u32)frames * 40503u ^ (u32)lane * 977u;
				h ^= h >> 15; h *= 2246822519u; h ^= h >> 13;
				if (h % 10000u < (u32)lb_pct[lane] * 100u * (u32)(lb_w[lane] - lline[lane]) / lb_w[lane])
					v ^= 0x10;
			}
		} else
			v = (u8)(k ^ (k >> 8) ^ frames ^ (src << 4));
		b[k] = v;
	}
	if ((regs[0x0A07] & 1) && src == 0 && !(regs[0x0A00] & 2)) {   /* A8.4: stream frame header (kind 1), 16 bytes */
		u64 ts = sine_ts;
		u8 x = 0;
		b[0] = 0x46; b[1] = 0x23; b[2] = 0x11; b[3] = 0;
		b[4] = (u8)frames; b[5] = (u8)(frames >> 8);
		for (int i = 0; i < 5; i++)
			b[6 + i] = (u8)(ts >> (8 * i));
		b[11] = 0; b[12] = 0xFF; b[13] = 0xFF; b[14] = 0;
		for (int i = 0; i < 15; i++)
			x ^= b[i];
		b[15] = x;
	}
	if (rc_hit) {
		u32 lane = regs[0x0A01] & 7, ec = (regs[0x0100] >> lane) & 1;
		if (rc_fr[lane][ec] != 255)
			rc_fr[lane][ec]--;
	}
	ring_c0 += len;
	frames++;
	ln_dn++;                                        /* F2-T: stream frame count for the drift (frames is reset by an output enable) */
	emitted++;
	res->ticks = len / 119;
	res->int_sta = 2;
	fpga_bus_gpio();
	return 0;
}

/* ---- F1.4-E: what rxcal_dev.c provides on the device: file from the loader, SID, charge, disk (model with failures) ---- */
static u8 boot_file[RXF_MAX] __attribute__((aligned(4)));
static u32 boot_len, sid_known = 1, batt_pct_m = 70, sid_m[4] = { 0x11111111u, 0x22222222u, 0x33333333u, 0x44444444u };
static u8 disk_main[RXF_MAX], disk_new[RXF_MAX];
static u32 disk_main_len, disk_has_main, disk_new_len, disk_has_new, disk_store = 1, disk_fail, disk_ops;
static char disk_log[512];
static void dlog(const char *w) { if (strlen(disk_log) + strlen(w) + 2 < sizeof disk_log) { strcat(disk_log, w); strcat(disk_log, ";"); } }
const u8 *rxcal_boot_file(u32 *len) { *len = boot_len; return boot_len ? boot_file : 0; }
int rxcal_boot_sid(u32 sid[4]) { if (!sid_known) return -1; memcpy(sid, sid_m, 16); return 0; }
static u32 build_m;                                           /* F1.4-E review: 32-bit build number from the loader; 0 — = the admitted one */
u32 rxcal_boot_build(void) { return build_m ? build_m : fpga_armed_usercode(); }
u32 rxcal_batt_pct(void) { return batt_pct_m; }
static int m_write_new(const char *name, const u8 *p, u32 n)
{
	(void)name;
	disk_ops++;
	dlog("write_new");
	if (disk_fail == 1)
		return -1;                                  /* nothing written */
	if (disk_fail == 2) {                           /* half written, then failure */
		memcpy(disk_new, p, n / 2);
		disk_new_len = n / 2;
		disk_has_new = 1;
		return -1;
	}
	memcpy(disk_new, p, n);
	disk_new_len = n;
	disk_has_new = 1;
	return 0;
}
static int m_read_new(const char *name, u8 *p, u32 cap, u32 *n)
{
	(void)name;
	dlog("read_new");
	if (!disk_has_new || disk_new_len > cap)
		return -1;
	memcpy(p, disk_new, disk_new_len);
	*n = disk_new_len;
	if (disk_fail == 3 && *n)
		p[*n / 2] ^= 0x01;                          /* the medium returned something other than what was written */
	if (disk_fail == 5)
		return -1;
	return 0;
}
static int m_replace(const char *name)
{
	(void)name;
	dlog("replace");
	if (disk_fail == 4)
		return -1;                                  /* the previous file is intact (a property of the medium, rxcal.h) */
	memcpy(disk_main, disk_new, disk_new_len);
	disk_main_len = disk_new_len;
	disk_has_main = 1;
	disk_has_new = 0;
	return 0;
}
static int m_remove_new(const char *name) { (void)name; dlog("remove_new"); disk_has_new = 0; disk_new_len = 0; return 0; }
static const struct rxcal_store m_store = { m_write_new, m_read_new, m_replace, m_remove_new };
const struct rxcal_store *rxcal_store_get(void) { return disk_store ? &m_store : 0; }

/* ---- command parsing (the app's proto_cmd: esp_link.c → c1_cmd → …; here only what the scenarios need) ---- */
static u32 reboot_req, usb_mode;
static u8 outbuf[1u << 20];
static u32 outlen;
void proto_out(const uint8_t *frame, uint32_t len)
{
	if (outlen + len <= sizeof outbuf) {
		memcpy(outbuf + outlen, frame, len);
		outlen += len;
	}
}
int proto_cmd(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	u8 *o = r->out;
	int c = c1_cmd(cmd, p, n, r);

	if (c != E_UNKNOWN_CMD)
		return c;
	switch (cmd) {
	case C_PING:
		return OK;
	case C_GET_STATUS:                              /* esp_link.c layout: [16] level, [17] protection, [18] mV, [24] % */
		memset(o, 0, 60);
		o[16] = 7; o[17] = 0; o[18] = (u8)3900; o[19] = (u8)(3900 >> 8); o[24] = 70;
		r->out_len = 60;
		return OK;
	case C_MEM_READ: {
		u32 a = p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24;
		u32 l = p[4] | (u32)p[5] << 8 | (u32)p[6] << 16 | (u32)p[7] << 24;
		if (n != 8)
			return E_BAD_LEN;
		if (a >= 0x43700000u && a + l <= 0x43700000u + sizeof bi_blk) {     /* F1.4-D: loader block, as on the device (DRAM 0x40000000…0x44000000) */
			memcpy(o, bi_blk + (a - 0x43700000u), l);
			r->out_len = l;
			return OK;
		}
		if (a >= RXCAL_FAIL_WIN && a < RXCAL_FAIL_WIN + 0x10000u) {            /* F2-Zh: raw frame of an RXCAL check failure (address in the state) */
			u32 fl, off = a - RXCAL_FAIL_WIN;
			const u8 *ff = rxcal_fail_frame(&fl);
			if (!ff || off + l > fl)
				return E_RANGE;
			memcpy(o, ff + off, l);
			r->out_len = l;
			return OK;
		}
		if (a < MEM_POOL0_LO || l > 65536 || a + l > MEM_POOL0_HI)
			return E_RANGE;
		memcpy(o, (void *)(uintptr_t)a, l);
		r->out_len = l;
		return OK;
	}
	case 0x0512:
		reboot_req = 1;
		return OK;
	case 0x0513:
		if (n < 1)
			return E_BAD_ARG;
		usb_mode = p[0] != 0;
		o[0] = (u8)usb_mode;
		r->out_len = 1;
		return OK;
	}
	return fpga_cmd(cmd, p, n, r);
}

/* ---- P-9 B1a: series CSI ring (instead of fpga_csi.c: there is no CSI controller on the PC; the ring itself — bench fw/tools/csi_ring_host).
 * A frame leaves the FAST model (fast_unload: no request needed with 0x0A2B bit 0, re-arm 0x0601, count 0x0654) when PE1 = 1, output
 * is enabled with source "frame" and the segment is ready — into the "next in order" slot (first N, then the spare; the ring — round robin), like
 * fpga_csi.c next_slot. Fault of the next frame (control 81): 1 — the design emitted it with a number k higher, CSI counted k merged
 * VSYNCs (gap = losses); 2 — header checksum corrupted; 3 — flags byte 3 |= k (checksum recomputed). */
static struct { int on, ring; u32 base, nslots, disc, fb, next, rno, lost, started, n1, base2; u32 sno[CSI_SER_MAX]; u8 ok[CSI_SER_MAX]; } fr;
static u32 sf_kind, sf_arg, sf_n;
static struct { u16 code; u8 p[16]; } evl[64];
static u32 ev_n;
int csi_ring_running(void) { return fr.on; }
void csi_ring_set_var(int v) { (void)v; }
void csi_ring_set_rate(u32 r) { (void)r; }
u32 csi_irq_lock(void) { return 0; }
void csi_irq_unlock(u32 v) { (void)v; }
void dcache_invalidate(void *p, u32 len) { (void)p; (void)len; }
u64 time_ticks(void) { now_ns += 1000; return now_ns * 24u / 1000u; }
void ev_post(u16 code, const void *p, u32 n) { evl[ev_n % 64].code = code; memcpy(evl[ev_n % 64].p, p, n > 16 ? 16 : n); ev_n++; }
int owner_take(int w, u32 what, u32 lo, u32 hi, int (*alive)(void)) { (void)w; (void)what; (void)lo; (void)hi; (void)alive; return 0; }
void owner_release(int w) { (void)w; }
int csi_ring_start_series2(u32 nl, u32 base, u32 n1, u32 base2, u32 nslots, u32 discard, int ring)
{
	if (fr.on || !nl || !nslots || nslots > CSI_SER_MAX || (ring && nslots < 3) || !n1 || n1 > nslots ||
	    (n1 < nslots && (!base2 || base2 + (u64)(nslots - n1) * nl * CSI_LINE > MODEL_MEM2_HI)) ||
	    base + (u64)n1 * nl * CSI_LINE > MEM_POOL0_HI)
		return 2;
	memset(&fr, 0, sizeof fr);
	fr.ring = ring; fr.base = base; fr.nslots = nslots; fr.disc = discard; fr.fb = nl * CSI_LINE; fr.n1 = n1; fr.base2 = base2;
	fpga_bus_csi();
	fpga_stream(1);
	fr.on = (pe_dat() & 2) != 0;
	return fr.on ? 0 : 3;
}
u32 csi_ser_addr(u32 slot)
{
	return slot >= fr.nslots ? fr.disc : slot < fr.n1 ? fr.base + slot * fr.fb : fr.base2 + (slot - fr.n1) * fr.fb;
}
int csi_ser_valid(u32 slot, u32 no) { return slot < fr.nslots && fr.ok[slot] && fr.sno[slot] == no; }
int csi_ring_idle(void) { return fr.on; }
void csi_ring_poll(void) { }
static u32 stop_calls, stop_reenter;              /* P-9 M N2: csi_ring_stop calls; a fault inside finish (a repeated series_abort from it) */
void csi_ring_stop(void)
{
	stop_calls++;
	if (stop_reenter) {
		stop_reenter = 0;
		series_abort(SR_BUS);                       /* like crash_handler → sys_reset → series_abort during finish */
	}
	if (!fr.on)
		return;
	fr.on = 0;
	fpga_bus_gpio();
}
void csi_ring_stat(struct csi_ring_stat *r)
{
	memset(r, 0, sizeof *r);
	r->on = fr.on; r->nslots = fr.nslots; r->started = fr.started; r->lost = fr.lost; r->missed_vs = fr.lost;
	r->irq_flags = 1;                               /* CSI_IRQ_ON: "the whole series by interrupt" */
	r->vs_bufa_max_us = 9; r->vs_gap_max_us = 700; r->fd_min_ticks = 4950; r->fd_max_ticks = 4975; r->fd_n = fr.started;   /* CSI clocks 12 MHz (P-9v2) */
	r->fp_min_ticks = 4940; r->fp_max_ticks = 4960; r->fp_n = fr.started;
}
int csi_ser_take(u32 *slot, u32 *no, u32 *flags, u64 *t_done)
{
	u32 s, a;
	u8 *b;

	if (!fr.on || !(pe_dat() & 2) || !fast_design() || !(regs[0x0A00] & 1) || ((regs[0x0A00] >> 2) & 3) != 1 || (regs[0x0A00] & 2))
		return 0;
	f_update();
	if (!f_done || f_unl)
		return 0;
	if (sf_kind == 1) {
		f_no = (f_no + sf_arg) & 0xFFFFu;
		fcount += sf_arg;
		fr.rno += sf_arg;
		fr.started += sf_arg;
		fr.lost += sf_arg;
	}
	s = fr.next;
	a = csi_ser_addr(s);
	b = (u8 *)(uintptr_t)a;
	if (fast_unload(b, fr.fb))
		return 0;
	frames++;
	emitted++;
	if (sf_kind == 2)
		b[15] ^= 0x5A;
	if (sf_kind == 3) {
		u8 x = 0;
		b[3] |= (u8)sf_arg;
		for (int i = 0; i < 15; i++)
			x ^= b[i];
		b[15] = x;
	}
	if (sf_kind && !--sf_n)
		sf_kind = 0;
	fr.started++;
	if (s >= fr.nslots) {                           /* spare slot: the design did not stop after N */
		fr.lost++;
		fr.rno++;
		return 0;
	}
	fr.sno[s] = fr.rno;
	fr.ok[s] = 1;
	fr.next = fr.ring ? (s + 1u) % fr.nslots : s + 1u;
	*slot = s;
	*no = fr.rno++;
	*flags = 0;
	*t_done = now_ns * 24u / 1000u;
	return 1;
}

int csi_ring_start_series(u32 nl, u32 base, u32 nslots, u32 discard, int ring)
{
	return csi_ring_start_series2(nl, base, nslots, 0, nslots, discard, ring);
}

/* ---- P-9 B1b: series memory (on the device series_mem.c per the memory map) and USB EP1 (on the device usb_musb.c) ---- */
static u32 mem2_on = 1;                             /* control 86: 0 — no second chunk */
void series_mem_get(u32 fb, struct ser_mem *m)
{
	m->base1 = CAP_BUF_LO; m->n1 = fb ? (CAP_BUF_HI - CAP_BUF_LO) / fb : 0;
	m->base2 = mem2_on ? MODEL_MEM2_LO : 0; m->n2 = mem2_on && fb ? (MODEL_MEM2_HI - MODEL_MEM2_LO) / fb : 0;
}
void series_mem_put(void) { }
/* EP1: job queue (pointer, length); bytes are taken from memory when the PC reads them (control 85) — like DMA, later than the send:
 * a buffer rewritten before its job ends will be seen corrupted by the PC. */
#define UQ 64u
static struct { const u8 *p; u32 len; } uq[UQ];
static u32 uq_h, uq_t, u_ready = 1, u_drops;
int usb_ready(void) { return (int)u_ready; }
static int uq_add(const void *p, u32 len)
{
	if (!u_ready || uq_h - uq_t >= USB_DATA_JOBS)
		return 0;
	uq[uq_h % UQ].p = p; uq[uq_h % UQ].len = len; uq_h++;
	return 1;
}
int usb_data_send(const void *p, u32 len) { return uq_add(p, len); }
int usb_data_send_nc(const void *p, u32 len) { return uq_add(p, len); }
u32 usb_data_space(void) { return USB_DATA_JOBS - (uq_h - uq_t); }
int usb_data_idle(void) { return uq_h == uq_t; }
void usb_data_service(void) { }
u32 usb_data_queued(void) { return uq_h; }
u32 usb_data_done(void) { return uq_t; }
u32 usb_data_stall_ms(void) { return 0; }
int usb_data_unstick(void) { return 0; }
u32 usb_data_drops(void) { return u_drops; }
void usb_data_drop(void) { uq_t = uq_h; }
static u32 u_idle_us = 0, u_late_us = 0;          /* P-9 Ts14: [33]/[37] of the series (on the device — usb_musb.c) */
u32 usb_data_idle_us(void) { return u_idle_us; }
u32 usb_data_late_us(void) { return u_late_us; }
void usb_data_est_reset(void) { u_idle_us = u_late_us = 0; }
static u8 *ep1, *model_big;                        /* model_big: control reply larger than ctlout */                                    /* what the PC read in one control 85 call */

/* ---- model control ---- */
static void put32(u8 *q, u32 v) { q[0] = (u8)v; q[1] = (u8)(v >> 8); q[2] = (u8)(v >> 16); q[3] = (u8)(v >> 24); }
static u32 get32(const u8 *q) { return q[0] | (u32)q[1] << 8 | (u32)q[2] << 16 | (u32)q[3] << 24; }
static void app_start(void)          /* like core_start: file state after loading, then P-E5 */
{
	u8 z[4] = { 0, 0, 0, 0 };
	struct cmd_result r = { outbuf, 0, 0, 0 };
	fpga_bus_host_reset();
	fpga_bus_acquire();
	fpga_cmd(0x0F50, z, 4, &r);       /* admission cleared (static armed from the previous run) */
	outlen = 0;
}
static u32 ctl(const u8 *p, u32 n, u8 *o)
{
	switch (n ? p[0] : 0xff) {
	case 1:                           /* design: u8 kind, u16 build, u8 map, u8 caps[16] (opt.) */
		design = p[1];
		build = p[2] | (u32)p[3] << 8;
		mapv = p[4];
		if (n >= 21)
			memcpy(caps, p + 5, 16);
		mk_caps();
		if (n >= 22 && p[21])
			caps[15] ^= 0xFF;             /* corrupted table checksum */
		after_load();
		f_armed = f_have = f_done = f_stopped = 0; fcount = 0; f_upl = f_given = f_pads = 0; f_was_up = 0; ff_fault = 0; ev_stuck = 0;
		f_nrem = 0; f_ncnt = f_cstop = f_unl = 0; e_cnt = e_cnt_s = 0; e_last = e_last_s = 0; e_fp = e_lfo = e_lfo_s = 0; e_jump(0);
		addr = last_cmd = id_n = sig_n = cnt24 = frames = lines = lock = off_req = 0;
		n_wr = stock_wr = family_bad_wr = strobes = w0003_01 = gen_wr = clk_sets = clk_bad = fast_strobes = fast_bad = 0;
		return 0;
	case 2: charge = p[1]; return 0;
	case 3: win_lo = p[1]; win_hi = p[2]; pclk = p[3]; return 0;
	case 4: tr_begin(); app_start(); return 0;
	case 5: {                         /* counters */
		u32 v[21] = { stock_wr, family_bad_wr, off_req, lock, strobes, n_wr, reboot_req, usb_mode, pclk, emitted,
		              fpga_bus_refusals(), (u32)fpga_bus_admitted(), w0003_01, gen_wr, regs[0x0900] & 1u, clk_sets, clk_bad,
		              fast_strobes, fast_bad, clk_hz, launches };
		for (int i = 0; i < 21; i++)
			put32(o + 4 * i, v[i]);
		return 84;
	}
	case 6: {                         /* write log: u16 address, u8 value */
		u32 k = n_wr < WLOG_N ? n_wr : WLOG_N;
		for (u32 i = 0; i < k; i++) {
			o[3 * i] = (u8)wlog[i].a; o[3 * i + 1] = (u8)(wlog[i].a >> 8); o[3 * i + 2] = wlog[i].v;
		}
		return 3 * k;
	}
	case 7:                           /* "broken exchange": the design holds a dangling address byte (A2.2) */
		last_cmd = 1;
		addr = p[1];
		return 0;
	case 8:                           /* power off (power.c power_off without irq_off and waiting): identification, then the S1 A5 order */
		{
			u8 id[FPGA_ID_LEN];
			fpga_bus_gpio();
			fpga_bus_power_off(fpga_id_read(id) == FID_FAMILY, 0);
		}
		return 0;
	case 10: {                        /* log of read mismatches with the external model: u32 external strobes, u32 mismatches, then 4 bytes each */
		u32 k = ext_nmis < 1024 ? ext_nmis : 1024;
		put32(o, ext_n);
		put32(o + 4, ext_nmis);
		for (u32 i = 0; i < k; i++) {
			o[8 + 4 * i] = (u8)ext_mis[i].a; o[9 + 4 * i] = (u8)(ext_mis[i].a >> 8);
			o[10 + 4 * i] = ext_mis[i].mine; o[11 + 4 * i] = ext_mis[i].ext;
		}
		return 8 + 4 * k;
	}
	case 11: {                        /* F1 step (5): "0x01 test" touch (main.c → c1_power_probe01) → i32 result, text */
		const char *why = 0;
		int k = c1_power_probe01(&why);
		put32(o, (u32)k);
		if (why) {
			strcpy((char *)o + 4, why);
			return 4 + (u32)strlen(why);
		}
		return 4;
	}
	case 18:                          /* F1.1-B: lock chatter — u8 losses after the first start, u32 µs, u8 broken exchange */
		jit_n = p[1];
		jit_ns = (u64)get32(p + 2) * 1000u;
		jit_garble = p[6];
		return 0;
	case 70:                          /* P-8 B3: substitution of the calibration info for DESIGN_*: 2 × (u8 state, u8 apply, u32 id, u32 have, u32 done), u8 rx_any, u8 rx_n, u32 rx_ksps[rx_n] */
		if (n < 1 + 28 + 2)
			return 0;
		memset(&env_ov, 0, sizeof env_ov);
		env_ov_set = 1;
		for (int k = 0; k < 2; k++) {
			const u8 *q = p + 1 + 14 * k;
			env_ov.cal[k].state = q[0];
			env_ov.cal[k].apply = q[1];
			env_ov.cal[k].id = get32(q + 2);
			env_ov.cal[k].have = get32(q + 6);
			env_ov.cal[k].done = get32(q + 10);
		}
		env_ov.rx_any = p[29];
		env_ov.rx_n = p[30] < DESIGN_RX_MAX ? p[30] : DESIGN_RX_MAX;
		for (u32 k = 0; k < env_ov.rx_n && 31 + 4 * k + 4 <= n; k++)
			env_ov.rx_ksps[k] = get32(p + 31 + 4 * k);
		return 0;
	case 25:                          /* F1.4-D: the whole loader block (bootinfo, 0x43700000), 512 bytes, prepared by the PC (contract, size, CRC) */
		if (n < 513)
			return 0;
		memcpy(bi_blk, p + 1, 512);
		return 0;
	case 19: cut_after_clk = p[1]; return 0;   /* F1.1-B: N identifications after the next clock change are broken (A2.3) */
	case 12: clk_never = p[1]; return 0;   /* 1 — clock start does not happen (negative scenario A10) */
	case 13:                          /* "loading the same build": design state after loading (A11), the app keeps running */
		after_load();
		addr = last_cmd = id_n = sig_n = cnt24 = frames = lines = lock = 0;
		return 0;
	case 17: {                        /* F1-S return 2: relays → u32 switches, u32 violations of "no more than 5 times/s", u8 0x0300; P-8 B1: + 0x0300…0x0313 (20 bytes) */
		put32(o, relay_n);
		put32(o + 4, relay_bad);
		o[8] = regs[0x0300];
		memcpy(o + 9, &regs[0x0300], 20);
		return 29;
	}
	case 74:                          /* P-8-fix item 2: app start — c1_cal_boot_load (file from the loader, controls 28/29/35) → u8 cal_state() (= byte 56 of GET_STATUS, esp_link.c) */
		c1_cal_boot_load();
		o[0] = (u8)cal_state();
		return 1;
	case 75:                          /* P-8-fix item 2: GET_CAL like esp_link.c: cal_get(request body) → reply */
		return cal_get(p + 1, n - 1, o, 4096);
	case 72:                          /* P-8 B1 return: u8 kind, u16 build — design change at the app's next wait (wdog_feed) */
		swap_pend[1] = p[1]; swap_pend[2] = p[2]; swap_pend[3] = p[3]; swap_pend[0] = 1;
		return 0;
	case 73:                          /* P-8 B1 return: u16 address, u8 value — a design register bypassing the app (the app's mirror does not know it) */
		regs[(p[1] | (u32)p[2] << 8) & 0xFFFF] = p[3];
		return 0;
	case 69: {                        /* P-8 B1: description of channel commands for GET_CAPS (chan_caps_json) — text */
		return chan_caps_json((char *)o, 4096);
	}
	case 20:                          /* F1.3-A: u8 lane, u8 position — initial (and reference for the shift) */
		lpos[p[1] & 7] = lpos0[p[1] & 7] = lline[p[1] & 7] = p[2] & 127;
		return 0;
	case 23:                          /* F1.3-G: u8 lane, u8 boundary width (line steps; 0 — none), u8 max. faults %, i8 ldsign */
		lb_w[p[1] & 7] = p[2] & 127;
		lb_pct[p[1] & 7] = p[3];
		ldsign = (s8)p[4];
		return 0;
	case 41:                          /* F1.4-R: u8 lane, i8 words at 850, i8 at 950, i8 at 1000 — lane word boundary (depends on the unit) */
		for (u32 q = 0; q < 3; q++)
			lane_w[p[1] & 7][q] = (s8)p[2 + q];
		return 0;
	case 42: early_acts = p[1]; return 0;   /* F1.4-R: 0x0130 bits that change the lane stream (on the device 0xF104 — none; refusal "0x0130 changed the stream") */
	case 43:                          /* F2-Zh: weak zone: u8 lane, u8 edge, u8 from, u8 to, u16 per mille of faulty samples */
		rw_lo[p[1] & 7][p[2] & 1] = p[3];
		rw_hi[p[1] & 7][p[2] & 1] = p[4];
		rw_pm[p[1] & 7][p[2] & 1] = (u16)(p[5] | p[6] << 8);
		return 0;
	case 50:                          /* F2-U7c: u8 lane, u8 from, u8 to — code hole (0, 0 — none) */
		hz_lo[p[1] & 7] = p[2];
		hz_hi[p[1] & 7] = p[3];
		return 0;
	case 49:                          /* F2-U7: u8 lane, u8 edge, u8 from, u8 to, u8 frames, u8 faults per frame (exact) */
		rc_lo[p[1] & 7][p[2] & 1] = p[3];
		rc_hi[p[1] & 7][p[2] & 1] = p[4];
		rc_fr[p[1] & 7][p[2] & 1] = p[5];
		rc_per[p[1] & 7][p[2] & 1] = p[6];
		return 0;
	case 36:                          /* F1.4-E (was 25, taken by F1.4-D): u8 lane, u8 edge, u8 from, u8 to, u8 % faulty (0 — no band) */
		rb_lo[p[1] & 7][p[2] & 1] = p[3];
		rb_hi[p[1] & 7][p[2] & 1] = p[4];
		rb_pct[p[1] & 7][p[2] & 1] = p[5];
		return 0;
	case 26: {                        /* F1.4-E: main loop — rxcal_poll until the calibration ends, at most u32 steps → u32 steps, u8 busy */
		u32 lim = get32(p + 1), k = 0;
		while (rxcal_busy() && k < lim) {
			rxcal_poll();
			k++;
		}
		put32(o, k);
		o[4] = (u8)rxcal_busy();
		return 5;
	}
	case 64: ln_drift_bus = (s8)p[1]; ln_drift16 = (s16)(p[2] | p[3] << 8); return 0;   /* F2-T: lane (−1 — none), drift 1/16 code per frame */
	case 63: {                        /* F2-T: main loop — lanecal_poll until the lane calibration ends, at most u32 steps → u32, u8 busy */
		u32 lim = get32(p + 1), k = 0;
		while (lanecal_busy() && k < lim) {
			lanecal_poll();
			k++;
		}
		put32(o, k);
		o[4] = (u8)lanecal_busy();
		return 5;
	}
	case 27: batt_pct_m = p[1]; return 0;   /* F1.4-E: charge, % */
	case 37: plan_m = p[1]; return 0;       /* F1.4-L: 1 — CLK0 as on the device (95 MHz → 94 999 997 Hz); 0 — exactly as set */
	case 34: safe95_m = p[1]; return 0;     /* F1.4-E review: 1 — MS5351M did not confirm the clock, 95 MHz is set (ms5351.c W-3, code −3) */
	case 35: build_m = get32(p + 1); return 0;   /* F1.4-E review: u32 design build number from the info block (0 — = the admitted one) */
	case 40: fpga_cmds_reset(); return 0;   /* F1.4-E review: a new ESP module client or the client leaving (esp_link.c take → fpga_cmds_reset) */
	case 28:                          /* F1.4-E: u8 known, SID 16 bytes */
		sid_known = p[1];
		if (n >= 18)
			memcpy(sid_m, p + 2, 16);
		return 0;
	case 29:                          /* F1.4-E: calibration file from the loader (bytes; empty — none) */
		boot_len = n - 1 < RXF_MAX ? n - 1 : 0;
		memcpy(boot_file, p + 1, boot_len);
		return 0;
	case 30:                          /* F1.4-E: disk: u8 has write, u8 failure (1 .new, 2 .new half-written, 3 wrong readback, 4 replace, 5 read) */
		disk_store = p[1];
		disk_fail = p[2];
		return 0;
	case 31: {                        /* F1.4-E: disk → u8 file exists, u8 .new exists, u32 operations, u16 log length, log, u32 length, file */
		u32 ll = (u32)strlen(disk_log), k = 0;
		o[k++] = (u8)disk_has_main;
		o[k++] = (u8)disk_has_new;
		put32(o + k, disk_ops); k += 4;
		o[k++] = (u8)ll; o[k++] = (u8)(ll >> 8);
		memcpy(o + k, disk_log, ll); k += ll;
		put32(o + k, disk_main_len); k += 4;
		memcpy(o + k, disk_main, disk_main_len); k += disk_main_len;
		return k;
	}
	case 32:                          /* F1.4-E: file on disk (before calibration; empty — none) */
		disk_main_len = n - 1 < RXF_MAX ? n - 1 : 0;
		disk_has_main = disk_main_len != 0;
		memcpy(disk_main, p + 1, disk_main_len);
		disk_has_new = 0;
		disk_log[0] = 0;
		disk_ops = 0;
		return 0;
	case 33: {                        /* F1.4-E: receive registers → 0x0100, 0x0130, lpos[8], lline[8] */
		o[0] = regs[0x0100];
		o[1] = regs[0x0130];
		memcpy(o + 2, lpos, 8);
		memcpy(o + 10, lline, 8);
		memcpy(o + 18, cpos, 8);                    /* F2-O: lane clock counters 0x0118+n and the real delays */
		memcpy(o + 26, creal, 8);
		o[34] = regs[0x0101];
		o[35] = regs[0x0102];
		return 36;
	}
	case 44:                          /* F2-O: u8 lane, s16 lane sampling time spread, ps (per unit; > 0 — late) */
		cskew_ps[p[1] & 7] = (s16)(p[2] | p[3] << 8);
		return 0;
	case 47:                          /* F2-O3: u8 lane, s16 lane phase on tone 1, µrad */
		lf_urad[p[1] & 7] = (s16)(p[2] | p[3] << 8);
		return 0;
	case 48:                          /* F2-O3: u16 gain of the measuring tone, ‰; s32 generator shift from the mark, 1/100 sample */
		t2_gain_m = p[1] | p[2] << 8;
		g_off_c = (s32)get32(p + 3);
		return 0;
	case 46:                          /* F2-O: u8[8] design CLK_DLY (values of 0x0118+n after loading) — from the next load */
		memcpy(cpos0, p + 1, 8);
		return 0;
	case 45:                          /* F2-O: i8 clock step sign (+1 UG289), u8 ps per step, u8 lanes where the step has no effect, u8 stream noise ± 1/10 code */
		csign = (s8)p[1];
		cstep_ps = p[2];
		cstuck = p[3];
		ln_noise = p[4];
		return 0;
	case 24:                          /* F1.3-G: u8 lane → u8 real line delay (to check the model; not readable on the device) */
		o[0] = lline[p[1] & 7];
		return 1;
	case 21:                          /* F1.3-A: i8 step sign (−1 "later" = sampling point earlier; 0 — none), u8 ps per step, u8 lstuck */
		lsign = (s8)p[1];
		lstep_ps = p[2];
		lstuck = p[3];
		return 0;
	case 22:                          /* F1.3-A: u32 number of writes to port 0x0103 */
		put32(o, lport_wr);
		return 4;
	case 16:                          /* F1-S return 1: u8 lane, i8 shift (0.1 sample), u8 amplitude in codes (0 — do not change) */
		lane_off[p[1] & 7] = (s8)p[2];
		if (n > 4)
			sine_amp = p[3];                        /* byte 4 present — the amplitude as given, including 0 (probe not on the output) */
		else if (n > 3 && p[3])
			sine_amp = p[3];
		return 0;
	case 15:                          /* F1-S, RTL trace: "H t hold" — the model's hold at this moment (cross-check without the end of the trace) */
		if (tr)
			fprintf(tr, "H %llu %u\n", (unsigned long long)tr_t(10), off_req ? 0u : 1u);
		return 0;
	case 14: {                        /* REBOOT path: c1_stock_now (Ch-009) → u32 */
		put32(o, (u32)c1_stock_now());
		return 4;
	}
	case 38:                          /* F2: FAST signal — u8 kind (0 sine, 1 constant, 2 form K3 — F2-O3), u8 span, u8 noise, u32 period, 1/1000 sample */
		fs_kind = p[1]; fs_amp = p[2]; fs_noise = p[3]; fs_per_m = get32(p + 4) ? get32(p + 4) : 1000370u;
		return 0;
	case 68: rc_clk_lo[p[1] & 7] = get32(p + 2); rc_clk_hi[p[1] & 7] = get32(p + 6); return 0;   /* P-3b: u8 lane, u32 clock from, u32 to (Hz) */
	case 67: fs_wx[p[1] & 7] = (s8)p[2]; return 0;   /* Sh4: u8 lane, i8 words */
	case 66: fs_follow = p[1]; return 0;   /* Sh4: see fs_follow */
	case 39: ff_fault = p[1]; return 0;   /* F2: upload fault for the parse test */
	case 80: {                        /* P-9 B1a: app loop — u32 passes, u32 µs per pass: series_poll → u8 running, u32 passes */
		u32 k, steps = get32(p + 1), us = get32(p + 5);
		for (k = 0; k < steps && series_running(); k++) {
			now_ns += (u64)us * 1000u;
			series_poll();
		}
		o[0] = (u8)series_running();
		put32(o + 1, k);
		return 5;
	}
	case 83: batt_g = p[1]; return 0;
	case 88: stop_calls = 0; stop_reenter = p[1]; return 0;   /* P-9 M N2: p[1] = 1 — the first csi_ring_stop calls series_abort again */
	case 89: put32(o, stop_calls); return 4;
	case 85: {                        /* P-9 B1b: the PC reads EP1 — u32 byte limit: stream steps (stream_step) and reading jobs in order */
		u32 mx = get32(p + 1), q = 0, idle = 0;
		if (!ep1)
			ep1 = malloc(64u << 20);
		if (mx > (64u << 20))
			mx = 64u << 20;
		while (idle < 2) {
			u32 before = q;
			if (u_ready)
				stream_step(2000);
			while (uq_t != uq_h && q + uq[uq_t % UQ].len <= mx) {
				memcpy(ep1 + q, uq[uq_t % UQ].p, uq[uq_t % UQ].len);
				q += uq[uq_t % UQ].len;
				uq_t++;
			}
			idle = q == before && (uq_t == uq_h || q + uq[uq_t % UQ].len > mx) ? idle + 1 : 0;
		}
		model_big = ep1; return q;
	}
	case 86: mem2_on = p[1]; return 0;
	case 90: {                        /* P-10 Z1: Wi-Fi — u32 count, u32 × count of module frames to "lose" (numbers since the stream opened): stream_step steps while the stream runs → blocks back to back */
		u32 k, nd = get32(p + 1);
		wifi_ndrop = nd < 64 ? nd : 64;
		for (k = 0; k < wifi_ndrop; k++)
			wifi_drop[k] = get32(p + 5 + 4 * k);
		wifi_n = 0;
		wifi_frames = 0;
		for (k = 0; k < 2000000u && stream_running() && !stream_on_usb(); k++)
			stream_step(2000);
		model_big = wifi_buf; return wifi_n;
	}
	case 87:                          /* P-9 B1b: USB cable — 0 unplugged (controller reset: jobs gone, stream_usb_gone), 1 plugged in */
		if (!p[1] && u_ready) {
			u_ready = 0;
			uq_t = uq_h;
			u_drops++;
			stream_usb_gone();
		} else if (p[1])
			u_ready = 1;
		return 0;
	case 84: fpga_gen_safe(1); return 0;   /* review B1a N1: like sys_reset (REBOOT, wdog.c) — before the processor reset */
	case 81: sf_kind = p[1]; sf_arg = get32(p + 2); sf_n = n >= 7 ? (p[6] ? p[6] : 1u) : 1u; return 0;   /* P-9 B1a: series frame fault */
	case 82: {                        /* P-9 B1a: events — u32 total, then 18 bytes each (u16 code, 16 bytes of fields) of the last ≤ 32 */
		u32 m = ev_n < 32 ? ev_n : 32, q = 4;
		put32(o, ev_n);
		for (u32 i = ev_n - m; i < ev_n; i++) {
			o[q] = (u8)evl[i % 64].code; o[q + 1] = (u8)(evl[i % 64].code >> 8);
			memcpy(o + q + 2, evl[i % 64].p, 16);
			q += 18;
		}
		return q;
	}
	case 65: ev_stuck = p[1]; return 0;   /* F2-T4: p[1] reads of 0x0400 with bit 0 = 1 */
	case 62:                          /* F2-T: zeros (i16, 1/16 code) and gains (i16, × 10 ppm) of 8 lanes by lane number */
		for (int q = 0; q < 8; q++) {
			ln_off16[q] = (s16)(p[1 + 2 * q] | p[2 + 2 * q] << 8);
			ln_gppm[q] = 10 * (s16)(p[17 + 2 * q] | p[18 + 2 * q] << 8);
		}
		return 0;
	case 60: for (int q = 0; q < 8; q++) fs_loff[q] = (s8)p[1 + q]; return 0;   /* F2-R4: offsets of the 8 lanes of the FAST signal, i8 codes */
	case 61: now_ns += (u64)get32(p + 1) * 1000u; return 0;   /* F2-R: model time forward by u32 µs (PC wait between reads) */
	case 9:                           /* design change without restarting the app (the ESP module loaded another one) */
		design = p[1];
		build = p[2] | (u32)p[3] << 8;
		mapv = p[4];
		return 0;
	}
	return 0;
}

static int rd_all(void *b, u32 n)
{
	u8 *q = b;
	while (n) {
		ssize_t k = read(0, q, n);
		if (k <= 0)
			return -1;
		q += k;
		n -= (u32)k;
	}
	return 0;
}
static void wr_all(const void *b, u32 n)
{
	const u8 *q = b;
	while (n) {
		ssize_t k = write(1, q, n);
		if (k <= 0)
			exit(3);
		q += k;
		n -= (u32)k;
	}
}

int main(void)
{
	struct sigaction sa = { 0 };
	static u8 in[70000], ctlout[140000];
	page = mmap((void *)PAGE, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
	if (page != (volatile u32 *)PAGE) {
		perror("mmap PIO page");
		return 3;
	}
	if (mmap((void *)(uintptr_t)MEM_POOL0_LO, MEM_POOL0_HI - MEM_POOL0_LO, PROT_READ | PROT_WRITE,
	         MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) != (void *)(uintptr_t)MEM_POOL0_LO) {
		perror("mmap capture buffer");
		return 3;
	}
	if (mmap((void *)(uintptr_t)MODEL_MEM2_LO, MODEL_MEM2_HI - MODEL_MEM2_LO, PROT_READ | PROT_WRITE,   /* P-9 B1b: second chunk */
	         MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) != (void *)(uintptr_t)MODEL_MEM2_LO) {
		perror("mmap second chunk");
		return 3;
	}
	/* after a processor reset: all port E pins released (fields 7, S0 §2); PE0 = 1 by the FPGA pull-up */
	page[0x890 / 4] = 0x77777777u; page[0x894 / 4] = 0x77777777u; page[(PE_DAT & 0xFFF) / 4] = 0x1;
	sa.sa_flags = SA_SIGINFO;
	sa.sa_sigaction = segv;
	sigaction(SIGSEGV, &sa, 0);
	sa.sa_sigaction = trap;
	sigaction(SIGTRAP, &sa, 0);
	prev = page[(PE_DAT & 0xFFF) / 4];
	mprotect((void *)PAGE, 4096, PROT_NONE);
	{
		const char *e = getenv("C1_EXT_SVC");
		if (e && sscanf(e, "%d,%d", &ext_out, &ext_in) != 2)
			ext_out = ext_in = -1;
		e = getenv("C1_CLK_LOCK_NS");
		if (e)
			clk_lock_ns = strtoull(e, 0, 10);
		e = getenv("C1_TRACE_GAP_MAX");
		if (e)
			tr_gap_max = strtoull(e, 0, 10);
		e = getenv("C1_BTN_ARM_NS");
		if (e)
			btn_arm_ns = strtoull(e, 0, 10);
		e = getenv("C1_LANES");                     /* build lane order "a,b,…" (design identity; S1 A6) */
		if (e && sscanf(e, "%hhu,%hhu,%hhu,%hhu,%hhu,%hhu,%hhu,%hhu", &lane_order[0], &lane_order[1], &lane_order[2],
		                &lane_order[3], &lane_order[4], &lane_order[5], &lane_order[6], &lane_order[7]) != 8)
			return 6;
		tr_path = getenv("C1_PIN_TRACE");
		if (tr_path) {                              /* as the loader leaves it (P-E4): PE0…PE3 outputs, PE0 = 1, D inputs */
			mprotect((void *)PAGE, 4096, PROT_READ | PROT_WRITE);
			page[0x890 / 4] = 0x77771111u; page[0x894 / 4] = 0; page[(PE_DAT & 0xFFF) / 4] = 0x1;
			prev = page[(PE_DAT & 0xFFF) / 4];
			mprotect((void *)PAGE, 4096, PROT_NONE);
		}
	}
	mk_caps();
	after_load();
	proto_init();
	app_start();
	for (;;) {
		u8 h[5];
		u32 n, k;
		if (rd_all(h, 5))
			return 0;
		n = get32(h + 1);
		if (n > sizeof in || rd_all(in, n))
			return 2;
		if (h[0] == 1) {
			outlen = 0;
			for (k = 0; k < n;) {
				u32 m = proto_room(), t = n - k < m ? n - k : m;
				proto_feed(in + k, t);
				k += t;
				if (!t)
					break;
			}
			proto_feed(in, 0);
			put32(h, outlen);
			wr_all(h, 4);
			wr_all(outbuf, outlen);
		} else {
			u32 m;
			model_big = 0;
			m = ctl(in, n, ctlout);
			put32(h, m);
			wr_all(h, 4);
			wr_all(model_big ? model_big : ctlout, m);
		}
	}
}
