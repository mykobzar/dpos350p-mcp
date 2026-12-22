/* R4-v. Own maths without libm (bare-metal) and filter design at start-up (as scipy.signal: firwin, firwin2, kaiserord).
   sin/cos, atan2, floor, log10 — port of dab_math.c (R4-a); exp/ln/I0 — series. All double — only during setup. */
#ifndef FM_MATH_H
#define FM_MATH_H
#include <stdint.h>
#define FM_PI 3.14159265358979323846

void fm_sincos(double x, double *s, double *c);     /* error ~1e-15 for |x| < 1e6 */
double fm_atan2(double y, double x);
double fm_floor(double x);
double fm_exp(double x);
double fm_log(double x);
float fm_log10f(float x);
double fm_i0(double x);                             /* modified Bessel function of order 0 (Kaiser window) */
static inline double fm_sqrt(double x)
{
#if defined(__arm__) && defined(__ARM_FP)
	double r;
	__asm__("vsqrt.f64 %P0, %P1" : "=w"(r) : "w"(x));
	return r;
#else
	return __builtin_sqrt(x);
#endif
}
static inline float fm_sqrtf(float x)
{
#if defined(__arm__) && defined(__ARM_FP)
	float r;
	__asm__("vsqrt.f32 %0, %1" : "=t"(r) : "t"(x));
	return r;
#else
	return __builtin_sqrtf(x);
#endif
}
static inline double fm_sin(double x) { double s, c; fm_sincos(x, &s, &c); return s; }
static inline double fm_cos(double x) { double s, c; fm_sincos(x, &s, &c); return c; }
static inline double fm_sinc(double x) { return x == 0 ? 1.0 : fm_sin(FM_PI * x) / (FM_PI * x); }
static inline int32_t fm_lround(double x) { return (int32_t)fm_floor(x + 0.5); }
static inline float fm_db10(float x) { return 10.0f * fm_log10f(x); }

/* windows: kaiser (beta) / hamming, as scipy.signal.get_window(..., fftbins=False) */
double fm_kaiser_beta(double atten_db);
int fm_kaiser_ord(double atten_db, double width_nyq, double *beta);   /* → numtaps (kaiserord) */
/* firwin: low-pass (f1 = 0) or band-pass [f1, f2]; beta < 0 — Hamming window; normalisation as scipy (scale=True) */
void fm_firwin(double *h, int n, double f1, double f2, double fs, double beta);
/* firwin2: grid (freq[], gain[]) of nf points on [0, fs/2], Kaiser window beta (as scipy.signal.firwin2) */
void fm_firwin2(double *h, int n, const double *freq, const double *gain, int nf, double fs, double beta);
/* |H(f)|² of a FIR (real taps) */
double fm_fir_pow(const double *h, int n, double f, double fs);
/* to Q15 with rounding; → sum of the quantised taps */
int32_t fm_q15(int16_t *q, const double *h, int n, double scale);
#endif
