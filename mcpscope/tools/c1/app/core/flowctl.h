/* R3 automatic decimation (STREAM_OPEN arg3 policy 1, docs/45 §0.7, docs/51 1.6): the decisions only — no hardware, no
 * stream state. fw/core/stream.c (flow_step) feeds it the CSI ring state and its byte / CPU counters at frame boundaries and
 * carries out a change; the x86 model fw/tools/csi_ring_host (scen_flow) runs the same code against the real fpga_csi.c.
 *
 * T-035 (r6, 2026-11-14): no gaps at the start and in the steady state.
 *  - Start from below: the first N is the smallest power of two whose WORST output fits FC_FIT_PCT of the channel's start
 *    capacity (raw: the CSI rate / N, input independent; block G: 2 bytes per element, an upper bound for any signal), never
 *    below the asked start N. The old start at N = 1 overran the 5-frame ring in the first 0.6 s (r3/r5: 4 gaps, 7 frames).
 *  - Down early: one step (N × 2) as soon as the backlog (frames captured, not yet sent: ready + taken) reaches
 *    nslots − 2 — one frame of margin before the ring has no free slot at a VSYNC (backlog nslots − 1). A further step only
 *    once the frames taken at the old N are sent and the backlog still grows past the level of the last step (or a frame
 *    was lost): the frames draining at the old N say nothing of the new N (r5: the loss while draining forced a second
 *    step, N = 8 for 2 s). A step down also caps the capacity estimate at the old N's worst output (that much did not go
 *    through), so the same step up waits until the estimate is restored (45 s) — no up/down swing on a slow channel.
 *  - Up late: after up_hold ms with the channel not the bottleneck (≥ 2 s, doubled after a step up that had to be undone,
 *    ≤ 60 s), only when the doubled worst output fits FC_FIT_PCT of the measured capacity and the CPU share stays ≤ 70 %.
 * Rates: N = 1 << log2 (raw, the CPU decimates whole frames when it takes them), N = g_n << log2 (block G in the FPGA). */
#pragma once
#include "hw.h"

#define FC_FIT_PCT       85u                    /* output ≤ 85 % of the channel capacity (start and step up) */
#define FC_CPU_UP_PM     700u                   /* raw: CPU share (decimation + CRC + copy) after a step up ≤ 70 % */
#define FC_UP_HOLD_MS    2000u                  /* a step up after the channel was not the bottleneck this long */
#define FC_UP_HOLD_MAX   60000u
#define FC_CAP_RESTORE_MS 45000u                /* a capacity estimate lowered by an overload goes back after this long */

struct fc_cfg {
	u32 src;                                    /* raw: CSI bytes/s at N = 1; G: elements/s into G */
	u32 g_n;                                    /* 0 = raw (CPU decimation); else G N at log2 0 */
	u32 max_log2;                               /* N ≤ (g_n or 1) << max_log2 */
	u32 cap0;                                   /* channel capacity at the start, bytes/s (USB 45 MB/s, Wi-Fi 8 MB/s) */
};

struct fc {
	struct fc_cfg c;
	u32 log2;                                   /* in force */
	u32 t_change, t_busy, up_hold_ms, last_up;  /* ms */
	u32 lost, b_down;                           /* ring lost count seen; backlog at the last step down (0 = none since calm) */
	u32 old_until;                              /* frames sent (fc_in.sent) once those taken at the old N are gone */
	u32 w_t0, w_bytes, w_cpu, w_n, w_busy;      /* 1-s measuring window */
	u32 cap, t_cap_low, cpu_pm;                 /* channel capacity bytes/s (STREAM_STAT [35]); CPU share ‰ ([36]) */
};

struct fc_in {
	u32 now;                                    /* ms */
	u32 nslots, ready, taken, lost;             /* csi_ring_stat */
	u32 sent;                                   /* frames given back to the ring so far (sent; differences only) */
	u32 bytes;                                  /* bytes sent so far (any wrap: differences only) */
	u32 cpu_us;                                 /* CPU µs in decimation + CRC + copy so far (differences only) */
};

/* Worst output at log2 k, bytes/s. */
u64 fc_worst(const struct fc_cfg *c, u32 k);
/* The first log2: smallest k ≥ start_log2 (≤ max_log2) with fc_worst ≤ FC_FIT_PCT of cap0; max_log2 when none fits. */
u32 fc_start_log2(const struct fc_cfg *c, u32 start_log2);
void fc_init(struct fc *f, const struct fc_cfg *c, u32 start_log2, u32 now);
/* Block G: the ring was started again at the new N (stream.c g_restart) — its backlog starts from 0, the level of the
 * last step down no longer applies, and every frame taken before is sent (sent = fc_in.sent now). */
void fc_ring_restart(struct fc *f, u32 sent);
/* One check (between frames). → +1: rate down (log2 + 1), −1: rate up (log2 − 1), 0: no change; f->log2 is updated. */
int fc_step(struct fc *f, const struct fc_in *in);
