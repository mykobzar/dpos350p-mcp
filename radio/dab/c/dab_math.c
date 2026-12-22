/* R4-a. Own math (no libm). Taylor series with argument reduction — accuracy is more than sufficient. */
#include "dab_math.h"

double dab_floor(double x)
{
	int64_t i = (int64_t)x;
	if ((double)i > x)
		i--;
	return (double)i;
}

void dab_sincos(double x, double *s, double *c)
{
	/* reduction to r ∈ [-π/4, π/4], x = r + k·π/2 (Cody-Waite, π/2 in two parts) */
	const double pio2_hi = 1.57079632673412561417, pio2_lo = 6.07710050650619224932e-11;
	double kd = dab_floor(x * 0.63661977236758134308 + 0.5);
	int k = (int)((int64_t)kd & 3);
	double r = (x - kd * pio2_hi) - kd * pio2_lo, r2 = r * r;
	double sn = r * (1 + r2 * (-1.0 / 6 + r2 * (1.0 / 120 + r2 * (-1.0 / 5040 + r2 * (1.0 / 362880 +
	            r2 * (-1.0 / 39916800 + r2 * (1.0 / 6227020800.0 + r2 * (-1.0 / 1307674368000.0))))))));
	double cs = 1 + r2 * (-0.5 + r2 * (1.0 / 24 + r2 * (-1.0 / 720 + r2 * (1.0 / 40320 + r2 * (-1.0 / 3628800 +
	            r2 * (1.0 / 479001600 + r2 * (-1.0 / 87178291200.0 + r2 * (1.0 / 20922789888000.0))))))));
	switch (k) {
	case 0: *s = sn; *c = cs; break;
	case 1: *s = cs; *c = -sn; break;
	case 2: *s = -sn; *c = -cs; break;
	default: *s = -cs; *c = sn; break;
	}
}

static double atan01(double z)            /* z ∈ [0, 1] */
{
	const double sqrt3 = 1.73205080756887729353;
	double add = 0;
	if (z > 0.26794919243112270) {        /* tg(π/12) */
		z = (z * sqrt3 - 1) / (sqrt3 + z);
		add = DAB_PI / 6;
	}
	double z2 = z * z, t = z, sum = 0;
	for (int n = 1; n <= 31; n += 2) {     /* |z| ≤ 0.268: 16 terms → < 1e-17 */
		sum += ((n & 2) ? -t : t) / n;
		t *= z2;
	}
	return sum + add;
}

double dab_atan2(double y, double x)
{
	double ax = x < 0 ? -x : x, ay = y < 0 ? -y : y, a;
	if (ax == 0 && ay == 0)
		return 0;
	if (ay <= ax)
		a = atan01(ay / ax);
	else
		a = DAB_PI / 2 - atan01(ax / ay);
	if (x < 0)
		a = DAB_PI - a;
	return y < 0 ? -a : a;
}

float dab_log10f(float x)
{
	union { float f; uint32_t u; } v = { x };
	if (x <= 0)
		return -1e30f;
	int e = (int)((v.u >> 23) & 255) - 127;
	v.u = (v.u & 0x007FFFFFu) | 0x3F800000u;    /* m ∈ [1, 2) */
	double m = v.f;
	if (m > 1.41421356237) {
		m *= 0.5;
		e++;
	}
	double t = (m - 1) / (m + 1), t2 = t * t, s = 0, p = t;  /* ln m = 2·atanh t, |t| ≤ 0,172 */
	for (int n = 1; n <= 15; n += 2) {
		s += p / n;
		p *= t2;
	}
	return (float)((2 * s + e * 0.69314718055994530942) * 0.43429448190325182765);
}
