/* Calibration of ADC lane zeros and gains — device program (lanecal.h; method — Ch-019 §5).
 *
 * Command LANECAL 0x0013: u8 op — 0 status, 1 start (u8 frames per lane and pass: 0 → 4 | 1…8), 2 stop. Reply — lc_status() (92 bytes).
 * The run goes step by step from the main loop (lanecal_poll). While it runs, PC commands that change the FPGA design, clock, generator, relays — E_BUSY (c1_cmds.c).
 * Needs the generator and the frame header (like RXCAL) and an applied section 8 (RXCAL) at each clock:
 * lane zeros and gains depend on the lane clocks (Ch-019 §2), so they are taken after the receiver calibration.
 *
 * At each clock 850 → 950 → 1000 MS/s:
 *   TB_SET (the receiver applies itself: rxcal_after_tb); section 8 of this clock is applied — otherwise refused "RXCAL first"; generator sine
 *   (GEN_SINE, CH1 on the generator output — the probe is always there); header 0x0A07 = 1; CH1 V/div (0x0300) by search: swing 100…205 codes
 *   without clipping (like RXCAL: ≤ 4 relay changes, safety rule item 11 — inside FPGA_REGW16);
 *   pass 1: for each lane 0x0A01 = lane, N stream frames (raw lane codes, before the FPGA design correction), fit of a sine of known frequency
 *   (rxcal_sine_fit) → amplitude and offset, mean over frames → coefficients (lanecal_coef: all lanes to the mean amplitude and
 *   the mean zero);
 *   pass 2 (check): N frames of each lane again; to their fit — the same correction the PC will do (lanecal_cor_q8, section 2
 *   as written): spread of corrected zeros ≤ 1 code and amplitudes within ±0.3 % — otherwise the whole calibration is refused.
 * Then the generator is off, 0x0A07 = 0, 0x0A01 = 0, CH1 → 0; the FPGA design file — the previous one with the section-2 entries of these clocks replaced (rxcal_store_file:
 * the same write as RXCAL's, Ch-013 §9); the clock — the previous one; applying.
 * Any refusal: the same safe state, the file is not written, the previous section is applied (or the correction is off).
 *
 * Applying (Ch-019 §3; after FPGA design admission, after every TB_SET, after a write of 0x0101/0x0102/0x0107 and of the level/hysteresis
 * 0x0414…0x0416): the FPGA design does not correct the frame — the PC corrects it by section 2; the trigger — by place thresholds 0x0460… (
 * 0x0450 bit 2): section 2 of the EXACT rate (the nearest is not substituted), place p → lane 0x0108 + p, threshold = the smallest
 * raw code whose corrected value ≥ the level (lanecal_thr16), a 32-byte write and read back. No section, no file, a foreign file,
 * two channels — thresholds without correction (T = level, lo) and "not calibrated". An FPGA design without per-place thresholds — nothing is written. */
#include "hw.h"
#include "proto.h"
#include "lanecal.h"
#include "rxcal.h"
#include "fpga_cmds.h"
#include "c1_cmds.h"
#include "fpga_csi.h"
#include "ms5351.h"

typedef long long lc_s64_t;

#define C_FPGA_REGW16 0x0F59
#define C_FPGA_REGR16 0x0F5A
#define C_CAPTURE     0x0F53
#define C_GEN_SINE    0x0F5D
#define CAP_LINES     2u
#define CAP_TMO_MS    2000u
#define FRAME_N       (CAP_LINES * CSI_LINE)
#define HDR_N         16u
#define CH1_START     7u
#define CH1_MIN       5u
#define CH1_MAX       10u
#define PP_LO         100u                  /* smaller swing — finer V/div (like RXCAL: 2·PP_MIN + PP_MIN/2) */
#define PP_MIN        40u
#define PP_MAX        205u

static const u32 rates[LC_NRATES] = { 850000u, 950000u, 1000000u };

static u8 ob[64];
static const char *last_why;
static int fc(u16 c, const u8 *p, u32 n)
{
	struct cmd_result r = { ob, 0, 0, 0 };
	int e = fpga_cmd(c, p, n, &r);
	last_why = r.text;
	return e;
}
static int wn(u16 a, const u8 *d, u32 n)
{
	u8 p[2 + 16];
	if (n > 16)
		return -1;
	p[0] = (u8)a;
	p[1] = (u8)(a >> 8);
	memcpy(p + 2, d, n);
	return fc(C_FPGA_REGW16, p, 2 + n) ? -1 : 0;
}
static int w1(u16 a, u8 v) { return wn(a, &v, 1); }
static int rn(u16 a, u8 *d, u32 n)
{
	u8 p[3] = { (u8)a, (u8)(a >> 8), (u8)n };
	if (fc(C_FPGA_REGR16, p, 3))
		return -1;
	memcpy(d, ob, n);
	return 0;
}
static u32 get32(const u8 *p) { return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }
static void put32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }

static int order_read(u8 ord[8])            /* 0x0108…0x010F: place → lane; permutation 0…7 */
{
	u32 i, seen = 0;
	if (rn(0x0108, ord, 8))
		return -1;
	for (i = 0; i < 8; i++)
		seen |= ord[i] < 8 ? 1u << ord[i] : 0x100u;
	return seen == 0xFFu ? 0 : -1;
}

static int has_thr(void)                     /* 0x0450 bit 2: comparator thresholds per place 0x0460… (FAST since F2-T) */
{
	u8 c[16], v = 0;
	return c1_design(c, 0, 0, 0) && !rn(0x0450, &v, 1) && (v & 4);
}

/* ---- applying ---- */
static struct { u32 state, ksps, id; u8 ord[8]; struct lc_sec s; u16 th[16]; const char *why; } A;

/* Place thresholds from the level 0x0414 and hysteresis 0x0416 (read from the FPGA design) and the place coefficients (NULL — no correction). → 0 valid. */
static int thr_set(const struct lc_bus *place[8])
{
	u8 lh[3], b[32], rb[32], ev, off;
	u32 k;
	int bad;
	if (rn(0x0414, lh, 3) || rn(0x0400, &ev, 1))
		return -1;
	lanecal_thr16(lh[0], lh[2], place, A.th);
	for (k = 0; k < 16; k++) {
		b[2 * k] = (u8)A.th[k];
		b[2 * k + 1] = (u8)(A.th[k] >> 8 & 1u);
	}
	/* review F2-T: thresholds take effect byte by byte at once — they are written with the event off. If the event is on (0x0400
	 * bit 0), it is turned off for the write and the read-back and turned on with the same byte 0x0400 (a write of 0x0400 does not reset
	 * the event count 0x0440, fst_trig.v ecnt). If it did not turn off — the thresholds are not touched. */
	/* the thresholds in the FPGA design are already the same — the event is not touched (no write needed) */
	if (rn(0x0460, rb, 16) || rn(0x0470, rb + 16, 16))
		return -1;
	for (k = 0; k < 32 && (rb[k] & (k & 1 ? 1u : 0xFFu)) == b[k]; k++)
		;
	if (k == 32)
		return 0;
	off = ev & 0xFEu;
	/* review F2-T3: refusal after the off write (read-back failed or bit 0 not cleared) — the event is restored with the same byte ev
	 * (an attempt: with FPGA design admission dropped or the bus busy the write will be refused too — state LCA_ERROR in the status) */
	if ((ev & 1u) && (wn(0x0400, &off, 1) || rn(0x0400, &off, 1) || (off & 1u))) {
		wn(0x0400, &ev, 1);
		return -1;
	}
	bad = wn(0x0460, b, 16) || wn(0x0470, b + 16, 16) || rn(0x0460, rb, 16) || rn(0x0470, rb + 16, 16);
	for (k = 0; !bad && k < 32; k++)
		if ((rb[k] & (k & 1 ? 1u : 0xFFu)) != b[k])
			bad = 1;
	if ((ev & 1u) && wn(0x0400, &ev, 1))
		bad = 1;
	return bad ? -1 : 0;
}

static void apply_rate(u32 ksps)
{
	const u8 *f;
	const struct lc_bus *pl[8];
	u32 len = 0, st = 0, p;
	u8 ch = 0;

	memset(&A, 0, sizeof A);
	A.ksps = ksps;
	if (!fpga_is_armed()) {
		A.state = LCA_NONE;
		A.why = "no family design admitted";
		return;
	}
	if (!has_thr()) {
		A.state = LCA_NO_BLOCK;
		A.why = "no per-place trigger thresholds in this design (0x0450 bit 2): trigger on raw codes; the PC corrects data by section 2 (S5 4)";
		return;
	}
	f = rxcal_file_cur(&len, &st);
	if (!ksps || !f || !lanecal_sec_get(f, len, ksps * 1000u, &A.s) || rn(0x0107, &ch, 1) || (ch & 1)) {
		A.state = thr_set(0) ? LCA_ERROR : LCA_NOT_CAL;
		A.why = A.state == LCA_ERROR ? "trigger thresholds 0x0460.. not set (write or read-back)" :
		        !ksps ? "ADC clock not set by the app (TB_SET): thresholds without correction, not calibrated" :
		        !f ? (st == RXFC_NONE ? "no calibration file: thresholds without correction, not calibrated" :
		              "calibration file not of this device/design or broken: thresholds without correction, not calibrated") :
		        (ch & 1) ? "two channels (0x0107 bit 0): thresholds without correction" :
		        "no buscorr section (2) for this exact rate: thresholds without correction, not calibrated";
		memset(&A.s, 0, sizeof A.s);
		return;
	}
	if (order_read(A.ord)) {
		thr_set(0);
		A.state = LCA_ERROR;
		A.why = "lane order 0x0108 not read or not a permutation of 0..7: thresholds without correction";
		return;
	}
	{                                                   /* Sh4: section 2 was taken with another RXCAL (clocks, duty) — do not apply as valid */
		u32 duty = 0xFFu, id = rxcal_link_id(f, len, ksps * 1000u, &duty);
		if (!A.s.linked || !id || id != A.s.rxcal_id || duty != A.s.duty) {
			A.state = thr_set(0) ? LCA_ERROR : LCA_NOT_CAL;
			A.why = A.state == LCA_ERROR ? "trigger thresholds 0x0460.. not set (write or read-back)" :
			        !A.s.linked ? "buscorr section has no link to a receive calibration (made before Sh4): thresholds without correction, calibrate again" :
			        "buscorr section was taken at another receive calibration (RXCAL changed since): thresholds without correction, run LANECAL again";
			memset(&A.s, 0, sizeof A.s);
			return;
		}
	}
	for (p = 0; p < 8; p++)
		pl[p] = &A.s.bus[A.ord[p]];
	if (thr_set(pl)) {
		A.state = LCA_ERROR;
		A.why = "trigger thresholds 0x0460.. not set (write or read-back)";
		return;
	}
	A.id = rxcal_file_crc(f, len);
	A.state = LCA_APPLIED;
	A.why = "buscorr applied: trigger thresholds per place; the PC corrects data by section 2";
}

/* ---- calibration ---- */
enum { L_BEGIN, L_RATE, L_RANGE, L_PASS, L_RATE_END, L_STORE };
static struct {
	u32 state, stage, ri, lane, pass, k, nfr, frames, write, id, stop, prev_ksps, ch1, ch1_tries, ch1_down;
	u64 rn, rd;
	u8 ord[8];
	lc_s64_t acc_a[8], acc_c[8];
	s32 amp[2][8], mean[2][8];
	struct lc_sec sec[LC_NRATES];
	s32 spread_q8[LC_NRATES], gdev_ppm[LC_NRATES];
	const char *why;
} J;

int lanecal_busy(void) { return J.state == LCS_RUN; }

static int frame_ok(const u8 *b)
{
	u8 x = 0;
	for (u32 i = 0; i < HDR_N; i++)
		x ^= b[i];
	return b[0] == 0x46 && b[1] == 0x23 && (b[2] >> 4) == 1 && !x;
}

static int grab(u32 *pp)
{
	u8 p[16] = { 0x01, 0, 0, 0 };
	const u8 *b = (const u8 *)CAP_BUF_LO;
	u32 i, lo = 255, hi = 0;

	p[4] = CAP_LINES;
	p[8] = (u8)CAP_TMO_MS;
	p[9] = (u8)(CAP_TMO_MS >> 8);
	if (fc(C_CAPTURE, p, 16))
		return -1;
	if (ob[16] | ob[17] | ob[18] | ob[19]) {
		last_why = "capture: error (no PCLK / timeout)";
		return -1;
	}
	if (!frame_ok(b)) {
		last_why = "frame header (S1 A8.4) not valid";
		return -1;
	}
	J.frames++;
	if (pp) {
		for (i = HDR_N; i < FRAME_N; i++) {
			if (b[i] < lo)
				lo = b[i];
			if (b[i] > hi)
				hi = b[i];
		}
		*pp = (lo <= 1 || hi >= 254) ? 0xFFFFu : hi - lo;
	}
	return 0;
}

static void fail(const char *why)
{
	J.why = why;
	J.state = LCS_FAIL;
}

static void quiet(void)
{
	u8 z = 0;
	fc(C_GEN_SINE, &z, 1);
	w1(0x0A07, 0);
	w1(0x0A01, 0);
	w1(0x0300, 0);
}

static char why_buf[160];

static void finish(void)
{
	u8 o[40];
	struct cmd_result r = { o, 0, 0, 0 };
	u32 now;
	quiet();
	now = (ms5351_clk0() + 50u) / 100u;
	if (J.prev_ksps && J.prev_ksps != now) {
		if (c1_tb_set(J.prev_ksps, o, &r) != OK || r.detail != C1_TB_OK) {     /* applying (receiver and lanes) — inside TB_SET */
			ksnprintf(why_buf, sizeof why_buf, "%s; ADC clock NOT returned to the one before calibration", J.why ? J.why : "");
			J.why = why_buf;
		}
	} else
		apply_rate(now);
}

void lanecal_abort(const char *why)
{
	if (J.state != LCS_RUN)
		return;
	J.why = why;
	J.state = LCS_STOPPED;
	finish();
}

static u32 file_build(const u8 *old, u32 old_len, u8 *out, u32 cap, u32 *len)
{
	u32 sid[4];
	if (rxcal_boot_sid(sid))
		return 1;
	return lanecal_file_build(old, old_len, sid, rxcal_build_now(), J.sec, LC_NRATES, out, cap, len) ? 1u : 0u;
}

/* Pass 2 check (Ch-019 §5): the section-2 correction (as the PC) applied to the pass-2 fits. → 0 valid. */
static int verify(void)
{
	const struct lc_sec *s = &J.sec[J.ri];
	s32 c[8], a[8], cmin = 0x7FFFFFFF, cmax = -0x7FFFFFFF - 1;
	lc_s64_t sa = 0;
	u32 l, worst = 0;
	for (l = 0; l < 8; l++) {
		c[l] = lanecal_cor_q8(J.mean[1][l], &s->bus[l]);
		a[l] = (s32)(((lc_s64_t)J.amp[1][l] * s->bus[l].gain_q14 + 8192) / 16384);
		cmin = c[l] < cmin ? c[l] : cmin;
		cmax = c[l] > cmax ? c[l] : cmax;
		sa += a[l];
	}
	for (l = 0; l < 8; l++) {
		lc_s64_t d = (lc_s64_t)a[l] * 8 - sa;
		u32 ppm = (u32)((d < 0 ? -d : d) * 1000000 / (sa ? sa : 1));
		if (ppm > worst)
			worst = ppm, J.lane = l;
	}
	J.spread_q8[J.ri] = cmax - cmin;
	J.gdev_ppm[J.ri] = (s32)worst;
	if (cmax - cmin > LC_SPREAD_MAX_Q8) {
		fail("check: corrected bus zeros spread more than 1 code (frames of pass 2) - not written");
		return -1;
	}
	if (worst > LC_GAIN_TOL_PPM) {
		fail("check: a corrected bus amplitude is more than 0.3 % off the mean (frames of pass 2) - not written");
		return -1;
	}
	return 0;
}

static void step_job(void)
{
	u8 o[40], e8;
	struct cmd_result r = { o, 0, 0, 0 };
	const u8 *b = (const u8 *)CAP_BUF_LO;
	u32 pp, l, bad, slot = 0;
	s32 am, me;
	u64 ts;

	if (J.stop) {
		J.why = "stopped by command";
		J.state = LCS_STOPPED;
		return;
	}
	if (rxcal_batt_pct() < RXCAL_BATT_MIN_PCT) {
		fail("battery below 40 %: nothing would be written - stopped");
		return;
	}
	switch (J.stage) {
	case L_BEGIN:
		J.ri = 0;
		J.stage = L_RATE;
		return;
	case L_RATE:
		if (c1_tb_set(rates[J.ri], o, &r) != OK || r.detail != C1_TB_OK || (ms5351_clk0() + 50u) / 100u != rates[J.ri]) {
			fail(r.detail == C1_TB_SAFE95 ? "TB_SET: MS5351M fell back to 95 MHz - data would go to a wrong rate section" :
			     r.text ? r.text : "TB_SET: clock not the one asked");
			return;
		}
		if (rxcal_applied_ksps() != rates[J.ri]) {
			fail("receive delays (RXCAL section 8) not applied at this rate: run RXCAL first (bus zeros and gains depend on them)");
			return;
		}
		e8 = 1;
		if (fc(C_GEN_SINE, &e8, 1)) {
			fail(last_why ? last_why : "GEN_SINE failed");
			return;
		}
		J.rn = (u64)get32(ob + 1) * get32(ob + 5);         /* f/fs = CLK1·K / (2048 · 10 · ADC clock) — like RXCAL */
		J.rd = 20480ull * ms5351_clk0();
		if (w1(0x0A07, 1) || w1(0x0A01, 0) || order_read(J.ord)) {
			fail(last_why ? last_why : "0x0A07/0x0A01 not written or lane order 0x0108 not a permutation");
			return;
		}
		J.ch1 = CH1_START;
		J.ch1_tries = J.ch1_down = 0;
		J.stage = L_RANGE;
		return;
	case L_RANGE:
		if (w1(0x0300, (u8)J.ch1) || grab(&pp)) {
			fail(last_why ? last_why : "CH1 range / capture");
			return;
		}
		J.ch1_tries++;
		if (pp > PP_MAX) {
			if (J.ch1 > CH1_MIN && J.ch1_tries < 4) {
				J.ch1--;
				J.ch1_down = 1;
				return;
			}
			fail("CH1: the sine is clipped or above 80 % at every V/div tried");
			return;
		}
		if (pp < PP_LO && !J.ch1_down && J.ch1 < CH1_MAX && J.ch1_tries < 4) {
			J.ch1++;
			return;
		}
		if (pp < PP_MIN) {
			fail("no sine on CH1 (generator output to CH1 expected): amplitude below 40 codes");
			return;
		}
		J.pass = 0;
		J.lane = 0;
		J.k = 0;
		memset(J.acc_a, 0, sizeof J.acc_a);
		memset(J.acc_c, 0, sizeof J.acc_c);
		J.stage = L_PASS;
		return;
	case L_PASS:                                    /* one frame of lane J.lane */
		if (!J.k && w1(0x0A01, (u8)J.lane)) {
			fail(last_why ? last_why : "0x0A01 not written");
			return;
		}
		if (grab(0)) {
			fail(last_why);
			return;
		}
		ts = b[6] | (u64)b[7] << 8 | (u64)b[8] << 16 | (u64)b[9] << 24 | (u64)b[10] << 32;
		for (l = 0; l < 8; l++)
			if (J.ord[l] == J.lane)
				slot = l;
		if (rxcal_sine_fit(b + HDR_N, FRAME_N - HDR_N, ts, slot, J.rn, J.rd, &am, &me)) {
			fail("no sine on a lane frame (amplitude below 8 codes or not a sine)");
			return;
		}
		J.acc_a[J.lane] += am;
		J.acc_c[J.lane] += me;
		if (++J.k < J.nfr)
			return;
		J.amp[J.pass][J.lane] = (s32)((J.acc_a[J.lane] + J.nfr / 2) / J.nfr);
		J.mean[J.pass][J.lane] = (s32)(J.acc_c[J.lane] / (lc_s64_t)J.nfr);
		J.k = 0;
		if (++J.lane < 8)
			return;
		J.lane = 0;
		if (J.pass == 0) {
			if (lanecal_coef(J.amp[0], J.mean[0], rates[J.ri] * 1000u, &J.sec[J.ri], &bad)) {
				for (l = 0; l < 8; l++)
					if (bad >> l & 1)
						J.lane = l;
				fail("a lane amplitude or zero is too far from the others (gain beyond 20 % or zero beyond 48 codes): not an ADC bus mismatch");
				return;
			}
			memset(J.acc_a, 0, sizeof J.acc_a);
			memset(J.acc_c, 0, sizeof J.acc_c);
			J.pass = 1;
			return;
		}
		if (verify())
			return;
		J.stage = L_RATE_END;
		return;
	case L_RATE_END:
		w1(0x0A01, 0);
		{                                           /* Sh4: link to the RXCAL of this clock — the number and duty from the file it was taken with */
			u32 len = 0, st = 0, duty = 0xFFu, id = 0;
			const u8 *f = rxcal_file_cur(&len, &st);
			if (f)
				id = rxcal_link_id(f, len, rates[J.ri] * 1000u, &duty);
			if (!id) {
				fail("RXCAL sections 8 and 1 of this rate are not in the file: bus zeros cannot be tied to the receive calibration");
				return;
			}
			J.sec[J.ri].rxcal_id = id;
			J.sec[J.ri].duty = (u8)duty;
			J.sec[J.ri].linked = 1;
		}
		if (++J.ri < LC_NRATES) {
			J.stage = L_RATE;
			return;
		}
		J.stage = L_STORE;
		return;
	case L_STORE:
		quiet();
		J.write = rxcal_store_file(file_build, &J.id);
		if (J.write != RXW_OK) {
			fail(J.write == RXW_BATT ? "battery below 40 %: file not written" :
			     J.write == RXW_NO_STORE ? "no disk write in this app: file not written" :
			     "calibration file not written (see write code)");
			return;
		}
		J.why = "bus zeros and gains calibrated and verified at 850/950/1000, file written";
		J.state = LCS_DONE;
		return;
	}
}

void lanecal_poll(void)
{
	if (J.state != LCS_RUN)
		return;
	step_job();
	if (J.state != LCS_RUN)
		finish();
}

/* Status (92 bytes): u8 state LCS_*, stage, clock (index), lane, pass, u8 write RXW_*, u8 applying LCA_*, u8 frames per lane,
 * u32 frames total, u32 calibration number of the written file, u32 applied clock (kS/s), u8 applied place order [8],
 * 3 × 4 bytes: spread of pass-2 corrected zeros (codes × 256), 3 × 4: the largest deviation of the corrected amplitude (ppm),
 * u32 lanes that hit the limit (bits), 36 bytes — section 2 of the last clock taken. Text — the reason. */
static int lc_status(struct cmd_result *r)
{
	u8 *o = r->out;
	u32 i, ri = J.ri < LC_NRATES ? J.ri : LC_NRATES - 1;
	memset(o, 0, 92);
	o[0] = (u8)J.state;
	o[1] = (u8)J.stage;
	o[2] = (u8)J.ri;
	o[3] = (u8)J.lane;
	o[4] = (u8)J.pass;
	o[5] = (u8)J.write;
	o[6] = (u8)A.state;
	o[7] = (u8)J.nfr;
	put32(o + 8, J.frames);
	put32(o + 12, J.id);
	put32(o + 16, A.ksps);
	memcpy(o + 20, A.ord, 8);
	for (i = 0; i < LC_NRATES; i++) {
		put32(o + 28 + 4 * i, (u32)J.spread_q8[i]);
		put32(o + 40 + 4 * i, (u32)J.gdev_ppm[i]);
	}
	put32(o + 52, 0);                                   /* was: the limit mask of the correction registers; there is no correction in the FPGA design (Ch-019 §3) */
	put32(o + 56, J.sec[ri].rate_hz);
	for (i = 0; i < 8; i++) {
		o[60 + 4 * i] = (u8)J.sec[ri].bus[i].offset_q8;
		o[61 + 4 * i] = (u8)((u16)J.sec[ri].bus[i].offset_q8 >> 8);
		o[62 + 4 * i] = (u8)J.sec[ri].bus[i].gain_q14;
		o[63 + 4 * i] = (u8)(J.sec[ri].bus[i].gain_q14 >> 8);
	}
	r->out_len = 92;
	r->text = J.state == LCS_IDLE ? A.why : J.why;
	return OK;
}

int lanecal_cmd(const u8 *p, u32 n, struct cmd_result *r)
{
	u8 c[16];
	u32 nfr;

	if (n < 1)
		return E_BAD_LEN;
	if (p[0] == 0)
		return n == 1 ? lc_status(r) : E_BAD_LEN;
	if (p[0] == 2) {
		if (n != 1)
			return E_BAD_LEN;
		if (J.state == LCS_RUN)
			J.stop = 1;
		return lc_status(r);
	}
	if (p[0] != 1 || n > 2)
		return E_BAD_ARG;
	nfr = n > 1 && p[1] ? p[1] : LC_FRAMES_DEF;
	if (nfr > LC_FRAMES_MAX) {
		r->text = "frames per lane 1..8";
		return E_BAD_ARG;
	}
	if (J.state == LCS_RUN) {
		r->text = "calibration already running";
		return E_BUSY;
	}
	if (!c1_design(c, 0, 0, 0)) {
		r->text = "no family design admitted: FPGA_ARM first";
		return E_STATE;
	}
	if (!(c[4] & 1) || !(c[4] & 8) || c[10] != 11) {
		r->text = "design without generator (0x0034 bit 0, 2^11 form) or frame header (bit 3)";
		return E_STATE;
	}
	if (rxcal_batt_pct() < RXCAL_BATT_MIN_PCT) {
		r->text = "battery below 40 %: calibration is not started (it could not be written)";
		return E_STATE;
	}
	memset(&J, 0, sizeof J);
	J.state = LCS_RUN;
	J.stage = L_BEGIN;
	J.nfr = nfr;
	J.prev_ksps = (ms5351_clk0() + 50u) / 100u;
	J.why = "running";
	return lc_status(r);
}

int lanecal_after_tb(u32 ksps)
{
	if (J.state == LCS_RUN)                         /* no correction during the measurement (the lane stream is raw), it is set at the end */
		return 0;
	apply_rate(ksps);
	return A.state == LCA_ERROR ? -1 : 0;
}

void lanecal_after_arm(void) { apply_rate((ms5351_clk0() + 50u) / 100u); }

int lanecal_apply_state(void) { return (int)A.state; }

void lanecal_after_order(void)
{
	if (J.state != LCS_RUN && A.state != LCA_NONE && A.state != LCA_NO_BLOCK)
		apply_rate(A.ksps);
}

u32 lanecal_caps_json(char *buf, u32 size)
{
	static const char *const as[] = { "none", "applied", "not calibrated", "error", "no thresholds in design" };
	static const char *const js[] = { "idle", "running", "done", "failed", "stopped" };
	u32 i;
	int k = ksnprintf(buf, size, ",\"lane_cal\":{\"cmd\":%u,\"apply\":\"%s\",\"in_design\":%s,\"rate_ksps\":%u,\"id\":%u,\"why\":\"%s\"",
	                  C_LANECAL, as[A.state < 5 ? A.state : 0], A.state != LCA_NONE && A.state != LCA_NO_BLOCK ? "true" : "false",
	                  A.ksps, A.id, A.why ? A.why : "");
	if (k < 0 || (u32)k >= size)
		return 0;
	k += ksnprintf(buf + k, size - (u32)k, ",\"place_lane\":[%u,%u,%u,%u,%u,%u,%u,%u],\"th\":[",
	               A.ord[0], A.ord[1], A.ord[2], A.ord[3], A.ord[4], A.ord[5], A.ord[6], A.ord[7]);
	for (i = 0; i < 16 && (u32)k < size; i++)
		k += ksnprintf(buf + k, size - (u32)k, "%s%u", i ? "," : "", A.th[i]);
	/* section 2 of the applied rate per lane [offset_q8, gain_q14] — the PC corrects the data with it; without a section — empty */
	if ((u32)k < size)
		k += ksnprintf(buf + k, size - (u32)k, "],\"buscorr\":[");
	for (i = 0; A.state == LCA_APPLIED && i < 8 && (u32)k < size; i++)
		k += ksnprintf(buf + k, size - (u32)k, "%s[%d,%u]", i ? "," : "", A.s.bus[i].offset_q8, A.s.bus[i].gain_q14);
	if ((u32)k < size)
		k += ksnprintf(buf + k, size - (u32)k, "],\"job\":\"%s\",\"job_why\":\"%s\",\"write\":%u}",
		               js[J.state < 5 ? J.state : 0], J.why ? J.why : "", J.write);
	return (u32)k < size ? (u32)k : 0;
}
