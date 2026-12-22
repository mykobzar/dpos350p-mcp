/* Measurements over one FAST frame — see fmeas.h. p1m_stats of the former p1meas.c moved as is (single lane, chunked so the
 * u32 vector accumulators cannot overflow at any n); p1m_edges rewritten for one lane in time order (same hysteresis state
 * machine, 16 samples at a time skipped when none can change the state); measure() formulas of p1frame.c unchanged.
 * GCC generic vectors: NEON on the device (mk.sh builds this file with -mfpu=neon-vfpv4, softfp), SSE on the PC. */
#include "hw.h"
#include "fmeas.h"

typedef u8 v16 __attribute__((vector_size(16)));
typedef unsigned short v8h __attribute__((vector_size(16)));
typedef u32 v4w __attribute__((vector_size(16)));

/* as rice_simd_init() (rice.c is not in this build): CPACR cp10/cp11 + FPEXC.EN, privileged mode, idempotent */
static void simd_init(void)
{
#if defined(__ARM_NEON) && !defined(FMEAS_HOST)
	static int on;
	u32 r;

	if (on)
		return;
	__asm__ volatile("mrc p15, 0, %0, c1, c0, 2" : "=r"(r));
	r |= 0xF00000u;
	__asm__ volatile("mcr p15, 0, %0, c1, c0, 2\n\tisb" : : "r"(r) : "memory");
	r = 0x40000000u;
	__asm__ volatile("vmsr fpexc, %0" : : "r"(r) : "memory");
	on = 1;
#endif
}

static inline v4w widen_lo(v8h x) { return __builtin_convertvector(__builtin_shufflevector(x, x, 0, 1, 2, 3), v4w); }
static inline v4w widen_hi(v8h x) { return __builtin_convertvector(__builtin_shufflevector(x, x, 4, 5, 6, 7), v4w); }

#define CHUNK 16384u    /* per vector lane ≤ CHUNK/16·4 squares of ≤ 65025 < 2^32; sum lanes far smaller */

void fm_stats(const u8 *b, u32 n, struct fm_stats *o)
{
	v16 mn, mx;
	u32 i, k, vmin = 255, vmax = 0, sum = 0;
	u64 sq = 0;
	u32 vend = n & ~15u;

	simd_init();
	for (k = 0; k < 16; k++) {
		mn[k] = 255;
		mx[k] = 0;
	}
	for (i = 0; i < vend;) {
		v4w s = { 0, 0, 0, 0 }, q = { 0, 0, 0, 0 };
		u32 e = vend - i > CHUNK ? i + CHUNK : vend;
		for (; i < e; i += 16) {
			v16 x = *(const v16 *)(b + i);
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
		for (k = 0; k < 4; k++) {
			sum += s[k];
			sq += q[k];
		}
	}
	for (; i < n; i++) {                             /* tail */
		u32 v = b[i];
		sum += v;
		sq += v * v;
		if (v < vmin)
			vmin = v;
		if (v > vmax)
			vmax = v;
	}
	if (vend) {
		for (k = 0; k < 16; k++) {
			if (mn[k] < vmin)
				vmin = mn[k];
			if (mx[k] > vmax)
				vmax = mx[k];
		}
	}
	o->vmin = vmin;
	o->vmax = vmax;
	o->sum = sum;
	o->sq = sq;
}

void fm_edges(const u8 *b, u32 n, u32 hi, u32 lo, struct fm_edges *o)
{
	u32 m = 0, edges = 0, first = 0, last = 0, end;
	int above;
	v16 vh, vl;
	u32 k;

	o->edges = o->first = o->last = 0;
	if (!n)
		return;
	for (k = 0; k < 16; k++) {
		vh[k] = (u8)(hi > 255 ? 255 : hi);
		vl[k] = (u8)(lo > 255 ? 255 : lo);
	}
	above = b[0] > hi;
	while (m < n) {
		end = n;
		if (m + 16 <= n) {
			v16 any;
			u64 a0, a1;
			if (above)                               /* only a sample below lo changes anything */
				any = lo > 255 ? (v16){ 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 }
					       : (v16)(*(const v16 *)(b + m) < vl);
			else if (hi < 255)                       /* only a sample above hi */
				any = (v16)(*(const v16 *)(b + m) > vh);
			else
				any = (v16){ 0 };
			memcpy(&a0, &any, 8);
			memcpy(&a1, (const u8 *)&any + 8, 8);
			if (!(a0 | a1)) {
				m += 16;
				continue;
			}
			end = m + 16;
		}
		for (; m < end; m++) {
			u32 v = b[m];
			if (!above && v > hi) {
				above = 1;
				if (!edges)
					first = m;
				last = m;
				edges++;
			} else if (above && v < lo)
				above = 0;
		}
	}
	o->edges = edges;
	o->first = first;
	o->last = last;
}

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

int fm_measure(const u8 *b, u32 n, struct fm_result *r)
{
	struct fm_stats ps;
	struct fm_edges pe;
	u32 mean8, hi, lo, h;
	u64 var_q16;

	r->vmin = r->vmax = 0;
	r->edges = 0;
	r->mean_q8 = 0;
	r->rms_q8 = r->period_q8 = 0;
	if (!n || n > FM_MAX_N)
		return -1;
	fm_stats(b, n, &ps);
	r->vmin = (u8)ps.vmin;
	r->vmax = (u8)ps.vmax;
	r->mean_q8 = (s32)(((u64)ps.sum << 8) / n);
	var_q16 = ((ps.sq << 16) - (((u64)ps.sum * ps.sum << 16) / n)) / n;   /* (E[x²] − E[x]²) × 65536 */
	r->rms_q8 = isqrt64(var_q16);
	h = r->rms_q8 >> 9;                              /* hysteresis ±rms/2, at least 1 code */
	if (!h)
		h = 1;
	mean8 = (u32)(r->mean_q8 + 128) >> 8;
	hi = mean8 + h;
	lo = mean8 > h ? mean8 - h : 0;
	fm_edges(b, n, hi, lo, &pe);
	r->edges = (u16)(pe.edges > 0xFFFF ? 0xFFFF : pe.edges);
	r->period_q8 = pe.edges >= 2 ? (u32)((((u64)(pe.last - pe.first)) << 8) / (pe.edges - 1)) : 0;
	return 0;
}

void fm_pack(const struct fm_result *r, u8 out[16])
{
	u32 m = (u32)r->mean_q8, i;

	out[0] = r->vmin;
	out[1] = r->vmax;
	out[2] = (u8)r->edges;
	out[3] = (u8)(r->edges >> 8);
	for (i = 0; i < 4; i++) {
		out[4 + i] = (u8)(m >> (8 * i));
		out[8 + i] = (u8)(r->rms_q8 >> (8 * i));
		out[12 + i] = (u8)(r->period_q8 >> (8 * i));
	}
}
