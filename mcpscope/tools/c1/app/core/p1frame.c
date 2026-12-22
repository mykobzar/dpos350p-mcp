/* Mode R1: frames from the FPGA ring (p1frame.h, docs/56_p1_frame.md). scope8 backend; scope9 → E_UNSUPPORTED. */
#include "hw.h"
#include "proto.h"
#include "fpga_bus.h"
#include "fpga_csi.h"
#include "fpga_cmds.h"
#include "stream.h"
#include "usb_musb.h"
#include "analog.h"
#include "trig.h"
#include "p2rec.h"
#include "fpga_map.h"                /* ring / trigger / measurement registers per design (docs/55) */
#include "owner.h"
#include "capmeas.h"                /* capmeas_pending: a user FRAME_ARM must not re-arm over a CAPTURE frame */
#include "p4acc.h"                  /* p4_busy: a user FRAME_ARM must not run inside R4 */                  /* FPGA / CSI / capture memory arbiter (docs/58 §8) */
#include "p1frame.h"
#include "events.h"
#include "p1meas.h"
#include "cal.h"                   /* cal_lane8: scope8 bus correction on the CPU (T-055) */

/* scope8 registers (scope8.v:266-335, docs/12 §2) */
/* registers: fpga_map.c fm_ring_* (scope8: 0x0F arm, 0x0A done, 0x18 hit, 0x14/0x15 trigger, 0x1F lane, 0x22 length) */
#define S8_WORDS  3070u
#define S8_POST   1536u                 /* post_len (scope8.v:169) */
#define S8_PRE_SAMPLES ((S8_WORDS - S8_POST - 1u) * 16u)   /* nominal; the exact place is trig_rel (FRAME_STAT) */
#define P1_MAX_SEG ((CAP_BUF_HI - CAP_BUF_LO) / P1_SEG_BYTES)   /* 640 */
#define LANE_TMO_MS 50u

struct seg_info {                       /* 32 bytes, as in FRAME_STAT */
	u16 no;
	u8 hit, tpos;
	u16 trel, flags;                    /* flags bit0: time = CPU time at the poll that saw "done"; bit1: measurements on CPU */
	u32 t_lo, t_hi;                     /* 24 MHz ticks, 48 bits used */
	u8 vmin, vmax;
	u16 edges;                          /* rising crossings of the mean (lane 0, hysteresis 2 codes) */
	s32 mean_q8;                        /* codes × 256, all lanes */
	u32 rms_q8;                         /* AC RMS (standard deviation), codes × 256 */
	u32 period_q8;                      /* full-rate samples × 256 (lane 0 crossings × 8); 0 = fewer than 2 crossings */
};
_Static_assert(sizeof(struct seg_info) == P1_SEG_INFO, "seg_info");

static struct {
	u32 state, id, backend, nseg, done, addr, flags, timeout_ms;
	u32 samples;                        /* samples per segment, from the design's ring (fm_ring_geometry) */
	u32 total;                          /* segments taken (ring mode: keeps counting; slot = total % nseg) */
	u32 t_arm_ms, read_us, rearms, err, lane_err, held;
	u64 t0, t_end;                      /* 24 MHz ticks: series start, and the moment it ended (READY/TIMEOUT/ERROR/STOPPED) */
	u8 mode;                            /* TM_* at arm time */
	u8 lvl_ok;                          /* scope8 comparator level known (trig_s8_level) at arm time */
	u32 lvl;                            /* that level, integer code */
} f;
static struct seg_info seg[P1_MAX_SEG];

static void put32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }
static void put16(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }
static u32 get32(const u8 *p) { return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }
static u32 get16(const u8 *p) { return p[0] | (u32)p[1] << 8; }

static u32 isqrt64(u64 x)
{
	u64 r = 0, b = 1ull << 62;
	while (b > x)
		b >>= 2;
	while (b) {
		if (x >= r + b) {
			x -= r + b;
			r = (r >> 1) + b;
		} else
			r >>= 1;
		b >>= 2;
	}
	return (u32)r;
}

/* for the bus/buffer arbiter: frames are being taken / taken frames still sit in the capture buffer */
int p1_busy(void) { return f.state == P1_ARMED || f.state == P1_READING; }
static u8 seg_read[P1_MAX_SEG];         /* FRAME_READ asked for this slot */
static u32 read_all;                    /* every taken slot was asked for: the hold ends when that stream ends */

int p1_holds_buffer(void) { return f.held && f.done && !(read_all && !stream_running()); }
static int p1_alive(void) { return p1_busy() || p1_holds_buffer(); }

/* end of the series: the acquisition is free again; the taken segments stay held (readers only) until they are all read
 * out by FRAME_READ, or FRAME_STOP 1, or a new FRAME_ARM (docs/56 §1b) */
static void end(u32 st)
{
	f.state = st;
	f.t_end = time_ticks();
	if (f.done)
		owner_take(OW_P1, OWN_MEM_R, f.addr, f.addr + f.done * P1_SEG_BYTES, p1_alive);
	else
		owner_release(OW_P1);
}

void p1_stop(void)
{
	if (p1_busy())
		end(P1_STOPPED);
}

static const u8 order8[P1_LANES] = { 1, 4, 0, 7, 3, 6, 2, 5 };   /* lane order in time at 950 MS/s (host/dposlib/scope8.py,
                                                                     docs/36 §33); bus shifts (cycles) not applied 🟡 */

static int arm8(void)                   /* the design's ring, one segment, auto as the design does it */
{
	static const struct fm_ring_cfg one = { 0, 0, 0, 0, 0, 1 };
	return fm_ring_arm(&one);
}

/* Frame geometry of the loaded design (docs/56 §1d): scope8 3070 words × 16 = 49 120 samples, lane-major (8 lanes × 6144 B,
 * 6140 samples each); scope9 3072 × 16 = 49 152 samples, in time order (block A orders the buses, docs/55 §1). A segment
 * takes P1_SEG_BYTES = 49 152 bytes in both. */
u32 p1_frame_samples(void)
{
	u32 words, maxseg, spw;
	if (fm_ring_geometry(&words, &maxseg, &spw) || !words || words * spw > P1_SEG_BYTES)
		return P1_LANES * P1_LANE_SAMP;
	return words * spw;
}

int p1_lane_major(void) { return fpga_map_kind() != FM_SCOPE9; }

/* scope9: measurements of block Zh for the frame (channel 0) → the same fields as the CPU ones. → 0 ok */
static int measure9(struct seg_info *s)
{
	struct fm_meas m;
	if (fm_meas_read(0, &m) || !m.n)
		return -1;
	s->vmin = (u8)m.vmin;
	s->vmax = (u8)m.vmax;
	s->mean_q8 = (s32)((m.sum << 8) / m.n);
	{
		u64 var_q16 = ((m.sumsq << 16) - ((m.sum * m.sum << 16) / m.n)) / m.n;
		s->rms_q8 = isqrt64(var_q16);
	}
	s->edges = (u16)(m.edges > 0xFFFF ? 0xFFFF : m.edges);
	s->period_q8 = m.edges >= 2 ? (u32)(((m.last_edge - m.first_edge) << 8) / (m.edges - 1)) : 0;
	s->flags |= 4;                          /* bit2: measurements from the FPGA (block Zh) */
	return 0;
}

/* CPU measurements over one segment (lane-major, P1_LANE_SAMP samples per lane): p1meas.c — one vector pass for the
 * statistics, the edges skipping columns that cannot change the state; bit-exact with the former two scalar passes
 * (1.28 ms per frame on the device, docs/56 §4b). */
static void measure(struct seg_info *s, const u8 *b)
{
	struct p1m_stats ps;
	struct p1m_edges pe;
	u32 n = P1_LANES * P1_LANE_SAMP, mean8, hi, lo, h;

	p1m_stats(b, P1_LANES, P1_LANE_STRIDE, P1_LANE_SAMP, &ps);
	s->vmin = (u8)ps.vmin;
	s->vmax = (u8)ps.vmax;
	s->mean_q8 = (s32)(((u64)ps.sum << 8) / n);
	{
		u64 var_q16 = ((ps.sq << 16) - (((u64)ps.sum * ps.sum << 16) / n)) / n;   /* (E[x²] − E[x]²) × 65536 */
		s->rms_q8 = isqrt64(var_q16);
	}
	/* rising crossings of the mean over the series in time order (sample 8·m + i = lane order8[i], index m),
	 * hysteresis ±rms/2 (at least 1 code): noise and the bus mismatch do not count as edges */
	h = s->rms_q8 >> 9;
	if (!h)
		h = 1;
	mean8 = (u32)(s->mean_q8 + 128) >> 8;
	hi = mean8 + h;
	lo = mean8 > h ? mean8 - h : 0;
	p1m_edges(b, P1_LANE_STRIDE, order8, P1_LANE_SAMP, hi, lo, &pe);
	s->edges = (u16)(pe.edges > 0xFFFF ? 0xFFFF : pe.edges);
	s->period_q8 = pe.edges >= 2 ? (u32)((((u64)(pe.last - pe.first)) << 8) / (pe.edges - 1)) : 0;
	s->flags |= 2;
}

/* Read one frozen scope8 ring into seg k: 8 lanes, one CSI line each. → 0 ok. The measurements come after (measure_seg),
 * so the next ring can be armed in between (p1_poll). The cache is cleaned + invalidated over the segment once, by
 * address, instead of a full set/way pass of L1 + L2 per lane (that took ~1 ms of the 2.3 ms per frame: 405/s on the
 * device, docs/56 §4). */
static u32 read_t0;

static int read8(u32 k, u32 no)
{
	u8 *dst = (u8 *)(f.addr + k * P1_SEG_BYTES);
	struct seg_info *s = &seg[k];
	u32 l;
	u64 t = time_ticks();
	struct csi_result res;
	struct fm_seg sg;

	if (fm_ring_seg(0, &sg)) {
		f.lane_err = 0xFF00;
		return 1;
	}
	memset(s, 0, sizeof(*s));
	s->no = (u16)no;                   /* ring mode: running number (low 16 bits); order by the time stamp */
	s->hit = (u8)sg.hit;
	s->tpos = (u8)(sg.trig_sample & 15);
	s->trel = (u16)(sg.trig_sample >> 4);
	s->flags = 1;
	s->t_lo = (u32)t;
	s->t_hi = (u32)(t >> 32) & 0xFFFF;
	read_t0 = time_us();
	dcache_clean_invalidate(dst, P1_SEG_BYTES);      /* no dirty line may fall onto the DMA data (the whole segment) */
	for (l = 0; l < P1_LANES; l++) {
		if (fm_ring_out_lane(l, P1_LANE_STRIDE)) {
			f.lane_err = 0xFE00 | l;
			return 1;
		}
		wdog_feed();
		if (csi_capture_ranged(dst + l * P1_LANE_STRIDE, 1, LANE_TMO_MS, &res)) {
			f.lane_err = res.err | l << 8;
			return 1;
		}
	}
	return 0;
}

/* scope8: where the trigger is in the data, and its polarity (docs/56 §1e).
 * The comparator (scope8.v:131-140) compares neighbouring BYTES of a 16-byte word — lanes 0..7 of clock 0, then of clock 1 —
 * not neighbouring samples in time (lanes go 1, 4, 0, 7, 3, 6, 2, 5 in time): it also fires inside a fall, tpos is a byte
 * number, and the bus zeros (up to 19 codes apart without the bus calibration) move it by up to 10 samples. Its byte j of
 * word trel is lane j & 7 at index 2·(trel − 4) + 1 + (j >> 3) of the frame (4 words of pipeline, the word boundary one lane
 * sample late: 100 of 100 segments of acc_p1_205627 and acc_p1_205717), i.e. time
 *     tc = 16·trel − 56 + 8·(j >> 3) + INV8[j & 7].
 * Around tc (± P1_EDGE_WIN) the mean of 8 neighbouring samples in time is compared with the level: every lane once in each
 * mean, so the bus zeros cancel and the 255 outliers of one lane are cut to 1/8. The mean is below the level at the start of
 * the window and at/above at its end → rising: label = the sample nearest the crossing (mean over t..t+7 crosses between
 * t − 1 and t → crossing time in (t + 2.5, t + 3.5] → t + 3), the up-crossing nearest tc; above → below → falling (flagged,
 * no label); else nothing found (flag PLACE only). The frame data is not changed. */
static const u8 inv8[P1_LANES] = { 2, 0, 6, 4, 1, 7, 5, 3 };   /* slot in time of lane l: order8[inv8[l]] = l */

/* With the bus correction on (cal_lane8: /cal buscorr, lut, lanes) the sample of time t is the corrected code of bus ord[t & 7]
 * (the measured order of the buses in time), taken at index (t >> 3) − cycles of that bus (T-055): the zeros and gains no longer
 * move the crossing, the late buses stand in their time. Off: the raw byte, as before. The frame data is not changed. */
static const struct cal_lane8 *pl8;

static u32 x8(const u8 *b, u32 t)
{
	u32 l, i = t >> 3;
	if (!pl8)
		return b[order8[t & 7] * P1_LANE_STRIDE + i];
	l = pl8->ord[t & 7];
	i -= (u32)(s32)pl8->cyc[l];
	return pl8->tab[l][i & 1u][b[l * P1_LANE_STRIDE + i]];
}

/* the samples a..z (time order) read lane indexes inside 0..P1_LANE_SAMP − 1 with the bus cycles of the table */
static int l8_fits(u32 a, u32 z)
{
	s32 cmax = 0, cmin = 0;
	if (!pl8)
		return 1;
	for (u32 l = 0; l < P1_LANES; l++) {
		if (pl8->cyc[l] > cmax)
			cmax = pl8->cyc[l];
		if (pl8->cyc[l] < cmin)
			cmin = pl8->cyc[l];
	}
	return (s32)(a >> 3) - cmax >= 0 && (s32)(z >> 3) - cmin <= (s32)P1_LANE_SAMP - 1;
}

static void place8(struct seg_info *s, const u8 *b)
{
	u32 tc, a, k, sum, th, best = 0, bestd = ~0u, lo0, up;
	s32 d;

	if (!f.lvl_ok || !s->hit || s->trel < 4)
		return;
	tc = 16u * s->trel - 56u + 8u * (s->tpos >> 3) + inv8[s->tpos & 7];
	if (tc < P1_EDGE_WIN || tc + P1_EDGE_WIN + 8u > P1_LANES * P1_LANE_SAMP)
		return;
	pl8 = cal_lane8();
	if (!l8_fits(tc - P1_EDGE_WIN, tc + P1_EDGE_WIN + 7u))
		return;
	th = (8u * f.lvl) << (pl8 ? CAL_L8_Q : 0);         /* corrected codes come × 16 */
	s->flags |= P1SF_PLACE | (pl8 ? P1SF_LCAL : 0);
	a = tc - P1_EDGE_WIN;
	for (sum = 0, k = 0; k < 8; k++)
		sum += x8(b, a + k);
	lo0 = sum < th;
	up = !lo0;
	for (k = 1; k <= 2u * P1_EDGE_WIN; k++) {
		u32 was = up, t = a + k, dd;
		sum += x8(b, t + 7) - x8(b, t - 1);
		up = sum >= th;
		if (up && !was) {
			dd = t + 3 > tc ? t + 3 - tc : tc - (t + 3);
			if (dd < bestd) {
				bestd = dd;
				best = t + 3;
			}
		}
	}
	if (lo0 && up && bestd != ~0u) {
		d = (s32)best - (s32)(s->trel * 16u + s->tpos);
		if (d >= -128 && d <= 127)
			s->flags = (u16)((s->flags & 0xFF) | P1SF_RISE | (((u32)d & 0xFFu) << 8));
	} else if (!lo0 && !up)
		s->flags |= P1SF_FALL;
}

/* Measurements of seg k (after read8, possibly while the next ring is filling) */
static void measure_seg(u32 k)
{
	if (p1_lane_major())
		place8(&seg[k], (const u8 *)(f.addr + k * P1_SEG_BYTES));
	if (!(f.flags & 1)) {
		if (p1_lane_major())
			measure(&seg[k], (const u8 *)(f.addr + k * P1_SEG_BYTES));   /* scope8: CPU over the lane-major segment */
		else
			(void)measure9(&seg[k]);        /* scope9: block Zh (no fields if it gave nothing; flags bit2 = 0) */
	}
	f.read_us = time_us() - read_t0;
}

/* Events (docs/45 §0.5, events.h): frame state changes, and the trigger of each segment read. */
static void ev_frame(void)
{
	u8 b[12];
	put32(b, f.id); b[4] = (u8)f.state; b[5] = 0; put16(b + 6, f.done); put16(b + 8, f.nseg); put16(b + 10, 0);
	ev_post(EV_FRAME, b, 12);
}

static void ev_trig(u32 k)
{
	const struct seg_info *s = &seg[k];
	u64 at = (u64)s->trel * 16u + s->tpos;
	u8 b[28];
	put32(b, f.id); put16(b + 4, k); b[6] = s->hit; b[7] = s->tpos;
	put32(b + 8, (u32)at); put32(b + 12, (u32)(at >> 32)); put32(b + 16, 0); put32(b + 20, s->t_lo); put32(b + 24, s->t_hi);
	ev_post(EV_TRIGGER, b, 28);
}

void p1_poll(void)
{
	u32 nr;

	if (f.state != P1_ARMED)
		return;
	if (f.timeout_ms && time_ms() - f.t_arm_ms > f.timeout_ms) {   /* limit for the whole series (0 = none) */
		end((f.flags & P1F_RING) && f.done ? P1_STOPPED : P1_TIMEOUT);
		ev_frame();
		return;
	}
	if (fm_ring_ready(&nr) <= 0)
		return;
	if (f.mode != TM_AUTO) {                /* normal/single: an auto-fired ring (no crossing) is not a frame */
		struct fm_seg sg;
		if (fm_ring_seg(0, &sg) || !sg.hit) {
			f.rearms++;
			arm8();
			return;
		}
	}
	f.state = P1_READING;
	{
		u32 k = f.total % f.nseg;
		int more = f.total + 1 < f.nseg || (f.flags & P1F_RING);
		if (read8(k, f.total)) {
			f.err = 1;
			end(P1_ERROR);
			ev_frame();
			return;
		}
		/* the ring is read out: arm the next one now, so it fills (and waits for its trigger) while the CPU measures this
		 * segment (scope8 measure ~0.25 ms; the FPGA ring fill ~52 µs + the trigger). scope9: block Zh holds the totals of
		 * the ring just read only until the next arm — read them first (docs/56 §4a). */
		if (!p1_lane_major())
			measure_seg(k);
		if (more)
			arm8();
		if (p1_lane_major())
			measure_seg(k);
		ev_trig(k);
		f.total++;
		f.done = f.total < f.nseg ? f.total : f.nseg;
		f.held = 1;
		if (!more) {
			end(P1_READY);
			ev_frame();
			return;
		}
		f.state = P1_ARMED;                 /* ring mode / more segments: already re-armed above */
	}
}

static int from_p4;                     /* set only while p4acc calls R1 (p1_cmd_from_p4): the arbiter nests OW_P1 in OW_P4 */

int p1_cmd_from_p4(u16 cmd, const u8 *p, u32 n, struct cmd_result *r)
{
	int e;
	from_p4 = 1;
	e = p1_cmd(cmd, p, n, r);
	from_p4 = 0;
	return e;
}

static int from_cap;                    /* set only while capmeas calls R1 (CAPTURE 0x0030 drives one R1 frame) */

int p1_cmd_from_cap(u16 cmd, const u8 *p, u32 n, struct cmd_result *r)
{
	int e;
	from_cap = 1;
	e = p1_cmd(cmd, p, n, r);
	from_cap = 0;
	return e;
}

/* drop the held segments (as FRAME_STOP 1): for R4 after it has summed them */
void p1_release_hold(void)
{
	p1_stop();
	owner_release(OW_P1);
	f.held = 0;
	f.done = 0;
	f.total = 0;
}

static int arm(const u8 *p, u32 n, struct cmd_result *r)
{
	u32 len = 0, nseg = 1, flags = 0, tmo = 2000, off = 0;
	struct trig_cfg tc;
	s32 q8[4];
	const char *why = 0;
	int e;

	if (n != 0 && n != 16)
		return E_BAD_LEN;
	if (n == 16) {
		len = get32(p);
		nseg = get16(p + 4) ? get16(p + 4) : 1;
		flags = get16(p + 6);
		tmo = get32(p + 8);
		off = get32(p + 12);
	}
	if (batt_guard_state() == 2) {
		r->text = "battery 1/10: capture stopped until it is charged";
		return E_STATE;
	}
	if (p4_busy() && !from_p4) {            /* the user's FRAME_ARM would overwrite the frames R4 is summing */
		r->text = "busy: Р4 accumulation running (ACCUM_STOP first)";
		return E_BUSY;
	}
	if (capmeas_pending() && !from_cap) {   /* ... or the frame of a CAPTURE before its stream is open */
		r->text = "busy: CAPTURE in progress (wait for its frame stream, or FRAME_STOP)";
		return E_BUSY;
	}
	if (p2_recording() || p2_has_record()) {
		r->text = "a P2 deep record sits in the capture buffer (read it out and free it first)";
		return E_BUSY;
	}
	/* a stream (or its USB data still in flight) may go on reading ANOTHER part of the capture buffer: capture the next
	 * series while the last one is sent (docs/56 §4 "double buffering", ~750/s by USB). Only an overlap with the range
	 * it reads, a CSI-source stream (stream_mem_busy: the whole buffer) or BUF_STREAM refuse. */
	if (stream_mem_busy(CAP_BUF_LO + off, nseg * P1_SEG_BYTES))
		stream_unstick_tail();              /* T-021b: only with no stream running (a running one: usb_orphan, 8 s) */                 /* USB data stuck 2 s (PC not reading): dropped, the range may be free now */
	if (bstream_running() || stream_mem_busy(CAP_BUF_LO + off, nseg * P1_SEG_BYTES)) {
		r->text = "a stream is sending from this part of the capture buffer (another offset, or STREAM_CLOSE first)";
		return E_BUSY;
	}
	e = analog_check(&why);
	if (e) {
		r->text = why;
		return e;
	}
	{
		u32 words, maxseg, spw;
		if (fm_ring_geometry(&words, &maxseg, &spw) || !words || words * spw > P1_SEG_BYTES) {
			r->text = fpga_map_kind() == FM_SCOPE9 ? "scope9: ring/trigger/measurement blocks (docs/55) are not in the design yet"
			                                       : "this design has no scope8 ring";
			return E_UNSUPPORTED;
		}
		if (!p1_lane_major() && fm_ring_out_lane(0, P1_LANE_STRIDE) == FM_UNSUPPORTED) {
			r->text = "scope9: the ring is not readable yet (output K does not read the ring, docs/55 §7)";
			return E_UNSUPPORTED;
		}
		if (len && len != words * spw) {
			r->text = "frame length is fixed by the design (scope8 49120, scope9 49152 samples); 0 = that";
			return E_UNSUPPORTED;
		}
	}
	if ((off & 63) || off >= CAP_BUF_HI - CAP_BUF_LO || nseg > (CAP_BUF_HI - CAP_BUF_LO - off) / P1_SEG_BYTES ||
	    tmo > 600000) {
		r->text = "segments 1..640 x 49152 B in the 30 MiB capture buffer, offset 64-aligned, timeout <= 600 s";
		return E_BAD_ARG;
	}
	/* arbiter: the acquisition + its segments while armed/reading (R2 record, R4 outside R1, autozero, CSI stream,
	   CAPTURE, readers of that memory → E_BUSY; R4 runs R1 inside — allowed). A new ARM drops the old held frames. */
	e = owner_take_cmd(OW_P1, OWN_ACQ | OWN_MEM_W, CAP_BUF_LO + off, CAP_BUF_LO + off + nseg * P1_SEG_BYTES, p1_alive, r);
	if (e)
		return e;
	memset(seg_read, 0, sizeof seg_read);
	read_all = 0;
	trig_get(&tc, q8);
	memset(&f, 0, sizeof(f));
	{
		static u32 ids;
		f.id = ++ids;
	}
	f.backend = fpga_map_kind() == FM_SCOPE9 ? 2u : 1u;
	f.nseg = nseg;
	f.addr = CAP_BUF_LO + off;
	f.flags = flags;
	f.timeout_ms = tmo;
	f.mode = tc.mode;
	f.lvl_ok = p1_lane_major() && trig_s8_level(&f.lvl);
	f.samples = p1_frame_samples();
	f.t0 = time_ticks();
	f.t_arm_ms = time_ms();
	f.state = P1_ARMED;
	arm8();
	put32(r->out, f.id);
	put32(r->out + 4, f.samples);
	put16(r->out + 8, nseg);
	r->out[10] = (u8)f.backend;
	r->out[11] = f.mode;
	put32(r->out + 12, P1_SEG_BYTES);
	put32(r->out + 16, f.addr);
	put32(r->out + 20, p1_lane_major() ? S8_PRE_SAMPLES : 0);   /* scope9: from the trigger table (trel), not nominal */
	r->out_len = 24;
	return OK;
}

#define STAT_HDR 40u
static u32 stat(const u8 *p, u32 n, u8 *o)
{
	u32 a = n >= 2 ? get16(p) : 0, c = n >= 4 ? get16(p + 2) : 0xFFFF, k, cap = (MAX_RESP - STAT_HDR) / P1_SEG_INFO;

	if (a > f.done)
		a = f.done;
	if (c > f.done - a)
		c = f.done - a;
	if (c > cap)
		c = cap;
	put32(o, f.id);
	o[4] = (u8)f.state;
	o[5] = (u8)f.backend;
	put16(o + 6, f.done);
	put16(o + 8, f.nseg);
	o[10] = f.mode;
	o[11] = (u8)(f.err | ((f.flags & P1F_RING) && f.total > f.nseg ? 0x80 : 0));   /* bit7: ring wrapped, oldest slot = total % N */
	put32(o + 12, f.samples ? f.samples : p1_frame_samples());   /* before the first FRAME_ARM: the design's length */
	put32(o + 16, P1_SEG_BYTES);
	put32(o + 20, f.addr);
	put32(o + 24, f.state ? (u32)(((p1_busy() ? time_ticks() : f.t_end) - f.t0) / 24u) : 0);   /* µs, frozen at the end */
	put32(o + 28, f.read_us);                                  /* µs: 8 lanes + the measurements of the last segment */
	put32(o + 32, f.rearms | f.lane_err << 16);
	put16(o + 36, a);
	put16(o + 38, c);
	for (k = 0; k < c; k++)
		memcpy(o + STAT_HDR + k * P1_SEG_INFO, &seg[a + k], P1_SEG_INFO);
	return STAT_HDR + c * P1_SEG_INFO;
}

static int fread_cmd(const u8 *p, u32 n, struct cmd_result *r)
{
	u8 q[20];
	u32 a, c;

	if (n != 8)
		return E_BAD_LEN;
	if (p1_busy()) {
		r->text = "frames still being captured (FRAME_STOP or wait for state 3)";
		return E_BUSY;
	}
	a = get16(p + 2);
	c = get16(p + 4) ? get16(p + 4) : f.done - (a < f.done ? a : f.done);
	if (!f.done || a >= f.done || c > f.done - a) {
		r->text = "no such segments";
		return E_BAD_ARG;
	}
	/* STREAM_OPEN payload (docs/45 §2.1): u8 id, u8 source 1 (buffer), u8 transport, u8 codec 0 (raw), u32 rate,
	   u32 addr, u32 len. first_sample of a block = byte offset in this range: segment, lane, index follow from it. */
	q[0] = p[0];
	q[1] = 1;
	q[2] = p[1] ? p[1] : 1;
	q[3] = 0;
	put32(q + 4, 0);
	put32(q + 8, f.addr + a * P1_SEG_BYTES);
	put32(q + 12, c * P1_SEG_BYTES);
	{
		int e = stream_cmd(C_STREAM2_OPEN, q, 16, r);
		u32 k, all = 1;
		if (e)
			return e;
		for (k = a; k < a + c; k++)
			seg_read[k] = 1;
		for (k = 0; k < f.done; k++)
			all &= seg_read[k];
		read_all = all;                     /* the hold ends with this stream (p1_holds_buffer) */
		return OK;
	}
}

int p1_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r)
{
	switch (cmd) {
	case C_FRAME_ARM:
		return arm(p, n, r);
	case C_FRAME_STAT:
		r->out_len = stat(p, n, r->out);
		return OK;
	case C_FRAME_READ:
		return fread_cmd(p, n, r);
	case C_FRAME_STOP:                      /* [u8 bit0: release the buffer — taken frames are dropped] */
		p1_stop();
		if (n >= 1 && (p[0] & 1))
			p1_release_hold();
		r->out_len = stat(0, 0, r->out);
		return OK;
	default:
		return E_UNKNOWN_CMD;
	}
}
