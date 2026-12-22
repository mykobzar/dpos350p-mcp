/* R4-a, block 2. FFT 2048 against numpy.fft (float64 → float32): relative error; tables against the model. */
#include "tutil.h"
#include "../dab_fft.h"
#include "../dab_tab.h"
#include "../dab_math.h"

int main(void)
{
	long n;
	dab_tab_init();
	float *in = readall(REF "/fft_in.f32", &n), *ref = readall(REF "/fft_out.f32", &n);
	static float re[2048], im[2048], wr[2048], wi[2048];
	for (int k = 0; k < 2048; k++) { re[k] = in[2 * k]; im[k] = in[2 * k + 1]; }
	dab_fft2048(re, im, wr, wi);
	double e = 0, p = 0;
	for (int k = 0; k < 2048; k++) {
		double dr = re[k] - ref[2 * k], di = im[k] - ref[2 * k + 1];
		e += dr * dr + di * di; p += ref[2 * k] * ref[2 * k] + ref[2 * k + 1] * ref[2 * k + 1];
	}
	double rel = sqrt(e / p);
	printf("  FFT 2048: rel. error %.2e (float32)\n", rel);
	CHECK(rel < 1e-6, "FFT error %.2e", rel);
	/* PRS and frequency interleaving tables */
	char *t = readall(REF "/prs.txt", &n), *q = t;
	int bad = 0;
	for (int i = 0; i < DAB_K; i++) bad += (int)strtol(q, &q, 10) != dab_prs_ph[i];
	CHECK(!bad, "PRS: %d mismatches", bad);
	t = readall(REF "/fmap.txt", &n); q = t; bad = 0;
	for (int i = 0; i < DAB_K; i++) bad += dab_kidx_k(dab_fmap_pos[i]) != (int)strtol(q, &q, 10);
	CHECK(!bad, "frequency interleaving: %d mismatches", bad);
	/* own math against libm */
	double me = 0;
	for (int i = -2000; i <= 2000; i++) {
		double x = i * 0.0137 * (1 + (i & 7)), s, c;
		dab_sincos(x, &s, &c);
		me = fmax(me, fmax(fabs(s - sin(x)), fabs(c - cos(x))));
		double a = dab_atan2(sin(x) * (1 + (i & 3)), cos(x) * (1 + (i & 3))) - atan2(sin(x), cos(x));
		me = fmax(me, fabs(a));
		me = fmax(me, fabs(dab_log10f((float)(fabs(x) + 1e-3)) - log10f((float)(fabs(x) + 1e-3))) * 1e-8);
	}
	printf("  sin/cos/atan2: max error %.1e\n", me);
	CHECK(me < 1e-12, "math %.2e", me);
	return t_done("t_fft");
}
