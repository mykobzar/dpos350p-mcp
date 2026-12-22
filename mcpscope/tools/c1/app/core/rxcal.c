/* Calibration of ADC lane receive delays — device program (rxcal.h; Ch-013 K2, section 8, writing).
 *
 * Command RXCAL 0x0012 ("calibrate"): u8 op — 0 state, 1 start (u8 sweep step 0 → 4 | 1, 2, 4, 8; u8 frames per position
 * 0 → 2 | 1…4; u8 method 0 → 1 | 1; 2 — placeholder of the second method, E_UNSUPPORTED; u8 K3 frame pairs per lane 0 → 16 | 1…32;
 * F2-U5: u8 capture duty 0 → the design reset value | 1 = 4/4, 3 = 3/5 — set at every clock instead of the reset value and written into section 1), 2 — stop.
 * Answer — rx_status() (296 bytes, F2-O3).
 * The start runs step by step from the main loop (rxcal_poll): communication does not stall while the sweep runs. While the calibration runs, PC commands that change
 * the design, clock, generator, relays or capture memory get E_BUSY (rxcal_cmd_ok_while_busy).
 *
 * Sweep (Ch-013 K2) at each clock 850 → 950 → 1000 MS/s:
 *   TB_SET (c1_tb_set: wait for the clock start and 10 ms of stability); the design's generator sine (GEN_SINE, CH1 on the generator output —
 *   the probe is always there); frame header 0x0A07 = 1; V/div of CH1 (0x0300) chosen by the frame swing of lane 0 (relays — by safety rule 11 inside
 *   FPGA_REGW16); for each lane and each edge (0x0100) — positions 0, step, …, 127 (0x0103 steps in chunks ≤ 16 waiting for
 *   0x0106 = 0 and checking 0x0110+n, № 273), at each — stream frames of one lane (0x0A01, CAPTURE 2 lines), glitch samples by the second
 *   difference (rxcal_calc.c). Choice — rxcal_pick_lane; "glitches everywhere" on both edges of any lane — refusal of the whole calibration. Background and bands —
 *   only for choosing the position (conclusion (a) "position chosen"). Data check (conclusion (b) "lane data usable", Sh4) —
 *   8 frames at the chosen edge and position of each calibrated lane: the frame is fitted with a sine of known frequency, a wrong
 *   sample — |x − sine| > T (RXCAL_WRONG_T16); the decision is absolute: 0 wrong. Glitch kind ("ADC/receive")
 *   and comparison with the background are not part of the decision. The code swing in the check is measured and written: ≥ RXCAL_SPAN_MIN — "full scale".
 *   Then (F1.4-R, K5) the integer lane shift: by the sine — δ of each lane from place 0 (0x0108), a lane with δ ≈ −8 (late by a PCLK word) —
 *   a bit in early_mask, 0x0130 written (read back) and measured again: the stream δ did not change (on the BASE design 0x0130 does not act on the stream), otherwise
 *   refusal; a lane with δ neither near 0 nor near −8 — "not calibrated" (margin 0). Sh4: the word after the mask is checked where it is assembled — in
 *   a FAST frame (J_WORD); "checked" — only after that (on a design without a FAST frame there is no word — "checked" is not set).
 *   F2-O (Ch-013 K3, order K2 → K3 → K2 → K5 per review V1): after the check of the first K2 — lane clocks (k3_step): fraction of each
 *   lane by the sine (frame pairs with the reference), 0x0104 steps towards the median of fractions, up to 60 rounds, remainder ≤ 1 step (the round that converged is a fresh measurement,
 *   no separate check); then K2 again at the new clocks (K4: the data band moves with the lane clock) and its check, then K5. Lane clocks,
 *   0x0102 and 0x0101 at the start of each ADC clock — the design reset values (the calibration does not depend on the previous file).
 *   F2-O3: measure of a pair — difference of the lane and the reference by each tone of the K3 waveform, whole periods of the measuring tone — by the tone 1 difference
 *   (rxcal_tone2_rel; the previous reduction of frame δ individually drove "one word" lanes at 850 to the edge 0…127 — device, F2-O). The time of tone 1
 *   over the time of the measuring tone per lane (lane phase at low frequency) — only in the state (bytes 272…295), not part of the calibration. A lane not converged by K3 — "not
 *   calibrated by K3" (clock — reset value), this is said in the summary line and in the state (bytes 164…).
 *   Then the generator is off, 0x0A07 = 0, 0x0A01 = 0; after the three clocks — CH1 to the coarsest (0), file (sections 8 and 1), write, clock — the previous.
 * Any refusal: generator off, CH1 → 0, 0x0A07/0x0A01 → 0, the calibration from the previous file is applied (or the reset values).
 *
 * Application (rule 3): after design admission (FPGA_ARM) and after each TB_SET — section 1 "timing" of the exact frequency (F2-O:
 * 0x0104 steps up to dly, check 0x0118+n; 0x0102 ← rot, 0x0101 ← duty; no section — lane clocks, 0x0102, 0x0101 to reset values), then
 * section 8: 0x0100 ← edge_mask, 0x0103 steps up to data_dly (chunks ≤ 16, wait 0x0106, check 0x0110+n), 0x0130 ← early_mask, read back.
 * No file, a foreign or unusable file, no section for the frequency — reset values (0x0100 = 0, lines 0, 0x0130 = 0) and "not calibrated".
 * The clock after load is not known to the app (ms5351_clk0() = 0) — registers are not touched (they hold the design reset values), "not calibrated". */
#include "hw.h"
#include "proto.h"
#include "rxcal.h"
#include "fpga_cmds.h"
#include "c1_cmds.h"
#include "fpga_csi.h"
#include "ms5351.h"

typedef long long rx64;

#ifndef ALIGNED
#define ALIGNED(n) __attribute__((aligned(n)))   /* model on the PC: its own hw.h */
#endif

#define C_FPGA_REGW16 0x0F59
#define C_FPGA_REGR16 0x0F5A
#define C_CAPTURE     0x0F53
#define C_GEN_SINE    0x0F5D
#define CAP_LINES     2u
#define CAP_TMO_MS    2000u
#define FRAME_N       (CAP_LINES * CSI_LINE)
#define HDR_N         16u
#define CH1_START     7u                    /* 100 mV/div — as on the bench (scenarios.CH1_START) */
#define CH1_MIN       5u
#define CH1_MAX       10u
#define RANGE_TRIES   6u                    /* Sh4: V/div changes at most (was 4): towards a swing ≥ RXCAL_SPAN_MIN we go finer step by step */
#define PP_MIN        40u                   /* smaller swing — "no signal" (bench SINE_PP_MIN) */
#define PP_MAX        250u                  /* Sh4: without clipping (grab sets 0xFFFF at 0/255 at the edge) — swing up to 250 codes; was 205 (80 %), but the signal is full-scale */
#define QWAIT_N       1000u                 /* reads of 0x0106 before "queue did not empty" (as bench delay_step) */

static const u32 rates[RXCAL_NRATES] = { 850000u, 950000u, 1000000u, 800000u };   /* 800 — at the end: indices 0…2 and the state layout unchanged */
static const u8 rate_order[RXCAL_NRATES] = { 3, 0, 1, 2 };   /* capture order: 800 first — 1000 stays last, as before (the clock "after" and the application) */

/* ---- accesses to the design: the same commands as the PC (fpga_cmd) — with their admission, write check (c1_writable), relay settling ---- */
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
static u32 get32(const u8 *p) { return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }
static int w1(u16 a, u8 v) { return wn(a, &v, 1); }
static int rn(u16 a, u8 *d, u32 n)
{
	u8 p[3] = { (u8)a, (u8)(a >> 8), (u8)n };
	if (fc(C_FPGA_REGR16, p, 3))
		return -1;
	memcpy(d, ob, n);
	return 0;
}
static int qwait(void)                      /* step queue empty: 0x0106 bit 0 = 0 */
{
	u8 v;
	for (u32 i = 0; i < QWAIT_N; i++) {
		if (rn(0x0106, &v, 1))
			return -1;
		if (!(v & 1))
			return 0;
	}
	return -1;
}
/* Lane data line → position t: read the counter, steps in chunks ≤ 16, wait for the queue, re-read (№ 273: extra bytes with a full
 * queue are lost, the counter does not lie). → 0 — counter = t. */
static int lane_goto(u32 lane, u32 t)
{
	u8 cur, buf[16];
	for (u32 round = 0; round < 24; round++) {
		u32 k, n;
		if (qwait() || rn((u16)(0x0110 + lane), &cur, 1))
			return -1;
		cur &= 0x7F;
		if (cur == t)
			return 0;
		n = cur < t ? t - cur : cur - t;
		if (n > 16)
			n = 16;
		for (k = 0; k < n; k++)
			buf[k] = (u8)((cur < t ? 0x80u : 0u) | lane);   /* bit 7 — "later" */
		if (wn(0x0103, buf, n))
			return -1;
	}
	return -1;
}

/* F2-O (Ch-013 K3): lane clock line → position t: port 0x0104, byte {bit 7 — later, bit 3 = 0 (not the PE0 output clock!), bits 2:0 —
 * lane}, read 0x0118+n; in chunks ≤ 16 waiting for the queue, as lane_goto (the queue is shared with 0x0103). → 0 — counter = t. */
static int clk_goto(u32 lane, u32 t)
{
	u8 cur, buf[16];
	if (lane > 7 || t > RXCAL_POS_MAX)
		return -1;
	for (u32 round = 0; round < 24; round++) {
		u32 k, n;
		if (qwait() || rn((u16)(0x0118 + lane), &cur, 1))
			return -1;
		cur &= 0x7F;
		if (cur == t)
			return 0;
		n = cur < t ? t - cur : cur - t;
		if (n > 16)
			n = 16;
		for (k = 0; k < n; k++)
			buf[k] = (u8)((cur < t ? 0x80u : 0u) | (lane & 7u));   /* bit 3 always 0: the PE0 output clock is not touched */
		if (wn(0x0104, buf, n))
			return -1;
	}
	return -1;
}

/* All 8 lane clocks → dly, read back 0x0118…0x011F. */
static int clk_set_all(const u8 *dly)
{
	u8 rb[8];
	u32 l;
	for (l = 0; l < 8; l++)
		if (dly[l] > RXCAL_POS_MAX || clk_goto(l, dly[l]))
			return -1;
	if (qwait() || rn(0x0118, rb, 8))
		return -1;
	for (l = 0; l < 8; l++)
		if ((rb[l] & 0x7F) != dly[l])
			return -1;
	return 0;
}

/* F2-O2: clock shift 0x0102 ← rot and duty 0x0101 ← duty, read back. */
static int rot_duty_set(u8 rot, u8 duty)
{
	u8 v;
	return w1(0x0102, rot) || rn(0x0102, &v, 1) || v != rot || w1(0x0101, duty) || rn(0x0101, &v, 1) || v != duty ? -1 : 0;
}

/* ---- calibration file: from the loader, then — the written one ---- */
static u8 fbuf[2][RXF_MAX] ALIGNED(4), tbuf[RXF_MAX] ALIGNED(4);
static const u8 *curf;
static u32 curlen, cur_from_ram;

/* Design build number — 32-bit, as in the loader (ldr_apps.c: file name a_hex(d->build, 8), bi->fpga_usercode = d->build). Valid
 * only if the low 16 bits are the admitted design (the ESP module could change the design: then the loader's file is not for it). 0 — not known. */
static u32 build_now(void)
{
	u32 b = rxcal_boot_build(), a = fpga_armed_usercode();
	return a && b && (b & 0xFFFFu) == a ? b : 0;
}

static const u8 *file_now(u32 *len, u32 *st)
{
	u32 sid[4];
	if (!curf && !cur_from_ram)
		curf = rxcal_boot_file(&curlen);
	if (!curf) {
		*st = RXFC_NONE;
		return 0;
	}
	if (rxcal_boot_sid(sid)) {
		*st = RXFC_SID;
		return 0;
	}
	if (!build_now()) {
		*st = RXFC_USERCODE;
		return 0;
	}
	*st = rxcal_file_check(curf, curlen, sid, build_now());
	*len = curlen;
	return *st == RXFC_OK ? curf : 0;
}

/* ---- application ---- */
static struct { u32 state, ksps, edge, early, flags, method, ver, id, file, nc, tstate, trot, tduty, tmask, tflags; u8 dly[8], tdly[8]; const char *why, *twhy; } A;

static int set_all(u32 edge, const u8 *dly, u32 early)
{
	u8 e = (u8)edge, x = (u8)early, rb[8];
	u32 l;
	for (l = 0; l < 8; l++)
		if (dly[l] > RXCAL_POS_MAX)                  /* values checked before writing (apply_rate); nothing unusable gets here */
			return -1;
	if (w1(0x0100, e))
		return -1;
	for (l = 0; l < 8; l++)
		if (lane_goto(l, dly[l]))
			return -1;
	if (w1(0x0130, x) || rn(0x0110, rb, 8))
		return -1;
	for (l = 0; l < 8; l++)
		if ((rb[l] & 0x7F) != dly[l])
			return -1;
	if (rn(0x0100, &e, 1) || rn(0x0130, &x, 1) || e != (u8)edge || x != (u8)early)
		return -1;
	return 0;
}

/* Design reset values (F1.4-O, № 307): each design has its own (BASE F101 — 0x0100 = 0, lines 0, 0x0130 = 0; F14A — lines 88).
 * Read from the design itself right after admission, before the first application, and remembered by build number: the same build loaded
 * again gives the same values. Not read — 0 (as before F1.4-O) and this is said in the text. */
static struct { u32 uc, ok; u8 edge, early, dly[8], cdly[8], rot, duty; } RV;   /* F2-O: + lane clocks 0x0118+n, 0x0102, 0x0101 */

static void reset_capture(void)
{
	u8 e, x, d[8];
	u32 uc = fpga_armed_usercode(), l;
	if (!uc || (RV.ok && RV.uc == uc))
		return;
	memset(&RV, 0, sizeof RV);
	RV.uc = uc;
	if (rn(0x0100, &e, 1) || rn(0x0130, &x, 1) || rn(0x0110, d, 8))
		return;
	for (l = 0; l < 8; l++)
		RV.dly[l] = d[l] & 0x7F;
	if (rn(0x0118, d, 8) || rn(0x0102, &RV.rot, 1) || rn(0x0101, &RV.duty, 1))
		return;
	for (l = 0; l < 8; l++)
		RV.cdly[l] = d[l] & 0x7F;
	RV.edge = e;
	RV.early = x;
	RV.ok = 1;
}

static int set_reset(void) { return set_all(RV.edge, RV.dly, RV.early); }

/* F2-O: section 1 "timing" of the exact frequency (Ch-013): lane clocks by 0x0104 steps up to dly (read 0x0118+n), 0x0102 ← rot, 0x0101 ← duty
 * code (0/0 — the design reset value, 54 §1 "3/5 by default"), with read-back. No section (or values out of range) —
 * lane clocks, 0x0102 and 0x0101 to this design's reset values (RV, F2-O2: not leftovers of the previous section).
 * → A.tstate: RXA_APPLIED, RXA_NOT_CAL, RXA_ERROR. */
static void apply_timing(const u8 *f, u32 len, u32 ksps)
{
	struct rxcal_tsec t;
	int dc = -1;
	u8 v;

	A.trot = A.tduty = 0xFF;
	A.tmask = A.tflags = 0;
	if (f && rxcal_tsec_get(f, len, ksps * 1000u, &t)) {
		u32 l, bad = t.rot > 7;
		for (l = 0; l < 8; l++)
			bad |= t.dly[l] > RXCAL_POS_MAX;
		if (t.duty_num || t.duty_den) {
			dc = rxcal_duty_code(t.duty_num, t.duty_den);
			bad |= dc < 0;
		} else if (RV.ok)
			dc = RV.duty;                        /* F2-O2: 0/0 — reset value, not a leftover of the previous section */
		if (!bad) {
			if (clk_set_all(t.dly) || w1(0x0102, t.rot) || rn(0x0102, &v, 1) || v != t.rot ||
			    (dc >= 0 && (w1(0x0101, (u8)dc) || rn(0x0101, &v, 1) || v != (u8)dc))) {
				A.tstate = RXA_ERROR;
				A.twhy = "timing: clock delays 0x0104/0x0118+n or 0x0101/0x0102 not set (write or read-back)";
				return;
			}
			memcpy(A.tdly, t.dly, 8);
			A.tmask = t.cal_mask;                /* F2-O: section version 2 mask (display; dly of uncalibrated ones — reset) */
			A.tflags = t.tflags;
			A.trot = t.rot;
			A.tduty = dc >= 0 ? (u32)dc : 0xFFu;
			A.tstate = RXA_APPLIED;
			A.twhy = "timing applied";
			return;
		}
		A.twhy = "timing section: a value out of range: clock delays at reset values, not calibrated";
	} else
		A.twhy = "no timing section for this exact rate: clock delays at reset values, not calibrated";
	if (!RV.ok) {                                /* reset values not read at admission — clocks are not touched */
		A.tstate = RXA_NOT_CAL;
		A.twhy = "no timing section and reset values of the design not read: clock delays left as they are";
		return;
	}
	if (clk_set_all(RV.cdly) || rot_duty_set(RV.rot, RV.duty)) {
		A.tstate = RXA_ERROR;
		A.twhy = "reset clock delays or 0x0101/0x0102 not set (write or read-back)";
		return;
	}
	memcpy(A.tdly, RV.cdly, 8);
	A.trot = RV.rot;
	A.tduty = RV.duty;
	A.tstate = RXA_NOT_CAL;
}

static void apply_rate(u32 ksps)
{
	struct rxcal_sec s;
	const u8 *f;
	u32 len = 0, v = 0, l, bad_val = 0, nc = 0;

	memset(&A, 0, sizeof A);
	A.ksps = ksps;
	if (!fpga_is_armed()) {
		A.state = RXA_NONE;
		A.why = "no family design admitted";
		return;
	}
	f = file_now(&len, &A.file);
	if (f)
		v = rxcal_sec_get(f, len, ksps * 1000u, &s);
	if (!ksps) {
		A.state = RXA_NO_RATE;
		A.why = "ADC clock not set by the app (TB_SET): reset values of the design, not calibrated";
		return;
	}
	apply_timing(f, len, ksps);                  /* F2-O: section 1 — before section 8 (the data band depends on the lane clock, Ch-013 K4) */
	if (A.tstate == RXA_ERROR) {
		A.state = RXA_ERROR;
		A.why = A.twhy;
		return;
	}
	if (!v) {
		A.state = set_reset() ? RXA_ERROR : RXA_NOT_CAL;
		A.why = A.state == RXA_ERROR ? "reset values not set (write or read-back)" :
		        !f ? (A.file == RXFC_NONE ? "no calibration file: reset values, not calibrated" :
		              "calibration file not of this device/design or broken: reset values, not calibrated") :
		        "no rxdelay section for this exact rate: reset values, not calibrated";
		return;
	}
	for (l = 0; l < 8; l++)
		if (s.data_dly[l] > RXCAL_POS_MAX)
			bad_val = 1;
	if (bad_val || (v == 2 && !(s.flags & RXF_TAKEN))) {     /* values out of 0…127 or section "not captured" — do not apply */
		A.state = set_reset() ? RXA_ERROR : RXA_NOT_CAL;
		A.why = A.state == RXA_ERROR ? "reset values not set (write or read-back)" :
		        bad_val ? "rxdelay section: a lane value is outside 0..127: reset values, not calibrated" :
		                  "rxdelay section not taken (flags bit 0 = 0): reset values, not calibrated";
		return;
	}
	if (v == 2)                                  /* lane with margin < 16 — "not calibrated": reset values (Ch-013 K2) */
		for (l = 0; l < 8; l++)
			if (s.margin[l] < RXCAL_MARGIN_MIN) {   /* this design's reset values (RV) */
				s.data_dly[l] = RV.dly[l];
				s.edge_mask = (u8)((s.edge_mask & ~(1u << l)) | (RV.edge & (1u << l)));
				s.early_mask = (u8)((s.early_mask & ~(1u << l)) | (RV.early & (1u << l)));
				nc++;
			}
	A.ver = v;
	A.edge = s.edge_mask;
	A.early = s.early_mask;
	A.flags = s.flags;
	A.method = s.method;
	A.nc = nc;
	memcpy(A.dly, s.data_dly, 8);
	A.id = rxcal_file_crc(f, len);
	if (set_all(s.edge_mask, s.data_dly, s.early_mask)) {
		A.state = RXA_ERROR;
		A.why = "rxdelay values not set (write or read-back)";
		return;
	}
	A.state = RXA_APPLIED;
	A.why = v == 1 ? "rxdelay v1 applied (not verified)" :
	        nc ? "rxdelay applied; lanes with margin below 16 at reset values (not calibrated)" : "rxdelay applied";
}

/* ---- calibration ---- */
enum { J_BEGIN, J_RATE, J_RANGE, J_EDGE, J_POS, J_VSET, J_VER, J_RATE_END, J_STORE, J_EARLY, J_K3, J_WORD };   /* J_EARLY — F1.4-R, J_K3 — F2-O, at the end: stage numbers in the state unchanged */
/* F2-O: K3 result of one clock (RXCAL state, bytes 164…) */
struct k3res { u8 dly[8], state, rounds, bad, res; signed short spread_m; u16 tap; signed char e_c[8]; u8 why[8];
               signed char lf_c[8]; };   /* F2-O3: lf_c — tone 1 time minus measuring tone time, from the reference, 1/100 sample; −128 — none */
static struct {
	u32 state, stage, step, reps, method, stop;
	u32 ro, ri, lane, edge, pi, npos, ch1, ch1_tries, ch1_down, prev_ksps, frames, write, fail_rate, fail_lane, old_bad;
	const char *why;
	u8 grid[RXCAL_NPOS_MAX];
	struct rxcal_edge sc[2];
	struct rxcal_pick pk[8];
	struct rxcal_sec sec[RXCAL_NRATES];
	u32 id;
	/* F2-Zh: data of a check refusal (J_VER) — for the PC; the frame — in fail_frame */
	u32 dg_valid, dg_bad, dg_raw, dg_bg, dg_vk, dg_pkn;
	/* Sh4: lane data check — residual from a sine, 8 frames together. v* — current lane, ver_* — the refused one (for the state) */
	u32 vlane, vk, vwrong, vemax, vlo, vhi, vnosine, vbest, vraw, vframe;
	u32 ver_wrong, ver_n, ver_emax, ver_lo, ver_hi, ver_why;
	u32 pos_bad, pbad_r[RXCAL_NRATES];           /* P-3v: lanes for which no glitch-free position was found (a subset of ver_bad), per clock — for the summary */
	u32 ver_bad, vbad_r[RXCAL_NRATES];           /* P-3b: lanes whose data failed check (b) at this clock (not calibrated; other lanes and clocks are captured); per clock — for the summary */
	u32 data_ok, pos_ok, span_short;             /* lane masks: (b) data usable; (a) position chosen; swing < RXCAL_SPAN_MIN */
	u32 e_word;                                  /* 0 word not checked (design without a FAST frame), 1 checked in a FAST frame, 2 refusal */
	u32 ch1_pp;                                  /* frame swing at the chosen V/div (J_RANGE) */
	/* F1.4-R: integer lane shift (0x0130) — measurement and repeated measurement, one frame per step */
	u32 e_init, e_pass, e_li, e_k, e_half, e_skip, e_bad, e_cur, e_final;
	u8 e_ord[8];
	u64 e_rn, e_rd;                              /* r = f/fs = CLK1·K / (2048 · 10 · clock) — as a fraction, in integers */
	u64 k_rn1, k_rn2;                            /* F2-O: the K3 waveform — ambiguity-resolving tone (K1) and measuring tone (K2), the same fraction */
	u32 e_period;                                /* 1/r, Q16 samples */
	s32 e_dref, e_rel[8][RXCAL_EARLY_N], e_rel0[8];          /* Q16 samples */
	/* F2-O (Ch-013 K3): lane clocks 0x0104 — rounds over frame pairs; k2pass 0 — K2 before K3, 1 — K2 after (K4: "K2 again") */
	u32 k2pass, pairs, k_init, k_round, k_li, k_k, k_half, k_use, k_bad, k_tap, k_rot, k_duty, k_moved;
	u32 duty_req;                                /* F2-U5: 0x0101 capture code (0 4/4, 2 3/5); 0xFF — the design reset value */
	u32 duty_set;                                /* F2-U5: 0x0101 set in J_RATE and read back (0xFF — not yet) */
	u8 k_pos[8], k_why[8];
	s32 k_d1r, k_d2r, k_fr[8][RXCAL_K3_PAIRS_MAX], k_lf[8][RXCAL_K3_PAIRS_MAX], k_e[8], k_prev_d[8], k_prev_s[8];
	u32 k_p2;                                    /* F2-O3: measuring tone period, Q16 samples */
	s32 k_lfm[8];                                /* F2-O3: mean lf of the lane in the last round (Q16); display */
	struct rxcal_tsec tsec[RXCAL_NRATES];
	struct k3res k3[RXCAL_NRATES];
} J;

int rxcal_busy(void) { return J.state == RXS_RUN; }

/* F2-Zh: raw lane frame (16-byte header + samples) on which the check failed. A copy, not the capture buffer: that one is overwritten
 * by any next CAPTURE. Read by the PC with MEM_READ at the address from the state (the disk is not written). Lives until a new RXCAL start. */
static u8 fail_frame[FRAME_N] ALIGNED(4);
static u32 fail_frame_ok;
#ifndef RXCAL_ADDR
#define RXCAL_ADDR(p) ((u32)(uintptr_t)(p))        /* the PC model redefines it (address of the model's MEM_READ window) */
#endif
const u8 *rxcal_fail_frame(u32 *len) { *len = fail_frame_ok ? FRAME_N : 0; return fail_frame_ok ? fail_frame : 0; }

int rxcal_cmd_ok_while_busy(u16 c)
{
	return c == 0x0001 || c == 0x0002 || c == 0x0003 || c == 0x0004 || c == 0x0010 || c == 0x0011 || c == C_RXCAL ||
	       c == 0x0111 || c == 0x0F10 || c == 0x0F55 || c == 0x0F56;
}

static int frame_ok(const u8 *b)            /* A8.4 header: 46 23, version 1, XOR 0…15 = 0 */
{
	u8 x = 0;
	for (u32 i = 0; i < HDR_N; i++)
		x ^= b[i];
	return b[0] == 0x46 && b[1] == 0x23 && (b[2] >> 4) == 1 && !x;
}

/* Stream frame of the chosen lane (0x0A01) → 0 and *bad (glitch samples), *pp (swing); −1 — capture or header. */
static int grab(u32 *bad, u32 *pp)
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
	if (bad)
		*bad = rxcal_glitches(b + HDR_N, FRAME_N - HDR_N, RXCAL_J);
	if (pp) {
		for (i = HDR_N; i < FRAME_N; i++) {
			if (b[i] < lo)
				lo = b[i];
			if (b[i] > hi)
				hi = b[i];
		}
		*pp = (lo <= 1 || hi >= 254) ? 0xFFFFu : hi - lo;   /* clipping — as "too much" */
	}
	return 0;
}

static void fail(const char *why)
{
	J.why = why;
	J.state = RXS_FAIL;
	J.fail_rate = J.ri;
	J.fail_lane = J.lane;
}

/* Safe state after the sweep and on refusal: generator off, 0x0A07 = 0, 0x0A01 = 0, CH1 — the coarsest (safety rule 11). */
static void quiet(int ch1_too)
{
	u8 z = 0;
	fc(C_GEN_SINE, &z, 1);
	w1(0x0A07, 0);
	w1(0x0A01, 0);
	if (ch1_too)
		w1(0x0300, 0);
}

/* Clock after the calibration: the previous one if it was set (TB_SET; application — inside); if not set — the last sweep clock stays, and this
 * is said in the state text (clk_note). */
static char why_buf[320];
static const char *clk_note;
static u32 clk_code;                         /* 0 — clock as before; 1 — the previous was not known; 2 — failed to restore */

static void finish(void)
{
	u8 o[40];
	struct cmd_result r = { o, 0, 0, 0 };
	u32 now;
	quiet(1);
	now = (ms5351_clk0() + 50u) / 100u;
	clk_note = 0;
	clk_code = 0;
	if (!J.prev_ksps) {
		clk_code = 1;
		apply_rate(now);
		clk_note = "ADC clock before calibration was not known (not set by TB_SET): left at the last calibration clock";
	} else if (J.prev_ksps != now) {
		if (c1_tb_set(J.prev_ksps, o, &r) != OK || r.detail != C1_TB_OK)
			clk_code = 2, clk_note = "ADC clock NOT returned to the one before calibration (TB_SET failed or 95 MHz fallback)";
	} else
		apply_rate(now);
	if (clk_note) {
		ksnprintf(why_buf, sizeof why_buf, "%s; %s", J.why ? J.why : "", clk_note);
		J.why = why_buf;
	}
}

/* Stop now (review F1.4-E): module client change (fpga_cmds_reset — before admission is removed) or GEN_OFF. Safe exit —
 * the same finish(): generator, 0x0A07/0x0A01, CH1 → 0, clock, application. fpga_cmds also removes the generator and relays itself (fpga_gen_safe). */
void rxcal_abort(const char *why)
{
	if (J.state != RXS_RUN)
		return;
	J.why = why;
	J.state = RXS_STOPPED;
	finish();
}

static void grid_make(void)
{
	u32 p = 0;
	J.npos = 0;
	for (;;) {
		J.grid[J.npos++] = (u8)p;
		if (p == RXCAL_POS_MAX)
			break;
		p = p + J.step > RXCAL_POS_MAX ? RXCAL_POS_MAX : p + J.step;
	}
}

static void pick_rate(void)
{
	struct rxcal_sec *s = &J.sec[J.ri];
	u32 l;
	memset(s, 0, sizeof *s);
	s->rate_hz = rates[J.ri] * 1000u;
	s->method = (u8)J.method;
	s->flags = RXF_TAKEN;
	for (l = 0; l < 8; l++) {
		s->data_dly[l] = J.pk[l].why == RXP_OK ? (u8)J.pk[l].pos : RV.dly[l];
		if (J.pk[l].why == RXP_OK ? J.pk[l].edge : (RV.edge >> l) & 1u)
			s->edge_mask |= (u8)(1u << l);
		s->margin[l] = (u8)(J.pk[l].why == RXP_OK ? (J.pk[l].margin > 255 ? 255 : J.pk[l].margin) :
		                    (J.pk[l].dist >= RXCAL_MARGIN_MIN ? RXCAL_MARGIN_MIN - 1 : J.pk[l].dist));
	}
	{                                           /* Sh4: "checked" — position (a) AND data (b) on all calibrated lanes AND the K5 word in a FAST frame */
		u32 all = J.pos_ok;
		if (J.e_word == 1)
			s->flags |= RXF_WORD;
		if (!J.span_short)
			s->flags |= RXF_FULLSCALE;
		if (all && !J.ver_bad && (J.data_ok & all) == all && J.e_word == 1)   /* a lane with a data refusal — the clock is not "checked" */
			s->flags |= RXF_VERIFIED;
	}
	J.vbad_r[J.ri] = J.ver_bad;
	J.pbad_r[J.ri] = J.pos_bad;
	s->early_mask = (u8)J.e_final;              /* 0x0130 (K5, F1.4-R): captured in J_EARLY; an unalignable lane — margin 0 (reset values) */
	for (l = 0; l < 8; l++)
		if (J.e_bad >> l & 1)
			s->margin[l] = 0;
	{                                           /* F2-O: section 1 "timing" — lane clock positions after K3 (uncalibrated — reset) */
		static const u8 dn[3] = { 4, 5, 3 }, dd[3] = { 4, 3, 5 };
		struct rxcal_tsec *t = &J.tsec[J.ri];
		memset(t, 0, sizeof *t);
		t->rate_hz = rates[J.ri] * 1000u;
		memcpy(t->dly, J.k_pos, 8);
		t->cal_mask = (u8)~(J.k3[J.ri].bad | J.ver_bad);     /* F2-O: lanes calibrated by K3 (P-3b: and that passed the data check) */
		t->tflags = RXT_TF_MASK;
		t->rot = (u8)J.k_rot;
		if (J.k_duty < 3) {
			t->duty_num = dn[J.k_duty];
			t->duty_den = dd[J.k_duty];
		}
	}
}

static void store(void)
{
	u32 sid[4], len = 0, fst, b;
	const u8 *old = file_now(&len, &fst);
	char name[64];

	J.write = RXW_NONE;
	if (rxcal_boot_sid(sid)) {
		J.write = RXW_NO_SID;
		return;
	}
	if (!build_now()) {
		J.write = RXW_NO_BUILD;
		return;
	}
	/* F1.4-Z (2026-12-03): a damaged previous file (CRC, format, SID, build) — "not calibrated", the calibration
	 * is done again; the new file is built without it (nothing to carry over from it — its sections are not checked). */
	if (fst != RXFC_OK)
		old = 0, len = 0;
	J.old_bad = fst != RXFC_OK && fst != RXFC_NONE;
	b = curf == fbuf[0] ? 1 : 0;                     /* build into the buffer that is not the current file */
	if (rxcal_file_build_t(old, len, sid, build_now(), J.sec, RXCAL_NRATES, J.tsec, RXCAL_NRATES, fbuf[b], RXF_MAX, &len)) {
		J.write = RXW_TOO_BIG;
		return;
	}
	rxcal_name(name, sizeof name, sid, build_now());
	J.write = rxcal_store_run(rxcal_store_get(), name, fbuf[b], len, rxcal_batt_pct(), tbuf, RXF_MAX);
	if (J.write == RXW_OK) {
		curf = fbuf[b];
		curlen = len;
		cur_from_ram = 1;
		J.id = rxcal_file_crc(fbuf[b], len);
	}
}

/* Chosen values of all lanes (as the application will set them): an uncalibrated lane — the design reset values (RV). */
static void chosen(u8 *dly, u32 *em)
{
	u32 i;
	*em = 0;
	for (i = 0; i < 8; i++) {
		dly[i] = J.pk[i].why == RXP_OK ? (u8)J.pk[i].pos : RV.dly[i];
		*em |= (J.pk[i].why == RXP_OK ? J.pk[i].edge : (RV.edge >> i) & 1u) << i;
	}
}

/* P-3v: reference for the K5 word and K3 — the first calibrated lane in the 0x0108 order (position chosen, data not refused: for the refused ones the choice
 * is reset in J_VSET). Not necessarily place 0: the integer shift is computed between calibrated lanes, and an uncalibrated lane gives no data.
 * → reference place 0…7; 8 — no calibrated lanes. */
static u32 ref_place(void)
{
	u32 k;
	for (k = 0; k < 8; k++)
		if (J.e_ord[k] < 8 && J.pk[J.e_ord[k]].why == RXP_OK)
			return k;
	return 8;
}

/* F1.4-R (Ch-013 K5): integer lane shift relative to place 0 by the sine — over RXCAL_EARLY_N frame pairs (reference lane, lane; close in
 * time: the common frequency error does not accumulate), median; a lane late by a word (δ ≈ −8) gets a 0x0130 bit; 0x0130
 * is written (read back) and measured again — the stream δ must not change (0x0130 does not act on the stream, rxcal.h). An unalignable lane
 * (δ neither near 0 nor near −8, including one word early) — "not calibrated" (margin 0 → reset values on application). */
static void early_step(void)
{
	const u8 *b = (const u8 *)CAP_BUF_LO;
	u32 i, ref, lane, slot = 0, sk;
	u64 ts;
	s32 d;

	if (!J.e_init) {
		u32 seen = 0;
		if (rn(0x0108, J.e_ord, 8)) {
			fail(last_why ? last_why : "0x0108 not read");
			return;
		}
		for (i = 0; i < 8; i++)
			seen |= J.e_ord[i] < 8 ? 1u << J.e_ord[i] : 0x100u;
		if (seen != 0xFFu) {
			fail("early: lane order 0x0108 is not a permutation of 0..7");
			return;
		}
		slot = ref_place();
		if (slot >= 8) {
			fail("early: no calibrated lane - no reference for the word shift");
			return;
		}
		ref = J.e_ord[slot];
		slot = 0;
		J.e_skip = 1u << ref;
		for (i = 0; i < 8; i++)
			if (J.pk[i].why != RXP_OK)
				J.e_skip |= 1u << i;
		J.e_cur = J.e_final = RV.early;
		J.e_bad = J.e_pass = J.e_li = J.e_k = J.e_half = 0;
		J.e_init = 1;
	}
	ref = J.e_ord[ref_place() & 7];
	while (J.e_li < 8 && (J.e_skip >> J.e_li & 1))
		J.e_li++;
	if (J.e_li < 8) {                            /* frame: the reference lane, then the measured one */
		lane = J.e_half ? J.e_li : ref;
		if (w1(0x0A01, (u8)lane) || grab(0, 0)) {
			J.lane = lane;
			fail(last_why ? last_why : "early: frame");
			return;
		}
		ts = b[6] | (u64)b[7] << 8 | (u64)b[8] << 16 | (u64)b[9] << 24 | (u64)b[10] << 32;
		for (i = 0; i < 8; i++)
			if (J.e_ord[i] == lane)
				slot = i;
		if (rxcal_sine_delta(b + HDR_N, FRAME_N - HDR_N, ts, slot, J.e_rn, J.e_rd, &d)) {
			J.lane = lane;
			fail("early: no sine on a lane frame (amplitude below 8 codes or not a sine)");
			return;
		}
		if (!J.e_half) {
			J.e_dref = d;
			J.e_half = 1;
			return;
		}
		J.e_rel[J.e_li][J.e_k] = rxcal_delta_rel(d, J.e_dref, J.e_period);
		J.e_half = 0;
		if (++J.e_k >= RXCAL_EARLY_N) {
			J.e_k = 0;
			J.e_li++;
		}
		return;
	}
	{                                            /* pass measured: analysis */
		s32 rel[8] = { 0 };
		u32 mask, bad, agree;
		u8 dly[8];
		u32 em;
		for (i = 0; i < 8; i++) {
			if (J.e_skip >> i & 1)
				continue;
			rel[i] = rxcal_median3(J.e_rel[i], &agree);
			if (!agree) {
				J.lane = i;
				fail("early: the frames of a lane do not agree (word shift not steady)");
				return;
			}
		}
		sk = J.e_skip;
		bad = rxcal_early_pick(rel, sk, J.e_cur, &mask);
		if (J.e_pass) {                          /* repeated measurement: 0x0130 written and read; the lane stream is not changed by it (see rxcal.h) */
			bad = rxcal_early_same(J.e_rel0, rel, sk);
			if (bad) {
				J.lane = (u32)__builtin_ctz(bad);
				fail("early: lane stream changed after writing 0x0130 (not the raw path expected) or unsteady - check measurement");
				return;
			}
			J.stage = J_WORD;
			J.e_init = 0;
			return;
		}
		memcpy(J.e_rel0, rel, sizeof rel);
		J.e_bad = bad;                           /* unalignable: "not calibrated" */
		if (mask == J.e_cur) {                   /* nothing to change — this measurement is the check */
			J.e_final = mask;
			J.stage = J_WORD;
			J.e_init = 0;
			return;
		}
		chosen(dly, &em);
		if (set_all(em, dly, mask)) {
			fail("early: 0x0130 not set (write or read-back)");
			return;
		}
		J.e_cur = J.e_final = mask;
		J.e_skip |= bad;
		J.e_pass = 1;
		J.e_li = J.e_k = J.e_half = 0;
	}
}

/* F2-O (Ch-013 K3): lane clocks. A lane that did not converge (60 rounds), that needs a position outside 0…127, on which the step has no effect
 * or acts the wrong way, without a sine or with disagreeing frames — "not calibrated by K3": clock to the design reset value (RV.cdly),
 * further without it; the others — further. Steps the wrong way on all moved lanes (≥ 2) — calibration refusal (the 0x0104 sign is not the one in
 * rxcal.h, or the port has no effect). End of K3 — K2 again (K4), then K5. */
static u32 popc(u32 x) { u32 n = 0; for (; x; x &= x - 1u) n++; return n; }   /* without __builtin_popcount: the gate does not analyse __popcountsi2 from libgcc (Thumb) */

static int k3_drop(u32 l, u32 why)               /* lane not calibrated by K3: clock — reset value */
{
	J.k_use &= ~(1u << l);
	J.k_bad |= 1u << l;
	J.k_why[l] = (u8)why;
	if (clk_goto(l, RV.cdly[l])) {
		J.lane = l;
		fail("K3: clock delay of a dropped lane not set back to the reset value");
		return -1;
	}
	J.k_pos[l] = RV.cdly[l];
	return 0;
}

static void k3_done(void)                         /* K3 result of the clock → state; then K2 again */
{
	struct k3res *k = &J.k3[J.ri];
	s32 lo = 0, hi = 0, m = rxcal_median_mask(J.k_e, J.k_use);
	u32 l, first = 1;

	for (l = 0; l < 8; l++) {
		if (!(J.k_use >> l & 1))
			continue;
		if (first || J.k_e[l] < lo)
			lo = J.k_e[l];
		if (first || J.k_e[l] > hi)
			hi = J.k_e[l];
		first = 0;
	}
	memcpy(k->dly, J.k_pos, 8);
	memcpy(k->why, J.k_why, 8);
	k->rounds = (u8)J.k_round;
	k->res = (u8)((J.k_rot & 7u) | (J.k_duty < 3 ? J.k_duty : 15u) << 4);   /* 0x0102 and the 0x0101 code at capture (section 1: rot, duty) */
	k->bad = (u8)J.k_bad;
	k->state = J.k_bad ? 2 : 1;
	k->tap = (u16)(J.k_tap > 0xFFFFu ? 0xFFFFu : J.k_tap);
	k->spread_m = (signed short)((((rx64)hi - lo) * 1000 + RXCAL_Q16 / 2) / RXCAL_Q16);
	for (l = 0; l < 8; l++) {
		rx64 c = J.k_use >> l & 1 ? ((rx64)(J.k_e[l] - m) * 100) / RXCAL_Q16 : 0;
		k->e_c[l] = (signed char)(c > 127 ? 127 : c < -127 ? -127 : c);
		c = ((rx64)J.k_lfm[l] * 100) / RXCAL_Q16;
		k->lf_c[l] = (signed char)(!(J.k_use >> l & 1) ? -128 : c > 127 ? 127 : c < -127 ? -127 : c);
	}
	if (hi - lo > (s32)RXCAL_K3_SPREAD) {        /* K3 check (Ch-013): spread of places ≤ 0.5 sample */
		k->state = 3;
		fail("K3: lane places spread over 0.5 sample after the clock steps (check of K3)");
		return;
	}
	{                                             /* F2-O: K2 and K5 — on the sine of waveform 1, as before K3 */
		u8 g = 1;
		if (fc(C_GEN_SINE, &g, 1) || (u64)get32(ob + 1) * get32(ob + 5) != J.e_rn) {
			fail(last_why ? last_why : "K3: GEN_SINE 1 after K3 failed or another frequency");
			return;
		}
	}
	J.k2pass = 1;                                 /* K4 (Ch-013): K2 again at the new lane clocks */
	J.lane = 0;
	J.edge = 0;
	J.stage = J_EDGE;
}

static void k3_step(void)
{
	const u8 *b = (const u8 *)CAP_BUF_LO;
	u32 i, l, ref, lane, slot = 0;
	u64 ts;
	s32 d, d1;

	if (!J.k_init) {
		u32 seen = 0;
		u8 v[8], x;
		if (rn(0x0108, J.e_ord, 8) || rn(0x0118, v, 8) || rn(0x0102, &x, 1)) {
			fail(last_why ? last_why : "K3: 0x0108/0x0118/0x0102 not read");
			return;
		}
		J.k_rot = x & 7u;
		if (rn(0x0101, &x, 1)) {
			fail(last_why ? last_why : "K3: 0x0101 not read");
			return;
		}
		J.k_duty = x;
		for (i = 0; i < 8; i++) {
			seen |= J.e_ord[i] < 8 ? 1u << J.e_ord[i] : 0x100u;
			J.k_pos[i] = v[i] & 0x7F;
		}
		if (seen != 0xFFu) {
			fail("K3: lane order 0x0108 is not a permutation of 0..7");
			return;
		}
		x = 2;                                   /* F2-O: the K3 waveform (two tones; Ch-013 K3 "higher frequency") — before the first frame of the round */
		if (fc(C_GEN_SINE, &x, 1)) {
			fail(last_why ? last_why : "K3: GEN_SINE 2 (form of K3) failed");
			return;
		}
		J.k_rn2 = (u64)get32(ob + 1) * get32(ob + 5);
		J.k_rn1 = (u64)get32(ob + 1) * get32(ob + 13);
		J.k_p2 = J.k_rn2 ? (u32)((J.e_rd << 16) / J.k_rn2) : 0;
		if (!J.k_rn1 || J.k_rn2 <= J.k_rn1 || J.k_rn1 != J.e_rn || !J.k_p2) {   /* tone 1 of the K3 waveform = the K2/K5 sine (the same δ modulo the period) */
			fail("K3: form of K3 does not carry the tone of the base sine (GEN_SINE 2 answer)");
			return;
		}
		J.k_tap = rxcal_tap_q16(ms5351_clk0());
		J.k_use = 0xFFu;
		J.k_bad = J.k_moved = 0;
		memset(J.k_why, 0, sizeof J.k_why);
		memset(J.k_lfm, 0, sizeof J.k_lfm);
		memset(J.k_prev_s, 0, sizeof J.k_prev_s);
		memset(J.k_e, 0, sizeof J.k_e);
		J.k_round = J.k_li = J.k_k = J.k_half = 0;
		J.k_init = 1;
		for (l = 0; l < 8; l++)                  /* P-3b: a lane with a data refusal — not calibrated, reset clock, does not take part in K3 */
			if ((J.ver_bad >> l & 1) && k3_drop(l, RX3_NOSINE))
				return;
	}
	ref = J.e_ord[ref_place() & 7];             /* P-3v: no calibrated lanes → place 0, K3 then stops at "fewer than 2 lanes" */
	while (J.k_li < 8 && !(J.k_use >> J.k_li & 1))
		J.k_li++;
	J.lane = J.k_li;
	J.pi = J.k_round;
	if (J.k_li < 8) {                            /* frame: the reference lane, then the round's lane (and the reference itself — also as a pair) */
		lane = J.k_half ? J.k_li : ref;
		if (w1(0x0A01, (u8)lane) || grab(0, 0)) {
			J.lane = lane;
			fail(last_why ? last_why : "K3: frame");
			return;
		}
		ts = b[6] | (u64)b[7] << 8 | (u64)b[8] << 16 | (u64)b[9] << 24 | (u64)b[10] << 32;
		for (i = 0; i < 8; i++)
			if (J.e_ord[i] == lane)
				slot = i;
		if (rxcal_tone2_phase(b + HDR_N, FRAME_N - HDR_N, ts, slot, J.k_rn1, J.k_rn2, J.e_rd, &d1, &d)) {
			if (!J.k_half) {
				J.lane = ref;
				fail("K3: no sine on a frame of the reference lane");
				return;
			}
			J.k_half = 0;                          /* lane without a sine: not calibrated by K3, further without it */
			J.k_k = 0;
			k3_drop(J.k_li, RX3_NOSINE);
			return;
		}
		if (!J.k_half) {
			J.k_d1r = d1;
			J.k_d2r = d;
			J.k_half = 1;
			return;
		}
		/* F2-O3: difference with the reference — for each tone, then ambiguity resolution (not the frame δ individually: rxcal.h) */
		J.k_fr[J.k_li][J.k_k] = rxcal_frac_word(rxcal_tone2_rel(d1, d, J.k_d1r, J.k_d2r, J.e_period, J.k_p2, &J.k_lf[J.k_li][J.k_k]));
		J.k_half = 0;
		if (++J.k_k >= J.pairs) {
			J.k_k = 0;
			J.k_li++;
		}
		return;
	}
	{                                            /* round measured: analysis */
		s32 steps[8], target, m;
		u32 conv, oor, noeff = 0, use0;

		for (l = 0; l < 8; l++)
			if ((J.k_use >> l & 1) && rxcal_k3_mean(J.k_fr[l], J.pairs, &J.k_e[l]) && k3_drop(l, RX3_UNSTEADY))
				return;
		for (l = 0; l < 8; l++) {                /* F2-O3: lf — simple mean over pairs (σ of a pair ≈ 0.25 sample: tone 1 is 20 times lower) */
			rx64 sum = 0;
			u32 k;
			if (!(J.k_use >> l & 1))
				continue;
			for (k = 0; k < J.pairs; k++)
				sum += J.k_lf[l][k];
			J.k_lfm[l] = (s32)(sum / (rx64)J.pairs);
		}
		if (J.k_round && J.k_moved) {            /* steps of the last round: the lane fraction must shrink (sign and effect of the port) */
			m = rxcal_median_mask(J.k_e, J.k_use);
			for (l = 0; l < 8; l++) {
				s32 dn, dp, want;
				if (!(J.k_use >> l & 1) || !(J.k_moved >> l & 1))
					continue;
				dn = J.k_e[l] - m;
				dn = dn < 0 ? -dn : dn;
				dp = J.k_prev_d[l] < 0 ? -J.k_prev_d[l] : J.k_prev_d[l];
				want = (J.k_prev_s[l] < 0 ? -J.k_prev_s[l] : J.k_prev_s[l]) * (s32)J.k_tap;
				if (dp - dn < want / 4)
					noeff |= 1u << l;
			}
			if (noeff && noeff == (J.k_moved & J.k_use) && popc(noeff) >= 2) {
				J.lane = (u32)__builtin_ctz(noeff);
				fail("K3: steps of 0x0104 do not bring the lanes closer (step sign or the port does not act) - nothing calibrated");
				return;
			}
			for (l = 0; l < 8; l++)
				if ((noeff >> l & 1) && k3_drop(l, RX3_NOEFF))
					return;
		}
		if (popc(J.k_use) < 2) {
			fail("K3: fewer than 2 lanes left to equalise");
			return;
		}
		J.k_round++;
		use0 = J.k_use;
		conv = rxcal_k3_round(J.k_e, J.k_use, J.k_tap, J.k_pos, steps, &target, &oor);
		if (conv == use0) {
			k3_done();
			return;
		}
		for (l = 0; l < 8; l++)                  /* at the edge of the line and still needs to go further — not calibrated */
			if ((oor >> l & 1) && !steps[l] && k3_drop(l, RX3_RANGE))
				return;
		if (J.k_round >= RXCAL_K3_ROUNDS) {      /* 60 rounds: those not converged — not calibrated */
			for (l = 0; l < 8; l++)
				if ((J.k_use >> l & 1) && !(conv >> l & 1) && k3_drop(l, RX3_NOT_CONV))
					return;
			k3_done();
			return;
		}
		J.k_moved = 0;
		for (l = 0; l < 8; l++) {
			J.k_prev_s[l] = 0;
			if (!(J.k_use >> l & 1) || !steps[l])
				continue;
			if (clk_goto(l, (u32)((s32)J.k_pos[l] + steps[l]))) {
				J.lane = l;
				fail("K3: clock delay counter 0x0118+n did not reach the position (queue 0x0106)");
				return;
			}
			J.k_pos[l] = (u8)((s32)J.k_pos[l] + steps[l]);
			J.k_prev_s[l] = steps[l];
			J.k_prev_d[l] = J.k_e[l] - target;
			if ((u32)(steps[l] < 0 ? -steps[l] : steps[l]) >= RXCAL_K3_NOEFF)
				J.k_moved |= 1u << l;
		}
		if (popc(J.k_use) < 2) {
			fail("K3: fewer than 2 lanes left to equalise");
			return;
		}
		J.k_li = J.k_k = J.k_half = 0;
	}
}

/* F2-N remark: the summary does not stay silent about uncalibrated lanes — K2 (margin < 16 or integer shift) and K3 per clock. */
static char done_buf[320];
static u32 done_k;
#define NOTE(...) do { if (done_k < sizeof done_buf) { done_k += (u32)ksnprintf(done_buf + done_k, sizeof done_buf - done_k, __VA_ARGS__); \
                                                      if (done_k >= sizeof done_buf) done_k = sizeof done_buf; } } while (0)
static const char *not_cal_note(const char *base)
{
	u32 i, l, any = 0;
	done_k = 0;
	NOTE("%s", base);
	for (i = 0; i < RXCAL_NRATES; i++) {
		u32 m2 = 0, m3 = J.k3[i].bad, mv = J.vbad_r[i], mp = J.pbad_r[i];   /* P-3b: lane data refusal (V) — also "not calibrated" */
		for (l = 0; l < 8; l++)
			if (J.sec[i].margin[l] < RXCAL_MARGIN_MIN)
				m2 |= 1u << l;
		if (!m2 && !m3 && !mv)
			continue;
		NOTE("%s %u:", any ? ";" : "; NOT calibrated lanes", rates[i]);
		any = 1;
		for (l = 0; l < 8; l++)
			if ((m2 | m3 | mv) >> l & 1)
				NOTE(" %u(%s%s%s)", l, mv >> l & 1 ? (mp >> l & 1 ? "P" : "V") : m2 >> l & 1 ? "K2" : "", !(mv >> l & 1) && (m2 & m3) >> l & 1 ? "," : "",
				     !(mv >> l & 1) && m3 >> l & 1 ? "K3" : "");
	}
	if (!any)
		NOTE("; all lanes calibrated (K2, K3, K5)");
	return done_buf;
}
#undef NOTE

/* Sh4: the word after the 0x0130 mask is checked where it is assembled — in a FAST frame (FAST_FRAME, "auto" mode, the signal — the same
 * generator sine): for each place in the word (samples j·8 + k) a fit of a sine of known frequency, δ of the place from place 0; a whole word
 * (δ near ±8 samples) for a calibrated lane — refusal. A design without a FAST frame (BASE) does not assemble words: e_word = 0, "checked" is not set. */
#define WORD_MAX_L 4000u
static u8 wplace[2u * WORD_MAX_L + 64u];
static void word_step(void)
{
	u8 c[16], fo[160], p[16] = { 1, 0, 0, 0, 200, 0, 0, 0 }, b2[8];
	struct cmd_result r = { fo, 0, 0, 0 };
	u32 dep, L, pre = 64, post, k, j, m, rk;
	const u8 *d;
	s32 dl[8], rel;
	u8 w[2] = { 1, 0 }, aw[4] = { 0, 0, 0, 0 };

	J.e_word = 0;
	if (!c1_design(c, 0, 0, 0) || c[1] != 2) {
		J.stage = J_RATE_END;
		return;
	}
	if (rn(0x0618, b2, 2)) {
		fail(last_why ? last_why : "word check: 0x0618 not read");
		return;
	}
	dep = b2[0] | (u32)b2[1] << 8;
	L = dep > 32u + WORD_MAX_L ? WORD_MAX_L : dep - 32u;
	post = L - 65u;
	{
		u8 sg[6] = { (u8)dep, (u8)(dep >> 8), (u8)pre, (u8)(pre >> 8), (u8)post, (u8)(post >> 8) };
		if (w1(0x0600, 4) || w1(0x0400, 0) || w1(0x0410, 0) || w1(0x0411, 0) || w1(0x0414, 150) || w1(0x0416, 6) ||
		    wn(0x0602, w, 2) || wn(0x0604, sg, 6) || wn(0x060C, aw, 4)) {
			fail(last_why ? last_why : "word check: FAST setup not written");
			return;
		}
	}
	J.e_word = 2;
	if (fpga_cmd(0x0F5E, p, 16, &r) != OK || get32(fo + 32) || get32(fo + 36)) {
		fail(r.text ? r.text : "word check: FAST frame not taken or its header check failed");
		return;
	}
	d = (const u8 *)(uintptr_t)get32(fo + 116);
	m = 2u * L;
	for (k = 0; k < 8; k++) {
		for (j = 0; j < m; j++)
			wplace[j] = d[8u * j + k];
		if (rxcal_sine_delta(wplace, m, 0, k, J.e_rn, J.e_rd, &dl[k]))
			dl[k] = (s32)0x7FFFFFFF;                 /* no sine at the place */
	}
	rk = ref_place() & 7;                        /* P-3v: reference — the first calibrated place, not necessarily 0 */
	for (k = 0; k < 8; k++) {
		u32 lane = J.e_ord[k];
		if (k == rk || J.pk[lane].why != RXP_OK || (J.e_bad >> lane & 1))
			continue;                                /* uncalibrated lane — the word is not judged */
		if (dl[k] == (s32)0x7FFFFFFF || dl[rk] == (s32)0x7FFFFFFF) {
			J.lane = lane;
			fail("word check: no sine on a place of the FAST frame");
			return;
		}
		rel = rxcal_delta_rel(dl[k], dl[rk], J.e_period);
		if (rel > RXCAL_EARLY_TOL || rel < -RXCAL_EARLY_TOL) {
			J.lane = lane;
			fail("word check: after the 0x0130 mask a lane is a whole word off the reference in the FAST frame (mask wrong)");
			return;
		}
	}
	J.e_word = 1;
	J.stage = J_RATE_END;
}

static void step_job(void)
{
	u8 o[40], e8;
	struct cmd_result r = { o, 0, 0, 0 };
	u32 i, bad, pp, sum, samp;

	if (J.stop) {
		J.why = "stopped by command";
		J.state = RXS_STOPPED;
		return;
	}
	if (rxcal_batt_pct() < RXCAL_BATT_MIN_PCT) {
		fail("battery below 40 %: nothing would be written - stopped");
		return;
	}
	switch (J.stage) {
	case J_BEGIN:
		J.ro = 0;
		J.ri = rate_order[0];
		J.stage = J_RATE;
		return;
	case J_RATE:
		/* F2-Z (review F2-Zh): lane choices — only of this clock; a refusal before the first choice does not show the choices of the previous clock */
		for (i = 0; i < 8; i++) {
			memset(&J.pk[i], 0, sizeof J.pk[i]);
			J.pk[i].why = RXP_NO_DATA;
		}
		J.dg_pkn = 0;
		J.ver_bad = J.pos_bad = 0;
		J.dg_valid = 0;
		J.k2pass = 0;
		J.e_word = 0;
		if (c1_tb_set(rates[J.ri], o, &r) != OK || r.detail != C1_TB_OK || (ms5351_clk0() + 50u) / 100u != rates[J.ri]) {   /* kS/s with rounding: at 950 CLK0 = 94 999 997 Hz (device, F1.4z) */
			fail(r.detail == C1_TB_SAFE95 ? "TB_SET: MS5351M fell back to 95 MHz - data would go to a wrong rate section" :
			     r.text ? r.text : "TB_SET: clock not the one asked");
			return;
		}
		e8 = 1;
		if (fc(C_GEN_SINE, &e8, 1)) {
			fail(last_why ? last_why : "GEN_SINE failed");
			return;
		}
		J.e_rn = (u64)get32(ob + 1) * get32(ob + 5);                   /* f/fs = CLK1·K / (2048 · 10 · ADC clock) */
		J.e_rd = 20480ull * ms5351_clk0();
		J.e_period = J.e_rn ? (u32)((J.e_rd << 16) / J.e_rn) : 0;
		/* F2-O: the calibration does not depend on the previous file — lane clocks, 0x0102 and 0x0101 from the design reset values (TB_SET above applied section 1 of the previous one) */
		/* F2-U5: capture duty — the one given at start (duty_req), otherwise the reset value; K3 reads 0x0101 and writes it into section 1 */
		J.duty_set = J.duty_req <= 2u ? J.duty_req : RV.ok ? RV.duty : 0xFFu;
		if (!RV.ok || clk_set_all(RV.cdly) || rot_duty_set(RV.rot, (u8)J.duty_set)) {
			J.duty_set = 0xFFu;
			fail(!RV.ok ? "reset values of the design were not read at FPGA_ARM: clock delays unknown" :
			              "clock delays 0x0104/0x0118+n or 0x0101/0x0102 not set to the reset values (write or read-back)");
			return;
		}
		if (w1(0x0A07, 1) || w1(0x0A01, 0)) {
			fail(last_why ? last_why : "0x0A07/0x0A01 not written");
			return;
		}
		J.ch1 = CH1_START;
		J.ch1_tries = J.ch1_down = 0;
		J.stage = J_RANGE;
		return;
	case J_RANGE:                                /* V/div of CH1: swing without clipping and ≤ 80 %; < 100 — finer, if there was no rollback (≤ 4 relay changes) */
		if (w1(0x0300, (u8)J.ch1) || grab(0, &pp)) {
			fail(last_why ? last_why : "CH1 range / capture");
			return;
		}
		J.ch1_tries++;
		if (pp > PP_MAX) {                           /* clipping or swing above 250 — coarser and no finer after that */
			if (J.ch1 > CH1_MIN && J.ch1_tries < RANGE_TRIES) {
				J.ch1--;
				J.ch1_down = 1;
				return;
			}
			fail("CH1: the sine is clipped at every V/div tried");
			return;
		}
		/* Sh4: full-scale signal — finer V/div while the swing is < 200 codes and there is no clipping (V/div step 2…2.5×: a jump over 200 into clipping — we stay
		 * at the previous one and write "swing < 200" into the state: the check judges the data only at this swing). Two 0x0310 offsets are not done:
		 * the PWM scale in codes was not measured on the device. */
		if (pp < RXCAL_SPAN_MIN && !J.ch1_down && J.ch1 < CH1_MAX && J.ch1_tries < RANGE_TRIES) {
			J.ch1++;
			return;
		}
		if (pp < PP_MIN) {
			fail("no sine on CH1 (generator output to CH1 expected): amplitude below 40 codes");
			return;
		}
		J.ch1_pp = pp;
		J.lane = 0;
		J.edge = 0;
		J.stage = J_EDGE;
		return;
	case J_EDGE:                                  /* lane edge, line → 0, sweep first */
		if (w1(0x0A01, (u8)J.lane) || w1(0x0100, (u8)(J.edge ? 1u << J.lane : 0u)) || lane_goto(J.lane, 0)) {
			fail(last_why ? last_why : "edge / lane position not set");
			return;
		}
		memset(&J.sc[J.edge], 0, sizeof J.sc[J.edge]);
		J.pi = 0;
		J.stage = J_POS;
		return;
	case J_POS: {
		struct rxcal_edge *e = &J.sc[J.edge];
		if (lane_goto(J.lane, J.grid[J.pi])) {
			fail("lane counter did not reach the position (queue 0x0106 / 0x0110+n)");
			return;
		}
		sum = samp = 0;
		for (i = 0; i < J.reps; i++) {
			if (grab(&bad, 0)) {
				fail(last_why);
				return;
			}
			sum += bad;
			samp += FRAME_N - HDR_N;
		}
		e->pos[e->n] = J.grid[J.pi];
		e->bad[e->n] = (u32)(((u64)sum * RXCAL_REF_N + samp / 2) / samp);
		e->n++;
		if (++J.pi < J.npos)
			return;
		if (++J.edge < 2) {
			J.stage = J_EDGE;
			return;
		}
		J.dg_pkn = J.lane + 1;                       /* F2-Zh: lane choices of the clock already made (on refusal — in the state) */
		if (rxcal_pick_lane(&J.sc[0], &J.sc[1], J.step, &J.pk[J.lane]) == RXP_ALL_BAD) {
			/* P-3v: glitches everywhere on both edges — the lane is not calibrated at this clock (reset values, the clock is not "checked"); other lanes and clocks are captured */
			J.ver_bad |= 1u << J.lane;
			J.pos_bad |= 1u << J.lane;
		}
		if (w1(0x0100, RV.edge) || lane_goto(J.lane, RV.dly[J.lane])) {   /* lane — to the design reset values before the check */
			fail(last_why ? last_why : "lane reset");
			return;
		}
		J.edge = 0;
		if (++J.lane < 8) {
			J.stage = J_EDGE;
			return;
		}
		J.vlane = 0;
		J.stage = J_VSET;
		return;
	}
	case J_VSET: {                                /* all lanes — to the chosen values (as the application will set them) */
		u8 dly[8];
		u32 em, seen = 0;
		for (i = 0; i < 8; i++)                 /* P-3b: a lane with a data refusal at this clock — not calibrated, reset values (also after K3, where the choice is made again) */
			if (J.ver_bad >> i & 1) {
				memset(&J.pk[i], 0, sizeof J.pk[i]);
				J.pk[i].why = RXP_NO_DATA;
				if (J.k2pass && J.k_pos[i] != RV.cdly[i]) {   /* P-3v: refusal after K3 — the lane clock also to the reset value (that goes into section 1, not the K3 value) */
					if (clk_goto(i, RV.cdly[i])) {
						J.lane = i;
						fail("check after K3: clock delay of a failed lane not set back to the reset value");
						return;
					}
					J.k_pos[i] = RV.cdly[i];
					J.k3[J.ri].dly[i] = RV.cdly[i];
					J.k3[J.ri].bad |= (u8)(1u << i);
					J.k3[J.ri].state = 2;
				}
			}
		chosen(dly, &em);                       /* uncalibrated lane — the design reset values (RV), as on application */
		if (set_all(em, dly, RV.early)) {
			fail("chosen values not set (write or read-back)");
			return;
		}
		if (rn(0x0108, J.e_ord, 8)) {            /* Sh4: lane place in the word — frame sample time for the sine fit */
			fail(last_why ? last_why : "0x0108 not read");
			return;
		}
		for (i = 0; i < 8; i++)
			seen |= J.e_ord[i] < 8 ? 1u << J.e_ord[i] : 0x100u;
		if (seen != 0xFFu) {
			fail("check: lane order 0x0108 is not a permutation of 0..7");
			return;
		}
		J.pos_ok = J.data_ok = J.span_short = 0;
		for (i = 0; i < 8; i++)
			if (J.pk[i].why == RXP_OK)
				J.pos_ok |= 1u << i;             /* conclusion (a): position chosen */
		J.vlane = 0;
		J.vk = 0;
		J.stage = J_VER;
		return;
	}
	case J_VER: {                                 /* Sh4: conclusion (b) — lane data: residual from the sine, 8 frames together, 0 wrong */
		const u8 *b = (const u8 *)CAP_BUF_LO;
		u32 slot = 0, w, em, lo, hi;
		u64 ts;
		while (J.vlane < 8 && J.pk[J.vlane].why != RXP_OK)
			J.vlane++;
		if (J.vlane >= 8) {
			if (!J.k2pass) {                         /* F2-O: K2 → K3 → K2 (K4) → K5 */
				J.k_init = 0;
				J.stage = J_K3;
				return;
			}
			J.e_init = 0;
			J.stage = J_EARLY;
			return;
		}
		if (!J.vk) {
			if (w1(0x0A01, (u8)J.vlane)) {
				fail(last_why);
				return;
			}
			J.vwrong = J.vemax = J.vhi = J.vnosine = J.vbest = 0;
			J.vlo = 255;
		}
		if (grab(&bad, 0)) {
			fail(last_why);
			return;
		}
		ts = b[6] | (u64)b[7] << 8 | (u64)b[8] << 16 | (u64)b[9] << 24 | (u64)b[10] << 32;
		for (i = 0; i < 8; i++)
			if (J.e_ord[i] == J.vlane)
				slot = i;
		if (rxcal_wrong(b + HDR_N, FRAME_N - HDR_N, ts, slot, J.e_rn, J.e_rd, &w, &em, &lo, &hi)) {
			J.vnosine++;                         /* not a sine — data unusable (all samples count as wrong) */
			w = FRAME_N - HDR_N;
			em = 255u * 16u;
			lo = 0;
			hi = 255;
		}
		if (!J.vk || w > J.vbest) {              /* frame for the PC — with the largest number of wrong ones (on a tie and 0 — the first) */
			memcpy(fail_frame, b, FRAME_N);
			fail_frame_ok = 1;
			J.vbest = w;
			J.vraw = w;
			J.vframe = J.vk + 1;
		}
		J.vwrong += w;
		if (em > J.vemax)
			J.vemax = em;
		if (lo < J.vlo)
			J.vlo = lo;
		if (hi > J.vhi)
			J.vhi = hi;
		if (++J.vk < RXCAL_VERIFY_N)
			return;
		{
			u32 L = J.vlane, n = RXCAL_VERIFY_N * (FRAME_N - HDR_N);
			J.ver_wrong = J.vwrong;
			J.ver_n = n;
			J.ver_emax = J.vemax;
			J.ver_lo = J.vlo;
			J.ver_hi = J.vhi;
			if (J.vwrong || J.vnosine) {         /* conclusion (b) "data unusable" — the lane is not calibrated at this clock (P-3b): other lanes and clocks are captured */
				J.lane = L;
				J.dg_valid = 0;                      /* a mark — not a calibration refusal: refusal data for the PC are not kept (the frame neither) */
				fail_frame_ok = 0;
				J.dg_raw = J.vraw;                   /* wrong ones in the saved frame; dg_bad — mean of 8 frames per 12 272 */
				J.dg_bad = (u32)(((u64)J.vwrong * RXCAL_REF_N + n / 2) / n);
				J.dg_bg = 0;                         /* no background in the decision */
				J.dg_vk = J.vframe ? J.vframe - 1 : 0;
				J.dg_pkn = 8;
				J.ver_why = (J.vwrong ? 1u : 0u) | (J.vnosine ? 2u : 0u);
				J.ver_bad |= 1u << L;
				J.vk = 0;
				J.stage = J_VSET;                    /* lanes — to the values (a refused lane — reset) and check again; at most 8 rounds */
				return;
			}
			J.data_ok |= 1u << L;
			if (J.vhi - J.vlo < RXCAL_SPAN_MIN)
				J.span_short |= 1u << L;
		}
		fail_frame_ok = 0;                           /* the lane passed: the frame is not refusal data */
		J.vk = 0;
		J.vlane++;
		return;
	}
	case J_EARLY:
		early_step();
		return;
	case J_WORD:
		word_step();
		return;
	case J_K3:
		k3_step();
		return;
	case J_RATE_END:
		pick_rate();
		quiet(0);
		if (++J.ro < RXCAL_NRATES) {
			J.ri = rate_order[J.ro];
			J.stage = J_RATE;
			return;
		}
		J.ri = RXCAL_NRATES;
		J.stage = J_STORE;
		return;
	case J_STORE:
		quiet(1);
		store();
		J.state = RXS_DONE;
		J.why = J.write == RXW_OK ? (J.old_bad ? "calibrated, checked and written (the old file was broken: new file without it)" :
		                                          "calibrated, checked and written") :
		        J.write == RXW_NO_STORE ? "calibrated and checked; NOT written: no disk write here (no loader info: SID or app folder)" :
		        J.write == RXW_BATT ? "calibrated and checked; NOT written: battery below 40 %" :
		        J.write == RXW_NO_SID ? "calibrated and checked; NOT written: chip SID not known (no loader info block)" :
		        J.write == RXW_NO_BUILD ? "calibrated and checked; NOT written: 32-bit design build not known (loader info block) or another design" :
		        J.write == RXW_OLD_BAD ? "calibrated and checked; NOT written: the existing file does not check (CRC/SID/build)" :
		        J.write == RXW_REPLACE ? "calibrated and checked; write failed at the replace step: the file may be broken - "
		                                 "seen as not calibrated, calibrate again" :
		        "calibrated and checked; NOT written: write failed before the replace, the old file stays";
		J.why = not_cal_note(J.why);
		return;
	}
}

void rxcal_poll(void)
{
	if (J.state != RXS_RUN)
		return;
	wdog_feed();
	step_job();
	if (J.state != RXS_RUN)
		finish();
}

#define RX_STATUS_LEN 404u                       /* Sh4: 296…319 — data check refusal: wrong ones, n, T×16, largest residual×16, lo, hi; 320 reason; 324 data usable (lane mask), 328 position chosen, 332 swing < 200; 336…359 section 8 of clock 800, 360…391 K3 of clock 800, 392…399 lf of clock 800; 400 K5 word (0 not checked, 1 checked, 2 refusal) */
static void put32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }

/* State (100 bytes; on a check refusal — 164, F2-Zh: bytes 100…163 — glitch count of the refused frame, background, choice, frame number, clock, lane choices,
 * raw frame address for MEM_READ; layout — in rx_status): u8 state RXS_*, stage, clock (index), lane, edge, position (index), u8 write RXW_*, u8 application RXA_*,
 * u32 frames, u32 calibration number of the written file, u32 application clock (kS/s), u32 0x0100|0x0130<<8|flags<<16|ver<<24
 * of the applied one, 3 × 24 bytes — sections 8 per clock (captured). Text — the reason. */
static int rx_status(struct cmd_result *r)
{
	u8 *o = r->out;
	memset(o, 0, 100);
	o[0] = (u8)J.state;
	o[1] = (u8)J.stage;
	o[2] = (u8)J.ri;
	o[3] = (u8)J.lane;
	o[4] = (u8)J.edge;
	o[5] = (u8)J.pi;
	o[6] = (u8)J.write;
	o[7] = (u8)A.state;
	put32(o + 8, J.frames);
	put32(o + 12, J.id);
	put32(o + 16, A.ksps);
	put32(o + 20, A.edge | A.early << 8 | A.flags << 16 | A.ver << 24);
	memcpy(o + 24, J.sec, 3 * sizeof J.sec[0]);          /* Sh4: the fourth clock (800) — at the end of the answer, bytes 336…359 */
	o[96] = (u8)clk_code;                        /* review F1.4-E: clock after the calibration (0 previous, 1 previous not known, 2 not restored) */
	o[97] = (u8)A.nc;                            /* section lanes with margin < 16 — at reset values */
	r->out_len = RX_STATUS_LEN;                  /* F2-U7b: always 336 bytes (F2-O3 — 296); [98] = 1 — bytes 100…163 (refusal data) filled */
	memset(o + 100, 0, RX_STATUS_LEN - 100);
	{                                            /* F2-O: K3 per clock (bytes 164…259, 32 per clock), application of section 1 (260…271) */
		u32 i;
		for (i = 0; i < RXCAL_NRATES; i++) {
			const struct k3res *k = &J.k3[i];
			u8 *q = i < 3 ? o + 164 + 32 * i : o + 360;
			memcpy(q, k->dly, 8);
			q[8] = k->state;                         /* 0 none, 1 all lanes, 2 there are uncalibrated ones, 3 check refusal */
			q[9] = k->rounds;
			q[10] = k->bad;
			q[11] = k->res;                          /* bits 2:0 — 0x0102 (rot), 7:4 — the 0x0101 code (15 — not one of the three) */
			q[12] = (u8)k->spread_m;
			q[13] = (u8)((u16)k->spread_m >> 8);     /* spread of places, 1/1000 sample */
			q[14] = (u8)k->tap;
			q[15] = (u8)(k->tap >> 8);               /* step, Q16 samples */
			memcpy(q + 16, k->e_c, 8);               /* lane fraction from the median, 1/100 sample */
			memcpy(q + 24, k->why, 8);               /* RX3_* */
		}
		o[260] = (u8)A.tstate;
		o[261] = (u8)A.trot;
		o[262] = (u8)A.tduty;
		o[263] = (u8)A.tmask;                    /* F2-O: section mask (bit l — lane calibrated by K3); [99] bit 0 — mask present */
		o[99] = (u8)A.tflags;
		memcpy(o + 264, A.tdly, 8);
		for (i = 0; i < RXCAL_NRATES; i++)      /* F2-O3: tone 1 time − measuring tone time per lane (1/100 sample; −128 — none) */
			memcpy(i < 3 ? o + 272 + 8 * i : o + 392, J.k3[i].lf_c, 8);
	}
	memcpy(o + 336, &J.sec[3], sizeof J.sec[3]);   /* Sh4: section 8 of the fourth clock (800) */
	put32(o + 324, J.data_ok);                   /* Sh4: conclusion (b) per lane — data usable; (a) — position chosen; swing < 200 codes; K5 word */
	put32(o + 328, J.pos_ok);
	put32(o + 332, J.span_short);
	put32(o + 400, J.e_word);
	if (J.state == RXS_FAIL && J.dg_valid) {     /* Sh4: data of the lane data check refusal */
		put32(o + 296, J.ver_wrong);             /* wrong samples over 8 frames */
		put32(o + 300, J.ver_n);
		put32(o + 304, RXCAL_WRONG_T16);         /* threshold T, codes × 16 */
		put32(o + 308, J.ver_emax);              /* largest |residual|, codes × 16 */
		put32(o + 312, J.ver_lo);
		put32(o + 316, J.ver_hi);
		put32(o + 320, J.ver_why);               /* bit 0 — wrong samples, bit 1 — not a sine */
	}
	if (J.state == RXS_FAIL && (J.dg_valid || J.dg_pkn)) {
		o[98] = 1;   /* F2-Zh: refusal data ([100] = 1 — check; lanes 101…105 only then; lane choices — always */
		u32 l;
			o[100] = (u8)J.dg_valid;
		o[101] = (u8)J.lane;                     /* lane of the refused check */
		o[102] = (u8)J.pk[J.lane & 7].edge;      /* chosen edge and position of this lane */
		o[103] = (u8)J.pk[J.lane & 7].pos;
		o[104] = (u8)J.dg_vk;                    /* check frame number 0…7 */
		o[105] = (u8)J.fail_rate;                /* clock: index 0…2 */
		o[106] = (u8)J.dg_pkn;                   /* lanes with a ready choice */
		o[107] = (u8)fail_frame_ok;
		put32(o + 108, J.dg_bad);                /* glitches in the refused frame per 12 272 samples */
		put32(o + 112, J.dg_raw);                /* the same, raw count per frame samples */
		put32(o + 116, J.dg_bg);                 /* background of the chosen edge (per 12 272) */
		put32(o + 120, fail_frame_ok ? RXCAL_ADDR(fail_frame) : 0);
		put32(o + 124, fail_frame_ok ? FRAME_N : 0);
		put32(o + 128, rates[J.fail_rate < RXCAL_NRATES ? J.fail_rate : 0]);
		for (l = 0; l < 8 && l < J.dg_pkn; l++) {        /* per lane: why RXP_*, edge, position, margin (255 — no bands) */
			o[132 + 4 * l] = (u8)J.pk[l].why;
			o[133 + 4 * l] = (u8)J.pk[l].edge;
			o[134 + 4 * l] = (u8)J.pk[l].pos;
			o[135 + 4 * l] = (u8)(J.pk[l].margin > 255 ? 255 : J.pk[l].margin);
		}
	}
	r->text = J.state == RXS_IDLE ? A.why : J.why;
	return OK;
}

int rxcal_cmd(const u8 *p, u32 n, struct cmd_result *r)
{
	u8 c[16];
	u32 step, reps, method, pairs, duty;

	if (n < 1)
		return E_BAD_LEN;
	if (p[0] == 0)
		return n == 1 ? rx_status(r) : E_BAD_LEN;
	if (p[0] == 2) {
		if (n != 1)
			return E_BAD_LEN;
		if (J.state == RXS_RUN)
			J.stop = 1;
		return rx_status(r);
	}
	if (p[0] != 1 || n > 6)
		return E_BAD_ARG;
	/* F2-U5: byte 5 — capture duty: 0 — the design reset value (3/5), 1 — 4/4 (0x0101 = 0), 3 — 3/5 (0x0101 = 2); 5/3 (2) — no:
	 * on the device it breaks receive of 5 lanes (F2-U4, stage 38 G) — nothing to calibrate */
	duty = n > 5 ? p[5] : 0u;
	if (duty == 2u || duty > 3u) {
		r->text = "duty: 0 design reset value, 1 = 4/4, 3 = 3/5 (5/3 is not offered: capture breaks, F2-U4)";
		return E_BAD_ARG;
	}
	step = n > 1 && p[1] ? p[1] : 4u;
	reps = n > 2 && p[2] ? p[2] : 2u;
	method = n > 3 && p[3] ? p[3] : RXM_EDGE_DATA;
	pairs = n > 4 && p[4] ? p[4] : RXCAL_K3_PAIRS;
	if ((step != 1 && step != 2 && step != 4 && step != 8) || reps > 4 || pairs > RXCAL_K3_PAIRS_MAX) {
		r->text = "step 1, 2, 4 or 8; frames per position 1..4; K3 frame pairs per lane 1..32";
		return E_BAD_ARG;
	}
	if (method == RXM_CLKRET) {
		r->text = "method 2 (clock return inputs, CLK2): place only, not made (F1.4-E)";
		return E_UNSUPPORTED;
	}
	if (method != RXM_EDGE_DATA)
		return E_BAD_ARG;
	if (J.state == RXS_RUN) {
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
	fail_frame_ok = 0;
	clk_code = 0;
	J.state = RXS_RUN;
	J.stage = J_BEGIN;
	J.step = step;
	J.reps = reps;
	J.method = method;
	J.pairs = pairs;
	J.duty_req = duty ? duty - 1u : 0xFFu;
	J.duty_set = 0xFFu;
	J.prev_ksps = (ms5351_clk0() + 50u) / 100u;
	grid_make();
	J.why = "running";
	return rx_status(r);
}

int rxcal_after_tb(u32 ksps) { apply_rate(ksps); return A.state == RXA_ERROR ? -1 : 0; }

void rxcal_after_arm(void) { reset_capture(); apply_rate((ms5351_clk0() + 50u) / 100u); }

u32 rxcal_caps_json(char *buf, u32 size)
{
	static const char *const as[] = { "none", "applied", "not calibrated", "error", "no rate" };
	static const char *const js[] = { "idle", "running", "done", "failed", "stopped" };
	struct rxcal_caps_in c;
	c.cmd = C_RXCAL;
	c.apply = as[A.state < 5 ? A.state : 0];
	c.rate_ksps = A.ksps;
	c.why = A.why;
	c.timing = as[A.tstate < 5 ? A.tstate : 0];
	c.twhy = A.twhy;
	c.timing_mask = (A.tflags & RXT_TF_MASK) ? (int)A.tmask : -1;   /* F2-O: −1 — no mask (version 1 section) */
	c.job = js[J.state < 5 ? J.state : 0];
	c.job_why = J.why;
	c.write = J.write;
	c.disk_write = rxcal_store_get() ? 1u : 0u;
	c.job_duty = J.state != RXS_IDLE && J.duty_set <= 3u ? (int)J.duty_set : -1;   /* F2-U5: 0x0101 of the capture (read back); −1 — not set yet */
	c.ver_wrong = J.state == RXS_FAIL && J.dg_valid ? (int)J.ver_wrong : -1;   /* Sh4: wrong samples of the data check refusal; −1 — no check refusal */
	c.ver_span = J.state == RXS_FAIL && J.dg_valid ? (int)(J.ver_hi - J.ver_lo) : -1;
	return rxcal_caps_fmt(buf, size, &c);                         /* review F2-U5: length bounded, the block is not lost */
}

/* ---- F2-T: common design file for the lane zero and gain calibration (lanecal.c, Ch-019): the same file, the same write order ---- */
const u8 *rxcal_file_cur(u32 *len, u32 *st) { return file_now(len, st); }

u32 rxcal_build_now(void) { return build_now(); }

u32 rxcal_store_file(u32 (*build)(const u8 *old, u32 old_len, u8 *out, u32 cap, u32 *len), u32 *id)
{
	u32 sid[4], len = 0, fst, b, w;
	const u8 *old = file_now(&len, &fst);
	char name[64];

	if (rxcal_boot_sid(sid))
		return RXW_NO_SID;
	if (!build_now())
		return RXW_NO_BUILD;
	if (fst != RXFC_OK)                              /* as store(): a damaged previous file is not carried over */
		old = 0, len = 0;
	b = curf == fbuf[0] ? 1 : 0;
	if (build(old, len, fbuf[b], RXF_MAX, &len))
		return RXW_TOO_BIG;
	rxcal_name(name, sizeof name, sid, build_now());
	w = rxcal_store_run(rxcal_store_get(), name, fbuf[b], len, rxcal_batt_pct(), tbuf, RXF_MAX);
	if (w == RXW_OK) {
		curf = fbuf[b];
		curlen = len;
		cur_from_ram = 1;
		*id = rxcal_file_crc(fbuf[b], len);
	}
	return w;
}

u32 rxcal_applied_ksps(void) { return A.state == RXA_APPLIED ? A.ksps : 0u; }
