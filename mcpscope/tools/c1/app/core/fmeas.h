/* Measurements over one FAST frame (one channel, one sequence of samples in time order): min, max, mean, RMS about the mean,
 * rising crossings of the mean with hysteresis, period (Ch-036 §6.1; formulas of the former core/p1meas.c + core/p1frame.c
 * measure(), bit-exact with them). Pure functions over memory: no registers, no pins. NEON must not be used from an
 * interrupt handler (C/ANALYSIS-r9-csi-irq.md:52) — call from the application loop only. */
#pragma once
#include "hw.h"

#define FM_MAX_N 65535u                 /* longest frame: (sum² << 16) must fit u64; the largest FAST frame is 48 640 samples */

struct fm_stats { u32 vmin, vmax, sum; u64 sq; };
struct fm_edges { u32 edges, first, last; };   /* first/last: index of the first/last rising crossing */
struct fm_result {                      /* Ch-036 §6 (+16): 16 bytes of measurements of one frame */
	u8 vmin, vmax;
	u16 edges;                          /* rising crossings (saturates at 65535) */
	s32 mean_q8;                        /* codes × 256 */
	u32 rms_q8;                         /* standard deviation, codes × 256 */
	u32 period_q8;                      /* samples × 256; 0 = fewer than 2 crossings */
};

/* b: 16-byte aligned, n ≥ 0 samples. */
void fm_stats(const u8 *b, u32 n, struct fm_stats *o);
/* crossings of hi after being below lo; the first state is "above" if b[0] > hi. */
void fm_edges(const u8 *b, u32 n, u32 hi, u32 lo, struct fm_edges *o);
/* all of it: → 0 ok, -1 if n == 0 or n > FM_MAX_N (r zeroed). */
int fm_measure(const u8 *b, u32 n, struct fm_result *r);
/* the 16 bytes of the SERIES_TABLE record, little endian: u8 min, u8 max, u16 edges, s32 mean, u32 rms, u32 period. */
void fm_pack(const struct fm_result *r, u8 out[16]);
