/* R4-a. FFT 2048 (forward, W = exp(-2πj/N), unnormalised — like numpy.fft.fft).
   Stockham DIF: stage of length n with stride s: a,b,c,d = x[q+s(p+{0,1,2,3}m)], m = n/4,
   y[q+s(4p+0..3)] = (a+c)+(b+d), W^p((a-c)-j(b-d)), W^2p((a+c)-(b+d)), W^3p((a-c)+j(b-d)). */
#include "dab_fft.h"
#include "dab_math.h"

static float tw_re[DAB_TU], tw_im[DAB_TU];

void dab_fft_init(void)
{
	for (int k = 0; k < DAB_TU; k++) {
		double s, c;
		dab_sincos(-2 * DAB_PI * k / DAB_TU, &s, &c);
		tw_re[k] = (float)c;
		tw_im[k] = (float)s;
	}
}

void dab_fft2048(float *re, float *im, float *sre, float *sim)
{
	float *xr = re, *xi = im, *yr = sre, *yi = sim, *t;
	int n = DAB_TU, s = 1;
	while (n >= 4) {
		int m = n >> 2, step = DAB_TU / n;
		for (int p = 0; p < m; p++) {
			float w1r = tw_re[p * step], w1i = tw_im[p * step];
			float w2r = tw_re[2 * p * step], w2i = tw_im[2 * p * step];
			float w3r = tw_re[3 * p * step], w3i = tw_im[3 * p * step];
			const float *ar = xr + s * p, *ai = xi + s * p;
			const float *br = ar + s * m, *bi = ai + s * m, *cr = br + s * m, *ci = bi + s * m;
			const float *dr = cr + s * m, *di = ci + s * m;
			float *y0r = yr + s * 4 * p, *y0i = yi + s * 4 * p;
			float *y1r = y0r + s, *y1i = y0i + s, *y2r = y1r + s, *y2i = y1i + s, *y3r = y2r + s, *y3i = y2i + s;
			for (int q = 0; q < s; q++) {       /* contiguous loop: candidate for NEON */
				float apcr = ar[q] + cr[q], apci = ai[q] + ci[q];
				float amcr = ar[q] - cr[q], amci = ai[q] - ci[q];
				float bpdr = br[q] + dr[q], bpdi = bi[q] + di[q];
				float bmdr = br[q] - dr[q], bmdi = bi[q] - di[q];
				float u1r = amcr + bmdi, u1i = amci - bmdr;   /* (a-c) - j(b-d) */
				float u2r = apcr - bpdr, u2i = apci - bpdi;
				float u3r = amcr - bmdi, u3i = amci + bmdr;   /* (a-c) + j(b-d) */
				y0r[q] = apcr + bpdr;
				y0i[q] = apci + bpdi;
				y1r[q] = u1r * w1r - u1i * w1i;
				y1i[q] = u1r * w1i + u1i * w1r;
				y2r[q] = u2r * w2r - u2i * w2i;
				y2i[q] = u2r * w2i + u2i * w2r;
				y3r[q] = u3r * w3r - u3i * w3i;
				y3i[q] = u3r * w3i + u3i * w3r;
			}
		}
		t = xr; xr = yr; yr = t;
		t = xi; xi = yi; yi = t;
		n = m;
		s <<= 2;
	}
	if (n == 2) {                               /* last radix-2 stage, s = 1024 */
		for (int q = 0; q < s; q++) {
			float ar = xr[q], ai = xi[q], br = xr[q + s], bi = xi[q + s];
			yr[q] = ar + br; yi[q] = ai + bi;
			yr[q + s] = ar - br; yi[q + s] = ai - bi;
		}
		t = xr; xr = yr; yr = t;
		t = xi; xi = yi; yi = t;
	}
	if (xr != re) {
		for (int k = 0; k < DAB_TU; k++) {
			re[k] = xr[k];
			im[k] = xi[k];
		}
	}
}
