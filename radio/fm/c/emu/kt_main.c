/* R4-v/R4-g. fm_dsp kernels: NEON (this image, -DFM_NEON=1) against a scalar copy of the same fm_dsp.c (built with prefix s_,
   -DFM_NEON=0) in one A7 image for the emulator. Random data (PRNG), lengths 1…320, pointer offsets 0…7 samples.
   "Real" class: taps — Q15 scale with sum |h| ≤ 1 (as the chain filters); "extreme": full int16 (the sum may
   overflow 2^31 — both versions modulo 2^32). */
#include "fm_dsp.h"

int32_t s_fm_dot16(const int16_t *a, const int16_t *b, int n);
void s_fm_dot16x2(const int16_t *iq, const int16_t *h, int n, int32_t *re, int32_t *im);
void s_fm_fir_init(fm_fir_t *f, const int16_t *h, int n, int d, int ch, int hb, int sh, int16_t *buf, int cap);
int s_fm_fir_run(fm_fir_t *f, const int16_t *x, int nx, int16_t *y);
void s_fm_fir16_blk(const int16_t *x, const int16_t *h, int n, int nout, int32_t *y);

typedef struct {
	uint32_t calls[6], bad[6];          /* 0 dot16, 1 dot16x2, 2 fir ch1, 3 fir ch2 (incl. d = 1), 4 fir hb, 5 fir16_blk */
	uint32_t maxdiff[6];
} kt_res_t;

void kt_run(kt_res_t *r, int extreme, int ncase);
int32_t kt_one(int which, int n, int neon);

static uint32_t s = 1;
static int16_t rnd16(int extreme) { s = s * 1103515245u + 12345u; int v = (int)(s >> 16) - 32768; return (int16_t)(extreme ? v : v / 2); }
static int rnd(int m) { s = s * 1103515245u + 12345u; return (int)((s >> 8) % (uint32_t)m); }

static int16_t A[2 * 400 + 16], B[400 + 16], X[2 * 2400], Y1[2 * 2400], Y2[2 * 2400], BUF1[2 * 3000], BUF2[2 * 3000];

static void taps(int16_t *h, int n, int extreme)
{
	for (int i = 0; i < n; i++)
		h[i] = extreme ? rnd16(1) : (int16_t)(rnd16(0) / (n > 1 ? n : 1));   /* Σ|h| ≤ 16384·n/n */
}

static uint32_t adiff(int32_t a, int32_t b) { int64_t d = (int64_t)a - b; return (uint32_t)(d < 0 ? -d : d); }

void kt_run(kt_res_t *r, int extreme, int ncase)
{
	for (int c = 0; c < ncase; c++) {
		int n = 1 + rnd(320), oa = rnd(8), ob = rnd(8);
		for (int i = 0; i < 2 * n + 16; i++) A[i] = rnd16(1);
		taps(B + ob, n, extreme);
		int32_t x = fm_dot16(A + oa, B + ob, n), y = s_fm_dot16(A + oa, B + ob, n);
		r->calls[0]++; r->bad[0] += x != y; if (adiff(x, y) > r->maxdiff[0]) r->maxdiff[0] = adiff(x, y);
		int32_t re1, im1, re2, im2;
		fm_dot16x2(A + 2 * (oa / 2), B + ob, n, &re1, &im1);
		s_fm_dot16x2(A + 2 * (oa / 2), B + ob, n, &re2, &im2);
		r->calls[1]++; r->bad[1] += re1 != re2 || im1 != im2;
		if (adiff(re1, re2) > r->maxdiff[1]) r->maxdiff[1] = adiff(re1, re2);
		if (adiff(im1, im2) > r->maxdiff[1]) r->maxdiff[1] = adiff(im1, im2);
	}
	/* fm_fir_run: decimation 1…8, chunks of various lengths, ch 1 / 2, half-band (n = 4m+3) */
	for (int c = 0; c < ncase / 8; c++) {
		for (int kind = 2; kind <= 4; kind++) {
			int ch = kind == 3 ? 2 : 1, hb = kind == 4;
			int n = hb ? 4 * (1 + rnd(20)) + 3 : 1 + rnd(160), d = hb ? 2 : (rnd(2) ? 1 : 1 + rnd(8)), sh = 15;
			taps(B, n, extreme);
			fm_fir_t f1, f2;
			fm_fir_init(&f1, B, n, d, ch, hb, sh, BUF1, 3000);
			s_fm_fir_init(&f2, B, n, d, ch, hb, sh, BUF2, 3000);
			for (int blk = 0; blk < 6; blk++) {
				int nx = 1 + rnd(1500);
				for (int i = 0; i < nx * ch; i++) X[i] = rnd16(1);
				int k1 = fm_fir_run(&f1, X, nx, Y1), k2 = s_fm_fir_run(&f2, X, nx, Y2);
				r->calls[kind]++;
				int bad = k1 != k2;
				for (int i = 0; i < k1 * ch && !bad; i++) {
					uint32_t dd = adiff(Y1[i], Y2[i]);
					if (dd > r->maxdiff[kind]) r->maxdiff[kind] = dd;
					bad |= dd != 0;
				}
				r->bad[kind] += bad;
			}
		}
	}
}

static int32_t Z1[1600], Z2[1600];

/* fm_fir16_blk: lengths 1…64, outputs 1…1200 */
void kt_blk(kt_res_t *r, int extreme, int ncase);
void kt_blk(kt_res_t *r, int extreme, int ncase)
{
	for (int c = 0; c < ncase; c++) {
		int n = 1 + rnd(64), no = 1 + rnd(1200), o = rnd(8);
		for (int i = 0; i < no + n + 8; i++) X[i] = rnd16(1);
		taps(B, n, extreme);
		fm_fir16_blk(X + o, B, n, no, Z1);
		s_fm_fir16_blk(X + o, B, n, no, Z2);
		r->calls[5]++;
		int bad = 0;
		for (int i = 0; i < no; i++) {
			uint32_t dd = adiff(Z1[i], Z2[i]);
			if (dd > r->maxdiff[5]) r->maxdiff[5] = dd;
			bad |= dd != 0;
		}
		r->bad[5] += bad;
	}
}

/* one kernel call on fixed data — for instruction counting (which: 0 dot16, 1 dot16x2) */
int32_t kt_one(int which, int n, int neon)
{
	int32_t re, im;
	if (which == 0)
		return neon ? fm_dot16(A, B, n) : s_fm_dot16(A, B, n);
	if (neon) fm_dot16x2(A, B, n, &re, &im); else s_fm_dot16x2(A, B, n, &re, &im);
	return re ^ im;
}
