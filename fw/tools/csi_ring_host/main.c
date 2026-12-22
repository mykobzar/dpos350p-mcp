/* T-021 (r5): fw/core/fpga_csi.c (the CSI ring, csi_ring_poll) on x86 against a model of the CSI in video mode fed by the
 * scope8 stream FIFO: a frame of `lines` × 6144 B takes frame_us (raw stream: fbytes / 118.75 MB/s = 39.7 ms; FPGA Rice: as
 * long as the compressed bytes take — 270 ms in the r4 run), VSYNC at its start latches the address in BUFA, frame done at
 * its end; the status bits stay until written back (write 1 to clear: the harness clears what the poll took). The model
 * writes the true frame number at the latched address when the frame is complete, the consumer (as stream.c: csi_ring_get,
 * release) compares it with the number the ring gives and counts the jumps in the numbers — each jump is a kind-3 block
 * "frames lost" on the PC. One JSON line per scenario for host/tests/test_csi_ring_var.py.
 *   var = 0: the rule before T-021 (frame time taken as constant) — on Rice timing it reports 6 lost frames after every one
 *   (r4: info (2, a, a+6, 4718592) in every gap, cycle/run-r4), though every frame is delivered;
 *   var = 1 (csi_ring_set_var): no lost frames on any frame time; a poll gap longer than the shortest frame is still
 *   reported (an upper bound). */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include "hw.h"
#include "fpga_csi.h"
#include "fpga_map.h"
#include "flowctl.h"

#define CSI_BASE  0x01CB4000u
#define R_CAP     (CSI_BASE + 0x08)
#define R_BUFA    (CSI_BASE + 0x50)
#define R_INTSTA  (CSI_BASE + 0x74)
#define PLL_ISP   0x01C2002Cu

static struct { u32 a, v; } regs[64];
static u32 nregs;
u32 *host_reg(u32 addr)
{
	for (u32 i = 0; i < nregs; i++)
		if (regs[i].a == addr)
			return &regs[i].v;
	if (nregs >= 64)
		abort();
	regs[nregs].a = addr;
	regs[nregs].v = addr == PLL_ISP ? 0x90000000u : 0;   /* PLL on and locked */
	return &regs[nregs++].v;
}

static u64 now = 24000000;                      /* 24 MHz ticks */
u64 time_ticks(void) { return now; }
u32 time_us(void) { return (u32)(now / 24u); }
u32 time_ms(void) { return (u32)(now / 24000u); }
void delay_us(u32 us) { now += (u64)us * 24u; }
void dcache_clean(const void *p, u32 len) { (void)p; (void)len; }
void dcache_invalidate(void *p, u32 len) { (void)p; (void)len; }
void dcache_clean_invalidate_all(void) { }
void fpga_bus_csi(void) { }
void fpga_bus_gpio(void) { }
static u64 t_stream_on;                        /* SEC-W-3 4: the stream starts here; the register writes take 10 µs */
void fpga_stream(int on) { if (on) { t_stream_on = now; now += 240; } }
int fpga_map_kind(void) { return FM_SCOPE8; }
int fm_stream_lines(u32 lines) { (void)lines; return 0; }
int memmap_in_rec(u32 addr, u32 len) { (void)addr; (void)len; return 1; }

/* poll_us: the main loop period; late_at / late_us: one poll gap of late_us after late_at frames were taken (0 = none);
 * hold: frames the consumer keeps before giving the oldest back (USB jobs still reading them) */
static void scen(const char *name, int var, u32 lines, u32 frame_us, u32 poll_us, u32 run_ms, u32 late_at, u32 late_us, u32 hold)
{
	u64 T = (u64)frame_us * 24u, t0, t_next_vs, t_done = 0, t_end;
	u32 fbytes = lines * CSI_LINE, nslots = csi_ring_slots_fit(lines), started = 0, completed = 0, wr_addr = 0, wr_no = 0;
	u32 got = 0, jumps = 0, jump_frames = 0, bad_no = 0, expect = 0, held = 0, late_done = 0, in_discard = 0, real_merged = 0;
	u32 vs_since_poll = 0, first_jump[2] = { 0, 0 };
	struct csi_ring_stat rs;
	int writing = 0;

	csi_ring_set_var(var);
	if (csi_ring_start(lines, nslots)) {
		printf("{\"case\":\"%s\",\"error\":\"start\"}\n", name);
		return;
	}
	t0 = now;
	t_next_vs = t0 + 2400;                      /* the first frame starts 100 µs after the stream is on */
	t_end = t0 + (u64)run_ms * 24000u;
	while (now < t_end) {
		u64 t_poll = now + (u64)poll_us * 24u;
		if (late_us && !late_done && got >= late_at) {
			t_poll = now + (u64)late_us * 24u;
			late_done = 1;
		}
		for (;;) {                              /* the CSI up to the poll */
			u64 te = writing && t_done <= t_next_vs ? t_done : t_next_vs;
			if (te > t_poll)
				break;
			if (writing && te == t_done) {      /* frame done: its number at its start, as the data would be */
				memcpy((void *)(unsigned long)wr_addr, &wr_no, 4);
				*host_reg(R_INTSTA) |= 2u;
				writing = 0;
				completed++;
			} else {                            /* VSYNC: the address in BUFA now is where this frame goes */
				wr_addr = *host_reg(R_BUFA) << 2;
				wr_no = started++;
				writing = 1;
				t_done = t_next_vs + T - 32u * 24u / 118u - 1u;   /* the pause of 32 clocks before the next VSYNC */
				t_next_vs += T;
				*host_reg(R_INTSTA) |= 0x80u;
				if (++vs_since_poll > 1)
					real_merged++;
			}
		}
		now = t_poll;
		vs_since_poll = 0;
		{                                       /* the consumer: as stream.c zc_csi / zc_release */
			u32 a, l, no, before = *host_reg(R_INTSTA);
			while (held > hold) {
				csi_ring_release();
				held--;
			}
			csi_ring_poll();
			if (before & 0x9Eu)
				*host_reg(R_INTSTA) = 0;        /* write 1 to clear: the poll wrote back all it saw */
			while (csi_ring_get(&a, &l, &no)) {
				u32 tr;
				memcpy(&tr, (void *)(unsigned long)a, 4);
				if (l != fbytes || tr != no)
					bad_no++;                   /* the ring's number is not the frame that is in the slot */
				if (no != expect) {
					if (!jumps) { first_jump[0] = expect; first_jump[1] = no; }
					jumps++;
					jump_frames += no - expect;
				}
				expect = no + 1;
				got++;
				held++;
			}
		}
	}
	csi_ring_stat(&rs);
	in_discard = rs.lost;
	csi_ring_stop();
	printf("{\"case\":\"%s\",\"var\":%d,\"lines\":%u,\"nslots\":%u,\"frame_us\":%u,\"completed\":%u,\"got\":%u,\"jumps\":%u,"
	       "\"jump_frames\":%u,\"first_jump\":[%u,%u],\"bad_no\":%u,\"lost\":%u,\"missed_vs\":%u,\"polls_late\":%u,"
	       "\"real_merged\":%u,\"poll_gap_max_us\":%u}\n", name, var, lines, nslots, frame_us, completed, got, jumps,
	       jump_frames, first_jump[0], first_jump[1], bad_no, in_discard, rs.missed_vs, rs.polls_late, real_merged,
	       rs.poll_gap_max_us);
}

/* W-3 (r7, T-D): a poll late by x100 / 100 frame periods after the VSYNC it should have seen (the main loop held up by the
 * ESP exchange, G4): every other poll 300 µs apart. The source runs at src_rate bytes/s (one lane: 100 MB/s
 * at 800 MS/s, 150 at 1200), so a frame takes fbytes / src_rate; the ring is told clk0_mhz (csi_stream_rate, as stream.c /
 * p2rec.c) or nothing (clk0_mhz = 1: csi_ring_set_rate(0), the 118.75 MB/s of 950 MS/s — the core before W-3).
 * late_at = frames taken before the late poll; 0 = the first poll after the start is the late one (first VSYNC 100 µs after
 * the start). real_merged = VSYNCs that came between two polls beyond the first — the frames really lost. */
static void scen_late(const char *name, u32 lines, u32 src_rate, u64 clk0_mhz, u32 late_at, u32 x100, u32 run_ms)
{
	u64 T = (u64)lines * CSI_LINE * 24000000u / src_rate, t0, t_next_vs, t_done = 0, t_end;
	u32 nslots = csi_ring_slots_fit(lines), started = 0, completed = 0, wr_addr = 0, wr_no = 0;
	u32 got = 0, jumps = 0, jump_frames = 0, bad_no = 0, expect = 0, held = 0, late_done = 0, real_merged = 0, vs_since_poll = 0;
	u64 first_poll_vs = 0;
	struct csi_ring_stat rs;
	int writing = 0;

	csi_ring_set_var(0);
	csi_ring_set_rate(clk0_mhz == 1 ? 0 : csi_stream_rate(clk0_mhz));
	if (csi_ring_start(lines, nslots)) {
		printf("{\"case\":\"%s\",\"error\":\"start\"}\n", name);
		return;
	}
	t0 = t_stream_on;                           /* the first frame starts 100 µs after the stream is on */
	t_next_vs = t0 + 2400;
	t_end = t0 + (u64)run_ms * 24000u;
	while (now < t_end) {
		u64 t_poll = now + 300u * 24u;
		if (!late_done && got >= late_at && t_next_vs <= t_poll) {   /* this poll would see the next VSYNC: it comes late */
			t_poll = t_next_vs + T * x100 / 100u;
			late_done = 1;
		}
		for (;;) {
			u64 te = writing && t_done <= t_next_vs ? t_done : t_next_vs;
			if (te > t_poll)
				break;
			if (writing && te == t_done) {
				memcpy((void *)(unsigned long)wr_addr, &wr_no, 4);
				*host_reg(R_INTSTA) |= 2u;
				writing = 0;
				completed++;
			} else {
				wr_addr = *host_reg(R_BUFA) << 2;
				wr_no = started++;
				writing = 1;
				t_done = t_next_vs + T - 32u * 24u / 118u - 1u;
				t_next_vs += T;
				*host_reg(R_INTSTA) |= 0x80u;
				if (++vs_since_poll > 1)
					real_merged++;
			}
		}
		now = t_poll;
		if (!first_poll_vs && vs_since_poll)
			first_poll_vs = now - t_stream_on;
		vs_since_poll = 0;
		{
			u32 a, l, no, before = *host_reg(R_INTSTA);
			while (held > 2) {
				csi_ring_release();
				held--;
			}
			csi_ring_poll();
			if (before & 0x9Eu)
				*host_reg(R_INTSTA) = 0;
			while (csi_ring_get(&a, &l, &no)) {
				u32 tr;
				memcpy(&tr, (void *)(unsigned long)a, 4);
				if (tr != no)
					bad_no++;
				if (no != expect) {
					jumps++;
					jump_frames += no - expect;
				}
				expect = no + 1;
				got++;
				held++;
			}
		}
	}
	csi_ring_stat(&rs);
	csi_ring_stop();
	printf("{\"case\":\"%s\",\"lines\":%u,\"src_rate\":%u,\"x100\":%u,\"late_at\":%u,\"frame_us\":%u,\"period_us\":%u,"
	       "\"completed\":%u,\"got\":%u,\"jumps\":%u,\"jump_frames\":%u,\"bad_no\":%u,\"lost\":%u,\"missed_vs\":%u,"
	       "\"real_merged\":%u,\"poll_gap_max_us\":%u,\"first_vs_us\":%u,\"first_poll_from_stream_us\":%u,\"vs_resets\":%u}\n",
	       name, lines, src_rate, x100, late_at, (u32)(T / 24u), rs.period_us, completed, got, jumps, jump_frames, bad_no, rs.lost,
	       rs.missed_vs, real_merged, rs.poll_gap_max_us, rs.first_vs_us, (u32)(first_poll_vs / 24u), rs.vs_resets);
}

/* Security review of W-3 (fail, item 1): random poll gaps — a share of the period in [gmin, gmax], with probability plate a
 * late one of 1..latemax periods — and a real frame period off the expected by err_ppm (rate × (1 + err)). Per poll: the
 * VSYNCs really merged against the ones counted; under = merged frames not counted (lost without a mark: the data in the
 * slot is two frames, numbers shifted) — must stay 0; over = false losses (an empty frame on the PC) — allowed. */
static u64 rr_s;
static double rr(void) { rr_s = rr_s * 6364136223846793005ull + 1442695040888963407ull; return (double)(rr_s >> 11) / 9007199254740992.0; }
static void scen_rand(const char *name, u32 seeds, u32 nsteps, u32 lines, double gmin, double gmax, double plate, double latemax,
		      int err_ppm)
{
	u32 src_rate = 118750000u, under = 0, under_fr = 0, over = 0, over_fr = 0, real = 0, counted = 0, polls = 0, resets = 0, unflagged = 0;

	for (u32 seed = 1; seed <= seeds; seed++) {
		u64 T = (u64)((double)lines * CSI_LINE * 24000000.0 / src_rate * (1.0 + err_ppm * 1e-6)), t_next_vs, t_done = 0;
		u32 nslots = csi_ring_slots_fit(lines), wr_addr = 0, held = 0, vs_since = 0, started = 0;
		struct csi_ring_stat b0, b1;
		int writing = 0;
		u32 under0 = under;

		rr_s = seed * 7919u + 1;
		csi_ring_set_var(0);
		csi_ring_set_rate(src_rate);
		if (csi_ring_start(lines, nslots)) {
			printf("{\"case\":\"%s\",\"error\":\"start\"}\n", name);
			return;
		}
		*host_reg(R_INTSTA) = 0;
		t_next_vs = now + (u64)(rr() * (double)T);
		for (u32 st = 0; st < nsteps; st++) {
			double g = rr() < plate ? 1.0 + rr() * (latemax - 1.0) : gmin + rr() * (gmax - gmin);
			u64 t_poll = now + (u64)(g * (double)T);
			for (;;) {
				u64 te = writing && t_done <= t_next_vs ? t_done : t_next_vs;
				if (te > t_poll)
					break;
				if (writing && te == t_done) {
					memcpy((void *)(unsigned long)wr_addr, &started, 4);
					*host_reg(R_INTSTA) |= 2u;
					writing = 0;
				} else {
					wr_addr = *host_reg(R_BUFA) << 2;
					started++;
					writing = 1;
					t_done = t_next_vs + T - 32u * 24u / 118u - 1u;
					t_next_vs += T;
					*host_reg(R_INTSTA) |= 0x80u;
					vs_since++;
				}
			}
			now = t_poll;
			{
				u32 a, l, no, before = *host_reg(R_INTSTA), rm = vs_since > 1 ? vs_since - 1 : 0, dm;
				vs_since = 0;
				csi_ring_stat(&b0);
				while (held > 2) {
					csi_ring_release();
					held--;
				}
				csi_ring_poll();
				if (before & 0x9Eu)
					*host_reg(R_INTSTA) = 0;
				csi_ring_stat(&b1);
				dm = b1.missed_vs - b0.missed_vs;
				real += rm;
				counted += dm;
				polls++;
				if (dm < rm) { under++; under_fr += rm - dm; }
				if (dm > rm) { over++; over_fr += dm - rm; }
				while (csi_ring_get(&a, &l, &no))
					held++;
			}
		}
		csi_ring_stat(&b1);
		resets += b1.vs_resets;
		if (under != under0 && !b1.vs_resets)
			unflagged++;                        /* a record with a silent loss and no «count unreliable» mark */
		csi_ring_stop();
	}
	printf("{\"case\":\"%s\",\"polls\":%u,\"err_ppm\":%d,\"real_merged\":%u,\"counted\":%u,\"under\":%u,\"under_frames\":%u,"
	       "\"over\":%u,\"over_frames\":%u,\"vs_resets\":%u,\"unflagged\":%u}\n", name, polls, err_ppm, real, counted, under,
	       under_fr, over, over_fr, resets, unflagged);
}

/* T-057 (r8, G1, T-R3): the poll pauses of 1–200 frame periods. Normal polls
 * gmin..gmax periods apart (main after T-041: 1.57 ms of 6.6 = 0.05–0.25), with probability pst a pause of smin..smax periods;
 * the consumer as p2rec.c (every frame taken and given back at once), 6 slots, 128-line frames; seeds × nsteps polls; the real
 * period off by err_ppm. Per poll: VSYNCs really merged (rm) against those counted (dm): under = counted fewer (a silent loss),
 * over = counted more (a false loss). Per frame given: d = number given − true number in its slot (bad_no = d ≠ 0; d_min < 0
 * would be a number lower than the true one). Per record: rec_over_nolost = records with a false loss and lost = 0 (unmarked);
 * rec_under_noreset = with a silent loss and vs_resets = 0. Known behaviour now (fpga_csi.h:60-93 counts an upper bound):
 * from one period on, false losses, and all frames after one get numbers one too high (bad_no) — T-R6 is the fix. */
static void scen_stall(const char *name, u32 seeds, u32 nsteps, u32 src_rate, double gmin, double gmax, double pst, double smin,
		       double smax, int err_ppm)
{
	u32 lines = 128, under = 0, under_fr = 0, over = 0, over_fr = 0, real = 0, counted = 0, polls = 0, resets = 0, lost = 0;
	u32 badno = 0, got = 0, rec_over = 0, rec_under = 0, rec_under_unfl = 0, rec_over_nolost = 0, ddown = 0, gapmax_us = 0, rec_bad = 0;
	int dmax = 0, dmin = 0;

	for (u32 seed = 1; seed <= seeds; seed++) {
		u64 T = (u64)((double)lines * CSI_LINE * 24000000.0 / src_rate * (1.0 + err_ppm * 1e-6)), t_next_vs, t_done = 0;
		u32 nslots = 6, wr_addr = 0, vs_since = 0, started = 0, wr_no = 0, under0 = under, over0 = over, bad0 = badno;
		struct csi_ring_stat b0, b1;
		int writing = 0, d = 0;

		rr_s = seed * 7919u + 1;
		csi_ring_set_var(0);
		csi_ring_set_rate(src_rate);
		if (csi_ring_start(lines, nslots)) {
			printf("{\"case\":\"%s\",\"error\":\"start\"}\n", name);
			return;
		}
		*host_reg(R_INTSTA) = 0;
		t_next_vs = now + 240 + (u64)(rr() * 2400.0);
		for (u32 st = 0; st < nsteps; st++) {
			double g = rr() < pst ? smin + rr() * (smax - smin) : gmin + rr() * (gmax - gmin);
			u64 t_poll = now + (u64)(g * (double)T);
			for (;;) {
				u64 te = writing && t_done <= t_next_vs ? t_done : t_next_vs;
				if (te > t_poll)
					break;
				if (writing && te == t_done) {
					memcpy((void *)(unsigned long)wr_addr, &wr_no, 4);
					*host_reg(R_INTSTA) |= 2u;
					writing = 0;
				} else {
					wr_addr = *host_reg(R_BUFA) << 2;
					wr_no = started++;
					writing = 1;
					t_done = t_next_vs + T - 32u * 24u / 118u - 1u;
					t_next_vs += T;
					*host_reg(R_INTSTA) |= 0x80u;
					vs_since++;
				}
			}
			now = t_poll;
			{
				u32 a, l, no, before = *host_reg(R_INTSTA), rm = vs_since > 1 ? vs_since - 1 : 0, dm;
				vs_since = 0;
				csi_ring_stat(&b0);
				csi_ring_poll();
				if (before & 0x9Eu)
					*host_reg(R_INTSTA) = 0;
				csi_ring_stat(&b1);
				dm = b1.missed_vs - b0.missed_vs;
				real += rm;
				counted += dm;
				polls++;
				if (dm < rm) { under++; under_fr += rm - dm; }
				if (dm > rm) { over++; over_fr += dm - rm; }
				while (csi_ring_get(&a, &l, &no)) {
					u32 tr;
					int dn;
					memcpy(&tr, (void *)(unsigned long)a, 4);
					dn = (int)(no - tr);
					if (dn < d)
						ddown++;
					d = dn;
					if (dn)
						badno++;
					if (dn > dmax)
						dmax = dn;
					if (dn < dmin)
						dmin = dn;
					got++;
					csi_ring_release();
				}
			}
		}
		csi_ring_stat(&b1);
		resets += b1.vs_resets;
		lost += b1.lost;
		if (b1.poll_gap_max_us > gapmax_us)
			gapmax_us = b1.poll_gap_max_us;
		if (over != over0) {
			rec_over++;
			if (!b1.lost)
				rec_over_nolost++;
		}
		if (under != under0) {
			rec_under++;
			if (!b1.vs_resets)
				rec_under_unfl++;
		}
		if (badno != bad0)
			rec_bad++;
		csi_ring_stop();
	}
	printf("{\"case\":\"%s\",\"rate\":%u,\"ppm\":%d,\"smin\":%.2f,\"smax\":%.2f,\"polls\":%u,\"gap_max_us\":%u,\"got\":%u,"
	       "\"real_merged\":%u,\"counted\":%u,\"lost\":%u,\"under\":%u,\"under_frames\":%u,\"over\":%u,\"over_frames\":%u,"
	       "\"bad_no\":%u,\"d_min\":%d,\"d_max\":%d,\"d_down\":%u,\"vs_resets\":%u,\"recs\":%u,\"rec_bad\":%u,\"rec_over\":%u,"
	       "\"rec_over_nolost\":%u,\"rec_under\":%u,\"rec_under_noreset\":%u}\n", name, src_rate, err_ppm, smin, smax, polls,
	       gapmax_us, got, real, counted, lost, under, under_fr, over, over_fr, badno, dmin, dmax, ddown, resets, seeds, rec_bad,
	       rec_over, rec_over_nolost, rec_under, rec_under_unfl);
}

/* T-030 (r6): the consumer bound by the channel, as stream.c on USB (zero copy: a frame is taken at once, its slot goes
 * back to the ring only when the USB has sent it). The source fills a frame in frame_us (FPGA Rice: fbytes / compressed
 * rate), the channel sends one in send_us (fbytes / channel rate), one after another. With frame_us < send_us the backlog
 * grows by (1 − frame_us / send_us) frame per frame until no slot is free at a VSYNC: that frame goes to the discard slot
 * (lost + 1, not missed_vs) — the one gap of run-r5 B=8 ([25] = 1, [27] = 0, gap info (2, 179, 180, 4718592)). */
static void scen_chan(const char *name, u32 lines, u32 frame_us, u32 send_us, u32 poll_us, u32 run_ms)
{
	u64 T = (u64)frame_us * 24u, S = (u64)send_us * 24u, t0, t_next_vs, t_done = 0, t_end, t_sent = 0;
	u32 nslots = csi_ring_slots_fit(lines), started = 0, completed = 0, wr_addr = 0, wr_no = 0;
	u32 got = 0, jumps = 0, jump_frames = 0, bad_no = 0, expect = 0, held = 0, sent = 0, first_jump[2] = { 0, 0 }, last_jump = 0;
	u32 first_ms = 0;
	struct csi_ring_stat rs;
	int writing = 0;

	csi_ring_set_var(1);
	if (csi_ring_start(lines, nslots)) {
		printf("{\"case\":\"%s\",\"error\":\"start\"}\n", name);
		return;
	}
	t0 = now;
	t_next_vs = t0 + 2400;
	t_end = t0 + (u64)run_ms * 24000u;
	while (now < t_end) {
		u64 t_poll = now + (u64)poll_us * 24u;
		for (;;) {
			u64 te = writing && t_done <= t_next_vs ? t_done : t_next_vs;
			if (te > t_poll)
				break;
			if (writing && te == t_done) {
				memcpy((void *)(unsigned long)wr_addr, &wr_no, 4);
				*host_reg(R_INTSTA) |= 2u;
				writing = 0;
				completed++;
			} else {
				wr_addr = *host_reg(R_BUFA) << 2;
				wr_no = started++;
				writing = 1;
				t_done = t_next_vs + T - 32u * 24u / 118u - 1u;
				t_next_vs += T;
				*host_reg(R_INTSTA) |= 0x80u;
			}
		}
		now = t_poll;
		{
			u32 a, l, no, before = *host_reg(R_INTSTA);
			while (held && t_sent <= now) {     /* the USB finished the oldest taken frame: its slot is free again */
				csi_ring_release();
				held--;
				sent++;
				t_sent = held ? t_sent + S : 0;
			}
			csi_ring_poll();
			if (before & 0x9Eu)
				*host_reg(R_INTSTA) = 0;
			while (csi_ring_get(&a, &l, &no)) {
				u32 tr;
				memcpy(&tr, (void *)(unsigned long)a, 4);
				if (tr != no)
					bad_no++;
				if (no != expect) {
					if (!jumps) { first_jump[0] = expect; first_jump[1] = no; first_ms = (u32)((now - t0) / 24000u); }
					jumps++;
					jump_frames += no - expect;
					last_jump = expect;
				}
				expect = no + 1;
				got++;
				if (!held++)
					t_sent = now + S;           /* the channel was idle: this frame starts now */
			}
		}
	}
	csi_ring_stat(&rs);
	csi_ring_stop();
	printf("{\"case\":\"%s\",\"lines\":%u,\"nslots\":%u,\"frame_us\":%u,\"send_us\":%u,\"completed\":%u,\"got\":%u,\"sent\":%u,"
	       "\"jumps\":%u,\"jump_frames\":%u,\"first_jump\":[%u,%u],\"first_jump_ms\":%u,\"last_jump\":%u,\"bad_no\":%u,"
	       "\"lost\":%u,\"missed_vs\":%u}\n", name, lines, nslots, frame_us, send_us, completed, got, sent, jumps, jump_frames,
	       first_jump[0], first_jump[1], first_ms, last_jump, bad_no, rs.lost, rs.missed_vs);
}

/* T-035 (r6): automatic decimation (fw/core/flowctl.c, as stream.c flow_step) + the CSI ring (fpga_csi.c) + the channel.
 * path 0 = raw (csiflow, scope8): a frame every 39.7 ms whatever the input; the sender takes a frame (at most 2 held: one
 * being sent, one queued, as zc_csi) and the CPU decimates it at the N in force then: (fbytes >> log2) bytes to send, ready
 * for the channel 15 ms later (N > 1: decim.c over the 4.7 MB frame, run-r5 [34] = 37.7 % of the time at N = 4; one frame at
 * a time; the CPU share of the step-up check is left at 0 here — run-r5 went 8 → 4 by it). A change applies from the next
 * frame taken, nothing lost
 * (stream.c: kind 3 reason 3, n_samples 0).
 * path 1 = block G (scope9-S): the FPGA decimates and Rice-codes, so a frame of fbytes fills in fbytes / (src / N × bytes
 * per element of the signal) — at least the raw 39.7 ms; a change restarts the stream (g_restart): the ring stops at once
 * (the frame being written is dropped), the frames captured are sent, then the ring starts at the new N; the time from the
 * last VSYNC to the new start is the pause (kind 3 reason 3 with pause µs: nothing captured).
 * The profile gives from t_ms on: bytes per element ×100 (the signal; raw ignores it) and the channel bytes/s.
 * rule 0 = flowctl.c; rule 1 = the rule before T-035 (start at the asked N, a step down at ready ≥ free − 1 or any loss, at
 * most one per 100 ms) — to check the model against run-r3/r5 (4 changes, 4 gaps, 7 frames lost, N = 4). */
struct prof { u32 t_ms, bpe100, cap; };

struct old_rule { u32 log2, max_log2, t_change, t_busy, up_hold, last_up, lost, cap; };

static int old_step(struct old_rule *o, const struct fc_in *in)
{
	u32 now = in->now, occ = in->nslots > in->taken ? in->nslots - in->taken : 1, thr, down, n0 = o->log2;

	thr = occ <= 4 ? (occ > 1 ? occ - 1 : 1) : (3 * occ + 3) / 4;
	down = in->ready >= thr || in->lost != o->lost;
	o->lost = in->lost;
	if (in->ready * 2 > occ)
		o->t_busy = now;
	if (down && o->log2 < o->max_log2 && now - o->t_change >= 100u) {
		if (o->last_up && now - o->t_change < o->up_hold && o->up_hold < 60000u)
			o->up_hold *= 2;
		o->log2++;
		o->last_up = 0;
	} else if (!down && o->log2 && now - o->t_busy >= o->up_hold && now - o->t_change >= o->up_hold &&
		   (118750000ull >> (o->log2 - 1)) * 100u <= (u64)o->cap * 85u) {
		o->log2--;
		o->last_up = 1;
	}
	if (o->log2 == n0)
		return 0;
	o->t_change = o->t_busy = now;
	return o->log2 > n0 ? 1 : -1;
}

static u32 prof_at(const struct prof *p, u32 np, u32 ms, int cap)
{
	u32 i = 0;

	while (i + 1 < np && p[i + 1].t_ms <= ms)
		i++;
	return cap ? p[i].cap : p[i].bpe100;
}

#define SRC_RATE 118750000u
static u32 raw_rate = SRC_RATE;               /* T-035 R5: one lane at the sample rate in force (TB_SET 800–1200 MS/s → 100–150 MB/s) */
static void scen_flow(const char *name, int path, int rule, u32 cap0, u32 g_n, u32 start_log2, u32 max_log2,
		      const struct prof *p, u32 np, u32 run_ms)
{
	u32 lines = 768, fbytes = lines * CSI_LINE, nslots = csi_ring_slots_fit(lines), started = 0, wr_addr = 0, wr_no = 0;
	u32 got = 0, jumps = 0, jump_frames = 0, bad_no = 0, expect = 0, held = 0, changes = 0, downs = 0, ups = 0;
	u32 gaps_start = 0, first_gap_ms = 0, pauses = 0, pause_ms = 0, b_max = 0, restarting = 0, ch_n = 0, log2_0;
	u32 ch_ms[8] = { 0 }, ch_to[8] = { 0 }, q[CSI_RING_MAX], qh = 0, qt = 0, head_left = 0, ms;
	u32 n_sent = 0;
	u64 q_at[CSI_RING_MAX], cpu_free = 0, t0, t_next_vs, t_done = 0, t_end, t_stop = 0, t_last_vs = 0, bytes_sent = 0, frac = 0;
	struct csi_ring_stat rs;
	struct fc_cfg c = { path ? SRC_RATE : raw_rate, path ? g_n : 0, max_log2, cap0 };
	struct fc f;
	struct old_rule o = { start_log2, max_log2, 0, 0, 2000, 0, 0, cap0 };
	int writing = 0, ring_on = 1;
	u32 log2;

	csi_ring_set_var(path == 1);
	t0 = now;
	fc_init(&f, &c, start_log2, (u32)(now / 24000u));
	o.t_change = o.t_busy = (u32)(now / 24000u);
	log2 = log2_0 = rule ? start_log2 : f.log2;
	if (csi_ring_start(lines, nslots)) {
		printf("{\"case\":\"%s\",\"error\":\"start\"}\n", name);
		return;
	}
	t_next_vs = t0 + 2400;
	t_end = t0 + (u64)run_ms * 24000u;
	while (now < t_end) {
		u64 t_poll = now + 300u * 24u;
		while (ring_on) {                       /* the CSI up to the poll */
			u64 te = writing && t_done <= t_next_vs ? t_done : t_next_vs;
			if (te > t_poll)
				break;
			if (writing && te == t_done) {
				memcpy((void *)(unsigned long)wr_addr, &wr_no, 4);
				*host_reg(R_INTSTA) |= 2u;
				writing = 0;
			} else {
				u64 T = (u64)fbytes * 24000000u / raw_rate;   /* raw: 4 718 592 B at 118.75 MB/s = 953 664 ticks */
				if (path == 1) {                /* G + Rice: bytes/s = elements/s × bytes per element, ≤ the raw rate */
					u64 bps = (u64)SRC_RATE * prof_at(p, np, (u32)((te - t0) / 24000u), 0) / 100u / ((u64)g_n << log2);
					u64 Tg = bps ? (u64)fbytes * 24000000u / bps : 0xFFFFFFFFFFull;
					T = Tg > T ? Tg : T;
				}
				wr_addr = *host_reg(R_BUFA) << 2;
				wr_no = started++;
				writing = 1;
				t_last_vs = te;
				t_done = te + T - 32u * 24u / 118u - 1u;
				t_next_vs = te + T;
				*host_reg(R_INTSTA) |= 0x80u;
			}
		}
		now = t_poll;
		ms = (u32)((now - t0) / 24000u);
		{                                       /* the channel: cap bytes/s over the poll, frames in the order taken */
			u64 budget = (u64)prof_at(p, np, ms, 1) * 300u + frac;
			frac = budget % 1000000u;
			budget /= 1000000u;
			while (budget && qh != qt && q_at[qt % CSI_RING_MAX] <= now) {
				u32 k = budget < head_left ? (u32)budget : head_left;
				head_left -= k;
				budget -= k;
				bytes_sent += k;
				if (!head_left) {
					csi_ring_release();
					held--;
					n_sent++;
					if (++qt != qh)
						head_left = q[qt % CSI_RING_MAX];
				}
			}
			if (qh == qt)
				frac = 0;                       /* an idle channel does not save up */
		}
		if (ring_on) {
			u32 before = *host_reg(R_INTSTA);
			csi_ring_poll();
			if (before & 0x9Eu)
				*host_reg(R_INTSTA) = 0;
		}
		csi_ring_stat(&rs);
		if (rs.ready + rs.taken > b_max)
			b_max = rs.ready + rs.taken;
		if (!restarting) {                      /* stream.c flow_step: between frames */
			struct fc_in in = { (u32)(now / 24000u), rs.nslots, rs.ready, rs.taken, rs.lost, n_sent, (u32)bytes_sent, 0 };
			int d = rule ? old_step(&o, &in) : fc_step(&f, &in);
			if (d) {
				log2 = rule ? o.log2 : f.log2;
				changes++;
				if (d > 0)
					downs++;
				else
					ups++;
				if (ch_n < 8) {
					ch_ms[ch_n] = ms;
					ch_to[ch_n++] = (path ? g_n : 1u) << log2;
				}
				if (path == 1) {                /* g_restart: stop now, drain, start again */
					csi_ring_stop();
					ring_on = 0;
					writing = 0;
					t_stop = t_last_vs ? t_last_vs : now;
					restarting = 1;
				}
			}
		}
		{                                       /* the sender takes frames (≤ 2 held), raw: decimated at the N in force */
			u32 a, l, no;
			while (held < 2 && csi_ring_get(&a, &l, &no)) {
				u32 tr;
				memcpy(&tr, (void *)(unsigned long)a, 4);
				if (tr != no)
					bad_no++;
				if (no != expect) {
					if (!jumps)
						first_gap_ms = ms;
					jumps++;
					jump_frames += no - expect;
					if (ms < 2000u)
						gaps_start++;
				}
				expect = no + 1;
				got++;
				q_at[qh % CSI_RING_MAX] = now;
				if (!path && log2) {            /* decim.c: one frame at a time on the CPU */
					cpu_free = (cpu_free > now ? cpu_free : now) + 15000u * 24u;
					q_at[qh % CSI_RING_MAX] = cpu_free;
				}
				q[qh++ % CSI_RING_MAX] = path ? fbytes : fbytes >> log2;
				if (qh - qt == 1)
					head_left = q[qt % CSI_RING_MAX];
				held++;
			}
		}
		if (restarting) {
			csi_ring_stat(&rs);
			if (!rs.ready && !held) {           /* everything captured is sent: G at the new N, stream and ring again */
				if (csi_ring_start(lines, nslots)) {
					printf("{\"case\":\"%s\",\"error\":\"restart\"}\n", name);
					return;
				}
				ring_on = 1;
				restarting = 0;
				if (!rule)
					fc_ring_restart(&f, n_sent);
				expect = 0;
				started = 0;
				t_next_vs = now + 2400;
				pauses++;
				pause_ms += (u32)((now + 2400 - t_stop) / 24000u);
			}
		}
	}
	csi_ring_stat(&rs);
	csi_ring_stop();
	printf("{\"case\":\"%s\",\"path\":%d,\"rule\":%d,\"nslots\":%u,\"n_start\":%u,\"n_end\":%u,\"changes\":%u,\"downs\":%u,"
	       "\"ups\":%u,\"change_ms\":[%u,%u,%u,%u,%u,%u,%u,%u],\"change_to\":[%u,%u,%u,%u,%u,%u,%u,%u],\"got\":%u,\"jumps\":%u,"
	       "\"jump_frames\":%u,\"gaps_start\":%u,\"first_gap_ms\":%u,\"pauses\":%u,\"pause_ms\":%u,\"b_max\":%u,\"bad_no\":%u,"
	       "\"missed_vs\":%u,\"mb_sent\":%.3f,\"cap_end\":%u}\n",
	       name, path, rule, nslots, (path ? g_n : 1u) << log2_0, (path ? g_n : 1u) << log2, changes, downs, ups,
	       ch_ms[0], ch_ms[1], ch_ms[2], ch_ms[3], ch_ms[4], ch_ms[5], ch_ms[6], ch_ms[7],
	       ch_to[0], ch_to[1], ch_to[2], ch_to[3], ch_to[4], ch_to[5], ch_to[6], ch_to[7], got, jumps, jump_frames,
	       gaps_start, first_gap_ms, pauses, pause_ms, b_max, bad_no, rs.missed_vs, (double)bytes_sent / 1e6, f.cap);
}

int main(void)
{
	void *m = mmap((void *)(unsigned long)CAP_BUF_LO, CAP_BUF_HI - CAP_BUF_LO, PROT_READ | PROT_WRITE,
	               MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
	if (m != (void *)(unsigned long)CAP_BUF_LO) {
		printf("{\"case\":\"mmap\",\"error\":\"no memory at CAP_BUF_LO\"}\n");
		return 2;
	}
	/* pure rule (fpga_csi.h csi_ring_missed): vs_dt, poll_dt, period in ticks */
	{
		u64 P = 953664;                         /* 768 lines at 118.75 MB/s */
		printf("{\"case\":\"rule\",\"v\":[%u,%u,%u,%u,%u,%u,%u,%u,%u,%u]}\n",
		       csi_ring_missed(P, 4800, P, 0), csi_ring_missed(7 * P, 4800, P, 0), csi_ring_missed(2 * P, 2 * P, P, 0),
		       csi_ring_missed(7 * P, 4800, P, 1), csi_ring_missed(7 * P, P, P, 1), csi_ring_missed(7 * P, P + 1, P, 1),
		       csi_ring_missed(7 * P, 2 * P + 1, P, 1), csi_ring_missed(0, 0, P, 1), csi_ring_missed(7 * P, 7 * P, 0, 1),
		       csi_ring_missed(0, 5 * P, P, 0));
		/* W-3: constant rate, the poll gap ≤ period hides no VSYNC whatever the time since the last one; the first VSYNC
		 * (vs_dt = poll_dt + period) after a first poll 1.2 / 2.5 periods late; the stream rate from CLK0 */
		printf("{\"case\":\"rule_w3\",\"v\":[%u,%u,%u,%u,%u,%u,%u],\"rate\":[%u,%u,%u,%u]}\n",
		       csi_ring_missed(P * 16 / 10, P * 6 / 10, P, 0), csi_ring_missed(P * 32 / 10, P * 22 / 10, P, 0),
		       csi_ring_missed(P * 22 / 10, P * 12 / 10, P, 0), csi_ring_missed(P * 12 / 10 + P, P * 12 / 10, P, 0),
		       csi_ring_missed(P * 25 / 10 + P, P * 25 / 10, P, 0), csi_ring_missed(P, P, P, 0), csi_ring_missed(5 * P, P + 1, P, 0),
		       csi_stream_rate(80000000000ull), csi_stream_rate(95000000000ull), csi_stream_rate(120000000000ull),
		       csi_stream_rate(0));
	}
	/* W-3 (r7, T-D): late polls against the VSYNC they should have seen; R2 frames (128 lines, 786 KB) and stream frames (768) */
	{
		static const struct { u32 rate; u64 clk; const char *nm; } R[] = {
			{ 118750000u, 95000000000ull, "950" }, { 100000000u, 80000000000ull, "800" }, { 150000000u, 120000000000ull, "1200" } };
		static const u32 X[] = { 60, 95, 150, 220, 340 };
		char nm[64];
		for (u32 r = 0; r < 3; r++)
			for (u32 l = 0; l < 2; l++) {
				u32 lines = l ? 768 : 128;
				for (u32 x = 0; x < 5; x++) {
					snprintf(nm, sizeof nm, "late_%s_%u_%u", R[r].nm, lines, X[x]);
					scen_late(nm, lines, R[r].rate, R[r].clk, 10, X[x], lines == 768 ? 2000 : 400);
					snprintf(nm, sizeof nm, "start_%s_%u_%u", R[r].nm, lines, X[x]);
					scen_late(nm, lines, R[r].rate, R[r].clk, 0, X[x], lines == 768 ? 2000 : 400);
				}
			}
		/* security review of W-3: random gaps 0.5–1.5 periods (10 % late up to 3.5), 0.2–0.9 (20 % late up to 3.5), period
		 * off by 0, ±30 ppm, ±0.1 %, ±0.2 %; 8 seeds × 3000 polls, 128-line frames */
		{
			static const int E[] = { 0, 30, -30, 1000, -1000, 2000, -2000, 3000, -3000, 5000, -5000 };
			for (u32 e = 0; e < sizeof E / sizeof E[0]; e++) {
				snprintf(nm, sizeof nm, "rand_w_%d", E[e]);   /* SEC-W-3 3: Wi-Fi-like polls 0.45–1.06, polls near the period 0.9–1.1 */
				scen_rand(nm, 8, 3000, 128, 0.45, 1.06, 0.0, 1.0, E[e]);
				snprintf(nm, sizeof nm, "rand_n_%d", E[e]);
				scen_rand(nm, 8, 3000, 128, 0.9, 1.1, 0.0, 1.0, E[e]);
				snprintf(nm, sizeof nm, "rand_a_%d", E[e]);
				scen_rand(nm, 8, 3000, 128, 0.5, 1.5, 0.1, 1.5, E[e]);
				snprintf(nm, sizeof nm, "rand_b_%d", E[e]);
				scen_rand(nm, 8, 3000, 128, 0.2, 0.9, 0.2, 3.5, E[e]);
				snprintf(nm, sizeof nm, "rand_c_%d", E[e]);
				scen_rand(nm, 8, 3000, 128, 0.5, 1.0, 0.1, 1.5, E[e]);
			}
		}
		/* T-057: pauses of the poll 0.8–200 periods (T-R3), 950 and 1200 MS/s, period off by 0 / ±0.2 %; 40 records × 3000
		 * polls each. 9–10 / 11.5–12.5 periods: the 60 ms slice of an ESP stream before T-057 at 950 / 1200 MS/s */
		{
			static const struct { const char *nm; double g0, g1, p, s0, s1; } S[] = {
				{ "none", 0.05, 0.25, 0.0, 0, 0 }, { "0.8-1.0", 0.05, 0.25, 0.02, 0.8, 1.0 },
				{ "1.0-1.3", 0.05, 0.25, 0.02, 1.0, 1.3 }, { "1.3-2", 0.05, 0.25, 0.02, 1.3, 2.0 },
				{ "2-4", 0.05, 0.25, 0.02, 2.0, 4.0 }, { "9-10", 0.05, 0.25, 0.02, 9.0, 10.0 },
				{ "11.5-12.5", 0.05, 0.25, 0.02, 11.5, 12.5 }, { "30-200", 0.05, 0.25, 0.01, 30.0, 200.0 } };
			static const int P[] = { 0, 2000, -2000 };
			static const struct { u32 rate; const char *nm; } RS[] = { { 118750000u, "950" }, { 150000000u, "1200" } };
			for (u32 i = 0; i < sizeof S / sizeof S[0]; i++)
				for (u32 r = 0; r < 2; r++)
					for (u32 e = 0; e < 3; e++) {
						snprintf(nm, sizeof nm, "stall_%s_%s_%d", S[i].nm, RS[r].nm, P[e]);
						scen_stall(nm, 40, 3000, RS[r].rate, S[i].g0, S[i].g1, S[i].p, S[i].s0, S[i].s1, P[e]);
					}
		}
		/* the core before W-3 (no csi_ring_set_rate: the period of 950 MS/s at any rate) — the new rule, the wrong period */
		scen_late("norate_800_768_95", 768, 100000000u, 1, 10, 95, 2000);
		scen_late("norate_1200_768_220", 768, 150000000u, 1, 10, 220, 2000);
		scen_late("norate_1200_768_60", 768, 150000000u, 1, 10, 60, 2000);
	}
	scen("raw", 0, 768, 39735, 300, 4000, 0, 0, 2);                /* raw stream, constant rate: as before */
	scen("rice_before", 0, 768, 270000, 300, 20000, 0, 0, 2);      /* r4: Rice frame time, the old rule */
	scen("rice", 1, 768, 270000, 300, 20000, 0, 0, 2);             /* the same with csi_ring_set_var(1) */
	scen("rice_poll3ms", 1, 768, 270000, 3300, 20000, 0, 0, 2);    /* the longest poll gap seen in r4 ([28] = 3265 µs) */
	scen("rice_dense", 1, 768, 39735, 300, 4000, 0, 0, 2);         /* data that does not compress: the raw frame time */
	scen("rice_slow", 1, 768, 1500000, 300, 20000, 0, 0, 2);       /* a constant input: frames every 1.5 s */
	scen("rice_42", 1, 42, 14000, 300, 4000, 0, 0, 2);             /* 42 lines (258 048 B): 2.17 ms raw, here 14 ms */
	scen("rice_42_before", 0, 42, 14000, 300, 4000, 0, 0, 2);
	scen("raw_late", 0, 768, 39735, 300, 4000, 10, 100000, 2);     /* one poll 100 ms late on the raw stream: as before */
	scen("rice_dense_late", 1, 768, 39735, 300, 4000, 10, 100000, 2);   /* the same in var mode: still reported */
	scen("rice_late", 1, 768, 270000, 300, 20000, 10, 100000, 2);  /* slow frames, one poll 100 ms late: reported (bound) */
	/* T-030: run-r5 B=8 — source 118.75 MS/s × 3.0668 bit = 45.523 MB/s (frame 103 653 µs), channel 45.019 MB/s payload
	 * (frame 104 813 µs): 1.11 % over the channel */
	scen_chan("b8_r5", 768, 103653, 104813, 300, 20012);
	scen_chan("b8_r5_1h", 768, 103653, 104813, 300, 3600000);
	scen_chan("b8_fit2", 768, 103653, 101580, 300, 3600000);       /* the channel 2 % above the source: no gap in 1 h */
	scen_chan("b8_fit0", 768, 103653, 103600, 300, 3600000);       /* 0.05 % above */
	scen_chan("b6_r5", 768, 202100, 104813, 300, 20000);           /* B=6: 23.35 MB/s */
	/* T-035: automatic decimation. Signal: bytes per element ×100 (G + Rice v2 B = 16: quiet input ~0.25, noise ~1.3; raw
	 * ignores it); channel: USB 45 MB/s, Wi-Fi 8 MB/s (start values of [35]) */
	{
		static const struct prof usb_noise[] = { { 0, 130, 45000000 } }, usb_q2n[] = { { 0, 25, 45000000 }, { 8000, 130, 45000000 } },
			usb_n2q[] = { { 0, 130, 45000000 }, { 8000, 25, 45000000 } }, wifi[] = { { 0, 130, 8000000 } },
			wifi_q2n[] = { { 0, 25, 8000000 }, { 8000, 130, 8000000 } }, wifi_slow[] = { { 0, 130, 3000000 } };
		char nm[64];
		scen_flow("raw_old_usb", 0, 1, 45000000, 0, 0, 6, usb_noise, 1, 20000);   /* the rule before: as run-r5 */
		scen_flow("raw_noise_usb", 0, 0, 45000000, 0, 0, 6, usb_noise, 1, 20000);
		scen_flow("raw_noise_usb_120", 0, 0, 45000000, 0, 0, 6, usb_noise, 1, 120000);
		scen_flow("raw_q2n_usb", 0, 0, 45000000, 0, 0, 6, usb_q2n, 2, 20000);
		scen_flow("raw_n2q_usb", 0, 0, 45000000, 0, 0, 6, usb_n2q, 2, 20000);
		scen_flow("raw_wifi", 0, 0, 8000000, 0, 0, 6, wifi, 1, 120000);
		scen_flow("raw_old_wifi", 0, 1, 8000000, 0, 0, 6, wifi, 1, 120000);
		scen_flow("raw_wifi_slow", 0, 0, 8000000, 0, 0, 6, wifi_slow, 1, 20000);   /* channel below the start estimate */
		scen_flow("g_noise_usb", 1, 0, 45000000, 8, 0, 6, usb_noise, 1, 20000);
		scen_flow("g_q2n_usb", 1, 0, 45000000, 8, 0, 6, usb_q2n, 2, 20000);
		scen_flow("g_n2q_usb", 1, 0, 45000000, 8, 0, 6, usb_n2q, 2, 20000);
		scen_flow("g_noise_wifi", 1, 0, 8000000, 8, 0, 6, wifi, 1, 20000);
		scen_flow("g_q2n_wifi", 1, 0, 8000000, 8, 0, 6, wifi_q2n, 2, 20000);
		/* T-035 R5: the sample rate set by TB_SET (T-033): 800 / 1200 MS/s → 100 / 150 MB/s on one lane */
		raw_rate = 100000000u;
		scen_flow("raw_800_usb", 0, 0, 45000000, 0, 0, 6, usb_noise, 1, 20000);
		raw_rate = 150000000u;
		scen_flow("raw_1200_usb", 0, 0, 45000000, 0, 0, 6, usb_noise, 1, 120000);
		scen_flow("raw_1200_wifi", 0, 0, 8000000, 0, 0, 6, wifi, 1, 20000);
		raw_rate = SRC_RATE;
		/* G: the channel drops at 8 s under noise (G output at N = 8 is 19.3 MB/s): a step down is a restart (pause) */
		for (u32 i = 0; i < 3; i++) {
			u32 cap = 15000000u - i * 6000000u;
			struct prof dr[] = { { 0, 130, 45000000 }, { 8000, 130, cap } };
			snprintf(nm, sizeof nm, "g_drop_%u", cap / 100000u);
			scen_flow(nm, 1, 0, 45000000, 8, 0, 6, dr, 2, 16000);
		}
		/* a channel drop at 8 s (USB 45 MB/s → cap): from which drop the one frame of margin is not enough (raw, N = 4) */
		for (u32 cap = 30000000; cap >= 2000000; cap -= cap > 10000000 ? 2500000 : 500000) {
			struct prof dr[] = { { 0, 130, 45000000 }, { 8000, 130, cap } };
			snprintf(nm, sizeof nm, "raw_drop_%u", cap / 100000u);
			scen_flow(nm, 0, 0, 45000000, 0, 0, 6, dr, 2, 16000);
		}
	}
	return 0;
}
