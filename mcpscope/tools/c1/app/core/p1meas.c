/* R1 measurements over one scope8 segment (8 lanes × 6140 samples, lane-major), fast (docs/56 §4b): one vector pass for
 * min/max/sum/sum of squares (u32 accumulators per vector lane — no u64 in the loop), and the edge count by the same
 * hysteresis state machine as before, but 16 sample columns (128 samples) at a time are skipped when they hold no sample
 * that could change the state. Bit-exact with the former p1frame.c measure() (test: fw/tools/p1_host, p1meas check).
 * GCC generic vectors (as rice.c): NEON on the device (mk.sh builds this file with -mfpu=neon), SSE on the PC. */
#include "hw.h"
#include "p1meas.h"

typedef u8 v16 __attribute__((vector_size(16)));
typedef u8 v8b __attribute__((vector_size(8)));
typedef unsigned short v8h __attribute__((vector_size(16)));
typedef unsigned short v4h __attribute__((vector_size(8)));
typedef u32 v4w __attribute__((vector_size(16)));

void rice_simd_init(void);              /* rice.c: FPU/NEON on (idempotent) */

static inline v4w widen_lo(v8h x) { return __builtin_convertvector(__builtin_shufflevector(x, x, 0, 1, 2, 3), v4w); }
static inline v4w widen_hi(v8h x) { return __builtin_convertvector(__builtin_shufflevector(x, x, 4, 5, 6, 7), v4w); }

void p1m_stats(const u8 *b, u32 lanes, u32 stride, u32 n, struct p1m_stats *o)
{
	static int simd;
	v16 mn, mx;
	v4w s = { 0, 0, 0, 0 }, q = { 0, 0, 0, 0 };
	u32 l, i, vmin = 255, vmax = 0, sum = 0, k;
	u64 sq = 0;

	if (!simd) {
		rice_simd_init();
		simd = 1;
	}
	for (k = 0; k < 16; k++) {
		mn[k] = 255;
		mx[k] = 0;
	}
	for (l = 0; l < lanes; l++) {
		const u8 *p = b + l * stride;
		for (i = 0; i + 16 <= n; i += 16) {
			v16 x = *(const v16 *)(p + i);
			v16 lt = (v16)(x < mn), gt = (v16)(x > mx);
			mn = (mn & ~lt) | (x & lt);
			mx = (mx & ~gt) | (x & gt);
			v8h lo = __builtin_convertvector(__builtin_shufflevector(x, x, 0, 1, 2, 3, 4, 5, 6, 7), v8h);
			v8h hi = __builtin_convertvector(__builtin_shufflevector(x, x, 8, 9, 10, 11, 12, 13, 14, 15), v8h);
			v8h ws = lo + hi;                        /* ≤ 510 */
			s += widen_lo(ws) + widen_hi(ws);
			v8h l2 = lo * lo, h2 = hi * hi;          /* ≤ 65025: fits u16 */
			q += widen_lo(l2) + widen_hi(l2) + widen_lo(h2) + widen_hi(h2);
		}
		for (; i < n; i++) {                         /* tail (6140 = 383·16 + 12) */
			u32 v = p[i];
			sum += v;
			sq += v * v;
			if (v < vmin)
				vmin = v;
			if (v > vmax)
				vmax = v;
		}
		/* per vector lane at most lanes·n/4 squares of ≤ 65025 per lane: flush q every lane to stay far from 2^32 */
		for (k = 0; k < 4; k++)
			sq += q[k];
		q = (v4w){ 0, 0, 0, 0 };
	}
	for (k = 0; k < 4; k++)
		sum += s[k];
	for (k = 0; k < 16; k++) {
		if (mn[k] < vmin)
			vmin = mn[k];
		if (mx[k] > vmax)
			vmax = mx[k];
	}
	o->vmin = vmin;
	o->vmax = vmax;
	o->sum = sum;
	o->sq = sq;
}

void p1m_edges(const u8 *b, u32 stride, const u8 order[8], u32 n, u32 hi, u32 lo, struct p1m_edges *o)
{
	const u8 *row[8];
	u32 m = 0, l, edges = 0, first = 0, last = 0, end;
	int above;
	v16 vh, vl;

	for (l = 0; l < 8; l++)
		row[l] = b + order[l] * stride;
	for (l = 0; l < 16; l++) {
		vh[l] = (u8)(hi > 255 ? 255 : hi);
		vl[l] = (u8)lo;
	}
	above = row[0][0] > hi;
	while (m < n) {
		end = n;
		if (m + 16 <= n) {
			v16 any = { 0 };
			if (above) {                             /* only a sample below lo changes anything */
				for (l = 0; l < 8; l++)
					any |= (v16)(*(const v16 *)(row[l] + m) < vl);
			} else if (hi < 255) {                   /* only a sample above hi */
				for (l = 0; l < 8; l++)
					any |= (v16)(*(const v16 *)(row[l] + m) > vh);
			}
			u64 a0, a1;
			memcpy(&a0, &any, 8);
			memcpy(&a1, (const u8 *)&any + 8, 8);
			if (!(a0 | a1)) {
				m += 16;
				continue;
			}
			end = m + 16;
		}
		for (; m < end; m++)                         /* as before, in time order: sample 8·m + l */
			for (l = 0; l < 8; l++) {
				u32 v = row[l][m], i = m * 8 + l;
				if (!above && v > hi) {
					above = 1;
					if (!edges)
						first = i;
					last = i;
					edges++;
				} else if (above && v < lo)
					above = 0;
			}
	}
	o->edges = edges;
	o->first = first;
	o->last = last;
}
