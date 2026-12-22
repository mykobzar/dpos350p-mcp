/* R4-v. B6 pilot PLL, B7 stereo. Loop in float once per 64 samples; per sample — 2 MAC (int16×Q15, int64 sum). */
#include "fm_pll.h"
#include "fm_math.h"

#define TWO_PI 6.283185307179586
static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

void fm_pll_init(fm_pll_t *p, double fs, float fn)
{
	p->fs = fs;
	double T = FM_PLL_NB / fs, wn = TWO_PI * fn, zeta = 0.707;
	p->kp = (float)(2 * zeta * wn * T);
	p->ki = (float)((wn * T) * (wn * T));
	p->W0 = p->W = (float)(TWO_PI * FM_FP / fs * FM_PLL_NB);
	p->wmax = (float)(TWO_PI * 30.0 * T);
	p->alpha = (float)(T / 0.05);
	p->lock_on = 0.02f;
	p->lock_off = 0.012f;
	p->th = 0;
	p->c_re = p->c_im = p->a_lp = 0;
	p->locked = 0;
}

void fm_pll_run(fm_pll_t *p, const int16_t *mpx, int n, uint32_t *th)
{
	const double r2p = 4294967296.0 / TWO_PI;
	const float sc = 2.0f / (FM_PLL_NB * 32768.0f * FM_MPX_ONE);
	for (int b = 0; b + FM_PLL_NB <= n; b += FM_PLL_NB) {
		uint32_t step = (uint32_t)(int64_t)((double)p->W / FM_PLL_NB * r2p + 0.5), ph = p->th;
		int64_t zr = 0, zi = 0;
		for (int i = 0; i < FM_PLL_NB; i++, ph += step) {
			th[b + i] = ph;
			zr += mpx[b + i] * fm_cos_q15(ph);
			zi -= mpx[b + i] * fm_sin_q15(ph);
		}
		float z_re = (float)zr * sc, z_im = (float)zi * sc;
		p->c_re += p->alpha * (z_re - p->c_re);
		p->c_im += p->alpha * (z_im - p->c_im);
		p->a_lp += p->alpha * (__builtin_sqrtf(z_re * z_re + z_im * z_im) - p->a_lp);
		float e = clampf(z_im / (p->a_lp > 0.005f ? p->a_lp : 0.005f), -1.5f, 1.5f);
		/* θ ← θ + W + kp·e (mod 2π) */
		p->th += (uint32_t)(int64_t)((double)(p->W + p->kp * e) * r2p + 0.5);
		p->W = clampf(p->W + p->ki * e, p->W0 - p->wmax, p->W0 + p->wmax);
	}
	float lvl = fm_pll_level(p), coh = lvl / (p->a_lp > 1e-12f ? p->a_lp : 1e-12f);
	float ang = (float)fm_atan2(p->c_im, p->c_re);
	if (!p->locked && lvl > p->lock_on && coh > 0.8f && ang > -0.3f && ang < 0.3f)
		p->locked = 1;
	else if (p->locked && (lvl < p->lock_off || coh < 0.5f))
		p->locked = 0;
}

float fm_pll_freq_hz(const fm_pll_t *p) { return (float)(p->W / FM_PLL_NB * p->fs / TWO_PI); }
float fm_pll_phase(const fm_pll_t *p) { return (float)fm_atan2(p->c_im, p->c_re); }

void fm_stereo_run(const int16_t *mpx, const uint32_t *th, int n, int32_t gq, int16_t *s)
{
	/* sin 2φ = sin(2θ + π) = −sin 2θ */
	for (int i = 0; i < n; i++) {
		int32_t v = -((mpx[i] * fm_sin_q15(2 * th[i])) >> 15);
		s[i] = fm_sat16((v * gq + (1 << 13)) >> 14);
	}
}
