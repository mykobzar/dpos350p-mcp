/* Mode R2 "deep record" (p2rec.h; docs/51 1.6, docs/45 §0.3, docs/58).
 *
 * Memory: memmap_rec_claim() → extents; each extent is cut into CSI slots (CSI_PREFIX + frame + CSI_PREFIX tail, the
 * tail being the next slot's prefix), at most CSI_RING_MAX + 1 slots (the last one = discard slot), frame lines grown until
 * that fits. The CSI ring (fpga_csi.c csi_ring_start_slots) writes frames round robin; every complete frame is noted
 * (slot → frame number) and given back at once, so the ring always overwrites the oldest frame = pre-trigger history.
 * Stop: the frame being written when the CSI stops (and the one after it) may be torn — only frames newer than
 * last_done − (nslots − 3) are kept: nslots − 2 frames at most.
 * Trigger: scope8 has no trigger mark in the CSI stream, and the register bus is the CSI bus while recording, so the
 * trigger is DEEP_STOP (mode 0 «trigger now») for now; p2_trigger(frame) is the hook for in-band marks (scope9).
 * Upload: DEEP_READ opens a stream of source SRC_REC (stream.c); blocks go straight from the frames (USB zero copy) and
 * stay there, so a STREAM_RESEND of any block is served from the record (p2_note_block / p2_block_locate). */
#include "p2rec.h"
#include "fpga_csi.h"
#include "fpga_bus.h"
#include "fpga_cmds.h"
#include "memmap.h"
#include "fpga_map.h"                           /* registers of scope8 / scope9 */
#include "stream.h"
#include "usb_musb.h"
#include "owner.h"                              /* one arbiter of FPGA / CSI / capture memory (docs/58 §8) */
#include "analog.h"                             /* rate / settings_seq at DEEP_START */
#include "ms5351.h"
#include "p1frame.h"                            /* R1 holds the FPGA bus while armed */

#define P2_DEF_LINES 128u                       /* 786 KB frames */
#define BT_CAP       49152u                     /* blocks with a known place (Wi-Fi: 1428 B each → 70 MB) */

static struct {
	u32 state, err;
	u32 lines, fbytes, nslots;                  /* nslots without the discard slot */
	u32 slot[CSI_RING_MAX + 1];
	u32 sno[CSI_RING_MAX];
	u8 sv[CSI_RING_MAX];
	u8 sbad[CSI_RING_MAX];                      /* T-065: the frame in this slot came with csi_ring_last_flags bit 0 (data suspect) */
	u32 n_suspect, first_suspect;               /* in the record (finish): frames with the flag, index of the first (~0 none) */
	u32 taken_suspect;                          /* while recording: frames taken with the flag so far (also those overwritten in the ring) */
	u32 csi_mode, codec, bits, order, mid, pre_pct, want_bytes;
	u32 done;                                   /* frames completed */
	u32 last_no;                                /* number of the last completed frame */
	u32 trig_set, trig_no, post, stop_no;
	u32 ord[CSI_RING_MAX], rec_n, rec_first;    /* the record: slots in frame order */
	u32 rd;                                     /* next frame for p2_frame_get */
	struct csi_ring_stat cs;                    /* CSI counters at the stop */
	u32 t0_us, t_trig_us, t_done_us;
	struct mm_extent ext[MM_REC_MAX_EXT];
	u32 n_ext, claimed;
	u32 rate_ksps, settings_seq, clk0_hz;       /* sample rate / settings at DEEP_START (SEC-T-033 R3): TB_SET may change them
	                                               while the record is kept; the time axis is the record's own */
} p;

#define P2_ERR_HOLD 2u                          /* DEEP_STAT err: the kept record could not be claimed (owner.h) */

static u32 *bt_first, *bt_plen;                 /* block table: seq → (first byte of the record, payload bytes) */

static void put32(u8 *b, u32 v) { b[0] = (u8)v; b[1] = (u8)(v >> 8); b[2] = (u8)(v >> 16); b[3] = (u8)(v >> 24); }
static u32 get32(const u8 *b) { return b[0] | (u32)b[1] << 8 | (u32)b[2] << 16 | (u32)b[3] << 24; }

/* slots of `lines` over the claimed extents (≤ max) → count; fills p.slot when fill */
static u32 cut(u32 lines, u32 max, int fill)
{
	u32 fb = lines * CSI_LINE, stride = CSI_PREFIX + fb, n = 0;

	for (u32 e = 0; e < p.n_ext && n < max; e++) {
		u32 a = p.ext[e].addr, end = p.ext[e].addr + p.ext[e].len;
		while (n < max && end - a >= stride + CSI_PREFIX) {
			if (fill)
				p.slot[n] = a;
			n++;
			a += stride;
		}
	}
	return n;
}

static void fpga_off(void)
{
	fm_stream(0);                               /* stream off */
	fm_rice(0, 0, 0);                           /* Rice off */
	fm_stream_lines(0);                         /* back to one frame per stream start (single captures after a ring) */
}

/* keep frames newer than last − (nslots − 3), in frame order */
static void finish(void)
{
	u32 keep_from = p.last_no + 3 > p.nslots ? p.last_no + 3 - p.nslots : 0;

	csi_ring_stat(&p.cs);
	csi_ring_stop();
	fpga_off();
	p.rec_n = 0;
	for (u32 i = 0; i < p.nslots; i++)
		if (p.sv[i] && p.sno[i] >= keep_from && p.done && p.sno[i] <= p.last_no)
			p.ord[p.rec_n++] = i;
	for (u32 i = 1; i < p.rec_n; i++)
		for (u32 j = i; j > 0 && p.sno[p.ord[j]] < p.sno[p.ord[j - 1]]; j--) {
			u32 t = p.ord[j];
			p.ord[j] = p.ord[j - 1];
			p.ord[j - 1] = t;
		}
	p.rec_first = p.rec_n ? p.sno[p.ord[0]] : 0;
	p.n_suspect = 0;
	p.first_suspect = 0xFFFFFFFFu;
	for (u32 k = 0; k < p.rec_n; k++)
		if (p.sbad[p.ord[k]]) {
			if (!p.n_suspect)
				p.first_suspect = k;
			p.n_suspect++;
		}
	p.rd = 0;
	p.t_done_us = time_us();
	p.state = P2_DONE;
	if (owner_take(OW_P2_HOLD, OWN_MEM_W | OWN_REC, 0, 0, p2_has_record))
		p.err = P2_ERR_HOLD;                    /* nobody should overlap the record here; if one does, DEEP_STAT says so */
}

void p2_trigger(u32 frame_no)
{
	if (p.state != P2_ARMED)
		return;
	p.trig_set = 1;
	p.trig_no = frame_no;
	p.t_trig_us = time_us();
	p.stop_no = frame_no + p.post;              /* frames trig_no .. trig_no + post − 1 after the trigger, inclusive */
	p.state = P2_POST;
}

void p2_poll(void)
{
	u32 a, len, no;

	if (p.state != P2_ARMED && p.state != P2_POST)
		return;
	while (csi_ring_get(&a, &len, &no)) {
		u32 base = a - CSI_PREFIX, i;
		for (i = 0; i < p.nslots && p.slot[i] != base; i++)
			;
		if (i < p.nslots) {
			p.sno[i] = no;
			p.sv[i] = 1;
			p.sbad[i] = (u8)(csi_ring_last_flags() & 1u);   /* FIFO overflow / storm: kept with the frame (SEC-T-065 № 2) */
			p.taken_suspect += p.sbad[i];       /* T-069: cumulative, does not fall when the slot is reused (CONTRACTS DEEP_STAT [28]) */
		}
		csi_ring_release();                     /* the ring may overwrite it later: that is the pre-trigger history */
		p.done++;
		p.last_no = no;
	}
	if (batt_guard_state() == 2) {              /* battery 1/10: keep what is there */
		finish();
		return;
	}
	if (p.state == P2_POST && p.done && (s32)(p.last_no + 1 - p.stop_no) >= 0)
		finish();
}

int p2_recording(void) { return p.state == P2_ARMED || p.state == P2_POST; }
int p2_has_record(void) { return p.state == P2_DONE && p.rec_n; }

void p2_drop(void)
{
	if (p2_recording()) {
		csi_ring_stop();
		fpga_off();
	}
	owner_release(OW_P2_REC);
	owner_release(OW_P2_HOLD);
	if (p.claimed)
		memmap_rec_release();
	p.claimed = 0;
	p.n_ext = 0;
	p.rec_n = 0;
	p.state = P2_IDLE;
}

/* ---- upload (stream.c, source SRC_REC) ---- */
int p2_frame_get(u32 *addr, u32 *len, u32 *frame_no)
{
	u32 s;

	if (!p2_has_record() || p.rd >= p.rec_n)
		return 0;
	s = p.ord[p.rd];
	*addr = p.slot[s] + CSI_PREFIX;
	*len = p.fbytes;
	*frame_no = p.sno[s] - p.rec_first;
	p.rd++;
	dcache_invalidate((void *)*addr, p.fbytes);  /* the CPU (CRC) must see what the CSI wrote */
	return 1;
}

void p2_frame_release(void) { }
void p2_frame_rewind(void) { p.rd = 0; }
u32 p2_frame_count(void) { return p2_has_record() ? p.rec_n : 0; }
u32 p2_frame_bytes(void) { return p.fbytes; }
u32 p2_rate_ksps(void) { return p.rate_ksps; }

void p2_blocks_reset(void)                      /* stream.c at every STREAM_OPEN of source 4 */
{
	if (bt_plen)
		memset(bt_plen, 0, BT_CAP * 4);
}

void p2_note_block(u32 seq, u64 first, u32 plen)
{
	if (!bt_first || seq >= BT_CAP)
		return;
	bt_first[seq] = (u32)first;
	bt_plen[seq] = plen;
}

int p2_block_locate(u32 seq, const u8 **data, u32 *plen, u64 *first)
{
	u32 f, k, off;

	if (!p2_has_record() || !bt_first || seq >= BT_CAP || !bt_plen[seq])
		return 0;
	f = bt_first[seq];
	k = f / p.fbytes;
	off = f % p.fbytes;
	if (k >= p.rec_n || off + bt_plen[seq] > p.fbytes)
		return 0;
	*data = (const u8 *)(p.slot[p.ord[k]] + CSI_PREFIX + off);
	*plen = bt_plen[seq];
	*first = f;
	return 1;
}

int p2_desc_json(char *t, u32 cap)
{
	int n = ksnprintf(t, cap, ",\"rec\":{\"frames\":%u,\"frame_bytes\":%u,\"frame_lines\":%u,\"line_bytes\":%u,"
			  "\"pre_pct\":%u,\"trigger_frame\":%d,\"csi_mode\":%u,\"csi_lost\":%u,\"csi_fifo_errors\":%u,"
			  "\"polls_late\":%u,\"memory\":%u,\"extents\":%u,\"trigger\":\"%s\",\"rate_ksps\":%u,\"clk0_hz\":%u,"
			  "\"settings_seq\":%u,\"rate_note\":\"sample rate and settings_seq at DEEP_START; clk0_hz 0 = not set by the core: launcher's 95 MHz assumed, frame_period_us 0 then\","
			  "\"missed_vs\":%u,\"poll_gap_max_us\":%u,\"first_vs_us\":%u,\"frame_period_us\":%u,\"vs_resets\":%u}",
			  p.rec_n, p.fbytes, p.lines, CSI_LINE, p.pre_pct,
			  p.trig_set && p.trig_no >= p.rec_first ? (int)(p.trig_no - p.rec_first) : -1,
			  p.csi_mode, p.cs.lost, p.cs.of_err, p.cs.polls_late, p.claimed, p.n_ext,
			  p.pre_pct ? "DEEP_STOP command (no FPGA trigger mark in scope8)" : "start of record", p.rate_ksps, p.clk0_hz,
			  p.settings_seq, p.cs.missed_vs, p.cs.poll_gap_max_us, p.cs.first_vs_us, p.cs.period_us,
			  p.cs.vs_resets);
	if (n < 0 || (u32)n >= cap)                 /* SEC-W-3 № 5: ksnprintf gives the full length when it cut: nothing then */
		n = 0;                                  /* (stream.c adds n to its offset) */
	if (cap)
		t[n] = 0;
	return n;
}

/* ---- commands ---- */
static u32 stat(u8 *o)
{
	u32 v[30], el = p.state == P2_DONE ? p.t_done_us - p.t0_us : (p.state ? time_us() - p.t0_us : 0);
	struct csi_ring_stat cs = p.cs;

	if (p2_recording())
		csi_ring_stat(&cs);
	v[0] = p.state; v[1] = p.done; v[2] = p.nslots; v[3] = p.fbytes; v[4] = p.lines;
	v[5] = p.rec_n; v[6] = p.rec_n * p.fbytes; v[7] = p.trig_set ? p.trig_no - p.rec_first : 0xFFFFFFFFu;
	v[8] = cs.lost; v[9] = cs.of_err; v[10] = cs.polls_late; v[11] = p.claimed; v[12] = p.n_ext; v[13] = el;
	v[14] = p.pre_pct; v[15] = p.err;
	v[16] = p.rate_ksps; v[17] = p.settings_seq;    /* at DEEP_START (SEC-T-033 R3); 0 = no record started */
	/* W-3 (r7, T-B): how late the main loop polled the ring: VSYNCs merged by a late poll (counted
	 * in [8]), longest gap between polls µs, ring start → the poll that saw the first VSYNC µs (0 = none yet), frame period µs
	 * used by the rule (from the actual CLK0). Old parsers take the first 16 / 18. */
	v[18] = cs.missed_vs; v[19] = cs.poll_gap_max_us; v[20] = cs.first_vs_us; v[21] = cs.period_us;
	v[22] = cs.vs_resets;                       /* SEC-W-3 2: > 0 — VSYNC timing off the period ± 0.25 % (CSI_PERIOD_TOL): [8]/[18] unreliable */
	/* T-065 (r9): the ring on the CSI interrupt — interrupts taken, VSYNCs handled by it, longest VSYNC → BUFA µs (upper
	 * bound), longest time between VSYNCs handled µs, flags (CSI_IRQ_*: 1 interrupt, 2 storm → polled, 4 line dead → polled;
	 * 2/4 also count in [22]). Old parsers take the first 23. */
	v[23] = cs.irq_n; v[24] = cs.vs_irq; v[25] = cs.vs_bufa_max_us; v[26] = cs.vs_gap_max_us; v[27] = cs.irq_flags;
	/* "data suspect" flag (CSI FIFO overflow, interrupt storm). Record finished (state 3): [28] frames of the record with the
	 * flag, [29] index of the first of them in the record (~0 none). Recording (1, 2): [28] frames taken so far with the flag
	 * (cumulative, DEEP_START zeroes it; includes frames the ring has since overwritten), [29] = ~0. Idle / error: 0, ~0. */
	if (p.state == P2_DONE) {
		v[28] = p.n_suspect;
		v[29] = p.first_suspect;
	} else {
		v[28] = p2_recording() ? p.taken_suspect : 0;
		v[29] = 0xFFFFFFFFu;
	}
	for (u32 i = 0; i < 30; i++)
		put32(o + 4 * i, v[i]);
	return 120;
}

/* DEEP_START: u32 bytes (0 = all memory), u8 pre-trigger % (0 = trigger at the start), u8 codec byte (codec | order << 2 |
 * B << 4: 0 raw, 3 FPGA Rice), u16 lines per frame (0 = auto), u32 stream mode (reg 0x7E, as STREAM_OPEN source csi),
 * u32 Rice middle. → DEEP_STAT. */
static int start(const u8 *q, u32 n, struct cmd_result *r)
{
	u32 want = n >= 4 ? get32(q) : 0, pre = n >= 5 ? q[4] : 0, cb = n >= 6 ? q[5] : 0;
	u32 lines = n >= 8 ? (u32)q[6] | (u32)q[7] << 8 : 0, mode = n >= 12 ? get32(q + 8) : 0, mid = n >= 16 ? get32(q + 12) : 128;
	u32 codec = cb & 3, order = (cb >> 2) & 3, bits = (cb >> 4) ? cb >> 4 : 8, tot, ns;
	int e;

	if (pre > 100 || (codec != 0 && codec != 3) || (codec == 3 && (bits < 4 || bits > 8 || order > 2)) ||
	    lines > CSI_MAX_LINES)
		return E_BAD_ARG;
	if (batt_guard_state() == 2) {
		r->text = "battery 1/10: no recording until it is charged";
		return E_STATE;
	}
	if (!fpga_is_armed()) {
		r->text = "FPGA_ARM (scope8 >= 0xC2DA) first";
		return E_STATE;
	}
	if (ms5351_clk0_failed()) {                 /* W-3 ESK (review item 2): the last CLK0 write missed an ACK — the frame */
		r->text = "CLK0 not known (MS5351M did not ACK the last TB_SET): TB_SET again";   /* period and rate unknown */
		return E_STATE;
	}
	if (p2_recording()) {
		r->text = "Р2 is recording (DEEP_STOP 1 first)";
		return E_BUSY;
	}
	/* T-057: no record under a stream over the ESP (p2rec.h P2_NO_ESP_STREAM). Over the ESP esp_link.c has already stopped the
	 * pattern stream and BUF_STREAM before DEEP_START (as before); what is left here: a protocol-v2 stream on ESP UDP, or any of
	 * them when DEEP_START comes over USB. */
	if (esp_pattern_running() || bstream_running() || (stream_running() && !stream_on_usb())) {
		r->text = "ESP stream running: STREAM_CLOSE/STREAM_STOP/BUF_STAT 1 first";
		return E_BUSY;
	}
	/* T-021b (SEC-T-021 № 2): USB data stuck 2 s is dropped BEFORE the owner check, as CAPTURE (capmeas.c) and STREAM_OPEN do:
	 * a finished stream (state DONE) whose PC died with its last blocks / end block / ZLP queued keeps its owner entry while
	 * those jobs wait (stream_alive), so the check came first and said E_BUSY. Not while a stream runs: its stall is its own
	 * (stream.c usb_orphan, 8 s) — then E_BUSY below while its jobs wait. stream_unstick_tail: tickets back, EV_ERROR 0x2102. */
	stream_unstick_tail();
	/* stream csi, R1, R4 (also while it keeps its frames), autozero, CAPTURE; and readers of the record kept now */
	e = owner_check_cmd(OW_P2_REC, OWN_ACQ | (p2_has_record() ? OWN_MEM_W | OWN_REC : 0), 0, 0, r);
	if (e)
		return e;
	if (!usb_data_idle()) {                     /* USB jobs may still read the memory of the last record (stuck 2 s: dropped above) */
		r->text = "USB data still going";
		return E_BUSY;
	}
	p2_drop();
	memset(&p, 0, sizeof p);
	if (!bt_first) {
		bt_first = mem_alloc(BT_CAP * 4, 64);
		bt_plen = mem_alloc(BT_CAP * 4, 64);
		if (!bt_first || !bt_plen)
			bt_first = bt_plen = 0;             /* resend from the record off; the stream still works */
	}
	if (bt_plen)
		memset(bt_plen, 0, BT_CAP * 4);
	tot = memmap_rec_claim(p.ext, MM_REC_MAX_EXT, 4096, 2u << 20);
	if (!tot) {                                 /* the reason from memmap_rec_claim (memmap.h, T-039) */
		static char why[72];
		r->detail = mm_claim_why_text(p.ext, why, sizeof why);
		memset(p.ext, 0, sizeof p.ext);
		r->text = why;
		return E_INTERNAL;
	}
	e = owner_take_cmd(OW_P2_REC, OWN_ACQ | OWN_MEM_W | OWN_REC, 0, 0, p2_recording, r);   /* readers of that memory */
	if (e) {
		memmap_rec_release();
		return e;
	}
	p.claimed = tot;
	for (p.n_ext = 0; p.n_ext < MM_REC_MAX_EXT && p.ext[p.n_ext].len; p.n_ext++)
		;
	if (want && want < tot - (tot >> 4))        /* fewer frames: keep the claim, use only part */
		tot = want;
	lines = lines ? lines : P2_DEF_LINES;
	for (;;) {                                  /* grow frames until the slots fit the CSI ring (+ discard) */
		ns = cut(lines, 0xFFFFFFFFu, 0);
		if (want) {
			u32 need = want / (lines * CSI_LINE) + 3;
			if (ns > need)
				ns = need;
		}
		if (ns <= CSI_RING_MAX + 1 || lines >= CSI_MAX_LINES)
			break;
		lines = lines * ns / (CSI_RING_MAX + 1) + 1;
		if (lines > CSI_MAX_LINES)
			lines = CSI_MAX_LINES;
	}
	if (ns > CSI_RING_MAX + 1)
		ns = CSI_RING_MAX + 1;
	if (ns < 4) {
		p2_drop();
		r->text = "frames too long for the memory (lines)";
		return E_BAD_ARG;
	}
	cut(lines, ns, 1);
	p.lines = lines;
	p.fbytes = lines * CSI_LINE;
	p.nslots = ns - 1;                          /* the last slot = discard */
	p.csi_mode = (mode & 0x7E) | 0x81;
	p.codec = codec;
	p.bits = codec ? bits : 8;
	p.order = order;
	p.mid = mid & 0xFF;
	p.pre_pct = pre;
	p.want_bytes = want;
	p.rate_ksps = analog_rate_ksps();           /* the clock cannot change while recording (analog_rate_check: arbiter) */
	p.settings_seq = analog_settings_seq();
	p.clk0_hz = ms5351_clk0();
	p.post = (p.nslots - 2) * (100 - pre) / 100;
	if (!p.post)
		p.post = 1;                             /* pre 100 %: the trigger frame itself is kept (review of a696887, item 8) */
	{
		u8 mids[8];
		fm_stream_lines(lines);
		fm_rice(0, 0, 0);
		if (codec == 3) {
			memset(mids, (int)p.mid, sizeof mids);
			fm_rice_mids(mids);
			fm_rice(1, order, bits);
		}
		fm_stream((u8)p.csi_mode);
	}
	csi_ring_set_var(codec == 3);               /* T-021: FPGA Rice — the frame time follows the compression (fpga_csi.h) */
	csi_ring_set_rate(csi_stream_rate(ms5351_clk0_mhz()));   /* W-3 (T-D 1): frame period from the actual CLK0 (was 950 always) */
	e = csi_ring_start_slots(lines, p.slot, p.nslots);
	if (e) {
		fpga_off();
		p2_drop();
		r->text = "csi ring start failed (slots / clock)";
		return E_INTERNAL;
	}
	p.t0_us = time_us();
	p.state = P2_ARMED;
	if (!pre)
		p2_trigger(0);                          /* trigger at the start: one pass over the memory */
	r->out_len = stat(r->out);
	return OK;
}

int p2_cmd(u16 cmd, const u8 *q, u32 n, struct cmd_result *r)
{
	switch (cmd) {
	case C_DEEP_START:
		return start(q, n, r);
	case C_DEEP_STOP:                           /* u8 mode: 0 trigger now (then the post-trigger part), 1 stop now, 2 drop */
		if (n >= 1 && q[0] == 2) {
			stream_unstick_tail();              /* T-021b: the upload's tail the PC stopped reading 2 s (end block, ZLP) */
			if (stream_running() || !usb_data_idle()) {   /* zero-copy USB jobs may still read the record */
				r->text = "upload running (or its USB data still in flight)";
				return E_BUSY;
			}
			p2_drop();
		} else if (p2_recording()) {
			p2_poll();
			if (n >= 1 && q[0] == 1)
				finish();
			else
				p2_trigger(p.done ? p.last_no + 1 : 0);   /* the frame being written now (frame 0 before the first) */
		} else if (p.state != P2_DONE) {
			r->text = "not recording";
			return E_STATE;
		}
		r->out_len = stat(r->out);
		return OK;
	case C_DEEP_STAT:
		p2_poll();
		r->out_len = stat(r->out);
		return OK;
	case C_DEEP_READ: {                         /* u8 stream id, u8 transport (1 ESP UDP, 2 USB), u32 rate kB/s → STREAM_OPEN reply */
		u8 sp[20];
		if (!p2_has_record()) {
			r->text = "no record (DEEP_START, then wait for DEEP_STAT state 3)";
			return E_STATE;
		}
		if (n < 2)
			return E_BAD_LEN;
		p2_frame_rewind();
		if (bt_plen)
			memset(bt_plen, 0, BT_CAP * 4);
		sp[0] = q[0];
		sp[1] = (u8)SRC_REC;
		sp[2] = q[1];
		sp[3] = (u8)(p.codec | p.order << 2 | (p.codec ? p.bits << 4 : 0));
		put32(sp + 4, n >= 6 ? get32(q + 2) : 0);
		put32(sp + 8, 0);
		put32(sp + 12, 0);
		put32(sp + 16, p.mid);
		return stream_cmd(C_STREAM2_OPEN, sp, 20, r);   /* stream.c: source 4 = this record (patch in docs/58 §7) */
	}
	}
	return E_UNKNOWN_CMD;
}

/* For stream.c's description block: codec/bits of the record. */
u32 p2_codec(void) { return p.codec; }
u32 p2_bits(void) { return p.bits; }
