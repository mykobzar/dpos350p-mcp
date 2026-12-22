/* R4-v. B0 (÷2 half-band), B1 (AFC mixer), B2 (channel FIR), B4 (detector). */
#include "fm_front.h"
#include "fm_math.h"

/* half-band ÷2: flat up to pass Hz, rejection ≥ 70 dB from fs_out − pass (otherwise it aliases into the band) */
static int hb_design(int16_t *q, double fs_in, double pass)
{
	double fs_out = fs_in / 2, beta, h[FM_HB_MAX];
	double width = ((fs_out - pass) - pass) / (fs_in / 2);
	int n = fm_kaiser_ord(70.0, width, &beta);
	n = ((n - 3 + 3) / 4) * 4 + 3;                 /* 4m+3 ≥ n: the outermost taps are non-zero */
	if (n < 7)
		n = 7;
	if (n > FM_HB_MAX)
		n = FM_HB_MAX;
	fm_firwin(h, n, 0, fs_in / 4, fs_in, beta);
	for (int i = 0; i < n; i++)                      /* even offsets from the centre — exactly 0 */
		if (((i - (n - 1) / 2) & 1) == 0 && i != (n - 1) / 2)
			h[i] = 0;
	fm_q15(q, h, n, 1.0);
	return n;
}

int fm_front_init(fm_front_t *f, double fs_in, int nhb, int ntaps, int cic_comp)
{
	uint8_t *p = (uint8_t *)f;
	for (size_t i = 0; i < sizeof *f; i++)
		p[i] = 0;
	double fs = fs_in / (1 << nhb);
	if (fs < FM_FS_MIN || fs > FM_FS_MAX || nhb < 0 || nhb > FM_DEC_STAGES || ntaps > FM_CH_MAX)
		return -1;
	f->fs_in = fs_in;
	f->fs = fs;
	f->nhb = nhb;
	double pass = 0.40 * fs < 120e3 ? 0.40 * fs : 120e3;       /* band that must reach B2 */
	for (int k = 0; k < nhb; k++) {
		double r = fs_in / (1 << k);
		f->hb_n[k] = hb_design(f->hb_h[k], r, pass);
		fm_fir_init(&f->hb[k], f->hb_h[k], f->hb_n[k], 2, 2, 1, 15, f->hb_buf[k], FM_HB_MAX + FM_IN_BLK);
	}
	/* B2: as rx.channel_taps (firwin2 on a 257-point grid, Kaiser 5) */
	double fc = 0.40 * fs < 110e3 ? 0.40 * fs : 110e3, fr[257], g[257], s = 0;
	for (int i = 0; i < 257; i++) {
		fr[i] = fs / 2 * i / 256;
		g[i] = fr[i] <= fc ? 1.0 : 0.0;
		if (cic_comp && fr[i] <= fc) {
			double c = 1;
			for (int k = 0; k < cic_comp; k++)
				c *= fm_sinc(fr[i] / fs);
			g[i] /= c > 0.05 ? c : 0.05;
		}
	}
	fm_firwin2(f->h_ch, ntaps, fr, g, 257, fs, 5.0);
	for (int i = 0; i < ntaps; i++)
		s += f->h_ch[i];
	if (!cic_comp)
		for (int i = 0; i < ntaps; i++)
			f->h_ch[i] /= s;
	f->nch = ntaps;
	fm_q15(f->ch_h, f->h_ch, ntaps, 1.0);
	fm_fir_init(&f->ch, f->ch_h, ntaps, 1, 2, 0, 15, f->ch_buf, FM_CH_MAX + FM_FRAME);
	f->xp_re = 1;
	f->xp_im = 0;
	f->kd = (float)(fs / (2 * FM_PI * FM_DEV) * FM_MPX_ONE);
	return 0;
}

int fm_front_decim(fm_front_t *f, const int16_t *iq, int nx, int16_t *y)
{
	if (f->nhb == 0) {
		for (int i = 0; i < 2 * nx; i++)
			y[i] = iq[i];
		return nx;
	}
	const int16_t *src = iq;
	int n = nx;
	for (int k = 0; k < f->nhb; k++) {
		int16_t *dst = k == f->nhb - 1 ? y : f->hb_tmp[k & 1];
		n = fm_fir_run(&f->hb[k], src, n, dst);
		src = dst;
	}
	return n;
}

void fm_front_mix_ch(fm_front_t *f, int16_t *x, int n, float f_corr, int16_t *xc)
{
	/* B1: x·e^{−jφ}, φ += 2π f_corr / fs (phase — uint32, as the model mix_ph) */
	if (f_corr != 0) {
		uint32_t step = fm_rad2ph(2 * FM_PI * f_corr / f->fs), ph = f->nco;
		for (int i = 0; i < n; i++, ph += step) {
			int32_t c = fm_cos_q15(ph), s = fm_sin_q15(ph), xr = x[2 * i], xi = x[2 * i + 1];
			x[2 * i] = fm_sat16((xr * c + xi * s + (1 << 14)) >> 15);
			x[2 * i + 1] = fm_sat16((xi * c - xr * s + (1 << 14)) >> 15);
		}
		f->nco = ph;
	}
	/* B2 */
	fm_fir_run(&f->ch, x, n, xc);
}

/* atan(z), 0 ≤ z ≤ 1: Abramowitz–Stegun 4.4.47 (|error| ≤ 1e-5 rad) — as the model atan2_poly */
float fm_atan2_poly(float y, float x)
{
	float ax = x < 0 ? -x : x, ay = y < 0 ? -y : y;
	float mx = ax > ay ? ax : ay, mn = ax > ay ? ay : ax;
	float z = mn / (mx == 0 ? 1.0f : mx), z2 = z * z;
	float a = z * (0.9998660f + z2 * (-0.3302995f + z2 * (0.1801410f + z2 * (-0.0851330f + z2 * 0.0208351f))));
	if (ay > ax)
		a = 1.57079632679f - a;
	if (x < 0)
		a = 3.14159265359f - a;
	return y < 0 ? -a : a;
}

int64_t fm_front_disc(fm_front_t *f, const int16_t *xc, int n, int16_t *mpx)
{
	float pr = f->xp_re, pi = f->xp_im;
	int64_t sum = 0;
	for (int i = 0; i < n; i++) {
		float xr = xc[2 * i], xi = xc[2 * i + 1];
		float dr = xr * pr + xi * pi, di = xi * pr - xr * pi;
		float v = fm_atan2_poly(di, dr) * f->kd;
		int32_t q = (int32_t)(v + (v >= 0 ? 0.5f : -0.5f));
		mpx[i] = fm_sat16(q);
		sum += mpx[i];
		pr = xr;
		pi = xi;
	}
	f->xp_re = pr;
	f->xp_im = pi;
	return sum;
}
