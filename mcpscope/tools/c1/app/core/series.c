/* P-9 B1a (F4, part 1): a series of FAST frames into CPU memory — see series.h; layout per Ch-036.
 *
 * Arming (Ch-036 §2 "Execution order"; model — FAST_FRAME fpga_cmds.c fast_frame): output off (0x0A00 = 0) →
 * "stop" (0x0600 = 4) → read 0x0652, 0x0602, 0x0604, 0x0618/19, 0x061A, 0x0107, 0x0041 → checks of §9 → write 0x0601 = 1
 * (re-arm after unload), 0x0A2B = 1 (unload without request), 0x0A21 = 0, 0x0A22…25 = 0, 0x0606/07, 0x0608/09, 0x060C…0F,
 * 0x0654/55 (N; 0 in ring mode), 0x0430…33 (H), 0x0658…5B (T), 0x0A02/03 (lines) → 0x0A00 = 5 (output, source "frame") → arm
 * 0x0600 = 1 | auto << 1 → the series CSI ring (bus → CSI, PE1 = 1, GIC interrupt 116) → reply. The unload waits for PE1,
 * so arming before PE1 rises is safe: a frame taken earlier goes first when PE1 = 1. Every write goes through c1_wr
 * (the same c1_writable rule as for FPGA_REGW16; addresses — the same 0x04xx/0x06xx/0x0Axx of the FAST private part).
 * Receiving: the interrupt handler writes the next slot address (fpga_csi.c), the app loop (series_poll) takes ready frames
 * in order, reads the header (one cache line) and keeps the accounting (series_acct.c). End: N frames (the FPGA design stops itself — 0x0654),
 * time limit, SERIES_STOP, battery 10 %: ring stop (PE1 = 0, interrupt off) → the same FPGA design on the bus (recognition) →
 * 0x0A00 = 0 → 0x0600 = 4 → read 0x0650, 0x0A2C, 0x0041. If the FPGA design changed — nothing is written to it, state 6. */
#include "hw.h"
#include "proto.h"
#include "series.h"
#include "series_acct.h"
#include "fpga_csi.h"
#include "fpga_bus.h"
#include "fpga_cmds.h"
#include "c1_cmds.h"
#include "owner.h"
#include "events.h"
#include "rxcal.h"
#include "lanecal.h"
#include "series_mem.h"
#include "design.h"
#include "stream.h"
#include "fmeas.h"
#include "trig_fast.h"
#include "chan.h"

#define SER_MAX_LINES 8u                        /* the largest 8-bit frame: 3 040 words + header = 8 lines */
#define SER_EV_MS     100u                      /* EV_SERIES_FRAME at most 10 times per second */
#define SER_TAKE_MAX  256u                      /* frames accounted per loop pass (the rest — in the next one) */

static u8 discard_slot[SER_MAX_LINES * CSI_LINE] __attribute__((aligned(64)));   /* a frame beyond N (the FPGA design did not stop) — goes here */
static struct sa acct;
static struct {
	u32 id, state, reason, ring, mode, n, lines, fbytes, nslots, fit, k, pre_w, post_w, aw_w, aw_us, limit_ms, ksps;
	u32 r41, r41_end, have_end, missed_end, upl_end, holds, t_alive;
	u64 t_arm, t_end;
	u32 ev_ms, ev_total, kept_bad;
	struct csi_ring_stat rs;
	struct ser_mem mem;                         /* P-9 B1b: memory chunks; slots 0 … n1 − 1 — the first chunk, then the second */
	u32 n1, hold, period, build, corr, cal_id, pause;          /* pause: 0x0A30, SCLK cycles (Ch-037 §9) */
	u8 r0a30[2];                                /* 0x0A30/31 read at arming */
	u8 r300[23], r400[128], r600[27];           /* input and event registers at arming (Ch-036 §7.1 "regs") */
	u32 meas, fm_ch, fm_lost, fm_n, fq_h, fq_t; /* P-9 M: per-frame measurements (SERIES_ARM flag 1): source channel, not measured, measured, queue */
} s;

/* P-9 M: per-frame measurements (Ch-036 §6, §6.1) are computed in the app loop (series_poll) over frames already received, not in the interrupt
 * handler. The queue (slot, ring number) is filled by drain; fm_run takes frames until the time budget per pass runs out; a frame whose
 * slot was already taken by a newer one (ring), and a frame pushed out of a full queue — "no measurement" (mark 5, counter fm_lost). */
#define FM_QLEN       1024u                     /* ≥ CSI_SER_MAX, a power of two */
#define FM_BUDGET_TK  24000u                    /* 1 ms (24 MHz) of measurements per loop pass */
struct fm_rec { u32 rno; u8 d[16]; u8 ok; };
static struct fm_rec fm_rec[CSI_SER_MAX];
static u32 fq_slot[FM_QLEN], fq_rno[FM_QLEN];
static u8 fm_tmp[SER_MAX_LINES * 384u * 8u] __attribute__((aligned(16)));   /* two channels: 8 channel samples from each word in a row */

static u32 get32(const u8 *p) { return p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24; }
static void put32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }
static void put16(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }
static void put64(u8 *p, u64 v) { put32(p, (u32)v); put32(p + 4, (u32)(v >> 32)); }

int series_running(void) { return s.state == SER_WAIT || s.state == SER_RUN; }
int series_holds_mem(void) { return s.holds; }
const u8 *series_r400(void) { return series_running() ? s.r400 : 0; }   /* P-10 Z1: TRIG_GET during a series — the arming snapshot */

/* ---- series end ---- */
static void ev_stop(void)
{
	u8 b[16];

	put32(b, s.id);
	if (s.state == SER_DONE) {
		put32(b + 4, acct.kept);
		put32(b + 8, acct.doubtful);
		put32(b + 12, s.have_end ? s.missed_end : acct.bit3);
		ev_post(EV_SERIES_DONE, b, 16);
	} else {
		b[4] = (u8)s.state;
		b[5] = (u8)s.reason;
		b[6] = b[7] = 0;
		put32(b + 8, acct.kept);
		put32(b + 12, acct.doubtful);
		ev_post(EV_SERIES_STOP, b, 16);
	}
}

static u32 drain(u32 max);
static void fm_run(u32 budget);

/* P-9 M N2: re-entry (a fault inside finish → crash_handler → sys_reset → series_abort → finish) does not repeat the series end — it only
 * stops the CSI ring (idempotent); the watchdog reset does the rest. finish clears the flag when it reaches the end. */
static volatile u32 in_finish;

static void finish(u32 state, u32 reason)
{
	u32 v = 0;
	int same;

	if (in_finish) {
		csi_ring_stop();
		return;
	}
	in_finish = 1;
	csi_ring_stop();                            /* interrupt off, CSI stop, PE1 = 0 (the output is interrupted within ≤ 2 us) */
	drain(0xFFFFFFFFu);                         /* everything that has arrived */
	if (s.meas)
		fm_run(0);                              /* the rest of the queue — while the slots are intact (the ring is stopped) */
	csi_ring_stat(&s.rs);
	s.t_end = time_ticks();
	s.state = state;
	s.reason = reason;
	for (u32 i = 0; i < acct.kept; i++) {       /* ring: every kept frame is still in its slot (otherwise — an internal error) */
		const struct sa_ent *e = sa_kept(&acct, i);
		if (!csi_ser_valid(e->slot, e->rno))
			s.kept_bad++;
	}
	/* P-9 B1b: the series' own right (c1_series_*): the ESP client may have changed and admission dropped — the series still turns off the output and
	 * stops the FPGA design (and the generator, if there is no admitted client), but only with the same FPGA design as at arming */
	same = c1_series_same();
	if (!same) {                                /* the FPGA design was changed during the series: nothing is written to it */
		s.state = SER_ERROR;
		s.reason = SR_BUS;
	} else if (c1_series_stop_wr(0x0A00, 0) || c1_series_stop_wr(0x0600, 4) || c1_series_rd(0x0650, 2, &s.missed_end) ||
	           c1_series_rd(0x0A2C, 2, &s.upl_end) || c1_series_rd(0x0041, 1, &v)) {
		s.state = SER_ERROR;                    /* the output is turned off by the first write; the bus failed — the PC sees state 6 */
		s.reason = SR_BUS;
	} else {
		s.have_end = 1;
		s.r41_end = v;
	}
	if (same && !c1_armed() && c1_gen_on())
		c1_series_stop_wr(0x0900, 0);           /* no admitted client — the series end turns the generator off (safety rule item 23) */
	c1_series_hold(0);
	if (s.kept_bad && s.state != SER_ERROR) {
		s.state = SER_ERROR;
		s.reason = SR_INTERNAL;
	}
	owner_take(OW_SERIES, OWN_MEM_W, CAP_BUF_LO, CAP_BUF_LO + s.n1 * s.fbytes, series_holds_mem);   /* the frames are kept */
	ev_stop();
	in_finish = 0;
}

/* Ready frames in order → accounting. The header — one cache line (64 bytes) invalidated and read; in ring mode the slot is checked again
 * after the read (taken by a newer frame — the header is of another frame, the frame counts as missed by the accounting). */
static u32 drain(u32 max)
{
	u32 slot, no, fl, got = 0;
	u64 td;
	u8 h[16];

	while (got < max && csi_ser_take(&slot, &no, &fl, &td)) {
		const u8 *hp = 0;
		got++;
		if (!(fl & CSI_SER_REUSED)) {
			u32 a = csi_ser_addr(slot);
			dcache_invalidate((void *)a, 64);
			memcpy(h, (const void *)a, 16);
			if (csi_ser_valid(slot, no))
				hp = h;
		}
		sa_frame(&acct, slot, hp, no, fl & 0xFFu, td);
		if (s.meas && !(fl & CSI_SER_REUSED)) {
			if (s.fq_t - s.fq_h >= FM_QLEN) {   /* the queue is full (ring, measurements fell behind): the oldest — without a measurement */
				s.fq_h++;
				s.fm_lost++;
			}
			fq_slot[s.fq_t % FM_QLEN] = slot;
			fq_rno[s.fq_t % FM_QLEN] = no;
			s.fq_t++;
		}
	}
	return got;
}

/* Measure one frame of a slot. → 1 measured and the slot was not taken by a newer frame meanwhile. */
static int fm_one(u32 slot, u32 no)
{
	u32 a, L = s.pre_w + s.post_w + 1u, n = L * s.k;
	const u8 *d;
	struct fm_result res;

	if (!csi_ser_valid(slot, no))
		return 0;
	a = csi_ser_addr(slot) + 16u;               /* samples after the 16-byte header; CSI wrote the frame bypassing the cache */
	dcache_invalidate((void *)(uintptr_t)a, L * 16u);
	d = (const u8 *)(uintptr_t)a;
	if (s.k == 8u) {                            /* two channels: in a word bytes 0…7 — channel 1, 8…15 — channel 2 */
		for (u32 w = 0; w < L; w++)
			memcpy(fm_tmp + w * 8u, d + w * 16u + (s.fm_ch ? 8u : 0u), 8);
		d = fm_tmp;
	}
	if (fm_measure(d, n, &res) || !csi_ser_valid(slot, no))
		return 0;
	fm_pack(&res, fm_rec[slot].d);
	fm_rec[slot].rno = no;
	fm_rec[slot].ok = 1;
	return 1;
}

/* Measurement queue: up to the time budget (budget = 0 — the whole queue, series end). */
static void fm_run(u32 budget)
{
	u64 t0 = time_ticks();

	while (s.fq_h != s.fq_t) {
		u32 i = s.fq_h++ % FM_QLEN;
		if (fm_one(fq_slot[i], fq_rno[i]))
			s.fm_n++;
		else
			s.fm_lost++;
		if (budget && time_ticks() - t0 >= budget)
			break;
	}
}

/* measurements of frame e: 16 bytes or 0 — none */
static const u8 *fm_of(const struct sa_ent *e)
{
	return s.meas && fm_rec[e->slot].ok && fm_rec[e->slot].rno == e->rno ? fm_rec[e->slot].d : 0;
}
static u8 marks_of(const struct sa_ent *e) { return fm_of(e) ? (u8)(e->marks & ~SA_M_NOMEAS) : e->marks; }

static int count_trusted(void)
{
	return !(s.rs.irq_flags & (CSI_IRQ_NOCNT | CSI_IRQ_CNTBAD)) && !s.rs.vs_resets;
}

void series_poll(void)
{
	u32 now = time_ms();

	if (!series_running())
		return;
	drain(SER_TAKE_MAX);
	if (s.meas)
		fm_run(FM_BUDGET_TK);
	csi_ring_stat(&s.rs);
	if (acct.total && s.state == SER_WAIT)
		s.state = SER_RUN;
	if (acct.total != s.ev_total && (!s.ev_total || now - s.ev_ms >= SER_EV_MS)) {
		u8 b[16];
		put32(b, s.id);
		put32(b + 4, acct.kept);
		put32(b + 8, acct.total);
		put32(b + 12, acct.doubtful);
		ev_post(EV_SERIES_FRAME, b, 16);
		s.ev_total = acct.total;
		s.ev_ms = now;
	}
	if (batt_guard_state() == 2) {              /* battery 10 %: series stop, generator off (safety rule item 23) */
		finish(SER_STOPPED, SR_BATTERY);
		fpga_gen_safe(0);
		return;
	}
	if (s.limit_ms && (time_ticks() - s.t_arm) / 24000u >= s.limit_ms) {
		finish(SER_LIMIT, SR_LIMIT);
		return;
	}
	/* first N: the FPGA design stops itself after the N-th (0x0654). End — by the FPGA design numbers (N frames from the first received) or, if
	 * the CSI count is reliable, — each of the N frames is either received or counted as lost. Otherwise — the time limit or SERIES_STOP. */
	if (!s.ring && (acct.fpga_frames >= s.n || (count_trusted() && acct.total + s.rs.lost >= s.n &&
	                                            s.rs.started >= s.n && !s.rs.ready && csi_ring_idle())))
		finish(SER_DONE, SR_COUNT);
}

/* ---- replies ---- */
static u32 stat_out(u8 *o)
{
	u32 fl = 0, el;
	const struct csi_ring_stat *r = &s.rs;
	const struct sa_ent *e0 = sa_kept(&acct, 0);
	u64 t1 = series_running() ? time_ticks() : s.t_end, ts0 = 0, ts1 = 0;

	memset(o, 0, SERIES_STAT_OUT);
	if (!s.id)
		return SERIES_STAT_OUT;
	if (series_running())
		csi_ring_stat(&s.rs);
	for (u32 i = 0; i < acct.kept && e0; i++) { /* the first valid timestamp among the kept frames (corrupted headers — no timestamp) */
		const struct sa_ent *e = sa_kept(&acct, i);
		if (!(e->marks & SA_M_BADHDR)) {
			ts0 = e->ts;
			break;
		}
	}
	ts1 = acct.ts_last;
	fl |= s.ring ? 1u : 0;
	fl |= s.meas ? 2u : 0;
	fl |= s.ring && acct.total > s.n ? 4u : 0;
	fl |= (acct.mism || r->vs_resets || (r->irq_flags & (CSI_IRQ_NOCNT | CSI_IRQ_CNTBAD)) || acct.order) ? 8u : 0;
	fl |= s.have_end && s.r41_end != s.r41 ? 16u : 0;
	fl |= s.holds ? 32u : 0;
	fl |= (r->irq_flags & CSI_IRQ_ON) && !(r->irq_flags & (CSI_IRQ_STORM | CSI_IRQ_DEAD)) ? 64u : 0;
	el = (t1 - s.t_arm) / 24u > 0xFFFFFFFFull ? 0xFFFFFFFFu : (u32)((t1 - s.t_arm) / 24u);
	put32(o, s.id);
	o[4] = (u8)s.state;
	o[5] = (u8)s.reason;
	put16(o + 6, fl);
	put32(o + 8, acct.kept);
	put32(o + 12, acct.total);
	put32(o + 16, s.have_end ? s.missed_end : acct.bit3);
	put32(o + 20, acct.doubtful);
	put32(o + 24, acct.bit3);
	put32(o + 28, acct.bit4);
	put32(o + 32, acct.bit6);
	put32(o + 36, acct.bad_hdr);
	put32(o + 40, acct.gaps);
	put32(o + 44, r->lost);
	put32(o + 48, el);
	put64(o + 52, ts0);
	put64(o + 60, ts1);
	put32(o + 68, acct.fifo);
	put32(o + 72, r->vs_bufa_max_us);
	put32(o + 76, r->vs_gap_max_us);
	put32(o + 80, r->fd_min_ticks);
	put32(o + 84, r->fd_max_ticks);
	put32(o + 88, s.ksps);
	put32(o + 92, r->irq_flags);
	/* P-9 B: tail (new fields go at the end; Ch-036 §3 does not change). 24 MHz ticks and the raw CSI counter registers —
	 * to tell "0" in 72/80/84 from "not measured" and to separate N1/N4/N5 by one reply */
	put32(o + 96, r->lat_max_ticks);
	put32(o + 100, r->cnt_used);
	put32(o + 104, r->itnl_zero);
	put32(o + 108, r->fd_n);
	put32(o + 112, r->fd_zero);
	put32(o + 116, r->cnt_raw);
	put32(o + 120, r->fd_raw);
	put32(o + 124, r->misc_before);
	put32(o + 128, r->misc_after);
	put32(o + 132, r->csi_en);
	put32(o + 136, r->frm_clk_cnt);
	put32(o + 140, s.fm_lost + (s.fq_t - s.fq_h));   /* P-9 M: frames without a measurement (lost or still queued); 0 when off */
	put32(o + 144, s.fm_n);                           /* frames measured */
	/* P-9 M: Ts-5 by clean unload — fd minus ITNL at the VSYNC of the same frame (CSI counter ticks, 12 MHz): min, max, frames */
	put32(o + 148, r->fp_min_ticks);
	put32(o + 152, r->fp_max_ticks);
	put32(o + 156, r->fp_n);
	{                                           /* P-10 Z1 (Ch-037 §8): CH1 input at arming */
		struct chan_snap c;
		if (chan_snap_get(0, &c)) {
			o[160] = c.vdiv; o[161] = c.probe; o[162] = c.ac; o[163] = c.bw;
			put16(o + 164, c.vdiv_mv);
			put16(o + 166, c.duty);
			put32(o + 168, c.seq);
			o[172] = 1;
		}
	}
	return SERIES_STAT_OUT;
}

/* Input and event registers at arming (PE1 = 0), as is: the stream description (Ch-036 §7.1). Read only. 0 — read. */
static int rd_block(u16 a, u8 *b, u32 n)
{
	for (u32 i = 0; i < n; i += 4) {
		u32 k = n - i < 4u ? n - i : 4u, v;
		if (c1_rd((u16)(a + i), k, &v))
			return -1;
		for (u32 j = 0; j < k; j++)
			b[i + j] = (u8)(v >> (8 * j));
	}
	return 0;
}

static int regs_read(void)
{
	return rd_block(0x0300, s.r300, sizeof s.r300) || rd_block(0x0400, s.r400, sizeof s.r400) ||
	       rd_block(0x0600, s.r600, sizeof s.r600) || rd_block(0x0A30, s.r0a30, sizeof s.r0a30);
}

/* ---- SERIES_ARM ---- */
static int bad(struct cmd_result *r, const char *t) { r->text = t; return E_BAD_ARG; }

static int arm(const u8 *p, u32 n, struct cmd_result *r)
{
	static char t[96];
	u8 caps[16], *o = r->out;
	u32 N, pre, post, mode, fl, bits, aw_us, lim, H, T, ring, e;
	u32 rbits, nseg, seg, dep, nmax, r107, r41, k, pw, qw, L, lines, fb, fit, nslots, aw = 0, ksps, pause = SER_PAUSE_DEF;

	if (n != SERIES_ARM_LEN && n != SERIES_ARM_LEN + 4u)
		return E_BAD_LEN;
	if (n == SERIES_ARM_LEN + 4u)                /* P-10 Z1 (Ch-037 §9): u32 pause between frames, SCLK cycles */
		pause = get32(p + 32);
	N = get32(p);
	pre = get32(p + 4);
	post = get32(p + 8);
	mode = p[12];
	fl = p[13];
	bits = p[14];
	aw_us = get32(p + 16);
	lim = get32(p + 20);
	H = get32(p + 24);
	T = get32(p + 28);
	ring = fl & 1u;
	if (mode != 1 && mode != 2 && mode != 4 && mode != 5 && mode != 9 && mode != 10)
		return bad(r, "event mode 1 wait, 2 auto, 4 no trigger, 5 PC start, 9 timer, 10 generator (3 = N 1, 6 always, "
		              "7 = hold H, 8 = ring flag)");
	if (pause < SER_PAUSE_MIN || pause > 0xFFFFu)
		return bad(r, "frame pause 32..65535 SCLK (S1-O4: no gaps down to 32)");
	if (fl & ~3u)
		return bad(r, "flags: bit 0 ring, bit 1 per-frame measurements; bits 2..7 = 0");
	if (p[15])
		return bad(r, "byte 15 reserved: 0");
	if (bits != 0 && bits != 8 && bits != 6 && bits != 4)
		return bad(r, "frame bits 0 (as the design), 8, 6, 4");
	if (mode == 2 ? (!aw_us || aw_us > 60000000u) : aw_us != 0)
		return bad(r, "auto wait: mode 2 - 1..60000000 us; other modes 0");
	if (lim > 86400000u)
		return bad(r, "time limit 0 (none) or 1..86400000 ms");
	if (mode == 9 ? !T : T != 0)
		return bad(r, "period T: mode 9 - not 0 (input words); other modes 0");
	if (bits == 6 || bits == 4) {
		r->text = "frame bits 6/4: packing not settled (S1-O9); 8-bit frames only";
		return E_UNSUPPORTED;
	}
	if ((e = (u32)c1_series_admit(caps, r)) != OK)       /* FPGA_ARM, kind FAST (E_UNSUPPORTED 0x0202), the same FPGA design */
		return (int)e;
	if (mode == 10 && !(caps[4] & 1u)) {
		r->detail = 0x0202;
		r->text = "event 10 (own generator): no generator in this design (0x0034 bit 0)";
		return E_UNSUPPORTED;
	}
	/* P-10 Z1 (Ch-037 §7 No. 2): the event source is not in the FPGA design table (0x003C bit 1 timer, bit 2 generator) —
	 * refused "FPGA design needed" before writing to the FPGA design, rather than waiting until the limit (Ch-036 §9) */
	if (mode == 9 && !(caps[12] & 2u))
		return design_unsupported_need(r, 0, "event 9 (timer): this design has no timer event source (0x003C bit 1); needs a design with it");
	if (mode == 10 && !(caps[12] & 4u))
		return design_unsupported_need(r, 0, "event 10 (generator): this design has no generator event source (0x003C bit 2); needs a design with it");
	if (batt_guard_state() == 2) {
		r->text = "battery 10 %: capture stopped until charged";
		return E_STATE;
	}
	ksps = c1_tb_ksps();
	if (mode == 2 && !ksps) {
		r->text = "auto wait needs the sample rate: TB_SET first";
		return E_STATE;
	}
	/* memory: a previous series nobody reads is dropped by a new ARM (Ch-036 §9); other holders — E_BUSY */
	if (series_stream_busy()) {
		r->text = "series memory is being read: STREAM_CLOSE first";
		return E_BUSY;
	}
	owner_release(OW_SERIES);
	s.holds = 0;
	series_mem_put();
	if ((e = (u32)owner_check_cmd(OW_SERIES, OWN_ACQ | OWN_MEM_W, CAP_BUF_LO, CAP_BUF_HI, r)) != OK)
		return (int)e;
	if ((e = (u32)chan_snapshot(r)) != OK) {    /* P-10 Z1 (Ch-037 §8): channel input at arming — read back, no writes */
		r->text = "port E bus not usable";
		return E_STATE;
	}
	trig_fast_resync();                         /* P-10 Z1: the level in uV — to the current channel before arming (Ch-037 §2.1); after all refusals (review Z-2) */
	if (c1_wr(0x0A00, 0, 1) || c1_wr(0x0600, 4, 1) || c1_rd(0x0652, 1, &rbits) || c1_rd(0x0602, 2, &nseg) ||
	    c1_rd(0x0604, 2, &seg) || c1_rd(0x0618, 2, &dep) || c1_rd(0x061A, 1, &nmax) || c1_rd(0x0107, 1, &r107) ||
	    c1_rd(0x0041, 1, &r41)) {
		r->text = "port E bus not usable";
		return E_STATE;
	}
	if (rbits != 8) {
		r->text = "frame bits of this design are not 8 (S1-O9): 8-bit frames only";
		return E_UNSUPPORTED;
	}
	k = (r107 & 1u) ? 8u : 16u;                 /* 0x0107 bit 0 — two channels: 8 samples of each per word (A8.4) */
	pw = (pre + k - 1u) / k;                    /* rounding up (Ch-036 §1) */
	qw = (post + k - 1u) / k;
	if (pre > 0xFFFFu * k || post > 0xFFFFu * k)
		return bad(r, "pre/post: at most 65535 input words");
	if (mode == 2) {
		aw = (u32)(((u64)aw_us * ksps + 15999u) / 16000u);   /* us → input words (ksps / 16 000 words per us), up */
		s.aw_us = (u32)(((u64)aw * 16000u + ksps - 1u) / ksps);
	} else
		s.aw_us = 0;
	L = pw + qw + 1u;
	lines = (L + 1u + 383u) / 384u;             /* lines per frame = ⌈(L + 1) / 384⌉ */
	if (L + 32u > seg || seg < 4u || seg > dep || nseg > 1u || nseg > nmax || ((mode == 2 || mode == 4) && pw + aw < 1u) ||
	    lines > SER_MAX_LINES) {
		ksnprintf(t, sizeof t, "S1 B3: pre+post+1+32 <= segment <= depth, segments <= 1; max frame %u words (%u samples)",
		          seg > 32u ? seg - 32u : 0u, seg > 32u ? (seg - 32u) * k : 0u);
		return bad(r, t);
	}
	fb = lines * CSI_LINE;
	series_mem_get(fb, &s.mem);                 /* P-9 B1b: the first chunk (pool 0) + the second by the memory map (series_mem.c) */
	fit = s.mem.n1 + s.mem.n2;
	if (fit > CSI_SER_MAX)
		fit = CSI_SER_MAX;
	if (ring)
		fit = fit > 2u ? fit - 2u : 0u;         /* ring: 2 more slots — the frame being written and the next one (fpga_csi.h) */
	if (!N || N > fit) {
		series_mem_put();
		ksnprintf(t, sizeof t, "N 1..%u at these lengths%s", fit, ring ? " (ring)" : "");
		return bad(r, t);
	}
	nslots = ring ? N + 2u : N;
	s.n1 = nslots < s.mem.n1 ? nslots : s.mem.n1;
	if (nslots <= s.n1)
		series_mem_put();                       /* the second chunk is not needed: release at once */
	/* write — only with the FPGA design not armed (0x0600 = 4 above; the block registers apply at once).
	 * P-10 Z1 (Ch-037 §4, change to Ch-036 §2): event by mode — 0x0400: 1, 2 → trigger condition; 4, 5 → off; 9 → timer;
	 * 10 → generator. The condition (0x0410…0x0416) — from TRIG_SET, SERIES_ARM does not change it. */
	if (c1_wr(0x0A30, pause, 2) ||                /* P-10 Z1 (Ch-037 §9): pause between frames — the output is already off (0x0A00 = 0 above) */
	    c1_wr(0x0400, mode == 1 || mode == 2 ? 0x01u : mode == 9 ? 0x11u : mode == 10 ? 0x21u : 0x00u, 1) || c1_wr(0x0601, 1, 1) || c1_wr(0x0A2B, 1, 1) || c1_wr(0x0A21, 0, 1) || c1_wr(0x0A22, 0, 4) || c1_wr(0x0606, pw, 2) ||
	    c1_wr(0x0608, qw, 2) || c1_wr(0x060C, aw, 4) || c1_wr(0x0654, ring ? 0u : N, 2) || c1_wr(0x0430, H, 4) ||
	    c1_wr(0x0658, T, 4) || c1_wr(0x0A02, lines, 2) || regs_read()) {
		c1_wr(0x0600, 4, 1);
		series_mem_put();
		r->text = "port E bus not usable";
		return E_STATE;
	}
	memset(&s.rs, 0, sizeof s.rs);
	sa_init(&acct, N, (int)ring, ksps);
	s.id++;
	s.ring = ring; s.mode = mode; s.n = N; s.lines = lines; s.fbytes = fb; s.nslots = nslots; s.fit = fit; s.k = k;
	s.pre_w = pw; s.post_w = qw; s.aw_w = aw; s.limit_ms = lim; s.ksps = ksps; s.r41 = r41;
	s.hold = H; s.period = T; s.pause = pause; s.corr = (caps[4] >> 1) & 1u;   /* 0x0034 bit 1 — lane zero and gain correction in the FPGA design */
	s.build = fpga_armed_usercode();
	s.build = (s.build & 0xFFFFu) ? (s.build & 0xFFFFu) : ((s.build >> 24) | ((s.build >> 8) & 0xFF00u));   /* as uc16() */
	{
		struct design_env de;
		c1_design_env(&de);
		s.cal_id = de.cal[0].state == 1 ? de.cal[0].id : 0;
	}
	s.meas = (fl >> 1) & 1u;
	s.fm_ch = (k == 8u && (s.r400[0x11] & 0x20u)) ? 1u : 0u;   /* two channels: the condition channel (0x0411 bit 5) — the source channel */
	s.fm_lost = s.fm_n = s.fq_h = s.fq_t = 0;
	memset(fm_rec, 0, sizeof fm_rec);
	s.have_end = s.missed_end = s.upl_end = s.kept_bad = 0;
	s.reason = SR_NONE;
	s.ev_total = 0;
	if (c1_wr(0x0A00, 5, 1) || c1_wr(0x0600, 1u | (mode == 2 || mode == 4 ? 2u : 0u), 1)) {   /* output (frame), arm */
		c1_wr(0x0A00, 0, 1);
		c1_wr(0x0600, 4, 1);
		series_mem_put();
		s.state = SER_ERROR;
		s.reason = SR_BUS;
		r->text = "port E bus not usable";
		return E_STATE;
	}
	csi_ring_set_var(1);                        /* the frame time is not constant (waits for the event): the time rule — upper bound only */
	csi_ring_set_rate(ksps ? (u32)((u64)ksps * 1000u / 8u) : 0u);   /* unload bytes/s at this rate (118.75 MB/s at 950) */
	if (csi_ring_start_series2(lines, s.mem.base1, s.n1, s.mem.base2, nslots, (u32)(uintptr_t)discard_slot, (int)ring)) {
		c1_wr(0x0A00, 0, 1);
		c1_wr(0x0600, 4, 1);
		series_mem_put();
		s.state = SER_ERROR;
		s.reason = SR_INTERNAL;
		r->text = "CSI ring did not start (clock or arguments)";
		return E_STATE;
	}
	owner_take(OW_SERIES, OWN_ACQ | OWN_MEM_W, CAP_BUF_LO, CAP_BUF_LO + s.n1 * fb, series_holds_mem);   /* the second chunk — held by the memory map */
	s.holds = 1;
	s.state = SER_WAIT;
	c1_series_hold(1);                          /* P-9 B1b: the FPGA design at arming — the right to stop it until the series end */
	s.t_arm = time_ticks();
	s.t_end = 0;
	put32(o, s.id);
	put32(o + 4, pw * k);
	put32(o + 8, qw * k);
	put32(o + 12, L * k);
	put32(o + 16, fit);
	put32(o + 20, N);
	put16(o + 24, pw);
	put16(o + 26, qw);
	put16(o + 28, lines);
	o[30] = (u8)(k == 8u ? 2 : 1);
	o[31] = 8;
	put32(o + 32, fb);
	put32(o + 36, s.aw_us);
	put32(o + 40, pause);                       /* P-10 Z1 (Ch-037 §9) */
	r->out_len = SERIES_ARM_OUT;
	return OK;
}

void series_abort(u32 reason)
{
	if (series_running())
		finish(SER_STOPPED, reason);
}

int series_manual_start(u8 v, struct cmd_result *r)
{
	u32 st;

	if (s.mode != 5) {
		r->text = "series running: 0x0438 (start) only in event mode 5; SERIES_STOP first";
		return E_BUSY;
	}
	if (v != 1)
		return bad(r, "0x0438: 1 = start");
	if (!csi_ring_idle()) {
		r->text = "a frame is being uploaded: start again after it";
		return E_BUSY;
	}
	st = csi_irq_lock();                        /* mode 5: PE1 down, ≥ 2.5 us, write, PE1 up */
	fpga_bus_gpio();
	delay_us(3);
	if (c1_wr(0x0438, 1, 1)) {
		fpga_bus_csi();
		fpga_stream(1);
		csi_irq_unlock(st);
		r->text = "port E bus not usable";
		return E_STATE;
	}
	fpga_bus_csi();
	fpga_stream(1);
	csi_irq_unlock(st);
	return OK;
}

/* ---- P-9 B1b: series frames for the table and the stream ---- */
static u32 slot_addr(u32 slot)
{
	return slot < s.n1 ? s.mem.base1 + slot * s.fbytes : s.mem.base2 + (slot - s.n1) * s.fbytes;
}

u32 series_rate_sps(void) { return s.ksps * 1000u; }

int series_frame(u32 sid, u32 i, struct ser_frame *f)
{
	const struct sa_ent *e, *ep;

	if (!s.id || sid != s.id || !s.holds || (s.ring && series_running()) || !(e = sa_kept(&acct, i)))
		return 0;
	ep = i ? sa_kept(&acct, i - 1u) : 0;
	f->addr = slot_addr(e->slot);
	f->len = 16u + (s.pre_w + s.post_w + 1u) * 16u;   /* header + L input words of 16 bytes (A8.4) */
	f->nsamp = f->len - 16u;
	f->marks = marks_of(e);
	f->lost = e->lost;
	f->no = e->no;
	f->prev_no = ep ? ep->no : 0;
	f->first = e->ts * s.k;                     /* timestamp × 16 (one channel), × 8 (two) */
	f->k = s.k;
	return 1;
}

static char hexd(u32 d) { return (char)(d < 10u ? '0' + d : 'a' + d - 10u); }   /* no table in .text (gate: "kind not recognised") */

static void hexs(char *o, const u8 *b, u32 n)
{
	for (u32 i = 0; i < n; i++) {
		o[2 * i] = hexd(b[i] >> 4);
		o[2 * i + 1] = hexd(b[i] & 15u);
	}
	o[2 * n] = 0;
}

int series_desc_json(char *b, u32 cap, u32 first, u32 count)
{
	static char h3[2 * 23 + 1], h4[2 * 128 + 1], h43[2 * 4 + 1], h6[2 * 27 + 1], ha[2 * 2 + 1], tj[640];
	int n;

	if (!trig_fast_desc_json(tj + 1, sizeof tj - 1, s.r400))   /* P-10 Z1: "trigger":{…} (Ch-037 §4) */
		tj[0] = 0;
	else
		tj[0] = ',';
	{                                           /* P-10 Z1 (Ch-037 §8): "input":{"ch1":{…}[,"ch2":{…}]} — input at arming */
		static const char *const cpl[2] = { "dc", "ac" };
		struct chan_snap c;
		u32 k = (u32)strlen(tj), ch;
		for (ch = 0; ch < 2 && chan_snap_get(ch, &c) && (ch == 0 || s.k == 8u); ch++) {
			int m = ksnprintf(tj + k, sizeof tj - k, "%s\"ch%u\":{\"vdiv_idx\":%u,\"vdiv_mV\":%u,\"probe\":%u,\"coupling\":\"%s\","
			                  "\"bw_MHz\":%u,\"duty\":%u,\"settings_seq\":%u}", ch ? "," : ",\"input\":{", ch + 1, c.vdiv,
			                  c.vdiv_mv, c.probe, cpl[c.ac & 1u], c.bw_mhz, c.duty, c.seq);
			if (m <= 0 || (u32)m >= sizeof tj - k - 2u)
				break;
			k += (u32)m;
		}
		if (ch && k + 1u < sizeof tj) {
			tj[k++] = '}';
			tj[k] = 0;
		}
	}

	hexs(h3, s.r300, sizeof s.r300);
	hexs(h4, s.r400, sizeof s.r400);
	hexs(h43, s.r400 + 0x30, 4);
	hexs(h6, s.r600, sizeof s.r600);
	hexs(ha, s.r0a30, sizeof s.r0a30);
	n = ksnprintf(b, cap, "\"series\":{\"id\":%u,\"sample_rate_ksps\":%u,\"frame_bits\":8,\"channels\":%u,\"pre\":%u,\"post\":%u,"
		      "\"pre_words\":%u,\"post_words\":%u,\"frame_samples\":%u,\"event_mode\":%u,\"ring\":%s,\"measure\":%s,"
		      "\"auto_wait_us\":%u,\"hold_words\":%u,\"period_words\":%u,\"regs\":{\"0300\":\"%s\",\"0400\":\"%s\",\"0430\":\"%s\","
		      "\"0600\":\"%s\",\"0A30\":\"%s\"},\"frame_pause_sclk\":%u,\"design\":{\"kind\":\"FAST\",\"build\":\"0x%04X\"},\"corrected_by_design\":%s,\"cal_id\":%u,"
		      "\"frames\":%u,\"first\":%u,\"count\":%u,\"missed_triggers\":%u,\"header_bytes\":16,"
		      "\"sample_index\":\"timestamp_words*%u\",\"timestamp_ext\":\"cpu_clock\",\"slots\":[%u,%u]%s}",
		      s.id, s.ksps, s.k == 8u ? 2u : 1u, s.pre_w * s.k, s.post_w * s.k, s.pre_w, s.post_w,
		      (s.pre_w + s.post_w + 1u) * s.k, s.mode, s.ring ? "true" : "false", s.meas ? "true" : "false", s.aw_us, s.hold, s.period, h3, h4, h43, h6, ha, s.pause,
		      s.build, s.corr ? "true" : "false", s.cal_id, acct.kept, first, count,
		      s.have_end ? s.missed_end : acct.bit3, s.k, s.n1, s.nslots - s.n1, tj);
	return n > 0 && (u32)n < cap - 1u ? n : 0;
}

int series_end_json(char *b, u32 cap, u32 sent)
{
	static const char *const why[] = { "running", "count", "stop", "time_limit", "battery", "bus", "internal" };
	const char *res = s.state == SER_ERROR ? "error" : series_running() ? "running" : "ok";
	int n;

	n = ksnprintf(b, cap, "\"series\":{\"id\":%u,\"result\":\"%s\",\"frames_sent\":%u,\"doubtful\":%u,\"bit3\":%u,"
		      "\"bit4\":%u,\"bit6\":%u,\"bad_header\":%u,\"gaps\":%u,\"csi_lost\":%u,\"stop_reason\":\"%s\","
		      "\"missed_triggers\":%u,\"count_unreliable\":%s}",
		      s.id, res, sent, acct.doubtful, acct.bit3, acct.bit4, acct.bit6, acct.bad_hdr, acct.gaps, s.rs.lost,
		      why[s.reason < 7u ? s.reason : 6u], s.have_end ? s.missed_end : acct.bit3,
		      (acct.mism || s.rs.vs_resets || (s.rs.irq_flags & (CSI_IRQ_NOCNT | CSI_IRQ_CNTBAD)) || acct.order) ? "true" : "false");
	return n > 0 && (u32)n < cap - 1u ? n : 0;
}

static int no_frames(struct cmd_result *r)
{
	static char t[48];
	ksnprintf(t, sizeof t, "no such frames: ready %u", acct.kept);
	return bad(r, t);
}

/* SERIES_TABLE (Ch-036 §6): u32 first, u32 count (0 — as many as fit), [u8 flags: bit 0 marks, bit 1 measurements]. */
static int table(const u8 *p, u32 n, struct cmd_result *r)
{
	u8 *o = r->out;
	u32 first, cnt, fl = 0, E, mx;

	if (n != 8 && n != 9)
		return E_BAD_LEN;
	first = get32(p);
	cnt = get32(p + 4);
	if (n == 9)
		fl = p[8];
	if (fl & ~3u)
		return bad(r, "flags: bit 0 app marks (4 bytes), bit 1 measurements (16 bytes); bits 2..7 = 0");
	if (s.ring && series_running()) {           /* the ring overwrites slots while running */
		r->text = "ring running: SERIES_STOP first";
		return E_BUSY;
	}
	if (!s.id || !s.holds || first >= acct.kept)
		return no_frames(r);
	E = 16u + (fl & 1u ? 4u : 0u) + (fl & 2u ? 16u : 0u);
	mx = (MAX_RESP - 16u) / E;
	if (!cnt || cnt > acct.kept - first)
		cnt = acct.kept - first;
	if (cnt > mx)
		cnt = mx;
	memset(o, 0, 16u + cnt * E);
	put32(o, s.id);
	put32(o + 4, first);
	put32(o + 8, cnt);
	put16(o + 12, acct.kept);
	o[14] = (u8)E;
	for (u32 i = 0; i < cnt; i++) {
		const struct sa_ent *e = sa_kept(&acct, first + i);
		u8 *q = o + 16u + i * E;
		u32 a = slot_addr(e->slot);
		dcache_invalidate((void *)(uintptr_t)a, 64);   /* the frame header as is (CSI wrote bypassing the cache) */
		memcpy(q, (const void *)(uintptr_t)a, 16);
		if (fl & 1u) {
			q[16] = marks_of(e);
			put16(q + 18, e->slot);
		}
		if (fl & 2u) {                          /* bit 1: measurements (Ch-036 §6); none — 16 zero bytes and mark bit 5 "no measurements" */
			const u8 *m = fm_of(e);
			if (m)
				memcpy(q + 16u + (fl & 1u ? 4u : 0u), m, 16);
		}
	}
	r->out_len = 16u + cnt * E;
	return OK;
}

/* SERIES_READ (Ch-036 §4): u8 stream, u8 transport (0 = 1), u16 0, u32 first, u32 count (0 — all ready ones from the first). */
static int sread(const u8 *p, u32 n, struct cmd_result *r)
{
	u32 tr, first, cnt;

	if (n != SERIES_READ_LEN)
		return E_BAD_LEN;
	tr = p[1] ? p[1] : 1u;
	first = get32(p + 4);
	cnt = get32(p + 8);
	if (tr > 2u || p[2] || p[3])
		return bad(r, "transport 1 Wi-Fi, 2 USB (0 = 1); bytes 2..3 reserved: 0");
	if (s.ring && series_running()) {
		r->text = "ring running: SERIES_STOP first";
		return E_BUSY;
	}
	if (!s.id || !s.holds || first >= acct.kept || (cnt && cnt > acct.kept - first))
		return no_frames(r);
	if (!cnt)
		cnt = acct.kept - first;
	/* P-10 Z1: over Wi-Fi — kind 5 + continuation as kind 0 (Ch-036 §7.2, Ch-037 §5) */
	return series_stream_open(p[0], (u8)tr, s.id, first, cnt, 16u + (s.pre_w + s.post_w + 1u) * 16u, r);
}

int series_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r)
{
	switch (cmd) {
	case C_SERIES_ARM:
		if ((n == SERIES_ARM_LEN || n == SERIES_ARM_LEN + 4u) && series_running()) {
			r->text = "series running: SERIES_STOP first";
			return E_BUSY;
		}
		if (rxcal_busy() || lanecal_busy()) {   /* review B1a N2: a calibration holds the generator, the CH1 relays and the output */
			r->text = "a calibration is running (RXCAL 0x0012 / LANECAL 0x0013: op 2 stops it): SERIES_ARM after it";
			return E_BUSY;
		}
		return arm(p, n, r);
	case C_SERIES_READ:
		if (series_running())
			series_poll();
		return sread(p, n, r);
	case C_SERIES_TABLE:
		if (series_running())
			series_poll();
		return table(p, n, r);
	case C_SERIES_STAT:
		if (n)
			return E_BAD_LEN;
		if (series_running())
			series_poll();
		r->out_len = stat_out(r->out);
		return OK;
	case C_SERIES_STOP:
		if (n > 1)
			return E_BAD_LEN;
		if (n && (p[0] & ~1u))
			return bad(r, "bit 0 = free the memory; bits 1..7 = 0");
		if (n && (p[0] & 1u) && series_stream_busy()) {   /* Ch-036 §5: release while a stream runs — nothing is done */
			r->text = "series memory is being read: STREAM_CLOSE first";
			return E_BUSY;
		}
		if (series_running())
			finish(SER_STOPPED, SR_STOP);
		if (n && (p[0] & 1u)) {
			s.holds = 0;
			owner_release(OW_SERIES);
			series_mem_put();
		}
		r->out_len = stat_out(r->out);
		return OK;
	}
	return E_UNKNOWN_CMD;
}
