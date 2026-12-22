/* R4-v. Common code for host tests: model reference data (dump_ref.py → REF), JSON parsing (flat key search), tone/SINAD. */
#ifndef TUTIL_H
#define TUTIL_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>
#ifndef SCR
#define SCR "/tmp/radio-scratch"   /* make S=dir — your own */
#endif
#ifndef REF
#define REF SCR "/fmc"
#endif
#ifndef REC
#define REC "recordings"   /* folder with your own IQ recordings; override with -DREC=... */
#endif
static int t_fail;
#define CHECK(c, ...) do { if (!(c)) { t_fail++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static void *readall(const char *path, long *len)
{
	FILE *f = fopen(path, "rb");
	if (!f) { printf("no file %s (run test/dump_ref.py)\n", path); exit(2); }
	fseek(f, 0, SEEK_END); *len = ftell(f); fseek(f, 0, SEEK_SET);
	void *p = malloc(*len + 1);
	if (fread(p, 1, *len, f) != (size_t)*len) exit(2);
	fclose(f);
	((char *)p)[*len] = 0;
	return p;
}
static int t_done(const char *name)
{
	printf("%s: %s\n", name, t_fail ? "FAIL" : "OK");
	return t_fail ? 1 : 0;
}
/* "key": value — first occurrence after from (NULL — from the start) */
static inline const char *jfind(const char *js, const char *key)
{
	char k[96];
	snprintf(k, sizeof k, "\"%s\":", key);
	const char *p = strstr(js, k);
	return p ? p + strlen(k) : NULL;
}
static inline double jnum(const char *js, const char *key)
{
	const char *p = jfind(js, key);
	if (!p) return NAN;
	while (*p == ' ') p++;
	if (!strncmp(p, "null", 4)) return NAN;
	if (!strncmp(p, "true", 4)) return 1;
	if (!strncmp(p, "false", 5)) return 0;
	if (*p == '"') p++;
	return strtod(p, NULL);
}
static inline int jstr(const char *js, const char *key, char *out, int cap)   /* → 0 null, 1 string */
{
	const char *p = jfind(js, key);
	out[0] = 0;
	if (!p) return 0;
	while (*p == ' ') p++;
	if (*p != '"') return 0;
	p++;
	int k = 0;
	while (*p && *p != '"' && k < cap - 1) {
		if (*p == '\\' && p[1]) p++;
		out[k++] = *p++;
	}
	out[k] = 0;
	return 1;
}
/* Least squares: a·sin + b·cos + c at frequency f0 → amplitude; res (if not NULL) — residual */
static inline double tone_fit(const float *y, int n, double fs, double f0, float *res)
{
	double S[3][3] = {{0}}, B[3] = {0};
	for (int i = 0; i < n; i++) {
		double w = 2 * M_PI * f0 * i / fs, v[3] = {sin(w), cos(w), 1};
		for (int a = 0; a < 3; a++) {
			B[a] += v[a] * y[i];
			for (int b = 0; b < 3; b++) S[a][b] += v[a] * v[b];
		}
	}
	/* Gauss 3×3 */
	for (int c = 0; c < 3; c++)
		for (int r = c + 1; r < 3; r++) {
			double k = S[r][c] / S[c][c];
			for (int q = 0; q < 3; q++) S[r][q] -= k * S[c][q];
			B[r] -= k * B[c];
		}
	double x[3];
	for (int r = 2; r >= 0; r--) {
		double s = B[r];
		for (int q = r + 1; q < 3; q++) s -= S[r][q] * x[q];
		x[r] = s / S[r][r];
	}
	if (res)
		for (int i = 0; i < n; i++) {
			double w = 2 * M_PI * f0 * i / fs;
			res[i] = (float)(y[i] - (x[0] * sin(w) + x[1] * cos(w) + x[2]));
		}
	return hypot(x[0], x[1]);
}
/* SINAD: tone against everything else in 20 Hz…15 kHz (FIR 255 forward-backward, no edge) — as meas.sinad */
static inline double sinad(const float *y0, int n0, double fs, double f0, double skip)
{
	int s = (int)(skip * fs), n = n0 - s;
	const float *y = y0 + s;
	float *r = malloc(n * sizeof *r), *t = malloc(n * sizeof *t);
	double amp = tone_fit(y, n, fs, f0, r);
	static double h[255];
	double c1 = 20 / (fs / 2), c2 = 15000 / (fs / 2), sc = 0;
	for (int i = 0; i < 255; i++) {
		double m = i - 127, w = 0.54 - 0.46 * cos(2 * M_PI * i / 254);
		double a = m == 0 ? c2 : sin(M_PI * c2 * m) / (M_PI * m), b = m == 0 ? c1 : sin(M_PI * c1 * m) / (M_PI * m);
		h[i] = (a - b) * w;
		sc += h[i] * cos(M_PI * m * (c1 + c2) / 2);
	}
	for (int i = 0; i < 255; i++) h[i] /= sc;
	for (int pass = 0; pass < 2; pass++) {
		for (int i = 0; i < n; i++) {
			double a = 0;
			for (int k = 0; k < 255; k++) { int j = pass ? i + k - 127 : i - k + 127; if (j >= 0 && j < n) a += h[k] * r[j]; }
			t[i] = (float)a;
		}
		memcpy(r, t, n * sizeof *r);
	}
	double p = 0;
	int m = 0;
	for (int i = 400; i < n - 400; i++) { p += (double)r[i] * r[i]; m++; }
	free(r); free(t);
	return 10 * log10(amp * amp / 2 / (p / m));
}
static inline double tone_amp(const float *y, int n, double fs, double f0, double skip)
{
	int s = (int)(skip * fs);
	return tone_fit(y + s, n - s, fs, f0, NULL);
}
/* comparison of two signals with an unknown (fractional) delay: x ≈ ref(t − d), |d| ≤ maxlag; → SNR of the difference, dB; *dly — d */
static inline double align_snr(const float *x, const float *ref, int n, int maxlag, int skip, double *dly, double *gain)
{
	double best = -1e300;
	int bl = 0;
	double cc[2 * 256 + 1];
	for (int l = -maxlag; l <= maxlag; l++) {
		double s = 0;
		for (int i = skip; i < n - skip; i++) s += (double)x[i] * ref[i - l];
		cc[l + maxlag] = s;
		if (s > best) { best = s; bl = l; }
	}
	double a = cc[bl + maxlag - 1], b = cc[bl + maxlag], c = cc[bl + maxlag + 1];
	double fr = (a - 2 * b + c) != 0 ? 0.5 * (a - c) / (a - 2 * b + c) : 0, d = bl + fr;
	/* ref(t − d) — sinc window of 64 samples (Kaiser 8) */
	double se = 0, ss = 0, sxr = 0, srr = 0;
	float *rs = malloc(n * sizeof *rs);
	for (int i = skip; i < n - skip; i++) {
		double t = i - d, v = 0;
		int i0 = (int)floor(t);
		for (int k = -31; k <= 32; k++) {
			int j = i0 + k;
			double u = t - j, w = u / 33.0;
			if (j < 0 || j >= n || fabs(w) >= 1) continue;
			double sn = fabs(u) < 1e-12 ? 1 : sin(M_PI * u) / (M_PI * u);
			double bw = 0, q = 64 * (1 - w * w) / 4, tt = 1;        /* I0(8√(1−w²)) */
			for (int m = 0; m < 40; m++) { bw += tt; tt *= q / ((m + 1.0) * (m + 1.0)); }
			v += ref[j] * sn * bw;
		}
		rs[i] = (float)(v / 427.56411572180474);                  /* I0(8) */
		sxr += (double)x[i] * rs[i];
		srr += (double)rs[i] * rs[i];
	}
	double g = sxr / srr;
	for (int i = skip; i < n - skip; i++) {
		double e = x[i] - rs[i];
		se += e * e;
		ss += (double)rs[i] * rs[i];
	}
	free(rs);
	if (dly) *dly = d;
	if (gain) *gain = g;
	return 10 * log10(ss / se);
}
#endif
