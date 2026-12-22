/* R4-v. B8–B10 and mapping to DAC codes. */
#include "fm_audio.h"
#include "fm_math.h"

#define FPASS 15e3
#define FSTOP 18.5e3

int fm_resamp_init(fm_resamp_t *r, double fs_in, double fs_out)
{
	uint8_t *p = (uint8_t *)r;
	for (size_t i = 0; i < sizeof *r; i++)
		p[i] = 0;
	r->fs_in = fs_in;
	r->fs_out = fs_out;
	r->P = FM_RS_P;
	double f = fs_in;
	int k = 0;
	while (k < FM_RS_HB && f / 2 >= 60e3) {          /* ÷2 while the polyphase stage keeps ≥ 60 kHz */
		double beta, h[FM_HB_MAX];
		int n = fm_kaiser_ord(70.0, ((f / 2 - FSTOP) - FSTOP) / (f / 2), &beta);
		n = (n / 4) * 4 + 3;
		if (n < 7)
			n = 7;
		if (n > FM_HB_MAX)
			return -1;
		fm_firwin(h, n, 0, f / 4, f, beta);
		for (int i = 0; i < n; i++)
			if (((i - (n - 1) / 2) & 1) == 0 && i != (n - 1) / 2)
				h[i] = 0;
		fm_q15(r->hb_h[k], h, n, 1.0);
		r->hb_n[k] = n;
		for (int c = 0; c < 2; c++)
			fm_fir_init(&r->hb[c][k], r->hb_h[k], n, 2, 1, 1, 15, r->hb_buf[c][k], FM_HB_MAX + FM_FRAME);
		f /= 2;
		k++;
	}
	r->nhb = k;
	r->fs_poly = f;
	/* prototype as the model PolyResampler: Kaiser 60 dB, transition 15 → 18.5 kHz, at fs_poly·P, × P */
	double beta;
	int n = fm_kaiser_ord(60.0, (FSTOP - FPASS) / (f * r->P / 2), &beta);
	int L = (n + r->P - 1) / r->P;
	if (L > FM_RS_LMAX)
		return -1;
	r->L = L;
	/* firwin(L·P, 16.75 kHz, fs·P) — per tap, without an array: the normalisation sum is a separate pass */
	const int N = L * r->P;
	double nyq = f * r->P / 2, c = (FPASS + FSTOP) / 2 / nyq, i0b = fm_i0(beta), s = 0;
	for (int pass = 0; pass < 2; pass++)
		for (int i = 0; i < N; i++) {
			double m = i - (N - 1) / 2.0, rr = 2.0 * i / (N - 1) - 1;
			double h = c * fm_sinc(c * m) * fm_i0(beta * fm_sqrt(1 - rr * rr > 0 ? 1 - rr * rr : 0)) / i0b;
			if (pass == 0) {
				s += h;
				continue;
			}
			h = h / s * r->P;
			/* tap i = ph + j·P → phase ph, position L−1−j */
			int ph = i % r->P, j = i / r->P;
			r->H[ph * L + (L - 1 - j)] = fm_sat16(fm_lround(h * 32768.0));
			if (ph == 0 && j >= 1)                   /* phase P = phase 0 shifted by 1: h[(j'+1)P] at position L−1−j' */
				r->H[r->P * L + (L - 1 - (j - 1))] = r->H[0 * L + (L - 1 - j)];
		}
	r->H[r->P * L + 0] = 0;                          /* h[L·P] = 0 (past the edge) */
	r->nx = L - 1;
	r->t = (uint64_t)(L - 1) << 32;
	r->step0 = r->step = (uint64_t)(f / fs_out * 4294967296.0 + 0.5);
	return 0;
}

void fm_resamp_ppm(fm_resamp_t *r, float ppm)
{
	r->step = (uint64_t)((double)r->step0 / (1.0 + ppm * 1e-6) + 0.5);
}

double fm_resamp_delay(const fm_resamp_t *r)
{
	double d = 0, f = r->fs_in;
	for (int k = 0; k < r->nhb; k++) {
		d += (r->hb_n[k] - 1) / 2.0 / f;
		f /= 2;
	}
	return d + (r->L * r->P - 1) / 2.0 / r->P / f;
}

int fm_resamp_run(fm_resamp_t *r, int nch, int16_t *const in[2], int n, int16_t *const y[2])
{
	const int L = r->L;
	int m = 0;
	for (int c = 0; c < nch; c++) {
		int16_t *dst = r->x[c] + r->nx;
		if (r->nhb == 0) {
			for (int i = 0; i < n; i++)
				dst[i] = in[c][i];
			m = n;
		} else {
			const int16_t *src = in[c];
			int k = n;
			for (int s = 0; s < r->nhb; s++) {
				int16_t *o = s == r->nhb - 1 ? dst : r->tmp;
				k = fm_fir_run(&r->hb[c][s], src, k, o);
				src = o;
			}
			m = k;
		}
	}
	int tot = r->nx + m, ny = 0;
	uint64_t t = r->t;
	while ((int)(t >> 32) < tot) {
		int idx = (int)(t >> 32), ph = (int)(((t & 0xFFFFFFFFu) * (uint64_t)r->P + 0x80000000u) >> 32);
		const int16_t *h = r->H + ph * L;
		for (int c = 0; c < nch; c++)
			y[c][ny] = fm_sat16((fm_dot16(r->x[c] + idx - L + 1, h, L) + (1 << 14)) >> 15);
		ny++;
		t += r->step;
	}
	int drop = tot - (L - 1);
	for (int c = 0; c < nch; c++)
		for (int i = 0; i < L - 1; i++)
			r->x[c][i] = r->x[c][drop + i];
	r->nx = L - 1;
	r->t = t - ((uint64_t)drop << 32);
	return ny;
}

void fm_deemph_init(fm_deemph_t *d, double fs, double tau)
{
	d->a = fm_lround((1 - fm_exp(-1 / (fs * tau))) * 32768.0);
	d->y[0] = d->y[1] = 0;
}

void fm_deemph_run(fm_deemph_t *d, int c, const int16_t *x, int n, int16_t *y)
{
	int32_t s = d->y[c];
	for (int i = 0; i < n; i++) {
		s += (int32_t)(((int64_t)d->a * ((int32_t)x[i] * 256 - s)) >> 15);
		y[i] = fm_sat16((s + 128) >> 8);
	}
	d->y[c] = s;
}

void fm_dcblk_run(fm_dcblk_t *d, int c, int16_t *x, int n)
{
	/* y = x − x1 + a·y1, a = 0,999 (Q15 32735) */
	int32_t x1 = d->x1[c], y1 = d->y1[c];
	for (int i = 0; i < n; i++) {
		int32_t xi = (int32_t)x[i] * 256;
		y1 = xi - x1 + (int32_t)(((int64_t)32735 * y1) >> 15);
		x1 = xi;
		x[i] = fm_sat16((y1 + 128) >> 8);
	}
	d->x1[c] = x1;
	d->y1[c] = y1;
}

void fm_dac_map(const int16_t *a, int n, int vol, uint16_t *dac)
{
	/* code = 0x2000 + a·vol·3000/(8192·256), window ± 3000 (the FPGA limits it once more) */
	for (int i = 0; i < n; i++) {
		int32_t v = (int32_t)(((int64_t)a[i] * vol * 375 + (1 << 17)) >> 18);
		if (v > 3000)
			v = 3000;
		if (v < -3000)
			v = -3000;
		dac[i] = (uint16_t)(0x2000 + v);
	}
}
