/* R4-e. RADIO frames → 2.048 MS/s (see dp_iq.h). */
#include "dp_iq.h"
#include "dab_math.h"
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#define DP_NEON 1
#else
#define DP_NEON 0
#endif

#define DAB_OUT_HZ 2048000u
#define F_CUT 1024000.0         /* middle of the transition band 0.768 … 1.28 MHz */
#define KBETA 4.5               /* Kaiser: ≈ 50 dB */

int dp_frame_parse(const uint8_t *p, uint32_t len, dp_frame_t *f)
{
	uint8_t x = 0;
	if (len < DP_FRAME)
		return DPF_LEN;
	if (p[0] != 0x46 || p[1] != 0x23)
		return DPF_MAGIC;
	for (int i = 0; i < 15; i++)
		x ^= p[i];
	if (x != p[15])
		return DPF_SUM;
	if (p[2] != 0x14)
		return DPF_KIND;
	f->flags = p[3];
	f->no = (uint16_t)(p[4] | p[5] << 8);
	f->ts = p[6] | (uint64_t)p[7] << 8 | (uint64_t)p[8] << 16 | (uint64_t)p[9] << 24 | (uint64_t)p[10] << 32;
	f->r2 = p[11] & 0x7f;
	f->s = p[12] & 0x1f;
	f->epoch = p[13];
	f->data = p + 16;
	return DPF_OK;
}

int dp_r2_for_fs(uint32_t fs_hz)
{
	uint32_t d = 16u * DP_FO_MAX;
	int r2 = (int)((fs_hz + d - 1) / d);
	return r2 < 12 ? 12 : r2 > 64 ? 64 : r2;
}

int dp_s_for_r2(int r2)
{
	double g = 4080.0 * r2 * r2 * (double)r2 * r2 / 32767;
	int s = 0;
	while ((double)(1u << s) < g)
		s++;
	return s;
}

static double bessel_i0(double x)
{
	double s = 1, t = 1, q = x * x / 4;
	for (int k = 1; k < 40; k++) {
		t *= q / ((double)k * k);
		s += t;
		if (t < 1e-17 * s)
			break;
	}
	return s;
}

static double kernel(double t, double fc)    /* fc — fraction of the input rate */
{
	const double T = DP_RS_NT / 2;
	if (t <= -T || t >= T)
		return 0;
	double u = t / T, w = bessel_i0(KBETA * dab_sqrtf((float)(1 - u * u))) / bessel_i0(KBETA);
	double a = 2 * DAB_PI * fc * t, s, c;
	if (a > -1e-9 && a < 1e-9)
		return 2 * fc * w;
	dab_sincos(a, &s, &c);
	return s / (DAB_PI * t) * w;
}

void dp_rs_reset(dp_rs_t *r)
{
	for (int i = 0; i < 2 * DP_RS_BUF; i++)
		r->buf[i] = 0;
	r->nbuf = DP_RS_NT - 1;     /* the first output's window lies on the zeroed history */
	r->pos = 0;
}

void dp_rs_set_ppm(dp_rs_t *r, double ppm)
{
	r->ppm = ppm;
	r->step = (uint64_t)((double)r->step0 * (1 + ppm * 1e-6) + 0.5);
}

void dp_rs_init(dp_rs_t *r, uint32_t fs_hz, int r2)
{
	uint64_t den = 16ull * (uint64_t)r2 * DAB_OUT_HZ;
	r->step0 = (((uint64_t)fs_hz << 32) + den / 2) / den;
	if (r->step0 < (3ull << 31))
		r->step0 = 3ull << 31;  /* Fo ≥ 3.07 MS/s (R2 ≤ fs/49 MHz): otherwise outputs per frame exceed DP_RS_OUT_MAX */
	double fin = (double)fs_hz / (16.0 * r2), fc = F_CUT / fin;
	/* row p: μ = p/PH; tap k — window sample k, time t = k − (NT/2 − 1) − μ relative to the output */
	for (int p = 0; p <= DP_RS_PH; p++) {
		double mu = (double)p / DP_RS_PH, v[DP_RS_NT], sum = 0;
		for (int k = 0; k < DP_RS_NT; k++)
			sum += v[k] = kernel(k - (DP_RS_NT / 2 - 1) - mu, fc);
		int32_t tot = 0, kmax = 0;
		for (int k = 0; k < DP_RS_NT; k++) {
			double q = v[k] / sum * 32768;
			int32_t qi = (int32_t)dab_floor(q + 0.5);
			r->h[p][k] = (int16_t)qi;
			tot += qi;
			if ((v[k] < 0 ? -v[k] : v[k]) > (v[kmax] < 0 ? -v[kmax] : v[kmax]))
				kmax = k;
		}
		r->h[p][kmax] = (int16_t)(r->h[p][kmax] + (32768 - tot));   /* DC gain exactly 1 */
	}
	r->n_in = r->n_out = 0;
	dp_rs_set_ppm(r, 0);
	dp_rs_reset(r);
}

static inline int16_t sat16r(int32_t a)
{
	a = (a + (1 << 14)) >> 15;
	return (int16_t)(a > 32767 ? 32767 : a < -32768 ? -32768 : a);
}

void dp_rs_dot_c(const int16_t *x, const int16_t *h, int16_t *o)
{
	int32_t si = 0, sq = 0;
	for (int k = 0; k < DP_RS_NT; k++) {
		si += x[2 * k] * h[k];
		sq += x[2 * k + 1] * h[k];
	}
	o[0] = sat16r(si);
	o[1] = sat16r(sq);
}

#if DP_NEON
#if DP_RS_NT != 24
#error "dp_rs_dot NEON: unrolled for 24 taps"
#endif
/* 24 taps unrolled: 3 × vld2 (8 IQ), 12 vmlal, sum, (x + 2^14) >> 15 with saturation (vqrshrn = sat16r) */
static inline __attribute__((always_inline)) void dot24(const int16_t *x, const int16_t *h, int16_t *o)
{
	int16x8x2_t a0 = vld2q_s16(x), a1 = vld2q_s16(x + 16), a2 = vld2q_s16(x + 32);
	int16x8_t c0 = vld1q_s16(h), c1 = vld1q_s16(h + 8), c2 = vld1q_s16(h + 16);
	int32x4_t si = vmull_s16(vget_low_s16(a0.val[0]), vget_low_s16(c0));
	int32x4_t sq = vmull_s16(vget_low_s16(a0.val[1]), vget_low_s16(c0));
	si = vmlal_s16(si, vget_high_s16(a0.val[0]), vget_high_s16(c0));
	sq = vmlal_s16(sq, vget_high_s16(a0.val[1]), vget_high_s16(c0));
	si = vmlal_s16(si, vget_low_s16(a1.val[0]), vget_low_s16(c1));
	sq = vmlal_s16(sq, vget_low_s16(a1.val[1]), vget_low_s16(c1));
	si = vmlal_s16(si, vget_high_s16(a1.val[0]), vget_high_s16(c1));
	sq = vmlal_s16(sq, vget_high_s16(a1.val[1]), vget_high_s16(c1));
	si = vmlal_s16(si, vget_low_s16(a2.val[0]), vget_low_s16(c2));
	sq = vmlal_s16(sq, vget_low_s16(a2.val[1]), vget_low_s16(c2));
	si = vmlal_s16(si, vget_high_s16(a2.val[0]), vget_high_s16(c2));
	sq = vmlal_s16(sq, vget_high_s16(a2.val[1]), vget_high_s16(c2));
	int32x2_t t = vpadd_s32(vadd_s32(vget_low_s32(si), vget_high_s32(si)), vadd_s32(vget_low_s32(sq), vget_high_s32(sq)));
	int16x4_t r = vqrshrn_n_s32(vcombine_s32(t, t), 15);
	vst1_lane_s32((int32_t *)(void *)o, vreinterpret_s32_s16(r), 0);
}
void dp_rs_dot(const int16_t *x, const int16_t *h, int16_t *o) { dot24(x, h, o); }
static void copy16(int16_t *d, const int16_t *s, int n)      /* n int16, need not be a multiple of 8 */
{
	int i = 0;
	if (s)
		for (; i + 8 <= n; i += 8)
			vst1q_s16(d + i, vld1q_s16(s + i));
	else
		for (; i + 8 <= n; i += 8)
			vst1q_s16(d + i, vdupq_n_s16(0));
	for (; i < n; i++)
		d[i] = s ? s[i] : 0;
}
#else
#define dot24 dp_rs_dot_c
void dp_rs_dot(const int16_t *x, const int16_t *h, int16_t *o) { dp_rs_dot_c(x, h, o); }
static void copy16(int16_t *d, const int16_t *s, int n)
{
	for (int i = 0; i < n; i++)
		d[i] = s ? s[i] : 0;
}
#endif

int dp_rs_run(dp_rs_t *r, const int16_t *iq, int n, int16_t *ring, uint32_t mask, uint32_t widx)
{
	if (n > DP_RS_BUF - (int)r->nbuf)
		n = DP_RS_BUF - (int)r->nbuf;
	copy16(r->buf + 2 * r->nbuf, iq, 2 * n);
	r->nbuf += (uint32_t)n;
	r->n_in += (uint64_t)n;
	/* 32.32 position — as two words (A7 is 32-bit): integer i, fraction f; phase — f rounded to 1/256.
	   Outputs per call ≤ (DP_RS_BUF − NT)/step + 1 < DP_RS_OUT_MAX (step ≥ 1.5 — checked in init) */
	uint32_t i = (uint32_t)(r->pos >> 32), f = (uint32_t)r->pos, si = (uint32_t)(r->step >> 32), sf = (uint32_t)r->step;
	uint32_t lim = r->nbuf - DP_RS_NT, w0 = widx & mask;
	const int16_t *b = r->buf;
	const int16_t (*h)[DP_RS_NT] = r->h;
	int m = 0;
	if (w0 + DP_RS_OUT_MAX - 1 <= mask) {          /* no ring wrap — fast loop */
		int16_t *o = ring + 2 * w0;
		while (i <= lim) {
			dot24(b + 2 * i, h[(f >> 24) + (f >> 23 & 1)], o);
			o += 2;
			uint32_t f2 = f + sf;
			i += si + (f2 < f);
			f = f2;
		}
		m = (int)(o - (ring + 2 * w0)) / 2;
	} else
		while (i <= lim) {
			dot24(b + 2 * i, h[(f >> 24) + (f >> 23 & 1)], ring + 2 * ((widx + (uint32_t)m) & mask));
			m++;
			uint32_t f2 = f + sf;
			i += si + (f2 < f);
			f = f2;
		}
	uint32_t k = i < r->nbuf ? i : r->nbuf;
	for (uint32_t j = 0; j < 2 * (r->nbuf - k); j++)
		r->buf[j] = r->buf[2 * k + j];
	r->nbuf -= k;
	r->pos = ((uint64_t)(i - k) << 32) | f;
	r->n_out += (uint64_t)m;
	return m;
}
