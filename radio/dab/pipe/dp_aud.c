/* R4-e. DAB+ audio → mono 48 kHz, level, DAC codes (see dp_aud.h). */
#include "dp_aud.h"
#include "dab_math.h"
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#if DP_AR_NT != 24
#error "dot24f NEON: 24 taps"
#endif
static inline float dot24f(const float *x, const float *h)
{
	float32x4_t a = vmulq_f32(vld1q_f32(x), vld1q_f32(h));
	a = vmlaq_f32(a, vld1q_f32(x + 4), vld1q_f32(h + 4));
	a = vmlaq_f32(a, vld1q_f32(x + 8), vld1q_f32(h + 8));
	a = vmlaq_f32(a, vld1q_f32(x + 12), vld1q_f32(h + 12));
	a = vmlaq_f32(a, vld1q_f32(x + 16), vld1q_f32(h + 16));
	a = vmlaq_f32(a, vld1q_f32(x + 20), vld1q_f32(h + 20));
	float32x2_t t = vadd_f32(vget_low_f32(a), vget_high_f32(a));
	return vget_lane_f32(vpadd_f32(t, t), 0);
}
#else
static inline float dot24f(const float *x, const float *h)
{
	float s = 0;
	for (int k = 0; k < DP_AR_NT; k++)
		s += x[k] * h[k];
	return s;
}
#endif

#define KBETA 7.0

static double bessel_i0(double x)
{
	double s = 1, t = 1, q = x * x / 4;
	for (int k = 1; k < 50; k++) {
		t *= q / ((double)k * k);
		s += t;
		if (t < 1e-17 * s)
			break;
	}
	return s;
}

/* Kaiser window × sinc; with fc = 0.5 at integer t ≠ 0 — exact zero (μ = 0 at 48 → 48 kHz — identity) */
static double kernel(double t, double fc)
{
	const double T = DP_AR_NT / 2;
	if (t <= -T || t >= T)
		return 0;
	if (t > -1e-12 && t < 1e-12)
		return 2 * fc;
	double ti = dab_floor(t + 0.5);
	if (fc == 0.5 && t - ti > -1e-12 && t - ti < 1e-12)
		return 0;
	double u = t / T, w = bessel_i0(KBETA * dab_sqrtf((float)(1 - u * u))) / bessel_i0(KBETA), s, c;
	dab_sincos(2 * DAB_PI * fc * t, &s, &c);
	return s / (DAB_PI * t) * w;
}

void dp_aud_flush(dp_aud_t *a)
{
	for (int i = 0; i < DP_AR_HIST; i++)
		a->x[i] = 0;
	a->nx = DP_AR_NT - 1;
	a->pos = (uint64_t)0;
	a->rh = a->rt = 0;
	a->ms = 0;
	a->peak = a->peak_hold = 0;
}

void dp_aud_init(dp_aud_t *a)
{
	uint8_t *p = (uint8_t *)a;
	for (uint32_t i = 0; i < sizeof *a; i++)
		p[i] = 0;
	dp_aud_flush(a);
}

static void set_step(dp_aud_t *a)
{
	double r = (double)a->rate / DP_AUD_HZ / (1 + a->ppm * 1e-6);
	a->step = (uint64_t)(r * 4294967296.0 + 0.5);
}

void dp_aud_rate(dp_aud_t *a, uint32_t rate)
{
	if (rate == a->rate)
		return;
	a->rate = rate;
	double fc = rate >= DP_AUD_HZ ? 0.5 * DP_AUD_HZ / rate : 0.45;   /* fraction of the input rate */
	if (rate == DP_AUD_HZ)
		fc = 0.5;
	for (int p = 0; p <= DP_AR_PH; p++) {
		double mu = (double)p / DP_AR_PH, v[DP_AR_NT], sum = 0;
		for (int k = 0; k < DP_AR_NT; k++)
			sum += v[k] = kernel(k - (DP_AR_NT / 2 - 1) - mu, fc);
		for (int k = 0; k < DP_AR_NT; k++)
			a->h[p][k] = (float)(p == 0 && fc == 0.5 ? v[k] / (2 * fc) : v[k] / sum);
	}
	set_step(a);
	for (int i = 0; i < DP_AR_HIST; i++)     /* history — from scratch (the 48 kHz ring stays) */
		a->x[i] = 0;
	a->nx = DP_AR_NT - 1;
	a->pos = 0;
}

void dp_aud_ppm(dp_aud_t *a, float ppm)
{
	a->ppm = ppm > 1000 ? 1000 : ppm < -1000 ? -1000 : ppm;
	if (a->rate)
		set_step(a);
}

static void out1(dp_aud_t *a, float y)
{
	int32_t v = (int32_t)(y < 0 ? y - 0.5f : y + 0.5f);
	v = v > 32767 ? 32767 : v < -32768 ? -32768 : v;
	if (a->rh - a->rt >= DP_AUD_RING) {
		a->rt++;
		a->overflow++;
	}
	a->ring[a->rh++ % DP_AUD_RING] = (int16_t)v;
	float f = (float)v;
	a->ms += (f * f - a->ms) * (1.0f / 4800);
	int32_t m = v < 0 ? -v : v;
	if (m > a->peak)
		a->peak = m;
	a->produced++;
}

static int run(dp_aud_t *a)
{
	int m = 0;
	uint64_t pos = a->pos;
	while ((uint32_t)(pos >> 32) + DP_AR_NT <= a->nx) {
		uint32_t i = (uint32_t)(pos >> 32), fr = (uint32_t)pos, ph = fr >> 24;
		const float *x = a->x + i;
		float f = (float)(fr & 0xFFFFFF) * (1.0f / 16777216.0f), s0 = dot24f(x, a->h[ph]);
		out1(a, f == 0 ? s0 : s0 + (dot24f(x, a->h[ph + 1]) - s0) * f);
		m++;
		pos += a->step;
	}
	uint32_t k = (uint32_t)(pos >> 32);
	if (k > a->nx)
		k = a->nx;
	for (uint32_t i = 0; i < a->nx - k; i++)
		a->x[i] = a->x[k + i];
	a->nx -= k;
	a->pos = pos - ((uint64_t)k << 32);
	return m;
}

int dp_aud_put(dp_aud_t *a, const int16_t *pcm, int n, int ch)
{
	int m = 0;
	if (!a->rate)
		return 0;
	while (n > 0) {
		int c = n < 1024 ? n : 1024;
		float *d = a->x + a->nx;
		for (int i = 0; i < c; i++)
			d[i] = !pcm ? 0.0f : ch == 2 ? 0.5f * (float)(pcm[2 * i] + pcm[2 * i + 1]) : (float)pcm[i];
		a->nx += (uint32_t)c;
		if (pcm)
			pcm += c * ch;
		n -= c;
		m += run(a);
	}
	return m;
}

int dp_aud_read(dp_aud_t *a, int16_t *dst, int n)
{
	int k = 0;
	while (k < n && a->rt != a->rh)
		dst[k++] = a->ring[a->rt++ % DP_AUD_RING];
	return k;
}

int dp_aud_level_db10(const dp_aud_t *a)
{
	float r = a->ms / (32768.0f * 32768.0f);
	if (r < 1e-10f)
		return -990;
	return (int)(100 * dab_log10f(r) - 0.5f);
}

int dp_dac_map(const int16_t *pcm, int16_t *v, int n, int vol_pct, dp_ramp_t *r, int dir, int ramp_n)
{
	int clip = 0, dg = ramp_n > 0 ? (32768 + ramp_n - 1) / ramp_n : 32768;
	if (vol_pct < 0) vol_pct = 0;
	if (vol_pct > 100) vol_pct = 100;
	if (dg < 1) dg = 1;
	for (int i = 0; i < n; i++) {
		if (dir > 0)
			r->g = r->g + dg > 32768 ? 32768 : r->g + dg;
		else if (dir < 0)
			r->g = r->g > dg ? r->g - dg : 0;
		int32_t a = ((int32_t)pcm[i] * DP_AUD_LIM) >> 15;           /* 32767 → 2999 */
		a = a * vol_pct / 100;
		a = (int32_t)(((int64_t)a * r->g) >> 15);
		if (a >= DP_AUD_LIM || a <= -DP_AUD_LIM) {
			a = a > 0 ? DP_AUD_LIM : -DP_AUD_LIM;
			clip++;
		}
		v[i] = (int16_t)a;
	}
	return clip;
}
