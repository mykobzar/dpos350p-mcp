/* T-057 (r8, G3, T-R3): a VSYNC between the INT_STA read and the BUFA write of a poll
 * (fw/core/fpga_csi.c csi_ring_poll: status read at :317, written back at :333, the next slot's address written at :387).
 * From analysis2 h/race.c. The real fpga_csi.c on x86; the CSI as in main.c (VSYNC latches BUFA, frame done just before the next
 * VSYNC, the true frame number written at the slot), INT_STA write-1-to-clear (a read leaves a marker bit 31 in the cell the
 * core never writes; the next access tells a store from a read). The window: the BUFA access costs W ticks and the CSI catches
 * up before the address lands, so a VSYNC in it latches the OLD address.
 * One record: polls every period / 5; at poll 100 one poll is skipped and the next lands W × x before the VSYNC after the next
 * one — the poll gap is just over a period (G1) and, for x < 1, that VSYNC falls into the window (G3).
 * One JSON line per case for host/tests/test_csi_ring_var.py: bad_no = frames given whose slot holds another frame; stale = of
 * them, slots not written on this round (never written, or a frame ≥ nslots older); flagged = of the bad ones, frames with a
 * flag (csi_ring_last_flags). The known behaviour today: a stale slot without a flag (T-R4 is the fix). */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include "hw.h"
#include "fpga_csi.h"
#include "fpga_map.h"

#define CSI_BASE  0x01CB4000u
#define R_BUFA    (CSI_BASE + 0x50)
#define R_INTSTA  (CSI_BASE + 0x74)
#define PLL_ISP   0x01C2002Cu

static u64 now = 24000000, T, t_next_vs, t_done, W;
static int on, writing;
static u32 shadow, last_addr, wr_addr, wr_no, started;
static struct { u32 a, v; } regs[64];
static u32 nregs;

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

static void catch_up(void)
{
	while (on) {
		u64 te = writing && t_done <= t_next_vs ? t_done : t_next_vs;
		if (te > now)
			break;
		if (writing && te == t_done) {
			memcpy((void *)(unsigned long)wr_addr, &wr_no, 4);
			shadow |= 2u;
			writing = 0;
		} else {
			wr_addr = *cell(R_BUFA) << 2;
			wr_no = started++;
			writing = 1;
			t_done = t_next_vs + T - 32u * 24u / 118u - 1u;
			t_next_vs += T;
			shadow |= 0x80u;
		}
	}
}

static void settle(void)                        /* a store to INT_STA (no marker bit left) = write 1 to clear */
{
	if (last_addr == R_INTSTA && !(*cell(R_INTSTA) & 0x80000000u))
		shadow &= ~*cell(R_INTSTA);
	last_addr = 0;
}

u32 *host_reg(u32 addr)
{
	settle();
	if (addr == R_BUFA && on) {                 /* the code between the status read and the address write */
		now += W;
		catch_up();
	}
	if (addr == R_INTSTA) {
		catch_up();
		*cell(R_INTSTA) = shadow | 0x80000000u;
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
void fpga_bus_csi(void) { }
void fpga_bus_gpio(void) { on = 0; }
void fpga_stream(int o) { if (o) { now += 240; on = 1; t_next_vs = now + 2400; } }
int fpga_map_kind(void) { return FM_SCOPE8; }
int fm_stream_lines(u32 lines) { (void)lines; return 0; }
int memmap_in_rec(u32 addr, u32 len) { (void)addr; (void)len; return 1; }

static void poll_w1c(void)
{
	csi_ring_poll();
	settle();
}

/* x100: the late poll lands W × x100 / 100 before the VSYNC (0 = no late poll); w_ticks: window width (24 = 1 µs) */
static void one(const char *name, u32 x100, u32 w_ticks, u32 rate)
{
	u32 lines = 128, nsl = 6, a, l, no, got = 0, bad = 0, stale = 0, flagged = 0, first_bad = 0;
	struct csi_ring_stat s;

	memset((void *)(unsigned long)CAP_BUF_LO, 0xEE, CAP_BUF_HI - CAP_BUF_LO);
	W = w_ticks;
	T = (u64)lines * CSI_LINE * 24000000u / rate;
	on = writing = 0;
	shadow = started = 0;
	csi_ring_set_var(0);
	csi_ring_set_rate(rate);
	if (csi_ring_start(lines, nsl)) {
		printf("{\"case\":\"%s\",\"error\":\"start\"}\n", name);
		return;
	}
	settle();
	shadow = 0;
	for (u32 st = 0; st < 400; st++) {
		if (x100 && st == 100) {                /* skip a poll: the next one just before the VSYNC after the coming one */
			catch_up();
			now = t_next_vs + T - W * x100 / 100u;
		} else
			now += T / 5;
		poll_w1c();
		while (csi_ring_get(&a, &l, &no)) {
			u32 tr;
			memcpy(&tr, (void *)(unsigned long)a, 4);
			if (tr != no) {
				if (!bad)
					first_bad = no;
				bad++;
				if (tr == 0xEEEEEEEEu || tr + nsl <= no)
					stale++;
				if (csi_ring_last_flags())
					flagged++;
			}
			got++;
			csi_ring_release();
			settle();
		}
	}
	csi_ring_stat(&s);
	csi_ring_stop();
	printf("{\"case\":\"%s\",\"x100\":%u,\"w_ticks\":%u,\"got\":%u,\"started\":%u,\"lost\":%u,\"missed_vs\":%u,\"polls_late\":%u,"
	       "\"vs_resets\":%u,\"poll_gap_max_us\":%u,\"period_us\":%u,\"bad_no\":%u,\"first_bad\":%u,\"stale\":%u,\"flagged\":%u}\n",
	       name, x100, w_ticks, got, started, s.lost, s.missed_vs, s.polls_late, s.vs_resets, s.poll_gap_max_us, s.period_us, bad,
	       first_bad, stale, flagged);
}

int main(void)
{
	void *m = mmap((void *)(unsigned long)CAP_BUF_LO, CAP_BUF_HI - CAP_BUF_LO, PROT_READ | PROT_WRITE,
	               MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
	if (m != (void *)(unsigned long)CAP_BUF_LO) {
		printf("{\"case\":\"mmap\",\"error\":\"no memory at CAP_BUF_LO\"}\n");
		return 2;
	}
	one("race_none", 0, 24, 118750000u);        /* polls every period / 5: nothing */
	one("race_in_1us", 50, 24, 118750000u);     /* window 1 µs, the VSYNC 0.5 µs after the status read: in the window */
	one("race_out_1us", 200, 24, 118750000u);   /* the VSYNC 1 µs after the address write: out of it (only the gap of G1) */
	one("race_in_10us", 50, 240, 118750000u);
	one("race_out_10us", 150, 240, 118750000u);
	one("race_in_1us_1200", 50, 24, 150000000u);
	return 0;
}
