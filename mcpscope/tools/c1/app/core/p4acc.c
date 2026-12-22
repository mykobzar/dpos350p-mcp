/* Mode R4 accumulation on the CPU over R1 frames (p4acc.h, docs/59). */
#include "hw.h"
#include "proto.h"
#include "fpga_csi.h"
#include "analog.h"
#include "stream.h"
#include "memmap.h"
#include "p1frame.h"
#include "p4acc.h"
#include "trig.h"                   /* trig_s8_level: the level frames are placed on */
#include "owner.h"                  /* FPGA / CSI / capture memory arbiter (docs/58 §8) */
#include "cal.h"                    /* cal_lane8: scope8 bus correction on the CPU (T-055) */

#define FRAME_SAMP  p1_frame_samples()      /* samples of one frame of the loaded design (scope8 49120, scope9 49152) */
#define ACC_MAX     P1_SEG_BYTES            /* the accumulators are made for the largest frame (49152) once */
#define DEF_PRE     24000u
#define DEF_LEN     48000u
#define DEF_BATCH   16u
#define MAX_BATCH   64u                         /* 3 MiB of the capture buffer per batch */
#define P1_OFF      0u                          /* batches at the start of the capture buffer */
#define P4_L8_MAX   1048576u                    /* frames with the bus correction: 4080 × 2^20 < 2^32 */

static struct {
	u32 state, id, width, n_target, n_done, rejected, frames, pre, len, batch, timeout_ms, flags;
	u32 t0_ms, k, nseg, seg_addr, err;
	u32 rej_fall, rej_noedge;               /* of `rejected`: fall at the comparator's place / no rising crossing found there */
	const char *why;
	const struct cal_lane8 *l8;             /* bus correction for this run (cal_lane8 at ACCUM_START, 0 = raw codes) */
	s32 cmax, cmin;                         /* largest / smallest bus cycles of l8 (window bounds) */
} a;
static u32 *acc32;                              /* heap, FRAME_SAMP × 4 */
static u16 *mean16;                             /* heap, FRAME_SAMP × 2 (mean × 256 after ACCUM_READ what = 1) */
static u8 st[40 + 32];                          /* scratch FRAME_STAT answer */

static void put32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }
static void put16(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }
static u32 get32(const u8 *p) { return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }
static u32 get16(const u8 *p) { return p[0] | (u32)p[1] << 8; }

int p4_busy(void) { return a.state == P4_WAIT || a.state == P4_ACC; }

/* Lane order in time at 950 MS/s: time slot k (0..7) inside 8 samples comes from lane ORDER8[k] — the same table as
 * p1frame.c order8 (host/dposlib/scope8.py, docs/36 §33). Bus shifts (cycles) not applied 🟡. */
static const u8 ORDER8[8] = { 1, 4, 0, 7, 3, 6, 2, 5 };

static void p1_release(void)            /* stop R1 and drop the hold on its segments (owner OW_P1), as FRAME_STOP 1 */
{
	if (p1_busy())
		p1_stop();
	p1_release_hold();
}

static void fail(u32 state, const char *why)
{
	p1_release();
	a.state = state;
	a.why = why;
}

static int p1_call(u16 cmd, const u8 *q, u32 n, u8 *out, const char **why)
{
	struct cmd_result r = { out, 0, 0, 0 };
	int e = p1_cmd_from_p4(cmd, q, n, &r);      /* R1 nested in R4 (p1frame.c a99b453) */
	*why = r.text;
	return e;
}

static int arm_batch(void)
{
	u8 q[16], o[24];
	u32 left = a.n_target - a.n_done, nseg = left < a.batch ? left : a.batch;
	const char *why = 0;
	int e;

	put32(q, 0);                                /* length: the fixed scope8 frame */
	put16(q + 4, nseg);
	put16(q + 6, 1);                            /* no CPU measurements: P4 does its own pass */
	put32(q + 8, 0);                            /* no P1 timeout: ours covers the whole run */
	put32(q + 12, P1_OFF);
	e = p1_call(C_FRAME_ARM, q, 16, o, &why);
	if (e) {
		fail(P4_ERROR, why ? why : "FRAME_ARM refused");
		a.err = (u32)e;
		return e;
	}
	a.seg_addr = get32(o + 16);
	a.nseg = nseg;
	a.k = 0;
	a.state = P4_WAIT;
	return OK;
}

/* add segment k: x(t) = seg[ORDER8[t & 7]·6144 + (t >> 3)], t = time from the oldest sample; acc[j] += x(P − pre + j).
 * Place P: the label R1 found in the data at the comparator's place (p1frame.c place8, FRAME_STAT flags P1SF_*): the sample
 * nearest the rising crossing of the trigger level by the mean of 8 neighbouring samples (bus zeros cancel), ±1 sample on
 * acc_p1_205627 (T-049). The comparator's own place (trel, tpos) is a byte number, fires inside falls too and stands ≈ 54
 * samples after the edge — not used. Frames with a fall there (scope8 has only "rise") or no rising crossing → rejected,
 * counted apart (ACCUM_STAT). */
/* Corrected codes (T-055): time slot k of each 8 comes from bus l = ord[k] (measured order, else ORDER8), index
 * i = (t >> 3) − cyc[l], value tab[l][i & 1][byte] (cal.h struct cal_lane8: zero, gain, LUT of that bus, × 16 — the sums are
 * of codes × 16; ACCUM_READ mean divides it back). 32-bit sums only (start() keeps width 16 raw). Per slot: the bus row start
 * and the table of each parity, then the samples in time order. */
static void add_corrected(const u8 *b, u32 t0)
{
	const u8 *row[8];
	const u16 *tab[8][2];
	u32 j, t = t0, k, i;

	for (k = 0; k < 8; k++) {
		u32 l = a.l8->ord[k], c1 = (u32)a.l8->cyc[l] & 1u;
		row[k] = b + (s32)(l * P1_LANE_STRIDE) - (s32)a.l8->cyc[l];   /* row[k][t >> 3] = byte of index (t >> 3) − cyc
		                                                                (bounds: add_segment) */
		tab[k][c1] = a.l8->tab[l][0];                 /* (t >> 3) even ↔ index parity cyc & 1 */
		tab[k][c1 ^ 1u] = a.l8->tab[l][1];
	}
	for (j = 0; j < a.len; j++, t++) {
		k = t & 7u;
		i = t >> 3;
		acc32[j] += tab[k][i & 1u][row[k][i]];
	}
}

static void add_segment(u32 k)
{
	u8 q[4];
	const u8 *b = (const u8 *)(a.seg_addr + k * P1_SEG_BYTES), *s = st + 40;
	const char *why;
	u32 P, t0, j, fl;

	put16(q, k);
	put16(q + 2, 1);
	if (p1_call(C_FRAME_STAT, q, 4, st, &why) != OK || get16(s) != k) {
		a.rejected++;
		return;
	}
	a.frames++;
	if (!s[2]) {                                /* no crossing: an auto-fired ring is not a triggered frame */
		a.rejected++;
		return;
	}
	fl = get16(s + 6);
	if (!(fl & P1SF_RISE)) {
		a.rejected++;
		if (fl & P1SF_FALL)
			a.rej_fall++;
		else
			a.rej_noedge++;
		return;
	}
	P = get16(s + 4) * 16u + s[3] + (u32)(s32)(signed char)(u8)(fl >> 8);
	if (P < a.pre || P - a.pre + a.len > FRAME_SAMP ||
	    (a.l8 && ((s32)((P - a.pre) >> 3) - a.cmax < 0 ||
	              (s32)((P - a.pre + a.len - 1u) >> 3) - a.cmin > (s32)P1_LANE_SAMP - 1))) {
		a.rejected++;                           /* the window (with the bus cycles) does not fit around this trigger */
		return;
	}
	t0 = P - a.pre;
	dcache_invalidate((void *)b, P1_SEG_BYTES);
	if (a.l8) {
		add_corrected(b, t0);
		a.n_done++;
		return;
	}
	if (a.width == 16) {
		u16 *acc = (u16 *)acc32;
		for (j = 0; j < a.len; j++) {
			u32 t = t0 + j;
			acc[j] = (u16)(acc[j] + b[ORDER8[t & 7] * P1_LANE_STRIDE + (t >> 3)]);
		}
	} else {
		for (j = 0; j < a.len; j++) {
			u32 t = t0 + j;
			acc32[j] += b[ORDER8[t & 7] * P1_LANE_STRIDE + (t >> 3)];
		}
	}
	a.n_done++;
}

void p4_poll(void)
{
	if (!p4_busy())
		return;
	if (a.timeout_ms && time_ms() - a.t0_ms > a.timeout_ms) {
		fail(P4_TIMEOUT, "timeout: not enough triggered frames");
		return;
	}
	if (a.state == P4_WAIT) {
		u8 q[4] = { 0, 0, 0, 0 };
		const char *why;
		u32 s;

		p1_call(C_FRAME_STAT, q, 4, st, &why);
		s = st[4];
		if (s == P1_ARMED || s == P1_READING)
			return;
		if (s != P1_READY) {
			fail(P4_ERROR, "Р1 frame failed (timeout/error/stopped): see FRAME_STAT");
			a.err = s;
			return;
		}
		a.state = P4_ACC;
		a.k = 0;
		return;
	}
	if (a.k < a.nseg && a.n_done < a.n_target) {    /* one segment per pass */
		add_segment(a.k++);
		return;
	}
	if (a.n_done >= a.n_target) {
		p1_release();                           /* the sums are ours; R1 segments are not needed any more */
		a.state = P4_DONE;
		return;
	}
	arm_batch();
}

/* any overlap with a region claimed for the R2 record (not only "wholly inside" one extent) */
static int rec_overlap(u32 lo, u32 len)
{
	u32 n = 0, i;
	const struct mm_region *t = memmap_table(&n);

	for (i = 0; t && i < n; i++)
		if (t[i].kind == MM_REC && lo < t[i].hi && t[i].lo < lo + len)
			return 1;
	return 0;
}

static int start(const u8 *p, u32 n, struct cmd_result *r)
{
	u32 m, pre, len, width, flags, batch;
	const struct cal_lane8 *l8;
	const char *why = 0;
	int e;

	if (n != 20)
		return E_BAD_LEN;
	m = get32(p);
	pre = get32(p + 4) ? get32(p + 4) : DEF_PRE;
	len = get32(p + 8) ? get32(p + 8) : DEF_LEN;
	width = p[12] ? p[12] : 32;
	flags = p[13];
	batch = get16(p + 14) ? get16(p + 14) : DEF_BATCH;
	if (flags & P4_FLAG_ET) {
		r->text = "equivalent-time sampling needs the fractional trigger time from the FPGA (block В, scope9) — not yet";
		return E_UNSUPPORTED;
	}
	if (width != 16 && width != 32) {
		r->text = "accumulator 16 or 32 bits";
		return E_BAD_ARG;
	}
	if (!m || (width == 16 && m > 257) || m > 16777216u) {
		r->text = "frames 1..16777216 (16-bit accumulator: <= 257)";
		return E_BAD_ARG;
	}
	/* bus correction: fixed for the run (cal_apply only changes it while nothing runs); codes × 16 need the 32-bit sums */
	l8 = (flags & P4_FLAG_RAW) || width != 32 ? 0 : cal_lane8();
	if (l8 && m > P4_L8_MAX) {
		r->text = "bus correction on: frames <= 1048576 (32-bit sums of codes x 16); ACCUM_START flag 2 = raw codes";
		return E_BAD_ARG;
	}
	if (len > FRAME_SAMP || pre >= FRAME_SAMP || !len || batch > MAX_BATCH) {
		r->text = "window: pre < frame, len 1..frame (frame samples: scope8 49120, scope9 49152; GET_CAPS); batch <= 64";
		return E_BAD_ARG;
	}
	if (!p1_lane_major()) {
		r->text = "Р4 sums the lane-major frames of scope8; scope9 frames (time order, output K) — not yet";
		return E_UNSUPPORTED;
	}
	{
		u32 lv;
		if (!trig_s8_level(&lv)) {          /* frames are placed by the crossing of this level in their data (T-049) */
			r->text = "scope8: set the trigger first (TRIG_SET: edge, rise, level) — Р4 places frames on that level's rising crossing";
			return E_STATE;
		}
	}
	if (p4_busy() || p1_busy()) {
		r->text = "Р1 or Р4 is running (FRAME_STOP / ACCUM_STOP first)";
		return E_BUSY;
	}
	if ((e = analog_check(&why))) {
		r->text = why;
		return e;
	}
	if (analog_chmode() == 0) {
		r->text = "Р4 on the CPU: one-channel mode only (two-channel lane order unknown, docs/59)";
		return E_UNSUPPORTED;
	}
	if (rec_overlap(CAP_BUF_LO + P1_OFF, batch * P1_SEG_BYTES)) {
		r->text = "the Р2 record holds this memory (DEEP_STOP first)";
		return E_BUSY;
	}
	/* the acquisition and the R1 segments, as long as p4_busy() (WAIT and ACC: the frames are still read); R1 runs inside */
	if ((e = owner_take_cmd(OW_P4, OWN_ACQ | OWN_MEM_W, CAP_BUF_LO + P1_OFF, CAP_BUF_LO + P1_OFF + batch * P1_SEG_BYTES,
	                        p4_busy, r)))
		return e;
	if (stream_running() || (acc32 && (stream_mem_busy((u32)acc32, FRAME_SAMP * 4u) ||
	                                   stream_mem_busy((u32)mean16, FRAME_SAMP * 2u)))) {
		r->text = "a stream is sending (ACCUM_READ / another stream): STREAM_CLOSE first";
		return E_BUSY;
	}
	if (!acc32) {
		acc32 = mem_alloc(ACC_MAX * 4u, 64);
		mean16 = mem_alloc(ACC_MAX * 2u, 64);
		if (!acc32 || !mean16) {
			r->text = "no memory for the accumulator";
			return E_INTERNAL;
		}
	}
	memset(acc32, 0, FRAME_SAMP * 4u);
	a.l8 = l8;
	a.cmax = a.cmin = 0;
	for (u32 l = 0; a.l8 && l < 8; l++) {
		if (a.l8->cyc[l] > a.cmax)
			a.cmax = a.l8->cyc[l];
		if (a.l8->cyc[l] < a.cmin)
			a.cmin = a.l8->cyc[l];
	}
	a.id++;
	a.width = width;
	a.n_target = m;
	a.n_done = a.rejected = a.frames = a.err = a.rej_fall = a.rej_noedge = 0;
	a.pre = pre;
	a.len = len;
	a.batch = batch;
	a.flags = flags;
	a.timeout_ms = get32(p + 16);
	a.t0_ms = time_ms();
	a.why = 0;
	e = arm_batch();
	if (e) {
		r->text = a.why;
		return e;
	}
	put32(r->out, a.id);
	put32(r->out + 4, a.len);
	put32(r->out + 8, a.pre);
	r->out[12] = (u8)a.width;
	r->out[13] = (u8)(1u | (a.l8 ? P4_BE_LANES : 0));   /* backend: CPU over scope8 R1 frames (| 0x80: corrected codes) */
	put16(r->out + 14, a.batch);
	put32(r->out + 16, (u32)acc32);
	r->out_len = 20;
	return OK;
}

static u32 stat(u8 *o)
{
	u32 k = 44, i;

	put32(o, a.id);
	o[4] = (u8)a.state; o[5] = (u8)a.width; o[6] = (u8)(1u | (a.l8 ? P4_BE_LANES : 0)); o[7] = (u8)a.err;
	put32(o + 8, a.n_target);
	put32(o + 12, a.n_done);
	put32(o + 16, a.rejected);
	put32(o + 20, a.frames);
	put32(o + 24, a.len);
	put32(o + 28, a.pre);
	put32(o + 32, a.state ? time_ms() - a.t0_ms : 0);
	put32(o + 36, (u32)acc32);
	put16(o + 40, a.rej_fall > 0xFFFF ? 0xFFFF : a.rej_fall);       /* was the mean's address (T-049, CONTRACTS.md) */
	put16(o + 42, a.rej_noedge > 0xFFFF ? 0xFFFF : a.rej_noedge);
	for (i = 0; a.why && a.why[i] && i < 120; i++)
		o[k++] = (u8)a.why[i];
	return k;
}

static int read_cmd(const u8 *p, u32 n, struct cmd_result *r)
{
	u8 q[16];
	u32 addr, len, j;

	if (n != 8)
		return E_BAD_LEN;
	if (p4_busy()) {
		r->text = "accumulation running (ACCUM_STOP or wait for state 3)";
		return E_BUSY;
	}
	if (!acc32 || !a.n_done) {
		r->text = "nothing accumulated";
		return E_STATE;
	}
	if (p[2] == 1) {                            /* mean × 256, u16 */
		for (j = 0; j < a.len; j++) {
			u32 s = a.width == 16 ? ((u16 *)acc32)[j] : acc32[j];
			mean16[j] = (u16)(((u64)s << (a.l8 ? 8u - CAL_L8_Q : 8u)) / a.n_done);   /* corrected sums are × 16 */
		}
		dcache_clean(mean16, a.len * 2u);
		addr = (u32)mean16;
		len = (a.len * 2u + 3u) & ~3u;
	} else if (p[2] == 0) {
		addr = (u32)acc32;
		len = (a.len * (a.width / 8u) + 3u) & ~3u;
		dcache_clean(acc32, len);
	} else {
		r->text = "what: 0 sums, 1 mean x 256 (u16)";
		return E_BAD_ARG;
	}
	/* STREAM_OPEN (docs/45 §2.1): source 1 buffer, raw; first_sample of a block = byte offset in this range */
	q[0] = p[0];
	q[1] = 1;
	q[2] = p[1] ? p[1] : 1;
	q[3] = 0;
	put32(q + 4, 0);
	put32(q + 8, addr);
	put32(q + 12, len);
	return stream_cmd(C_STREAM2_OPEN, q, 16, r);
}

int p4_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r)
{
	switch (cmd) {
	case C_ACCUM_START:
		return start(p, n, r);
	case C_ACCUM_STAT:
		r->out_len = stat(r->out);
		return OK;
	case C_ACCUM_READ:
		return read_cmd(p, n, r);
	case C_ACCUM_STOP:
		if (p4_busy())
			fail(P4_STOPPED, "stopped; the sums so far are kept");   /* fail() also drops the R1 hold */
		r->out_len = stat(r->out);
		return OK;
	}
	return E_UNKNOWN_CMD;
}

int p4_caps(char *buf, u32 size)
{
	int n = ksnprintf(buf, size,
		"{\"backend\":\"cpu over P1 frames (scope8)\",\"frame_samples\":%u,\"pre_default\":%u,\"len_default\":%u,"
		"\"acc_bits\":[16,32],\"max_frames\":{\"16\":257,\"32\":16777216},\"batch_max\":%u,\"one_channel_mode_only\":true,"
		"\"align\":\"rising crossing of the trigger level in the data, 1 full-rate sample\",\"reject\":\"fall or no rise at the trigger\","
		"\"read\":[\"sums\",\"mean_q8_u16\"],\"equivalent_time\":false,"
		"\"bus_correction\":\"scope8 /cal buscorr+lut+lanes on the CPU when calibration_applied.done has 0x400 (32-bit sums only); "
		"backend|0x80 = corrected codes, sums x 16 (mean_q8 as always); flag 2 = raw codes\",\"bus_correction_on\":%u,"
		"\"equivalent_time_note\":\"needs fractional trigger time from the FPGA (scope9 block V)\",\"fpga_accumulator\":false}",
		FRAME_SAMP, DEF_PRE, DEF_LEN, MAX_BATCH, cal_lane8() ? 1u : 0u);
	return n < (int)size ? n : (int)size - 1;
}
