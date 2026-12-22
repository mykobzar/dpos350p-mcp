/* R4-v. Common FIR kernels and the NCO table. */
#include "fm_dsp.h"
#include "fm_math.h"
#if defined(FM_NEON) && FM_NEON && defined(__ARM_NEON)
#include <arm_neon.h>
#define USE_NEON 1
#else
#define USE_NEON 0
#endif

int16_t fm_sin_tab[(1 << FM_SIN_BITS) + (1 << (FM_SIN_BITS - 2))];

void fm_dsp_init(void)
{
	const int N = 1 << FM_SIN_BITS;
	for (int i = 0; i < N + N / 4; i++)
		fm_sin_tab[i] = fm_sat16(fm_lround(32767.0 * fm_sin(2 * FM_PI * i / N)));
}

uint32_t fm_rad2ph(double rad)
{
	double t = rad / (2 * FM_PI);
	t -= fm_floor(t);
	return (uint32_t)(uint64_t)(t * 4294967296.0 + 0.5);
}

int32_t fm_dot16(const int16_t *a, const int16_t *b, int n)
{
#if USE_NEON
	int32x4_t acc = vdupq_n_s32(0);
	int i = 0;
	for (; i + 8 <= n; i += 8) {
		int16x8_t va = vld1q_s16(a + i), vb = vld1q_s16(b + i);
		acc = vmlal_s16(acc, vget_low_s16(va), vget_low_s16(vb));
		acc = vmlal_s16(acc, vget_high_s16(va), vget_high_s16(vb));
	}
	int32x2_t s2 = vadd_s32(vget_low_s32(acc), vget_high_s32(acc));
	int32_t s = vget_lane_s32(vpadd_s32(s2, s2), 0);
	for (; i < n; i++)
		s += a[i] * b[i];
	return s;
#else
	int32_t s = 0;
	for (int i = 0; i < n; i++)
		s += a[i] * b[i];
	return s;
#endif
}

void fm_dot16x2(const int16_t *iq, const int16_t *h, int n, int32_t *re, int32_t *im)
{
#if USE_NEON
	int32x4_t ar = vdupq_n_s32(0), ai = vdupq_n_s32(0);
	int i = 0;
	for (; i + 4 <= n; i += 4) {
		int16x4x2_t v = vld2_s16(iq + 2 * i);
		int16x4_t vh = vld1_s16(h + i);
		ar = vmlal_s16(ar, v.val[0], vh);
		ai = vmlal_s16(ai, v.val[1], vh);
	}
	int32x2_t r2 = vadd_s32(vget_low_s32(ar), vget_high_s32(ar)), i2 = vadd_s32(vget_low_s32(ai), vget_high_s32(ai));
	int32_t sr = vget_lane_s32(vpadd_s32(r2, r2), 0), si = vget_lane_s32(vpadd_s32(i2, i2), 0);
	for (; i < n; i++) {
		sr += iq[2 * i] * h[i];
		si += iq[2 * i + 1] * h[i];
	}
	*re = sr;
	*im = si;
#else
	int32_t sr = 0, si = 0;
	for (int i = 0; i < n; i++) {
		sr += iq[2 * i] * h[i];
		si += iq[2 * i + 1] * h[i];
	}
	*re = sr;
	*im = si;
#endif
}

void fm_fir_init(fm_fir_t *f, const int16_t *h, int n, int d, int ch, int hb, int sh, int16_t *buf, int cap)
{
	f->h = h;
	f->n = n;
	f->d = d;
	f->ch = ch;
	f->hb = hb;
	f->sh = sh;
	f->buf = buf;
	f->cap = cap;
	for (int i = 0; i < (n - 1) * ch; i++)
		buf[i] = 0;
	f->nxt = n - 1;               /* first output — at the first new sample */
}

static inline int16_t rnd(int32_t acc, int sh) { return fm_sat16((acc + (1 << (sh - 1))) >> sh); }

/* int16 copy (areas do not overlap, or d < s — history shift to the start): NEON by 8, otherwise one by one */
static void cp16(int16_t *d, const int16_t *s, int n)
{
	int i = 0;
#if USE_NEON
	for (; i + 8 <= n; i += 8)
		vst1q_s16(d + i, vld1q_s16(s + i));
#endif
	for (; i < n; i++)
		d[i] = s[i];
}

#if USE_NEON
static inline int16x4_t rnd4(int32x4_t acc, int32x4_t rq, int32x4_t shq) { return vqmovn_s32(vshlq_s32(vaddq_s32(acc, rq), shq)); }
#endif

/* FIR of consecutive outputs (real): y[i] = Σ_k x[i+k]·h[k], i < nout. NEON — 4 outputs per pass (the same sum modulo 2^32). */
void fm_fir16_blk(const int16_t *x, const int16_t *h, int n, int nout, int32_t *y)
{
	int i = 0;
#if USE_NEON
	for (; i + 4 <= nout; i += 4) {
		int32x4_t acc = vdupq_n_s32(0);
		int k = 0;
		for (; k + 4 <= n; k += 4) {
			const int16x4_t hv = vld1_s16(h + k);
			acc = vmlal_lane_s16(acc, vld1_s16(x + i + k), hv, 0);
			acc = vmlal_lane_s16(acc, vld1_s16(x + i + k + 1), hv, 1);
			acc = vmlal_lane_s16(acc, vld1_s16(x + i + k + 2), hv, 2);
			acc = vmlal_lane_s16(acc, vld1_s16(x + i + k + 3), hv, 3);
		}
		for (; k < n; k++)
			acc = vmlal_s16(acc, vld1_s16(x + i + k), vdup_n_s16(h[k]));
		vst1q_s32(y + i, acc);
	}
#endif
	for (; i < nout; i++)
		y[i] = fm_dot16(x + i, h, n);
}

int fm_fir_run(fm_fir_t *f, const int16_t *x, int nx, int16_t *y)
{
	const int n = f->n, ch = f->ch, sh = f->sh;
	int16_t *b = f->buf;
	int held = n - 1, tot = held + nx, ny = 0;
	cp16(b + held * ch, x, nx * ch);
	int p = f->nxt;
	if (f->hb) {
		/* y = hc·x[c] + Σ_k h[c-(2k+1)]·(x[c-(2k+1)] + x[c+(2k+1)]);  window b[p-n+1..p], centre c = p - (n-1)/2 */
		const int c0 = (n - 1) / 2, np = (n + 1) / 4;
		const int16_t hc = f->h[c0];
#if USE_NEON
		/* NEON: 4 outputs per pass (d = 2 → the needed samples are every other one: vld2 / vld4 pick them), without pre-addition
		   (two vmlal per tap pair — the same sum modulo 2^32), rounding as rnd(): addition with carry modulo,
		   arithmetic shift, vqmovn saturation — bit-exact with the scalar path below. The last sample read is p + 7 < tot. */
		if (f->d == 2) {
			const int32x4_t rq = vdupq_n_s32(1 << (sh - 1)), shq = vdupq_n_s32(-sh);
			if (ch == 1) {
				for (; p + 7 < tot; p += 8) {
					const int16_t *w = b + (p - n + 1) + c0;
					int32x4_t acc = vmull_n_s16(vld2_s16(w).val[0], hc);
					int j = 0;
					for (; j + 4 <= np; j += 4) {
						const int16x4_t hv = vld2_s16(f->h + c0 - 7 - 2 * j).val[0];
#define HB1(l, L) { int o = 2 * (j + l) + 1; \
						acc = vmlal_lane_s16(acc, vld2_s16(w - o).val[0], hv, L); acc = vmlal_lane_s16(acc, vld2_s16(w + o).val[0], hv, L); }
						HB1(0, 3) HB1(1, 2) HB1(2, 1) HB1(3, 0)
#undef HB1
					}
					for (; j < np; j++) {
						int o = 2 * j + 1;
						int16x4_t hj = vdup_n_s16(f->h[c0 - o]);
						acc = vmlal_s16(acc, vld2_s16(w - o).val[0], hj);
						acc = vmlal_s16(acc, vld2_s16(w + o).val[0], hj);
					}
					vst1_s16(y + ny, rnd4(acc, rq, shq));
					ny += 4;
				}
			} else if (ch == 2) {
				for (; p + 7 < tot; p += 8) {
					const int16_t *w = b + 2 * ((p - n + 1) + c0);
					int16x4x4_t v = vld4_s16(w);
					int32x4_t ai = vmull_n_s16(v.val[0], hc), aq = vmull_n_s16(v.val[1], hc);
					int j = 0;
					for (; j + 4 <= np; j += 4) {        /* 4 pairs: taps h[c0−1−2(j+3)…c0−1−2j] with one vld2 (lane 3−l) */
						const int16x4_t hv = vld2_s16(f->h + c0 - 7 - 2 * j).val[0];
#define HB2(l, L) { int o = 2 * (j + l) + 1; int16x4x4_t a = vld4_s16(w - 2 * o), c = vld4_s16(w + 2 * o); \
						ai = vmlal_lane_s16(ai, a.val[0], hv, L); aq = vmlal_lane_s16(aq, a.val[1], hv, L); \
						ai = vmlal_lane_s16(ai, c.val[0], hv, L); aq = vmlal_lane_s16(aq, c.val[1], hv, L); }
						HB2(0, 3) HB2(1, 2) HB2(2, 1) HB2(3, 0)
#undef HB2
					}
					for (; j < np; j++) {
						int o = 2 * j + 1;
						int16x4_t hj = vdup_n_s16(f->h[c0 - o]);
						int16x4x4_t l = vld4_s16(w - 2 * o), r = vld4_s16(w + 2 * o);
						ai = vmlal_s16(ai, l.val[0], hj);
						aq = vmlal_s16(aq, l.val[1], hj);
						ai = vmlal_s16(ai, r.val[0], hj);
						aq = vmlal_s16(aq, r.val[1], hj);
					}
					int16x4x2_t out;
					out.val[0] = rnd4(ai, rq, shq);
					out.val[1] = rnd4(aq, rq, shq);
					vst2_s16(y + 2 * ny, out);
					ny += 4;
				}
			}
		}
#endif
		for (; p < tot; p += f->d) {
			const int16_t *w = b + (p - n + 1) * ch;
			for (int k = 0; k < ch; k++) {
				int32_t acc = hc * w[c0 * ch + k];
				for (int j = 0; j < np; j++) {
					int o = 2 * j + 1;
					acc += f->h[c0 - o] * (w[(c0 - o) * ch + k] + w[(c0 + o) * ch + k]);
				}
				y[ny * ch + k] = rnd(acc, sh);
			}
			ny++;
		}
	} else if (ch == 2) {
#if USE_NEON
		/* d = 1 (channel FIR B2): 4 outputs per pass, window samples consecutive → vld2 gives I/Q of four outputs per tap k */
		if (f->d == 1) {
			const int32x4_t rq = vdupq_n_s32(1 << (sh - 1)), shq = vdupq_n_s32(-sh);
			for (; p + 3 < tot; p += 4) {
				const int16_t *w = b + (p - n + 1) * 2;
				int32x4_t ai = vdupq_n_s32(0), aq = vdupq_n_s32(0);
				int k = 0;
				for (; k + 4 <= n; k += 4) {             /* 4 taps with one vld1, multiply by lane (vmlal_lane) */
					const int16x4_t hv = vld1_s16(f->h + k);
					int16x4x2_t v0 = vld2_s16(w + 2 * k), v1 = vld2_s16(w + 2 * k + 2);
					int16x4x2_t v2 = vld2_s16(w + 2 * k + 4), v3 = vld2_s16(w + 2 * k + 6);
					ai = vmlal_lane_s16(ai, v0.val[0], hv, 0); aq = vmlal_lane_s16(aq, v0.val[1], hv, 0);
					ai = vmlal_lane_s16(ai, v1.val[0], hv, 1); aq = vmlal_lane_s16(aq, v1.val[1], hv, 1);
					ai = vmlal_lane_s16(ai, v2.val[0], hv, 2); aq = vmlal_lane_s16(aq, v2.val[1], hv, 2);
					ai = vmlal_lane_s16(ai, v3.val[0], hv, 3); aq = vmlal_lane_s16(aq, v3.val[1], hv, 3);
				}
				for (; k < n; k++) {
					int16x4x2_t v = vld2_s16(w + 2 * k);
					int16x4_t hk = vdup_n_s16(f->h[k]);
					ai = vmlal_s16(ai, v.val[0], hk);
					aq = vmlal_s16(aq, v.val[1], hk);
				}
				int16x4x2_t out;
				out.val[0] = rnd4(ai, rq, shq);
				out.val[1] = rnd4(aq, rq, shq);
				vst2_s16(y + 2 * ny, out);
				ny += 4;
			}
		}
#endif
		for (; p < tot; p += f->d) {
			int32_t re, im;
			fm_dot16x2(b + (p - n + 1) * 2, f->h, n, &re, &im);
			y[2 * ny] = rnd(re, sh);
			y[2 * ny + 1] = rnd(im, sh);
			ny++;
		}
	} else {
		for (; p < tot; p += f->d)
			y[ny++] = rnd(fm_dot16(b + p - n + 1, f->h, n), sh);
	}
	/* keep the last n-1 samples */
	int drop = tot - held;
	cp16(b, b + drop * ch, held * ch);           /* shift to the start: d < s, ascending — safe */
	f->nxt = p - drop;
	return ny;
}
