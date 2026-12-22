/* T-065 (r9): the CSI ring served by its interrupt (GIC 116) — the real fw/core/fpga_csi.c on x86, the handler preempting
 * the consumer at RANDOM points of its code: a second thread sends SIGUSR1 to the consumer thread at random moments; the
 * signal handler is "the world": it moves the CSI model to its next event (VSYNC latches BUFA, frame done) and, as the GIC
 * would, delivers the interrupt (calls the handler fpga_csi.c registered) unless the CPU is masked (csi_irq_lock).
 *  - CPU mask = a flag (csi_irq_lock/unlock, attach/detach as the core's cpsid/cpsie); an interrupt arriving masked is
 *    delivered at unlock (as CPSR.I). While it waits, the world stands still (a masked section is a few instructions).
 *  - Delay: the interrupt of an event at e is delivered at e + d, d drawn per event: 0 … dmax × period (and with
 *    p_merge, period × [1, 2.5]: merges must be counted, not hidden). Events up to e + d happen before it.
 *  - INT_STA write-1-to-clear: a store leaves no marker bit (race.c's trick); the world settles it before every event.
 *  - The CSI writes a marker (0xDEAD0000 | n) at the slot start at VSYNC and the true frame number at frame done.
 * Consumer (as stream.c / p2rec.c): csi_ring_get all, check, hold a random number, release, csi_ring_poll, now and then
 * csi_ring_stat / csi_ring_now. Checks: the number in the slot = the ring's number (bad_no), the slot not being written
 * (writing), not given twice while held (dup), the CSI never latches a held slot (held_hit), numbers rise (jumps).
 * Polled (storm / dead line: line off) the world does not move inside a csi_ring_* call (on the device those take µs,
 * a frame takes ms); with the interrupt it moves anywhere — that is the test.
 * One JSON line per case for host/tests/test_csi_ring_irq.py. FRAMES=<n> scales the long case (default 1 000 000). */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <signal.h>
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#include "hw.h"
#include "fpga_csi.h"
#include "fpga_map.h"

#define CSI_BASE  0x01CB4000u
#define R_BUFA    (CSI_BASE + 0x50)
#define R_INTEN   (CSI_BASE + 0x70)
#define R_INTSTA  (CSI_BASE + 0x74)
#define R_ACC     (CSI_BASE + 0x94)
#define PLL_ISP   0x01C2002Cu
#define CCU_MISC  0x01C20130u                   /* P-9 B: bit 31 CSI_MISC — the 24 MHz of the frame clock counter (N1) */
#define MISC_INIT 0x00008105u                   /* other bits of 0x130 (CSI0_MCLK) set: a read-modify-write must keep them */

/* ---- registers ---- */
static struct { u32 a, v; } regs[64];
static volatile u32 nregs, last_addr, shadow, stuck;
static volatile u32 hw_acc, acc_fill, cnt_on = 1, cnt_bad_at;           /* the CSI's VSYNC counter (V3s 6.1.4.24) */
/* P-9 B: clk_gate (CSI_CLK_GATE=1 in the environment) — ITNL (23:0) runs only while CCU 0x130 bit 31 is set (N1, as the device
 * read it in P-9); cnt_on: 0 — CH_ACC reads 0; 1 — counts; 2 — VSYNCs counted (31:24) but ITNL always 0 (N4: no tick counter) */
static u32 clk_gate;
static u32 cnt_div = 1;                          /* CPU ticks (24 MHz) per tick of the CSI counter: 1 — fw/core as before; 2 — the device (P-9v2: 12 MHz) */
static volatile u64 hw_t_vs;
static u32 *cell(u32 addr)
{
	for (u32 i = 0; i < nregs; i++)
		if (regs[i].a == addr)
			return &regs[i].v;
	if (nregs >= 64)
		abort();
	regs[nregs].a = addr;
	regs[nregs].v = addr == PLL_ISP ? 0x90000000u : 0;
	return &regs[nregs++].v;
}
static volatile u64 now = 24000000;
static void settle(void)                        /* a store to INT_STA (no marker bit left) = write 1 to clear */
{
	if (last_addr == R_INTSTA && !(*cell(R_INTSTA) & 0x80000000u))
		shadow &= ~(*cell(R_INTSTA) & ~stuck);
	if (last_addr == R_ACC && *cell(R_ACC) != acc_fill && *cell(R_ACC) == 0)
		hw_acc = 0;                             /* writing 0 clears the count */
	last_addr = 0;
}
u32 *host_reg(u32 addr)
{
	settle();
	if (addr == R_INTSTA)
		*cell(R_INTSTA) = shadow | 0x80000000u;
	if (addr == R_ACC) {
		u64 d = now - hw_t_vs;
		int tick = cnt_on == 1 && (!clk_gate || (*cell(CCU_MISC) & 0x80000000u));
		if (!d)
			d = 1;                              /* a read is never in the tick of the VSYNC itself (the handler's entry and the
			                                       status read before it take > 1 tick of 24 MHz on the device) */
		d = (d + cnt_div - 1u) / cnt_div;       /* P-9v2: the device's CSI counter runs at 12 MHz (never 0 after a tick) */
		acc_fill = cnt_on ? (hw_acc & 0xFFu) << 24 | (tick ? (u32)(d > 0xFFFFFFu ? 0xFFFFFFu : d) : 0u) : 0;
		*cell(R_ACC) = acc_fill;
	}
	last_addr = addr;
	return cell(addr);
}

u64 time_ticks(void) { return now; }
u32 time_us(void) { return (u32)(now / 24u); }
u32 time_ms(void) { return (u32)(now / 24000u); }
void delay_us(u32 us) { now += (u64)us * 24u; }
void dcache_clean(const void *p, u32 len) { (void)p; (void)len; }
void dcache_invalidate(void *p, u32 len) { (void)p; (void)len; }
void dcache_clean_invalidate_all(void) { }
static volatile int stream_on;
static volatile u64 t_next_vs;
void fpga_bus_csi(void) { }
void fpga_bus_gpio(void) { stream_on = 0; }
void fpga_stream(int o) { if (o) { stream_on = 1; t_next_vs = now + 2400; } }
int fpga_map_kind(void) { return FM_SCOPE8; }
int fm_stream_lines(u32 lines) { (void)lines; return 0; }
u32 mm_deny_lo;                                 /* P-9 M N1: addresses from it upward are not in the R2 record (0 — everything is recorded) */
int memmap_in_rec(u32 addr, u32 len) { (void)len; return !mm_deny_lo || addr < mm_deny_lo; }

/* ---- GIC + CPU mask ---- */
static void (*volatile irq_fn)(void);
static volatile int line_on, cpu_masked = 1, in_world, gic_dead;
static volatile u32 deliveries, irq_storm_loops;
int csi_irq_attach(void (*fn)(void)) { irq_fn = fn; line_on = 1; cpu_masked = 0; return 1; }
void csi_irq_detach(void) { cpu_masked = 1; line_on = 0; }
void csi_irq_line_off(void) { line_on = 0; }
static int asserted(void) { return line_on && !gic_dead && irq_fn && (shadow & *cell(R_INTEN) & 0x82u); }
static void deliver(void)                       /* the CPU takes the IRQ (masked inside, as in IRQ mode); level: again */
{
	u32 n = 0;
	int m = cpu_masked;

	cpu_masked = 1;
	while (asserted()) {
		u32 la = last_addr;
		last_addr = 0;
		deliveries++;
		irq_fn();
		settle();
		last_addr = la;
		if (++n > 100000) {                     /* the core would hang here: never expected */
			irq_storm_loops++;
			break;
		}
	}
	cpu_masked = m;
}
u32 csi_irq_lock(void) { u32 m = (u32)cpu_masked; cpu_masked = 1; return m; }
void csi_irq_unlock(u32 m)
{
	if (m)
		return;
	in_world = 1;                               /* no world step while we look */
	cpu_masked = 0;
	if (asserted())
		deliver();
	in_world = 0;
}

/* ---- the CSI ---- */
static u64 T;                                   /* shortest frame time (ticks) */
static u32 var_mode, dmax_x1000, p_merge_x1000, stuck_at, nslots_g, discard_addr, slot_len;
static volatile int writing;
static volatile u32 wr_addr, wr_no, started, completed, completed_disc, real_merged, held_hit, last_latched, bufa_at_vs;
static volatile u64 t_done;
static u32 rs_w = 0x9E3779B9u;                  /* the world's random */
static u32 rnd_w(void) { rs_w ^= rs_w << 13; rs_w ^= rs_w >> 17; rs_w ^= rs_w << 5; return rs_w; }
static volatile u32 held_addr[CSI_RING_MAX], n_held;   /* written by the consumer only; the world reads (volatile: no copy in registers) */

static int is_held(u32 a)
{
	for (u32 i = 0; i < n_held; i++)
		if (held_addr[i] == a)
			return 1;
	return 0;
}

/* P-9 B1a (series.c of this harness): what the CSI writes at frame done / where a VSYNC latches; the FPGA stops after
 * w_stop_after frames (0x0654, 0 = never). Defaults: the ring cases above. */
static void (*fd_hook)(u32 addr, u32 no);
static void (*vs_hook)(u32 addr, u32 no);
static u32 w_stop_after;
static u64 next_event(void) { return writing && t_done <= t_next_vs ? t_done : t_next_vs; }

static void event(void)                         /* the one at next_event() */
{
	if (writing && t_done <= t_next_vs) {
		u32 no = wr_no;
		if (fd_hook)
			fd_hook(wr_addr, no);
		else
			memcpy((void *)(unsigned long)wr_addr, &no, 4);
		writing = 0;
		if (wr_addr == discard_addr)
			completed_disc++;
		else
			completed++;
		shadow |= 2u;
		return;
	}
	u32 a = *cell(R_BUFA) << 2, mk = 0xDEAD0000u | (started & 0xffffu);
	if (w_stop_after && started >= w_stop_after) {
		t_next_vs = ~0ull >> 1;                 /* the FPGA stood still after its N-th frame */
		return;
	}
	if (vs_hook)
		vs_hook(a, started);
	u64 L = var_mode ? T + (u64)(rnd_w() % 2000u) * T / 1000u : T;
	if (started && a == last_latched && a != discard_addr && *cell(R_BUFA) == bufa_at_vs)
		real_merged++;                          /* no new address since the VSYNC before: two frames, one slot */
	if (a != discard_addr && is_held(a))
		held_hit++;
	last_latched = a;
	bufa_at_vs = *cell(R_BUFA);
	wr_addr = a;
	wr_no = started++;
	memcpy((void *)(unsigned long)a, &mk, 4);
	hw_acc++;                                   /* 8 bit, wraps (never cleared during the ring) */
	if (cnt_bad_at && started == cnt_bad_at + 1u)
		hw_acc += 3u;                           /* the counter over-counts once (more than the timing allows): CSI_IRQ_CNTBAD */
	hw_t_vs = t_next_vs;
	writing = 1;
	t_done = t_next_vs + L - 6u;                /* 32 clocks of pause before the next VSYNC */
	t_next_vs += L;
	shadow |= 0x80u;
	if (stuck_at && started == stuck_at)
		stuck = 2u, shadow |= 2u;               /* storm: the frame done bit cannot be cleared any more */
}

static volatile int in_ring;                    /* the consumer is inside a csi_ring_* call */
static void world(int sig)
{
	(void)sig;
	if (in_world || !stream_on)
		return;
	if (!writing && t_next_vs >= (~0ull >> 2)) {   /* the FPGA stopped (w_stop_after): only what is pending is delivered */
		in_world = 1;
		settle();
		if (!cpu_masked && asserted())
			deliver();
		in_world = 0;
		return;
	}
	if (!line_on && in_ring)
		return;                                 /* polled (no interrupt): the poll's few instructions take no frame time —
		                                           the world never jumps between its time read and its status read */
	in_world = 1;
	settle();
	if (!(cpu_masked && asserted())) {          /* a masked CPU with a pending IRQ: the world waits for it */
		u64 e = next_event(), d;
		u32 r = rnd_w() % 1000u;
		if (p_merge_x1000 && r < p_merge_x1000)
			d = T + (u64)(rnd_w() % 1500u) * T / 1000u;
		else
			d = (u64)(rnd_w() % (dmax_x1000 + 1u)) * T / 1000u;
		while (next_event() <= e + d)
			event();
		if (e + d > now)
			now = e + d;
		if (!cpu_masked && asserted())
			deliver();
	}
	in_world = 0;
}

/* ---- the thread that interrupts ---- */
static pthread_t main_th;
static volatile u32 iter, run_gen;
static void *gen(void *x)
{
	u32 r = 12345u, last = 0;
	(void)x;
	while (run_gen) {
		while (run_gen && iter == last)
			sched_yield();
		last = iter;
		r ^= r << 13; r ^= r >> 17; r ^= r << 5;
		for (volatile u32 k = r % 400u; k; k--)
			;                                   /* lands anywhere in the next consumer pass */
		pthread_kill(main_th, SIGUSR1);
	}
	return 0;
}

static u32 cnt_bad_frame;                       /* scen(): frame at which the CSI's VSYNC counter jumps (0 = never) */
__attribute__((unused)) static void scen(const char *name, u32 frames, int var, u32 dmax, u32 pmerge, u32 stuck_frame, int dead, u32 lines, u32 nsl,
                 int cnt)
{
	u32 a, l, no, got = 0, bad_no = 0, wr_seen = 0, unflagged = 0, dup = 0, jumps = 0, jump_frames = 0, expect = 0, first = 1;
	u32 rc = 0xC0FFEEu, hold;
	struct csi_ring_stat rs;
	pthread_t th;

	memset(regs, 0, sizeof regs);
	nregs = 0; shadow = stuck = 0; last_addr = 0; hw_acc = 0; hw_t_vs = now; cnt_on = (u32)cnt; cnt_bad_at = cnt_bad_frame;
	*cell(CCU_MISC) = MISC_INIT;
	writing = 0; started = completed = completed_disc = real_merged = held_hit = 0; last_latched = 0; bufa_at_vs = 0;
	deliveries = irq_storm_loops = 0; n_held = 0; gic_dead = dead; line_on = 0; cpu_masked = 1; irq_fn = 0;
	var_mode = (u32)var; dmax_x1000 = dmax; p_merge_x1000 = pmerge; stuck_at = stuck_frame;
	T = (u64)lines * CSI_LINE * 24000000u / 118750000u;
	nslots_g = nsl;
	slot_len = CSI_PREFIX + lines * CSI_LINE;
	discard_addr = CAP_BUF_LO + nsl * slot_len + CSI_PREFIX;
	csi_ring_set_var(var);
	csi_ring_set_rate(118750000u);
	if (csi_ring_start(lines, nsl)) {
		printf("{\"case\":\"%s\",\"error\":\"start\"}\n", name);
		return;
	}
	run_gen = 1;
	pthread_create(&th, 0, gen, 0);
	hold = 0;
	while (completed + completed_disc < frames) {
		for (;;) {
			u32 tr;
			int g;
			in_ring = 1;
			g = csi_ring_get(&a, &l, &no);
			in_ring = 0;
			if (!g)
				break;
			memcpy(&tr, (void *)(unsigned long)a, 4);
			if (writing && a == wr_addr)
				wr_seen++;                      /* given while the CSI writes it */
			if ((tr & 0xFFFF0000u) == 0xDEAD0000u && tr != no)
				wr_seen++;
			if (is_held(a))
				dup++;
			if (l != lines * CSI_LINE || tr != no) {
				bad_no++;
				if (!(csi_ring_last_flags() & 1u))
					unflagged++;                /* wrong data without the frame's flag */
			}
			if (!first && no != expect) {
				jumps++;
				jump_frames += no - expect;
			}
			first = 0;
			expect = no + 1;
			got++;
			held_addr[n_held] = a;              /* entry first, then the count: the world reads both (n_held++ in one */
			n_held = n_held + 1;                /* expression may store the count first and show a stale entry) */
		}
		while (n_held > hold) {
			for (u32 i = 1; i < n_held; i++)    /* the oldest taken goes first (out of the list before the ring frees it) */
				held_addr[i - 1] = held_addr[i];
			n_held--;
			in_ring = 1;
			csi_ring_release();
			in_ring = 0;
		}
		rc ^= rc << 13; rc ^= rc >> 17; rc ^= rc << 5;
		hold = rc % (nsl - 4u);                 /* up to nslots − 5 held: latched + pending + the next one + one ready (a frame
		                                           done before this pass took the one before) — no loss by back-pressure */
		if ((rc & 63u) == 0) {
			u32 f, o;
			csi_ring_stat(&rs);
			csi_ring_now(&f, &o);
		}
		in_ring = 1;
		csi_ring_poll();
		in_ring = 0;
		iter++;
	}
	run_gen = 0;
	pthread_join(th, 0);
	csi_ring_stat(&rs);
	csi_ring_stop();
	u32 misc_stop = *cell(CCU_MISC);
	while (n_held) {
		csi_ring_release();
		n_held--;
	}
	printf("{\"case\":\"%s\",\"var\":%d,\"dmax_x1000\":%u,\"pmerge_x1000\":%u,\"nslots\":%u,\"lines\":%u,\"frames\":%u,"
	       "\"completed\":%u,\"completed_discard\":%u,\"got\":%u,\"ready_left\":%u,\"lost\":%u,\"missed_vs\":%u,"
	       "\"real_merged\":%u,\"polls_late\":%u,\"jumps\":%u,\"jump_frames\":%u,\"bad_no\":%u,\"writing\":%u,\"dup\":%u,"
	       "\"held_hit\":%u,\"unflagged\":%u,\"irq_n\":%u,\"deliveries\":%u,\"vs_irq\":%u,\"vs_bufa_max_us\":%u,\"vs_gap_max_us\":%u,"
	       "\"period_us\":%u,\"poll_gap_max_us\":%u,\"irq_flags\":%u,\"vs_resets\":%u,\"hang\":%u,\"cpu_masked_after\":%d,"
	       "\"line_on_after\":%d,\"cnt_on\":%u,\"period_ticks\":%u",
	       name, var, dmax, pmerge, nsl, lines, frames, completed, completed_disc, got, rs.ready, rs.lost, rs.missed_vs,
	       real_merged, rs.polls_late, jumps, jump_frames, bad_no, wr_seen, dup, held_hit, unflagged, rs.irq_n, deliveries, rs.vs_irq,
	       rs.vs_bufa_max_us, rs.vs_gap_max_us, rs.period_us, rs.poll_gap_max_us, rs.irq_flags, rs.vs_resets,
	       irq_storm_loops, cpu_masked, line_on, cnt_on, (u32)T);
#ifdef CSI_IRQ_NOITNL                           /* P-9 B: only the mcpscope app copy has these */
	printf(",\"lat_max_ticks\":%u,\"cnt_used\":%u,\"itnl_zero\":%u,\"misc_before\":%u,\"misc_after\":%u,\"misc_stop\":%u,"
	       "\"csi_en\":%u", rs.lat_max_ticks, rs.cnt_used, rs.itnl_zero, rs.misc_before, rs.misc_after, misc_stop, rs.csi_en);
#else
	(void)misc_stop;
#endif
	printf("}\n");
	fflush(stdout);
}

#ifndef IRQ_NO_MAIN
int main(int argc, char **argv)
{
	u32 big = getenv("FRAMES") ? (u32)strtoul(getenv("FRAMES"), 0, 0) : 1000000u;
	struct sigaction sa;
	void *m = mmap((void *)(unsigned long)CAP_BUF_LO, CAP_BUF_HI - CAP_BUF_LO, PROT_READ | PROT_WRITE,
	               MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
	(void)argc; (void)argv;
	clk_gate = getenv("CSI_CLK_GATE") && atoi(getenv("CSI_CLK_GATE"));
	cnt_div = getenv("CSI_CNT_12M") && atoi(getenv("CSI_CNT_12M")) ? 2u : 1u;
	if (m != (void *)(unsigned long)CAP_BUF_LO) {
		printf("{\"case\":\"mmap\",\"error\":\"no memory at CAP_BUF_LO\"}\n");
		return 2;
	}
	main_th = pthread_self();
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = world;
	sa.sa_flags = SA_RESTART;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGUSR1, &sa, 0);
	/* name, frames, var, dmax ‰ of the period, merge ‰, stuck at frame, dead line, lines, slots, CSI VSYNC counter */
	scen("irq_long", big, 0, 900, 0, 0, 0, 128, 8, 1);           /* ≥ 10^6 frames, delay 0 … 0.9 period */
	scen("irq_var", big / 10u, 1, 900, 0, 0, 0, 128, 8, 1);       /* Rice: frame time 1 … 3 shortest */
	scen("irq_fast", big / 10u, 0, 900, 0, 0, 0, 16, 8, 1);       /* short frames (0.8 ms) */
	scen("irq_merge", big / 10u, 0, 900, 100, 0, 0, 128, 8, 1);   /* 10 % of the interrupts 1 … 2.5 periods late */
	scen("irq_nocnt", big / 10u, 0, 900, 0, 0, 0, 128, 8, 0);     /* the counter reads 0: timing rule (upper bound) */
	scen("irq_nocnt_short", big / 10u, 0, 10, 0, 0, 0, 128, 8, 0);    /* … with delays ≤ 1 % of the period (66 µs) */
	cnt_bad_frame = 5000u;
	scen("irq_cntbad", 20000u, 0, 900, 0, 0, 0, 128, 8, 1);     /* the counter jumps once: not trusted from then, marked */
	cnt_bad_frame = 0;
	scen("irq_storm", 20000u, 0, 900, 0, 5000u, 0, 128, 8, 1);    /* frame done stuck from frame 5000 */
	scen("irq_dead", 20000u, 0, 900, 0, 0, 1, 128, 8, 1);         /* the line never reaches the CPU */
	scen("irq_noitnl", 20000u, 0, 900, 0, 0, 0, 128, 8, 2);       /* P-9 B: VSYNCs counted, ITNL always 0 (N4) */
	return 0;
}
#endif
