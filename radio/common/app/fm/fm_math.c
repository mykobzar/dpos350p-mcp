/* R4-v. Own maths (no libm): sin/cos/atan2/floor/log10 — copy of fm_math.c (R4-a); exp/ln/I0 and FIR design — own. */
#include "fm_math.h"

double fm_floor(double x)
{
	int64_t i = (int64_t)x;
	if ((double)i > x)
		i--;
	return (double)i;
}

void fm_sincos(double x, double *s, double *c)
{
	/* reduction to r ∈ [-π/4, π/4], x = r + k·π/2 (Cody–Waite, π/2 in two parts) */
	const double pio2_hi = 1.57079632673412561417, pio2_lo = 6.07710050650619224932e-11;
	double kd = fm_floor(x * 0.63661977236758134308 + 0.5);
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
		add = FM_PI / 6;
	}
	double z2 = z * z, t = z, sum = 0;
	for (int n = 1; n <= 31; n += 2) {     /* |z| ≤ 0.268: 16 terms → < 1e-17 */
		sum += ((n & 2) ? -t : t) / n;
		t *= z2;
	}
	return sum + add;
}

double fm_atan2(double y, double x)
{
	double ax = x < 0 ? -x : x, ay = y < 0 ? -y : y, a;
	if (ax == 0 && ay == 0)
		return 0;
	if (ay <= ax)
		a = atan01(ay / ax);
	else
		a = FM_PI / 2 - atan01(ax / ay);
	if (x < 0)
		a = FM_PI - a;
	return y < 0 ? -a : a;
}

float fm_log10f(float x)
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

double fm_exp(double x)
{
	/* e^x = 2^k · e^r, |r| ≤ ln2/2 */
	const double ln2 = 0.69314718055994530942;
	if (x < -700)
		return 0;
	double kd = fm_floor(x / ln2 + 0.5), r = x - kd * ln2, s = 1, t = 1;
	for (int n = 1; n < 20; n++) {
		t *= r / n;
		s += t;
	}
	int k = (int)kd;
	union { double d; uint64_t u; } v;
	while (k > 1000) { s *= 8.98846567431158e307; k -= 1023; }
	v.u = (uint64_t)(k + 1023) << 52;
	return s * v.d;
}

double fm_log(double x)
{
	union { double d; uint64_t u; } v = { x };
	if (x <= 0)
		return -1e300;
	int e = (int)((v.u >> 52) & 2047) - 1023;
	v.u = (v.u & 0x000FFFFFFFFFFFFFull) | 0x3FF0000000000000ull;
	double m = v.d;
	if (m > 1.41421356237309504880) {
		m *= 0.5;
		e++;
	}
	double t = (m - 1) / (m + 1), t2 = t * t, s = 0, p = t;     /* ln m = 2·atanh t, |t| ≤ 0,172 */
	for (int n = 1; n <= 31; n += 2) {
		s += p / n;
		p *= t2;
	}
	return 2 * s + e * 0.69314718055994530942;
}

double fm_i0(double x)
{
	double s = 1, t = 1, q = x * x / 4;
	for (int k = 1; k < 200; k++) {
		t *= q / ((double)k * k);
		s += t;
		if (t < s * 1e-17)
			break;
	}
	return s;
}

double fm_kaiser_beta(double a)
{
	if (a > 50)
		return 0.1102 * (a - 8.7);
	if (a > 21)
		return 0.5842 * fm_exp(0.4 * fm_log(a - 21)) + 0.07886 * (a - 21);
	return 0;
}

int fm_kaiser_ord(double a, double width, double *beta)
{
	*beta = fm_kaiser_beta(a);
	double n = (a - 7.95) / 2.285 / (FM_PI * width) + 1;
	int k = (int)n;
	return (double)k < n ? k + 1 : k;
}

static double win(int i, int n, double beta)
{
	if (n == 1)
		return 1;
	if (beta < 0)
		return 0.54 - 0.46 * fm_cos(2 * FM_PI * i / (n - 1));
	double r = 2.0 * i / (n - 1) - 1;
	return fm_i0(beta * fm_sqrt(1 - r * r > 0 ? 1 - r * r : 0)) / fm_i0(beta);
}

void fm_firwin(double *h, int n, double f1, double f2, double fs, double beta)
{
	double nyq = fs / 2, c1 = f1 / nyq, c2 = f2 / nyq, sf = f1 > 0 ? (c1 + c2) / 2 : 0, s = 0;
	for (int i = 0; i < n; i++) {
		double m = i - (n - 1) / 2.0;
		h[i] = (c2 * fm_sinc(c2 * m) - (f1 > 0 ? c1 * fm_sinc(c1 * m) : 0)) * win(i, n, beta);
		s += h[i] * fm_cos(FM_PI * m * sf);
	}
	for (int i = 0; i < n; i++)
		h[i] /= s;
}

void fm_firwin2(double *h, int n, const double *freq, const double *gain, int nf, double fs, double beta)
{
	/* scipy: nfreqs = 1 + 2^ceil(log2 n); fx = interp(grid, freq, gain); · e^{-jπ(n-1)/2·x}; irfft; [:n] · window */
	int p = 1;
	while (p < n)
		p <<= 1;
	int nfr = p + 1, len = 2 * p;
	double nyq = fs / 2;
	for (int k = 0; k < n; k++) {
		double acc = 0;
		for (int m = 0; m < nfr; m++) {
			double x = (double)m / (nfr - 1), fx;          /* frequency / nyq */
			double f = x * nyq;
			int j = 0;
			while (j < nf - 2 && freq[j + 1] < f)
				j++;
			if (f <= freq[0])
				fx = gain[0];
			else if (f >= freq[nf - 1])
				fx = gain[nf - 1];
			else
				fx = gain[j] + (gain[j + 1] - gain[j]) * (f - freq[j]) / (freq[j + 1] - freq[j]);
			double ang = -(n - 1) / 2.0 * FM_PI * x + 2 * FM_PI * m * k / len;
			double re = fx * fm_cos(ang);
			acc += (m == 0 || m == nfr - 1) ? re : 2 * re;
		}
		h[k] = acc / len * win(k, n, beta);
	}
}

double fm_fir_pow(const double *h, int n, double f, double fs)
{
	double re = 0, im = 0, s, c, wr = 1, wi = 0;
	fm_sincos(-2 * FM_PI * f / fs, &s, &c);
	for (int i = 0; i < n; i++) {             /* e^{−jωi} by rotation (n ≤ 127: error ~1e-14) */
		re += h[i] * wr;
		im += h[i] * wi;
		double t = wr * c - wi * s;
		wi = wr * s + wi * c;
		wr = t;
	}
	return re * re + im * im;
}

int32_t fm_q15(int16_t *q, const double *h, int n, double scale)
{
	int32_t s = 0;
	for (int i = 0; i < n; i++) {
		int32_t v = fm_lround(h[i] * scale * 32768.0);
		q[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
		s += q[i];
	}
	return s;
}
