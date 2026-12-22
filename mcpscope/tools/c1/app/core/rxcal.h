/* Calibration of ADC lane receive delays in the device program (task F1.4-E; method — Ch-013 K2, format —
 * section 8 "rxdelay" version 2, writing — 2026-12-03). The FPGA design only provides registers: edge 0x0100,
 * data line steps 0x0103 (read 0x0110+n), queue 0x0106, clock select 0x0130.
 *
 *   rxcal_calc.c — pure computation (no hardware; also built on the PC for tests): glitch samples by second difference, band by rule
 *                  № 266, choice of edge and position, section 8, calibration file (64-byte header, CRC-32 = calibration number).
 *   rxcal.c      — device program: the "calibrate" command (RXCAL 0x0012), position sweep at three clocks, check by a repeated
 *                  measurement, writing by exactly the agreed function, applying the section after the design is admitted and after each
 *                  TB_SET.
 *   rxcal_dev.c  — what is taken from the device: file and SID from the loader (info block), disk write (the app has NONE:
 *                  rxcal_store_get() = 0 — the write refuses with a text).
 * F2-O: + step K3 (lane clocks, port 0x0104 / 0x0118+n) and section 1 "timing" (writing — since 2026-12-04; applied after
 * design admission and each TB_SET, as section 8). Order at a clock: K2 → K3 → K2 (K4) → K5.
 * Method 2 (clock return inputs, CLK2) — placeholder only: RXM_CLKRET answers "not done". */
#pragma once
#include "hw.h"
struct cmd_result;

/* ---- method K2 (Ch-013) ---- */
#define RXM_EDGE_DATA     1u        /* edge Q0/Q1 and data line by latch glitches (Ch-013 K2) — method field of the section */
#define RXM_CLKRET        2u        /* placeholder for the second method (clock return inputs, CLK2) — not done */
#define RXCAL_POS_MAX     127u
#define RXCAL_NPOS_MAX    129u      /* positions in the sweep: 0, step, 2·step, …, 127 (step 1 → 128) */
#define RXCAL_J           32u       /* glitch sample: |x[n+1] − 2x[n] + x[n−1]| > J, codes (chosen from device data F1.4/F1.4b 🟡) */
#define RXCAL_REF_N       12272u    /* samples the band rule is written for (№ 266): a 2-line frame − header */
#define RXCAL_BAND_MIN    64u       /* band: glitches above background by max(64, background/2) per 12 272 samples (№ 266, Ch-013 K2) */
#define RXCAL_BG_MAX      120u      /* background (median) above — "glitches everywhere" (F1.4-V, LW_BG_MAX) */
#define RXCAL_MARGIN_MIN  16u       /* margin ≥ 16 positions after ±step (Ch-013 K2); less — the lane is "not calibrated" */
#define RXCAL_VERIFY_N    8u        /* check frames at the chosen position (Ch-013 K2) */
#define RXCAL_NRATES      4u        /* 850, 950, 1000 MS/s and 800 (Sh4: ADC datasheet limit, 100 MS/s per lane; index 3 — at the end, state layout unchanged) */

/* Count of one lane on one edge: sweep positions ascending and glitches at each (scaled to RXCAL_REF_N samples). */
struct rxcal_edge { u32 n; u8 pos[RXCAL_NPOS_MAX]; u32 bad[RXCAL_NPOS_MAX]; };
struct rxcal_band { u32 bg, thr, usable, nruns; u8 lo[RXCAL_NPOS_MAX], hi[RXCAL_NPOS_MAX]; };

enum { RXP_OK = 0, RXP_NARROW = 1, RXP_ALL_BAD = 2, RXP_NO_DATA = 3 };
struct rxcal_pick {
	u32 why;                        /* RXP_* */
	u32 edge, pos;                  /* choice (with why ≠ OK — reset values: 0, 0) */
	u32 dist;                       /* smallest distance to a band ±step and to the edges 0/127 — the choice margin */
	u32 margin;                     /* to the nearest band ±step (255 — no bands) — margin field of the section */
	u32 thr[2], bg[2], usable[2];   /* per edge: band threshold, background, usable or not (background ≤ RXCAL_BG_MAX and data present) */
	u32 dist_e[2], pos_e[2];        /* best on each edge (dist 0 — unusable) */
};

u32 rxcal_glitches(const u8 *x, u32 n, u32 j);
void rxcal_band(const struct rxcal_edge *e, struct rxcal_band *b);
/* e1 = 0 — the second edge was not measured (bench data F1.4 — Q0 only). → why. */
u32 rxcal_pick_lane(const struct rxcal_edge *e0, const struct rxcal_edge *e1, u32 step, struct rxcal_pick *p);

/* ---- Sh4: check of the chosen position — residual from a sine, an absolute decision ----
 * The lane frame is fitted with a sine of KNOWN frequency rn/rd (3 passes rejecting outliers > 4 codes), a wrong sample — |x − sine| > T
 * over ALL samples of the frame. T = AD9288 datasheet INL 1.25 + quantisation 0.5 + 6σ of noise, σ = 1.1 code from clean data (not from the checked
 * frame): 8.35 → 134/16 code. Lane "data usable" ⇔ 0 wrong on RXCAL_VERIFY_N frames. Background and glitch kind ("ADC/receive/unclear") are not part of
 * the decision; the background is used only for choosing the position (rxcal_band). */
#define RXCAL_WRONG_T16   134u      /* T = 8.375 codes × 16 */
#define RXCAL_WRONG_REJ16 64u       /* outlier rejection in the fit: 4 codes × 16 */
#define RXCAL_SPAN_MIN    200u      /* full-scale signal: swing ≥ 200 codes (two offsets are not done, see rxcal.c) */
/* Lane frame: x — n samples; ts (header stamp), slot (lane place in the 0x0108 order) — as for rxcal_sine_delta. → 0 and *wrong
 * (wrong samples), *emax16 (largest |residual|, codes × 16), *lo, *hi (smallest and largest code output); −1 — not a sine
 * (too few samples, amplitude < RXCAL_AMP_MIN, fewer than half accepted) — this too is "data unusable". */
int rxcal_wrong(const u8 *x, u32 n, u64 ts, u32 slot, u64 rn, u64 rd, u32 *wrong, u32 *emax16, u32 *lo, u32 *hi);

/* ---- integer lane shift, register 0x0130 (Ch-013 K5, F1.4-R) ----
 * IMPORTANT (device, F1.4-R): on the BASE design 0xF104 the lane stream 0x0A01 is taken from r0 (mcb_out.v), before mcb_word, and the word w128 is not used anywhere
 * (osnova.v: .w128()) — 0x0130 does NOT act on the stream. Therefore the stream δ is measured once, and the repeated measurement after writing 0x0130 is
 * only a check that it was written (read back) and that the stream δ did not change; "no integers" after the mask is checked where the word
 * is used (FAST design), not here.
 * Lane δ — shift of the generator sine relative to the lane at place 0 (0x0108), in ADC samples; computed as on the bench (lanes_sine.fit_lane):
 * time of the j-th lane sample ts·16 + 8j + place, sine of known frequency r = f/fs by least squares. A lane late by a word
 * gives δ = −8 (PCLK word = 8 samples); bit 0x0130 takes its sample one word earlier (mcb_word.v: ep ? r1 : r2) — δ grows by 8. */
#define RXCAL_AMP_MIN     8u        /* codes: lane sine swing smaller — no signal */
#define RXCAL_FIT_THR     4         /* codes: glitch sample for the second fit pass (bench BAD_THR) */
#define RXCAL_Q16         65536     /* δ — in Q16: ADC samples × 65 536 (integers, no floating point) */
#define RXCAL_WORD        (8 * RXCAL_Q16)           /* PCLK word — 8 samples */
#define RXCAL_EARLY_TOL   (2 * RXCAL_Q16)           /* δ within ±2 samples of 0 or −8 — integer shift determined; further — the lane is not aligned */
#define RXCAL_EARLY_N     3u        /* frame pairs (reference lane, lane) per lane; the median is taken */
/* Sine frequency to sample rate r = rn / rd: rn = CLK1·K, rd = 2048 · 10 · ADC clock, Hz (rd < 2^42, rn < 2^32). → 0 and *delta (Q16
 * samples, modulo the period); −1 — not a sine (amplitude < RXCAL_AMP_MIN or residual > 35 % of the amplitude). x — n lane samples. */
int rxcal_sine_delta(const u8 *x, u32 n, u64 ts, u32 slot, u64 rn, u64 rd, s32 *delta);
/* F2-O (Ch-013 K3): frame δ from the K3 waveform (GEN_SINE 2) for each tone separately: ambiguity-resolving tone rn1/rd (CLK1·23) → *d1 (Q16,
 * modulo its period p1) and the measuring tone rn2/rd (CLK1·449) → *d2 (modulo p2); weighted fit with a Blackman–Harris window.
 * −1 — no tone (amplitude < RXCAL_K3_AMP_MIN). rn2 < 2^40.
 * F2-O3: frame δ values are NOT reduced to one number individually — p1 is not a multiple of p2 (449/23 = 19.52), and a frame whose δ lies beyond ±p1/2
 * would get δ shifted by 0.48·p2 (18.6 samples at 850 MS/s): with the lane and the reference on different sides of the edge — the fraction off by 2.6
 * samples (device, 850: lanes one word earlier — 0, 4, 7 — were driven to the edge 0…127). The difference of the lane and the reference is reduced — rxcal_tone2_rel. */
#define RXCAL_K3_AMP_MIN  4         /* codes: K3 waveform tone "present" (lane noise ≈ 1 code, RMS of the fitted amplitude ≈ 0.02) */
int rxcal_tone2_phase(const u8 *x, u32 n, u64 ts, u32 slot, u64 rn1, u64 rn2, u64 rd, s32 *d1, s32 *d2);
/* Difference of the lane and the reference (Q16 samples) by the measuring tone, its whole periods — by the tone 1 difference: r1 = (d1 − d1r) mod p1, r2 = (d2 − d2r)
 * mod p2, rel = r2 + p2·round((r1 − r2)/p2) — unambiguous while |r1 − rel| < p2/2 (≈ 19 samples). *lf (if not 0) = r1 − rel: time
 * of tone 1 minus time of the measuring tone — frequency-dependent lane phase (F2-O3, display only). p1, p2 — periods, Q16. */
s32 rxcal_tone2_rel(s32 d1, s32 d2, s32 d1r, s32 d2r, u32 p1, u32 p2, s32 *lf);
/* Lane δ in the frame minus the reference δ — modulo the period (Q16 samples). */
s32 rxcal_delta_rel(s32 d, s32 dref, u32 period);
/* F2-T (Ch-019): fit of the same sine → amplitude and offset, codes × 256 (lanecal.c). → 0; −1 — not a sine. */
int rxcal_sine_fit(const u8 *x, u32 n, u64 ts, u32 slot, u64 rn, u64 rd, s32 *amp_q8, s32 *mean_q8);
/* Median of three; *agree = 1 if one more value is within RXCAL_EARLY_TOL of it (a single "+8" frame outlier is no obstacle). */
s32 rxcal_median3(const s32 v[3], u32 *agree);
/* Integer shift: rel[l] — δ of lane l (median, Q16) with 0x0130 = cur; lanes in skip are not analysed. → mask of lanes that cannot be aligned (δ not within
 * ±RXCAL_EARLY_TOL of 0 and of −8 with cur = 0); *mask — the new 0x0130 value (for skip lanes and unalignable ones — the bit from cur). */
u32 rxcal_early_pick(const s32 rel[8], u32 skip, u32 cur, u32 *mask);
/* Mask of lanes (except skip) whose δ in the repeated measurement (b) moved from the first (a) by more than RXCAL_EARLY_TOL. */
u32 rxcal_early_same(const s32 a[8], const s32 b[8], u32 skip);

/* ---- lane clocks, port 0x0104 (Ch-013 K3, F2-O) ----
 * Measure — the same lane stream δ by the sine (rxcal_sine_delta) as in K5: a pair of frames (reference lane at place 0, lane) close in time;
 * the reference lane itself is measured too (pair "reference, reference") — the common shift of a pair (frequency error over the time between frames) is the same for all lanes
 * and does not enter the equality of places. Lane fraction — δ modulo the word (8 samples; the whole word — K5), mean over pairs.
 * Goal — an equal time step between lanes: each lane's fraction to the median of fractions. Step 0x0104 (bit 3 = 0, bits 2:0 — lane): bit 7 = 1 —
 * "later" (UG289E table 4-49: SETN = 0 — larger delay; mcb_rx.v F1.4-A) → lane clock later → sampling later → lane δ larger.
 * Lanes converged in a round: |fraction − median| ≤ 1 step; a round where all converged — the end; up to 60 rounds (as the factory, Ch-013 K3). */
#define RXCAL_K3_ROUNDS   60u       /* rounds at most (Ch-013 K3) */
#define RXCAL_K3_PAIRS    16u       /* frame pairs per lane per round by default (σ of a pair ≈ 0.05 sample on the device, K1-G2 → 0.013) */
#define RXCAL_K3_PAIRS_MAX 32u
#define RXCAL_TAP_PS      29u       /* IODELAY step, ps (Ch-013 K3: "29 ps"; UG289/SDF 24…36) — for converting the fraction to steps */
#define RXCAL_K3_STEP_MAX 24u       /* steps per lane per round at most (one wrong measurement does not drive a lane far) */
#define RXCAL_K3_OUTLIER  (RXCAL_Q16 / 2)          /* a pair further than 0.5 sample from the median of the lane's pairs — an outlier, not included in the mean */
#define RXCAL_K3_NOEFF    4u        /* step ≥ 4: the fraction must shrink by at least a quarter of the expected, otherwise "the step has no effect / goes the wrong way" */
/* Reasons for "lane not calibrated by K3" (per lane, RXCAL state) */
enum { RX3_OK = 0, RX3_NOT_CONV = 1, RX3_RANGE = 2, RX3_NOEFF = 3, RX3_NOSINE = 4, RX3_UNSTEADY = 5 };
#define RXCAL_K3_SPREAD   (RXCAL_Q16 / 2)          /* K3 check: spread of places ≤ 0.5 sample (Ch-013 K3) */
s32 rxcal_frac_word(s32 rel);                         /* rel − 8·round(rel/8), Q16: (−4; 4] samples */
u32 rxcal_tap_q16(u32 clk0_hz);                       /* the RXCAL_TAP_PS step in Q16 ADC samples at clock clk0_hz (fs = 10·clk0) */
s32 rxcal_median_mask(const s32 v[8], u32 mask);      /* median of v[l] over the lanes of the mask (even — mean of the two middle ones); empty — 0 */
/* Mean of n pair fractions (Q16) without outliers further than RXCAL_K3_OUTLIER from their median. → 0 and *mean; −1 — fewer than half usable. */
int rxcal_k3_mean(const s32 *v, u32 n, s32 *mean);
/* One round: e[l] — fraction of lane l (Q16), use — lanes in the computation, tap — step in Q16, pos[l] — position 0x0118+l. → mask of converged
 * (|e − median| ≤ tap); steps[l] — steps (+ later, − earlier; 0 for converged), at most RXCAL_K3_STEP_MAX; *target — median;
 * *oor — lanes that need a position outside 0…127 (steps clipped to the edge). */
u32 rxcal_k3_round(const s32 e[8], u32 use, u32 tap, const u8 pos[8], s32 steps[8], s32 *target, u32 *oor);

/* ---- section 1 "timing" (D/54 §3, version 1, 32 bytes; Ch-013: dly — CLK_DLY, 0x0104 up to dly, 0x0118+n; rot — 0x0102; duty — 0x0101) ---- */
#define RXT_TYPE          1u
#define RXT_VER           2u        /* F2-O: version 2 — mask of lanes calibrated by K3 (data bytes 26, 27; D/54 §3); 1 — no mask */
#define RXT_TF_MASK       1u        /* tflags bit 0: cal_mask written (version ≥ 2) */
#define RXT_LEN           32u
struct rxcal_tsec {
	u32 rate_hz;
	u8 dly[8];                      /* positions of the lane clock lines 0…127 (0x0118+n) */
	u8 rot, duty_num, duty_den, channels;   /* 0x0102; duty 0x0101: 4/4 = 0, 5/3 = 1, 3/5 = 2 (0/0 — do not touch); channels 0 — any */
	u16 pclk_ring, pclk_fifo, pclk_win_lo, pclk_win_hi, pclk_rice;   /* output clock — section 9; here 0 */
	u8 cal_mask, tflags;            /* F2-O, version 2 (was u16 0): bit l — lane l clock calibrated by K3 (otherwise dly = reset value);
	                                   tflags bit 0 — mask present (version 1 section — 0: not known) */
	u32 res1;
};
_Static_assert(sizeof(struct rxcal_tsec) == RXT_LEN, "rxcal_tsec");
/* Section 1 of the exact frequency of a checked file → 1 and *t; 0 — none. */
u32 rxcal_tsec_get(const u8 *f, u32 len, u32 rate_hz, struct rxcal_tsec *t);
/* Sh4: RXCAL calibration number for the exact frequency — CRC-32 of the data of its sections 8 "rxdelay" and 1 "timing"; 0 — one of them missing.
 * *duty — duty code of section 1 (0 4/4, 1 5/3, 2 3/5; 0xFF — not one of the three / not set). Section 2 (LANECAL) stores both: with a different RXCAL it
 * was captured at other clocks and is not applied as valid. The file number is no good for this — it changes with every write. */
u32 rxcal_link_id(const u8 *f, u32 len, u32 rate_hz, u32 *duty);
/* Code 0x0101 ↔ section duty: → 0…2; −1 — the pair is not one of the three. */
int rxcal_duty_code(u32 num, u32 den);

/* ---- F2-U5 (review F2-U5): block "rx_cal" of the GET_CAPS answer — length bounded for any data ---- */
#define RXCAL_CAPS_STR    160u     /* reason text in the block: no longer (with "..." when truncated); " and \ and control chars — replaced */
#define RXCAL_CAPS_LEN    1024u    /* block buffer: worst case — constant part + 3 texts of RXCAL_CAPS_STR + numbers (< 900) */
struct rxcal_caps_in {
	const char *apply, *why, *timing, *twhy, *job, *job_why;   /* 0 — empty string */
	u32 cmd, rate_ksps, write, disk_write;
	int timing_mask, job_duty;                                  /* −1 — none */
	int ver_wrong, ver_span;                                    /* Sh4: data check refusal — wrong samples and code swing; −1 — no check refusal */
};
/* ',"rx_cal":{…}' into buf; → length without NUL; 0 — did not fit (does not happen with size ≥ RXCAL_CAPS_LEN). Any numbers and texts. */
u32 rxcal_caps_fmt(char *buf, u32 size, const struct rxcal_caps_in *in);

/* ---- section 8 "rxdelay" (Ch-013) ---- */
#define RXSEC_TYPE        8u
#define RXSEC_V2          2u
#define RXSEC_V2_LEN      24u
#define RXSEC_V1_LEN      16u
#define RXF_TAKEN         1u        /* flags bit 0 — captured */
#define RXF_VERIFIED      2u        /* flags bit 1 — checked: position (a) AND lane data (b, residual from the sine) AND word 0x0130 in the device (Sh4) */
#define RXF_WORD          4u        /* flags bit 2 — the word after the 0x0130 mask checked in a FAST frame (the BASE design has no FAST frame — bit 0, "checked" is not set) */
#define RXF_FULLSCALE     8u        /* flags bit 3 — the check signal covered the scale: swing ≥ RXCAL_SPAN_MIN codes on all lanes */
struct rxcal_sec {                  /* version 2, 24 bytes (v1 layout — the first 16, its bytes 13…15 are 0) */
	u32 rate_hz;
	u8 data_dly[8];
	u8 edge_mask, early_mask, flags, method;
	u8 margin[8];                   /* < RXCAL_MARGIN_MIN — lane not calibrated (reset values); 255 — no band */
};
_Static_assert(sizeof(struct rxcal_sec) == RXSEC_V2_LEN, "rxcal_sec");

/* ---- FPGA design calibration file (D/54 §2): 64-byte header, sections {u16 type, u16 version, u32 length, data to 4} ---- */
#define RXF_HDR           64u
#define RXF_MAX           65536u    /* larger — the file is not rebuilt (write refusal; the design file — sections 1, 8, 9: hundreds of bytes) */
enum { RXFC_OK = 0, RXFC_NONE = 1, RXFC_FORMAT = 2, RXFC_CRC = 3, RXFC_SID = 4, RXFC_USERCODE = 5 };
u32 rxcal_crc32(const u8 *p, u32 n);                            /* zlib */
u32 rxcal_file_crc(const u8 *f, u32 total);                     /* CRC-32 of the file with the crc field = 0 (calibration number) */
u32 rxcal_file_check(const u8 *f, u32 len, const u32 sid[4], u32 usercode);   /* RXFC_* */
/* Section 8 of the exact frequency (rate_hz) of a checked file → 2 (version 2), 1 (version 1: early_mask = 0, flags = 0), 0 — none. */
u32 rxcal_sec_get(const u8 *f, u32 len, u32 rate_hz, struct rxcal_sec *s);
/* New file: the previous one (old, checked by rxcal_file_check = OK; 0 — no file) with the sections 8 of the frequencies from s replaced — the other sections
 * byte by byte and in the previous order, new sections 8 — at the end; header as before, except total_len, n_sections, crc. Without a previous one —
 * a new header (SID, usercode = build number, version 1, tool "mcpscope-rx"). → 0 and *len; −1 does not fit in cap. */
int rxcal_file_build(const u8 *old, u32 old_len, const u32 sid[4], u32 usercode, const struct rxcal_sec *s, u32 ns, u8 *out,
                     u32 cap, u32 *len);
/* The same plus sections 1 "timing" of the frequencies from t (F2-O): previous sections 1 of these frequencies are replaced, new ones — after the new sections 8. */
int rxcal_file_build_t(const u8 *old, u32 old_len, const u32 sid[4], u32 usercode, const struct rxcal_sec *s, u32 ns,
                       const struct rxcal_tsec *t, u32 nt, u8 *out, u32 cap, u32 *len);

/* ---- write: exactly the Ch-013 function ---- */
struct rxcal_store {                /* name — "CAL/<SID 32 hex>_<build 8 hex>.cal" in the app folder; .new — name + ".new" */
	int (*write_new)(const char *name, const u8 *p, u32 n);         /* 0 — written completely */
	int (*read_new)(const char *name, u8 *p, u32 cap, u32 *n);      /* 0 — read */
	int (*replace)(const char *name);                               /* .new → name; on refusal the previous file is intact (property of the medium) */
	int (*remove_new)(const char *name);                            /* remove our own .new after a refusal (no copies on the disk) */
};
enum { RXW_NONE = 0, RXW_OK = 1, RXW_NO_STORE = 2, RXW_BATT = 3, RXW_NO_SID = 4, RXW_OLD_BAD = 5, RXW_TOO_BIG = 6, RXW_NEW = 7,
       RXW_READBACK = 8, RXW_REPLACE = 9, RXW_NOT_DONE = 10,
       RXW_NO_BUILD = 11 };   /* F1.4-E review: the 32-bit design build number is not known or belongs to another design */
#define RXCAL_BATT_MIN_PCT 40u      /* "does not write at charge < 40 %"; charge = step × 10 */
/* Order: charge → .new → read back and compare length and CRC-32 → replace. → RXW_*. tmp — read-back buffer (cap ≥ n). */
u32 rxcal_store_run(const struct rxcal_store *st, const char *name, const u8 *p, u32 n, u32 batt_pct, u8 *tmp, u32 cap);
void rxcal_name(char *buf, u32 size, const u32 sid[4], u32 build);   /* "CAL/<SID>_<build>.cal" */

/* ---- device (rxcal.c) ---- */
#define C_RXCAL 0x0012              /* "calibrate": u8 op 0 state, 1 start, 2 stop */
enum { RXS_IDLE = 0, RXS_RUN = 1, RXS_DONE = 2, RXS_FAIL = 3, RXS_STOPPED = 4 };
enum { RXA_NONE = 0, RXA_APPLIED = 1, RXA_NOT_CAL = 2, RXA_ERROR = 3, RXA_NO_RATE = 4 };
int rxcal_cmd(const u8 *p, u32 n, struct cmd_result *r);
int rxcal_busy(void);
int rxcal_cmd_ok_while_busy(u16 cmd);
const u8 *rxcal_fail_frame(u32 *len);                      /* F2-Zh: raw frame of a refused check (0 — none) */
void rxcal_poll(void);                                     /* main loop: one sweep step */
int rxcal_after_tb(u32 ksps);                              /* c1_tb_set: the clock changed (OK / SAFE95) → 0; −1 — the values were not set */
void rxcal_abort(const char *why);                         /* F1.4-E review: stop the calibration now (client change, GEN_OFF) */
void rxcal_after_arm(void);                                /* FPGA_ARM: design admitted */
u32 rxcal_caps_json(char *buf, u32 size);                  /* ,"rx_cal":{…} for GET_CAPS */
/* rxcal_dev.c (on the PC — a model): design file and SID from the loader; disk write. */
const u8 *rxcal_boot_file(u32 *len);
int rxcal_boot_sid(u32 sid[4]);                            /* 0 — SID known (loader info block) */
u32 rxcal_boot_build(void);                                /* 32-bit design build number by which the loader named the file (0 — none) */
const struct rxcal_store *rxcal_store_get(void);           /* 0 — the app has no disk write */
u32 rxcal_batt_pct(void);

/* ---- F2-T: design file for lanecal.c (Ch-019) — the same file and the same write as RXCAL ---- */
const u8 *rxcal_file_cur(u32 *len, u32 *st);               /* checked design file (RXFC_OK) or 0 and *st */
u32 rxcal_build_now(void);                                 /* 32-bit build number (0 — not known) */
/* Build a new file with the function build (the previous checked file or 0) and write it; in memory — it. → RXW_*; *id — calibration number. */
u32 rxcal_store_file(u32 (*build)(const u8 *old, u32 old_len, u8 *out, u32 cap, u32 *len), u32 *id);
u32 rxcal_applied_ksps(void);                              /* clock for which section 8 is applied (0 — none) */
