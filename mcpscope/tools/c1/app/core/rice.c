/* Block-Rice encoder (see rice.h), bit-exact with fpga/scope9/rice_ref.py.
 *
 * Full 64-sample blocks go through a vector pass (GCC generic vectors, 16 × u8: NEON on the Cortex-A7 when rice.c is built
 * with -mfpu=neon-vfpv4, SSE on the PC, plain scalar code otherwise — same results everywhere):
 *   quantize (x >> sh plus the rounding bit sh-1, saturate), minus middle, predictor through shifted loads of the v[]
 *   buffer, zigzag, and for every k = 0..7 the per-sample limited-code length (q < 8 ? q + 1 + k : 8 + B), summed in
 *   u8 lanes (≤ 4 × 16 per lane) and folded at the end of the block. Short blocks (end of a source) use the scalar pass.
 * The bit writer keeps a left-aligned 32-bit word (no 64-bit shifts on ARM). */
#include "rice.h"

typedef u8 v16 __attribute__((vector_size(16)));
typedef u8 v16u __attribute__((vector_size(16), aligned(1)));
typedef unsigned short v8h __attribute__((vector_size(16)));
typedef u32 v4w __attribute__((vector_size(16)));
typedef u32 u32u __attribute__((aligned(1), may_alias));

struct bw { u32 acc, fr; u8 *p; };                         /* acc: pending bits from bit 31 down; fr: free bits 1..32 */

static inline void wr_be(u8 *p, u32 x)
{
	*(u32u *)p = __builtin_bswap32(x);
}

static inline void put(struct bw *w, u32 v, u32 len)       /* len 1..32, v < 2^len */
{
	if (len < w->fr) {
		w->fr -= len;
		w->acc |= v << w->fr;
	} else {
		len -= w->fr;                                       /* bits of v that go to the next word */
		wr_be(w->p, w->acc | (v >> len));
		w->p += 4;
		w->fr = 32 - len;
		w->acc = len ? v << w->fr : 0;
	}
}

struct qp { u32 half, sh, B, mask, m, pa, pb, order; };

/* Scalar pass (short blocks): residuals and per-k cost sums, the CLZ way (rice.h history: u >> k only for k = L-3..L-1). */
static void analyse_scalar(const struct qp *c, const u8 *x, u32 nb, u32 *hh, u8 *u, u32 *cost, u32 *zero)
{
	u32 s[11] = { 0 }, hist[9] = { 0 }, h1 = hh[0], h2 = hh[1], j, k, esc;

	for (j = 0; j < nb; j++) {
		u32 t = (x[j] + c->half) >> c->sh, q = t - (t >> c->B), v = (q - c->m) & c->mask, e, z, cz, L, nz;

		e = (v - c->pa * h1 + c->pb * h2) & c->mask;
		h2 = h1; h1 = v;
		e = ((e << 1) ^ (0u - (e >> (c->B - 1)))) & c->mask;
		u[j] = (u8)e;
		z = 2u * e + 1u;
		cz = (u32)__builtin_clz(z);
		L = 31u - cz;
		nz = z << cz;
		hist[L]++;
		s[L] += nz >> 29;
		s[L + 1] += nz >> 30;
		s[L + 2] += 1;
	}
	hh[0] = h1; hh[1] = h2;
	*zero = hist[0] == nb;
	esc = nb - hist[0] - hist[1] - hist[2] - hist[3];
	for (k = 0; k < 8; k++) {
		cost[k] = s[k + 3] + (nb - esc) * (1u + k) + esc * (8u + c->B);
		if (k + 4 <= 8)
			esc -= hist[k + 4];
	}
}

static inline u32 hsum(v16 a)                               /* lanes ≤ 64 */
{
	v8h b = (v8h)a;
	v4w w;

	b = (b & 0xFF) + (b >> 8);
	w = (v4w)b;
	w = (w & 0xFFFF) + (w >> 16);
	return w[0] + w[1] + w[2] + w[3];
}

/* Vector pass, nb = 64. */
static __attribute__((noinline)) void analyse64(const struct qp *c, const u8 *x, u32 *hh, u8 *u, u32 *cost, u32 *zero)
{
	u8 vb[16 + 64] __attribute__((aligned(16)));            /* vb[14] = h2, vb[15] = h1, vb[16..79] = v */
	const u8 sh = (u8)c->sh, B = (u8)c->B, m = (u8)c->m, mask = (u8)c->mask, bm1 = (u8)(c->B - 1);
	v16 acc0 = { 0 }, acc1 = acc0, acc2 = acc0, acc3 = acc0, acc4 = acc0, acc5 = acc0, acc6 = acc0, acc7 = acc0, za = acc0;
	u32 j;

	vb[14] = (u8)hh[1]; vb[15] = (u8)hh[0];
	for (j = 0; j < 64; j += 16) {
		v16 X = *(const v16u *)(x + j), Q;

		if (sh) {
			v16 t = (X >> sh) + ((X >> (u8)(sh - 1)) & 1);  /* (x + 2^(sh-1)) >> sh without overflow */
			Q = t - (t >> B);
		} else {
			Q = X;
		}
		*(v16 *)(vb + 16 + j) = (Q - m) & mask;
	}
	for (j = 0; j < 64; j += 16) {
		v16 V = *(const v16 *)(vb + 16 + j), P1 = *(const v16u *)(vb + 15 + j), E, U, S;

		if (c->order == 0)
			E = V;
		else if (c->order == 1)
			E = V - P1;
		else
			E = V - P1 - P1 + *(const v16u *)(vb + 14 + j);
		E &= mask;
		S = (E >> bm1) & 1;
		U = ((E << 1) ^ (0 - S)) & mask;
		*(v16u *)(u + j) = U;
		za |= U;
#define ACC(k, a) do { v16 q_ = U >> (k), c_ = q_ + (u8)(1 + (k)); \
		c_ ^= (c_ ^ (u8)(8 + B)) & (v16)(q_ > 7); a += c_; } while (0)
		ACC(0, acc0); ACC(1, acc1); ACC(2, acc2); ACC(3, acc3);
		ACC(4, acc4); ACC(5, acc5); ACC(6, acc6); ACC(7, acc7);
#undef ACC
	}
	hh[0] = vb[79]; hh[1] = vb[78];
	cost[0] = hsum(acc0); cost[1] = hsum(acc1); cost[2] = hsum(acc2); cost[3] = hsum(acc3);
	cost[4] = hsum(acc4); cost[5] = hsum(acc5); cost[6] = hsum(acc6); cost[7] = hsum(acc7);
	{
		v4w z = (v4w)za;
		*zero = !(z[0] | z[1] | z[2] | z[3]);
	}
}

/* Codes of one block in mode k (0..7) or raw (8): value and length per sample (vector pass for full blocks), then the
 * bit writer takes two codes per call (each <= 16 bits). */
static __attribute__((noinline)) void emit(struct bw *w, const u8 *u, u32 nb, u32 mode, u32 B)
{
	u8 cv[RICE_BLOCK] __attribute__((aligned(16))), cl[RICE_BLOCK] __attribute__((aligned(16)));
	u32 j;

	if (nb == RICE_BLOCK) {
		for (j = 0; j < RICE_BLOCK; j += 16) {
			v16 U = *(const v16u *)(u + j), C, L;

			if (mode == 8) {
				C = U;
				L = U * 0 + (u8)B;
			} else {
				const u8 k = (u8)mode, one = (u8)(1u << mode);
				v16 Q = U >> k, esc = (v16)(Q > 7);

				C = (U & (u8)(one - 1)) | one;
				C ^= (C ^ U) & esc;                         /* escape: the value itself, after 8 zeros */
				L = Q + (u8)(1 + k);
				L ^= (L ^ (u8)(8 + B)) & esc;
			}
			*(v16 *)(cv + j) = C;
			*(v16 *)(cl + j) = L;
		}
	} else {
		for (j = 0; j < nb; j++) {
			u32 e = u[j], q = e >> mode;

			if (mode == 8) { cv[j] = (u8)e; cl[j] = (u8)B; }
			else if (q < 8) { cv[j] = (u8)((1u << mode) | (e & ((1u << mode) - 1u))); cl[j] = (u8)(q + 1u + mode); }
			else { cv[j] = (u8)e; cl[j] = (u8)(8u + B); }
		}
	}
	for (j = 0; j + 1 < nb; j += 2) {
		u32 l1 = cl[j + 1];

		put(w, (u32)cv[j] << l1 | cv[j + 1], cl[j] + l1);
	}
	if (j < nb)
		put(w, cv[j], cl[j]);
}

u32 rice_packet_fit(const struct rice_cfg *c, const u8 *x, u32 n, u32 seq, u8 *out, u32 max, u32 *used)
{
	const u32 B = c->bits, sh = 8u - B, half = sh ? 1u << (sh - 1) : 0u, mask = (1u << B) - 1u;
	struct qp qp;
	u32 t, m, hh[2] = { 0, 0 }, i, k;
	struct bw w = { 0, 32, out };
	u8 u[RICE_BLOCK] __attribute__((aligned(16)));

	*used = 0;
	t = (c->mid + half) >> sh;
	m = t - (t >> B);                                       /* quantized middle (saturated) */
	qp.half = half; qp.sh = sh; qp.B = B; qp.mask = mask; qp.m = m;
	qp.order = c->order; qp.pa = c->order; qp.pb = c->order == 2;   /* e = v - pa*h1 + pb*h2 */
	put(&w, 0xA5u << 24 | (B - 1u) << 21 | c->order << 19 | (seq & 0xFFFFu), 32);
	for (i = 0; i < n; i += RICE_BLOCK) {
		u32 nb = n - i < RICE_BLOCK ? n - i : RICE_BLOCK;
		u32 cost[8], zero, best, bk, mode;
		struct bw save = w;
		u32 sh0 = hh[0], sh1 = hh[1];

		if (nb == RICE_BLOCK)
			analyse64(&qp, x + i, hh, u, cost, &zero);
		else
			analyse_scalar(&qp, x + i, nb, hh, u, cost, &zero);
		if (zero) {
			mode = 9;                                       /* zero block */
		} else {
			best = cost[0]; bk = 0;
			for (k = 1; k < 8; k++)
				if (cost[k] < best) { best = cost[k]; bk = k; }
			mode = nb * B < best ? 8 : bk;
		}
		if (nb < RICE_BLOCK) {
			put(&w, 0xE, 4);
			put(&w, nb, 6);
		}
		put(&w, mode, 4);
		if (mode != 9)
			emit(&w, u, nb, mode, B);
		/* closed now: END (4 bits) + pad to a word */
		if ((u32)(w.p - out) + ((32u - w.fr + 4u + 31u) >> 5) * 4u > max) {
			w = save; hh[0] = sh0; hh[1] = sh1;            /* this block goes into the next packet */
			break;
		}
		*used = i + nb;
	}
	if (!*used)
		return 0;
	put(&w, 0xF, 4);
	if (w.fr < 32)
		put(&w, 0, w.fr);
	return (u32)(w.p - out);
}

u32 rice_packet(const struct rice_cfg *c, const u8 *x, u32 n, u32 seq, u8 *out)
{
	u32 used;

	return rice_packet_fit(c, x, n, seq, out, RICE_PKT_MAX, &used);
}

void rice_simd_init(void)
{
#if defined(__ARM_NEON) && !defined(RICE_HOST)
	/* CPACR: cp10/cp11 full access (the stock firmware sets this too, hw_state.md), then FPEXC.EN. Privileged mode. */
	u32 r;

	__asm__ volatile("mrc p15, 0, %0, c1, c0, 2" : "=r"(r));
	r |= 0xF00000u;
	__asm__ volatile("mcr p15, 0, %0, c1, c0, 2\n\tisb" : : "r"(r) : "memory");
	r = 0x40000000u;
	__asm__ volatile("vmsr fpexc, %0" : : "r"(r) : "memory");
#endif
}
