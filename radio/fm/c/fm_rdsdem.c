/* R4-v. R1 + R2 (RDS demodulator). */
#include "fm_rdsdem.h"
#include "fm_math.h"

/* symbol shape: H_T(f) = sqrt(cos(π f td/4)), 0 ≤ f ≤ 2/td; h(t) = 2∫H cos 2πft df (trapezoids, 801 points) — as gen.rds_shape_h */
static double shape_h(double t)
{
	const double td = 1 / FM_RDS_RATE, fmax = 2 / td;
	const int N = 801;
	double s = 0, df = fmax / (N - 1);
	for (int i = 0; i < N; i++) {
		double f = i * df, c = fm_cos(FM_PI * f * td / 4);
		double v = fm_sqrt(c > 0 ? c : 0) * fm_cos(2 * FM_PI * f * t);
		s += (i == 0 || i == N - 1) ? v / 2 : v;
	}
	return 2 * s * df;
}

void fm_rdsdem_init(fm_rdsdem_t *r, double fs, fm_rds_t *dec)
{
	uint8_t *p = (uint8_t *)r;
	for (size_t i = 0; i < sizeof *r; i++)
		p[i] = 0;
	r->dec = dec;
	r->fs = fs;
	double f4 = fs / 4;
	r->D2 = (int)(f4 / 19000 + 0.5);
	if (r->D2 < 1)
		r->D2 = 1;
	r->fs_r = f4 / r->D2;
	r->sps = r->fs_r / FM_RDS_RATE;
	r->step_free = fm_rad2ph(2 * FM_PI * 3 * FM_FP / fs);
	/* R1: FIR ÷D2 at fs/4 */
	int n1 = (int)(f4 / 1000) | 1;
	if (n1 > FM_R1_MAX)
		n1 = FM_R1_MAX;
	double h[FM_R1_MAX];
	fm_firwin(h, n1, 0, 3000, f4, 7.0);
	fm_q15(r->h1, h, n1, 1.0);
	r->n1 = n1;
	fm_fir_init(&r->fir, r->h1, n1, r->D2, 2, 0, 15, r->fir_buf, FM_R1_MAX + FM_FRAME / 4);
	/* R2: matched filter = biphase symbol (3 bits) reversed, / Σ g² */
	const double td = 1 / FM_RDS_RATE;
	int n = ((int)(3.0 * td * r->fs_r + 0.5)) | 1;
	if (n > FM_MF_MAX)
		n = FM_MF_MAX;
	double g[FM_MF_MAX], gmax = 0, e = 0;
	for (int i = 0; i < n; i++) {
		double t = (double)(i - n / 2) / r->fs_r + td / 4;
		g[i] = shape_h(t) - shape_h(t - td / 2);
		if (g[i] > gmax)
			gmax = g[i];
		if (-g[i] > gmax)
			gmax = -g[i];
	}
	for (int i = 0; i < n; i++) {
		g[i] /= gmax;
		e += g[i] * g[i];
	}
	for (int i = 0; i < n; i++)
		r->mf[i] = (float)(g[n - 1 - i] / e);
	r->nmf = n;
	r->t = n;
	r->kt = 0.08f;
	r->kc0 = 0.05f;
	r->kc1 = 0.002f;
	r->re_lp = r->im_lp = 1e-30f;
	r->ref_locked = -1;
}

static void put_bit(fm_rdsdem_t *r, int b)
{
	r->bits[r->nbits++] = (uint8_t)b;
	if (r->log && r->log_n < r->log_cap)
		r->log[r->log_n++] = (uint8_t)b;
	if (r->nbits == (int)sizeof r->bits) {
		fm_rds_bits(r->dec, r->bits, r->nbits);
		r->nbits = 0;
	}
}

static inline void interp(const fm_rdsdem_t *r, double t, float *re, float *im)
{
	int i = (int)t;                 /* t > 0 */
	float f = (float)(t - i);
	*re = r->br[i] * (1 - f) + r->br[i + 1] * f;
	*im = r->bi[i] * (1 - f) + r->bi[i + 1] * f;
}

/* R2 over the R1 outputs (complex, MPX units) */
static int r2_run(fm_rdsdem_t *r, const float *xr, const float *xi, int n)
{
	int nb = 0;
	const int L = r->nmf;
	for (int k = 0; k < n; k++) {
		/* matched filter (lfilter: y[n] = Σ mf[j]·z[n−j]) — history in a ring */
		r->zr[r->zpos] = xr[k];
		r->zi[r->zpos] = xi[k];
		float sr = 0, si = 0;
		/* walk the ring backwards from zpos — in two straight chunks (same order of additions, no wrap check at every step) */
		const float *mf = r->mf, *zr = r->zr, *zi = r->zi;
		int j = 0;
		for (int q = r->zpos; q >= 0; q--, j++) {
			sr += mf[j] * zr[q];
			si += mf[j] * zi[q];
		}
		for (int q = L - 1; j < L; q--, j++) {
			sr += mf[j] * zr[q];
			si += mf[j] * zi[q];
		}
		r->zpos = r->zpos + 1 == L ? 0 : r->zpos + 1;
		if (r->nbuf < FM_RDS_BUF) {
			r->br[r->nbuf] = sr;
			r->bi[r->nbuf] = si;
			r->nbuf++;
		}
	}
	const double d = r->sps / 4;
	while (r->t + d + 2 < r->nbuf) {
		float yr, yi, er, ei, lr, li;
		interp(r, r->t, &yr, &yi);
		interp(r, r->t + d, &er, &ei);
		interp(r, r->t - d, &lr, &li);
		float p = yr * yr + yi * yi;
		r->p_lp = r->have_p ? r->p_lp + 0.02f * (p - r->p_lp) : p;
		r->have_p = 1;
		float pl = r->p_lp > 1e-30f ? r->p_lp : 1e-30f;
		float et = ((er * er + ei * ei) - (lr * lr + li * li)) / pl;
		r->t += r->sps + r->kt * r->sps * et / 4;
		if (r->nsym < 24) {                       /* initial phase by squaring (BPSK) */
			r->acq_re += yr * yr - yi * yi;
			r->acq_im += 2 * yr * yi;
			r->ph = 0.5f * (float)fm_atan2(r->acq_im, r->acq_re);
		}
		double s_, c_;
		fm_sincos(-r->ph, &s_, &c_);
		float rr = yr * (float)c_ - yi * (float)s_, ri = yr * (float)s_ + yi * (float)c_;
		float sg = rr >= 0 ? 1.0f : -1.0f;
		float ec = ri * sg / fm_sqrtf(pl);
		if (r->nsym >= 24) {
			r->fr += r->kc1 * ec;
			r->ph += r->kc0 * ec + r->fr;
		}
		r->re_lp += 0.01f * (rr * rr - r->re_lp);
		r->im_lp += 0.01f * (ri * ri - r->im_lp);
		int b = sg > 0;
		put_bit(r, b ^ r->prev_bit);              /* differential decoding */
		r->prev_bit = b;
		r->nsym++;
		nb++;
	}
	int cut = (int)(r->t - r->sps) - 2;           /* tail for interpolation t − d */
	if (cut > 0) {
		for (int i = cut; i < r->nbuf; i++) {
			r->br[i - cut] = r->br[i];
			r->bi[i - cut] = r->bi[i];
		}
		r->nbuf -= cut;
		r->t -= cut;
	}
	return nb;
}

int fm_rdsdem_run(fm_rdsdem_t *r, const int16_t *mpx, const uint32_t *th, int n, int locked)
{
	if (r->ref_locked >= 0 && r->ref_locked != locked) {   /* reference phase changed → new phase estimate */
		r->nsym = 0;
		r->acq_re = r->acq_im = 0;
	}
	r->ref_locked = locked;
	/* R1: ×e^{−jψ}, ψ = 3φ = 3θ + 3π/2 (locked) or own NCO; CIC³ ÷4 */
	int nc = 0;
	uint32_t tf = r->th_free;
	/* CIC state — in locals (the compiler keeps it in registers; same arithmetic, modulo 2³²) */
	uint32_t a0 = r->ci[0][0], a1 = r->ci[0][1], a2 = r->ci[0][2], b0 = r->ci[1][0], b1 = r->ci[1][1], b2 = r->ci[1][2];
	int ph = r->cic_ph;
	for (int i = 0; i < n; i++, tf += r->step_free) {
		uint32_t psi = locked ? 3 * th[i] + 0xC0000000u : tf;
		int32_t m = mpx[i];
		int32_t vr = (m * fm_cos_q15(psi)) >> 15, vi = -((m * fm_sin_q15(psi)) >> 15);
		a0 += (uint32_t)vr; a1 += a0; a2 += a1;
		b0 += (uint32_t)vi; b1 += b0; b2 += b1;
		if (++ph == 4) {
			ph = 0;
			uint32_t xa[2] = {a2, b2};
			for (int c = 0; c < 2; c++) {
				uint32_t x = xa[c];
				for (int s = 0; s < 3; s++) {     /* combs (modulo 2³²) */
					uint32_t y = x - r->cc[c][s];
					r->cc[c][s] = x;
					x = y;
				}
				r->cic_out[2 * nc + c] = fm_sat16(((int32_t)x + 32) >> 6);   /* CIC gain 4³ = 64 */
			}
			nc++;
		}
	}
	r->ci[0][0] = a0; r->ci[0][1] = a1; r->ci[0][2] = a2; r->ci[1][0] = b0; r->ci[1][1] = b1; r->ci[1][2] = b2;
	r->cic_ph = ph;
	r->th_free = tf;
	int nr = fm_fir_run(&r->fir, r->cic_out, nc, r->r1_out);
	float *xr = r->xr, *xi = r->xi;
	for (int i = 0; i < nr; i++) {
		xr[i] = r->r1_out[2 * i] * (1.0f / FM_MPX_ONE);
		xi[i] = r->r1_out[2 * i + 1] * (1.0f / FM_MPX_ONE);
	}
	int nb = r2_run(r, xr, xi, nr);
	if (r->nbits) {
		fm_rds_bits(r->dec, r->bits, r->nbits);
		r->nbits = 0;
	}
	return nb;
}
