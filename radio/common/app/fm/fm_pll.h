/* R4-v. B6 19 kHz pilot PLL (block-wise: NCO uint32 per sample, phase detector and PI filter once per 64 samples,
   linear PD Im(z)/|z|avg) and B7 stereo demodulator S = MPX·2g·sin 2φ — port of the model rx.PilotPLL and FmRx._frame.
   θ — NCO phase, pilot = 0.09·sin φ, φ = θ + π/2. */
#ifndef FM_PLL_H
#define FM_PLL_H
#include "fm_dsp.h"

#define FM_PLL_NB 64

typedef struct {
	double fs;
	float kp, ki, W0, W, wmax, alpha, lock_on, lock_off;
	uint32_t th;                    /* NCO phase at the start of the next block */
	float c_re, c_im, a_lp;         /* smoothed complex pilot amplitude and |z| */
	int locked;
} fm_pll_t;

void fm_pll_init(fm_pll_t *p, double fs, float fn);
/* n a multiple of 64; th[] — phase θ of every sample (for RDS and stereo) */
void fm_pll_run(fm_pll_t *p, const int16_t *mpx, int n, uint32_t *th);
static inline float fm_pll_level(const fm_pll_t *p) { return __builtin_sqrtf(p->c_re * p->c_re + p->c_im * p->c_im); }
float fm_pll_freq_hz(const fm_pll_t *p);
float fm_pll_phase(const fm_pll_t *p);   /* arg(c_lp), rad */
/* B7: s = mpx·(2g)·sin 2φ, g = 1/sinc(38 kHz/fs) — detector droop correction; gq = round(2g·2^14) */
void fm_stereo_run(const int16_t *mpx, const uint32_t *th, int n, int32_t gq, int16_t *s);
#endif
