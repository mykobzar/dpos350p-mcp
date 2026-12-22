/* R4-a. Own math without libm (bare-metal): sin/cos, atan2, sqrt, log10, floor. */
#ifndef DAB_MATH_H
#define DAB_MATH_H
#include <stdint.h>
#define DAB_PI 3.14159265358979323846

void dab_sincos(double x, double *s, double *c);   /* error ~1e-15 for |x| < 1e6 */
double dab_atan2(double y, double x);              /* error ~1e-14 */
double dab_floor(double x);
float dab_log10f(float x);                         /* error ~1e-6 */

static inline float dab_sqrtf(float x)
{
#if defined(__arm__) && defined(__ARM_FP)
	float r;
	__asm__("vsqrt.f32 %0, %1" : "=t"(r) : "t"(x));
	return r;
#else
	return __builtin_sqrtf(x);
#endif
}
static inline int64_t dab_lround(double x) { return (int64_t)dab_floor(x + 0.5); }
#endif
