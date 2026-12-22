/* CSI1 receiver (0x01CB4000) + its DMA for the FPGA stream (fw/core/fpga_csi.md). No firmware calls. */
#pragma once
#include "hw.h"

#define CSI_LINE      6144u                     /* scope8 stream line (reg 0x7E), bytes; CSI HSIZE */
#define CSI_MAX_LINES 8191u                     /* 13-bit VSIZE field */

/* Capture buffer: the whole pool 0 (mem_alloc no longer hands it out). 30 MiB = 5120 lines. */
#define CAP_BUF_LO MEM_POOL0_LO
#define CAP_BUF_HI MEM_POOL0_HI

struct csi_result {
	u32 addr, len, lines;                       /* where the frame went */
	u32 ticks;                                  /* 24 MHz ticks from capture start to frame done (or timeout) */
	u32 err;                                    /* 0 ok, 1 timeout, 2 bad args, 3 clock (PLL) did not lock */
	u32 int_sta;                                /* CSI CH0_INT_STA at the end (bit1 frame done, bits 2-4 FIFO overflow) */
	u32 buf_sta;                                /* CSI CH0_BUF_STA */
};

int csi_setup(u32 line_bytes, u32 lines);       /* clocks (as firmware csi_clk_init), module reset, format, sizes; 0 ok */
/* One frame of `lines` × CSI_LINE bytes to dst (64-byte aligned, inside DRAM). Bus goes to CSI, PE1 = 1 for the frame,
 * back to command mode after. The FPGA must be set up already (stream register written by the caller). */
int csi_capture(void *dst, u32 lines, u32 timeout_ms, struct csi_result *res);
/* The same, without the full set/way cache pass: the caller cleaned + invalidated the destination by address before
 * (dcache_clean_invalidate) and nothing writes there through the cache until the capture is done (R1, docs/56 §4). */
int csi_capture_ranged(void *dst, u32 lines, u32 timeout_ms, struct csi_result *res);

/* Continuous video capture into a ring of `nslots` frames of `lines` × CSI_LINE in the capture buffer (+ one discard slot).
 * scope8 >= 0xC2DA with reg 0x56 = lines (VSYNC per frame) and the stream mode (0x7E) set by the caller first. Bus → CSI,
 * PE1 = 1 until csi_ring_stop. T-065: served by the CSI interrupt (GIC 116; CPU IRQs open only while the ring runs, the
 * next slot's address written first in the handler); without the interrupt (storm, dead line, harness) csi_ring_poll()
 * at least once per frame (VSYNC → next address). */
#define CSI_RING_MAX 64
/* Slot layout (zero-copy USB, docs/51 1.1): every frame has CSI_PREFIX bytes in front of it that belong to the consumer —
 * [0, 480) zeros (padding of the block of the frame before), [480, 512) free for a 32-byte block header — and the 480 bytes
 * after the frame end are zeros (the next slot's prefix; the last slot has its own tail). The CSI never writes there. */
#define CSI_PREFIX   512u
struct csi_ring_stat { u32 on, lines, fbytes, nslots, started, lost, of_err, polls_late, ready, taken;
	u32 missed_vs, poll_gap_max_us, bad_frames;   /* VSYNCs merged by a late poll (counted lost); longest poll gap; frames with FIFO overflow */
	u32 first_vs_us, period_us;                 /* W-3 (r7): ring start → the poll that saw the first VSYNC (0 = none yet;
	                                               the VSYNC itself came within that poll's gap); frame period used by the
	                                               rule, µs — 0 when the clock is not known (csi_ring_set_rate(0), W-3 ESK:
	                                               the rule then runs on the assumed 118.75 MB/s) or the frame time is not
	                                               constant (csi_ring_set_var(1), FPGA Rice: VSYNC timing is not checked,
	                                               vs_resets stays 0) — in both the lost-frame count is not checked */
	u32 vs_resets;                              /* W-3 SEC 2: times the VSYNC timing did not fit the period ± CSI_PERIOD_TOL
	                                               (the bounds were reset to the poll gap): lost-frame count unreliable;
	                                               T-065: +1 also when the interrupt is given up (storm / line dead) */
	/* T-065 (r9): the ring served by the CSI interrupt (GIC 116) */
	u32 irq_n;                                  /* interrupts of line 116 taken while the ring ran */
	u32 vs_irq;                                 /* VSYNCs handled (BUFA written) by the interrupt handler */
	u32 vs_bufa_max_us;                         /* longest VSYNC → BUFA write, µs: an UPPER bound (the VSYNC came after the
	                                               last status read without it; constant rate: also ≥ the period lattice) */
	u32 vs_gap_max_us;                          /* longest time between two VSYNCs handled (≈ period; ≈ 2 periods = a merge) */
	u32 irq_flags;                              /* CSI_IRQ_*: how the ring was served */
	/* P-9 B1a (series, csi_ring_start_series): Ts-5 — VSYNC → frame done of one frame (CH_ACC 23:0 read at frame done, only
	 * when the CSI counter is trusted and the status had no VSYNC with it), CSI counter ticks = 12 MHz (P-9v2); 0/0 = none measured */
	u32 fd_min_ticks, fd_max_ticks, fd_n;
	u32 fp_min_ticks, fp_max_ticks, fp_n;       /* P-9 M: fd minus ITNL at the VSYNC of the same frame (upload without the handler's delay), 12 MHz ticks; fp_n = frames measured */
	u32 q_drop;                                 /* series ring: completed frames the consumer had not taken before the queue
	                                               wrapped (counted, the consumer skips them) */
	/* P-9 B (O4(a), Ts-5): ticks, not µs, and what tells "0" from "not measured" */
	u32 lat_max_ticks;                          /* vs_bufa_max_us in CSI counter ticks, 12 MHz (exact with the counter, else the upper bound / 2) */
	u32 cnt_used, itnl_zero, fd_zero;           /* VSYNCs counted by the CSI; of them / of the frame-done reads: ITNL = 0 */
	u32 cnt_raw, fd_raw;                        /* raw CH_ACC (0x01CB4094) at the last VSYNC / at the last frame done */
	u32 misc_before, misc_after;                /* raw CCU 0x01C20130 before / after ring_go's write (bit 31 CSI_MISC) */
	u32 csi_en, frm_clk_cnt; };                 /* raw CSI_EN (0x01CB4000), FRM_CLK_CNT (0x01CB4090): now, or at the stop */
#define CSI_IRQ_ON    1u                        /* the ring was served by the interrupt (else: polled, as before T-065) */
#define CSI_IRQ_STORM 2u                        /* interrupt storm: line 116 switched off, the ring polled from then on */
#define CSI_IRQ_DEAD  4u                        /* a status bit stood 2 ms with no interrupt taken: line off, polled */
#define CSI_IRQ_NOCNT 8u                        /* the CSI's VSYNC counter (CH_ACC) did not count: timing rule as before */
#define CSI_IRQ_CNTBAD 16u                      /* its count left the timing bounds once: not trusted, timing rule, marked */
#define CSI_IRQ_NOITNL 32u                      /* P-9 B: ITNL (CH_ACC 23:0) read 0 — the CSI counter does not run: no
                                                   exact VSYNC time (VSYNC → BUFA stays the timing bound), no Ts-5 value */
/* T-065 (r9): interrupt glue (fw/core/irq.c on the device). fpga_csi.c has weak defaults: attach returns 0 — no interrupt,
 * the ring is polled exactly as before (the x86 harnesses that do not model the GIC). The handler and all it calls are
 * integer only (no VFP/NEON: exc_irq does not save the FPU, rice.c / decim.c may be interrupted). */
int  csi_irq_attach(void (*fn)(void));          /* register on GIC 116 (level), enable it, open CPU IRQs; 1 = done */
void csi_irq_detach(void);                      /* mask CPU IRQs, then disable GIC 116 (and clear its pending state) */
void csi_irq_line_off(void);                    /* GIC 116 off only (from the handler: storm) */
u32  csi_irq_lock(void);                        /* mask CPU IRQs; returns the state to give back to csi_irq_unlock */
void csi_irq_unlock(u32 s);
/* Before csi_ring_start*: stream bytes/s (expected frame time). 0 = the clock is not known (W-3 ESK): the rule uses
 * 118.75 MB/s (95 MHz) and csi_ring_stat says period_us = 0, so the PC does not take the lost-frame count as checked. */
void csi_ring_set_rate(u32 bytes_per_s);
/* W-3 (r7, T-D 1): bytes/s of the one-lane scope8 stream from the actual CLK0 (ms5351_clk0_mhz(), mHz; 0 = not known to the
 * core — never set by it or the last write missed an ACK — → 0: csi_ring_set_rate(0), period not known, W-3 ESK). Sample rate = 10 × CLK0 (TB_SET 950 000 kS/s ↔ CLK0 95 MHz), one lane of 8 → CLK0 × 1.25:
 * 80 MHz → 100 MB/s, 95 → 118.75, 120 → 150. Callers: csi_ring_set_rate(csi_stream_rate(ms5351_clk0_mhz())) before every
 * csi_ring_start* (stream csi, G restart, R2). */
static inline u32 csi_stream_rate(u64 clk0_mhz)
{
	return clk0_mhz ? (u32)((clk0_mhz * 5u + 2000u) / 4000u) : 0u;
}
/* T-021 (r5): the frame time is not constant when the FPGA Rice coder feeds the stream — PCLK runs only while the FIFO has
 * data (scope8.v st_fifo), so a frame of fbytes takes fbytes / (compressed bytes per second): 4.7 MB at B = 6 on a quiet input
 * took ~270 ms, not 39.7 ms. var = 1 (before csi_ring_start*; kept until changed): fbytes / rate is only the SHORTEST frame time
 * (the coder gives at most 2 bytes per SCLK = the raw rate). 0 = constant rate (raw stream). */
void csi_ring_set_var(int var);
/* VSYNCs merged into the one this poll sees (frames that began unseen: counted lost). period = fbytes / rate in ticks.
 * Every VSYNC after the last one seen came after the poll before (else that poll saw it), so the k VSYNCs since then lie in
 * (poll before, this poll], at least the shortest period apart; k − 1 of them were merged. An UPPER bound is counted: a frame
 * lost without a mark is data spoiled silently, a false loss is only an empty frame on the PC (security review of W-3).
 * The period is known to CSI_PERIOD_TOL (the actual CLK0, the 24 MHz timer, the pause between frames): pmin / pmax.
 * poll_dt = this poll − the poll before (the first poll after the ring start: − the start; 0 = none).
 * Constant rate: k ≤ floor((now − vs_lo) / pmin), vs_lo = the earliest the last VSYNC seen could have come (fpga_csi.c;
 * since_lo = 0: none seen yet), and k ≤ floor((poll_dt − 1) / pmin) + 1 — so a poll gap up to pmin hides none, whatever the
 * time since the last VSYNC (W-3, r7, T-D 2: the rule before took the VSYNC interval from the poll moments, so a poll
 * 0.5…1 period late was a false loss); a first poll more than pmin late counts the overwritten first
 * frames (T-D 3).
 * Variable rate (T-021): the time since the last VSYNC says nothing (r4: every 270-ms Rice frame was taken for 7 frames);
 * the poll gap bound only: (poll_dt − 1) / period. */
#define CSI_PERIOD_TOL 400u                     /* bounds ±1/400 = ±0.25 % (the CLK0 plan is a few Hz off, the 24 MHz timer
                                                   and the pause between frames inside); a larger error → vs_resets */
#define CSI_VS_SLACK   48u                      /* 2 µs: a VSYNC may latch between the time read and the status read */
static inline u64 csi_period_min(u64 period) { return period - period / CSI_PERIOD_TOL; }
static inline u64 csi_period_max(u64 period) { return period + period / CSI_PERIOD_TOL + 1u; }
static inline u32 csi_ring_missed(u64 since_lo, u64 poll_dt, u64 period, int var)
{
	u64 pmin, k, k2;

	if (!period || !poll_dt)
		return 0;
	if (var)
		return poll_dt > period ? (u32)((poll_dt - 1) / period) : 0;
	pmin = csi_period_min(period);
	k2 = (poll_dt - 1) / pmin + 1;
	k = since_lo ? since_lo / pmin : k2;
	if (k > k2)
		k = k2;
	return k > 1 ? (u32)(k - 1) : 0;
}
/* P-9 B1a: series of FAST frames into processor memory (Ch-036). Slots WITHOUT the 512-byte prefix: slot i =
 * base + i × lines × CSI_LINE (64-byte aligned, contiguous), discard = a separate frame-size area (never a slot). The slot for
 * the frame after next is the NEXT IN ORDER (no search in the handler): ring = 0 — slots 0 … nslots − 1 once each, then the
 * discard slot (the FPGA stops itself after N, 0x0654); ring = 1 — cyclic over nslots (≥ 3): the CSI writes over the oldest
 * frame, so with nslots = N + 2 the last N completed frames are never written (latched + pending are the other two).
 * Frames are not released: csi_ser_take gives each completed frame once, in order (no cache operation — the caller
 * invalidates what it reads), csi_ser_valid says whether the slot still holds that frame (ring: it may have been reused). */
#define CSI_SER_MAX 1024u                       /* slots of a series */
#define CSI_QLEN    1024u                       /* completed-frame queue (power of 2); ≥ CSI_RING_MAX, ≥ CSI_SER_MAX */
int  csi_ring_start_series(u32 lines, u32 base, u32 nslots, u32 discard, int ring);   /* 0 ok, 2 bad args, 3 clock */
/* P-9 B1b: the same over two chunks — slots 0 … n1 − 1 from base, n1 … nslots − 1 from base2 (each contiguous, 64-aligned,
 * in [MEM_POOL0_LO, 0x43800000), off the framebuffer sections 0x41F00000 … 0x42100000, not overlapping each other or the
 * discard slot). n1 = nslots: one chunk (base2 unused). Slot order = the order frames are written. */
int  csi_ring_start_series2(u32 lines, u32 base, u32 n1, u32 base2, u32 nslots, u32 discard, int ring);
int  csi_ser_take(u32 *slot, u32 *frame_no, u32 *flags, u64 *t_done);   /* 1 = a frame; flags bit 0 CSI FIFO overflow */
#define CSI_SER_REUSED 0x100u                   /* csi_ser_take flags: the slot already holds a newer frame (cyclic, consumer late) */
int  csi_ser_valid(u32 slot, u32 frame_no);     /* 1: the slot still holds this frame (complete, not reused) */
u32  csi_ser_addr(u32 slot);                    /* data address of a slot (series) */
int  csi_ring_idle(void);                       /* running and no frame being written (its frame done seen after its VSYNC) */
u64  csi_ring_vs_ticks(void);                   /* time of the last VSYNC seen (start of the frame being written) */
int  csi_ring_now(u32 *frame_no, u32 *byte_off);  /* frame being written and the byte now (from the last VSYNC seen; ± poll gap) */
u32  csi_ring_last_flags(void);                 /* the frame from the last csi_ring_get: bit 0 = CSI FIFO overflow while written */
u32  csi_ring_slots_fit(u32 lines);             /* how many slots (without the discard slot) fit the capture buffer, ≤ MAX */
int  csi_ring_start(u32 lines, u32 nslots);     /* 0 ok, 2 bad args, 3 clock */
int  csi_ring_start_slots(u32 lines, const u32 *slot, u32 nslots);   /* slots anywhere (R2): slot[nslots] = discard */
/* With the interrupt (CSI_IRQ_ON): nothing but a check that the line delivers (a status bit standing 2 ms with no interrupt
 * taken → the line is given up and the ring polled, CSI_IRQ_DEAD). Without it: the poll as before (at least once per frame). */
void csi_ring_poll(void);
/* The next complete frame not taken yet (oldest first; cache invalidated); 0 = none. Several frames may be taken at once. */
int  csi_ring_get(u32 *addr, u32 *len, u32 *frame_no);
void csi_ring_release(void);                    /* frees the oldest taken frame (frames are released in the order taken) */
void csi_ring_stop(void);
int  csi_ring_running(void);
void csi_ring_stat(struct csi_ring_stat *s);
