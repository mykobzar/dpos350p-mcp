/* R4-a. Synchronisation + OFDM, port of the model's dab_ofdm.py into streaming form (see dab_ofdm.h).
   Differences from the model (which sees the whole recording): CFO — from the frames already received (first frame — from its own CP),
   timing — a 2nd-order loop on the CIR peak instead of a least-squares fit over all frames (the LSQ is also computed — for the SCO report). */
#include "dab_ofdm.h"
#include "dab_fft.h"
#include "dab_math.h"
#include "dab_tab.h"

enum { ST_FOLD, ST_NULL, ST_CFO0, ST_PRS, ST_SYM, ST_END };
#define MASK (DAB_RING - 1)
#define NB (DAB_TF / 256)
#define LOOP_A 0.25            /* timing loop: fraction of the error applied to the position */
#define LOOP_B 0.02            /* and to the slope (SCO) */
#define CP_ALPHA 0.2           /* smoothing of the CP correlation between frames */

static inline const int16_t *ring_at(const dab_ofdm_t *o, int64_t i) { return &o->ring[2 * (size_t)(i & MASK)]; }

void dab_ofdm_init(dab_ofdm_t *o)
{
	uint8_t *p = (uint8_t *)o;
	for (size_t i = 0; i < sizeof *o; i++)
		p[i] = 0;
	o->state = ST_FOLD;
	o->fold_target = 1;
	o->meas = 1;
	o->slope = 1;
	for (int l = 0; l <= DAB_L; l++)
		o->sel[l] = l >= 2;
}

void dab_ofdm_select(dab_ofdm_t *o, const uint8_t *sel)
{
	for (int l = 0; l <= DAB_L; l++)
		o->sel[l] = sel ? (l >= 2 && sel[l]) : (l >= 2);
	o->sel[DAB_L + 1] = 0;
}

size_t dab_ofdm_feed(dab_ofdm_t *o, const int16_t *iq, size_t n)
{
	int64_t room = (int64_t)DAB_RING - (o->n_in - o->tail);
	if (room <= 0)
		return 0;
	if ((int64_t)n > room)
		n = (size_t)room;
	for (size_t i = 0; i < n; i++) {
		int16_t *d = &o->ring[2 * (size_t)((o->n_in + (int64_t)i) & MASK)];
		d[0] = iq[2 * i];
		d[1] = iq[2 * i + 1];
	}
	o->n_in += (int64_t)n;
	return n;
}

/* window of TU samples starting at a → fre/fim (×1/2048, optionally × NCO table); → mean power */
static float load(dab_ofdm_t *o, int64_t a, int nco)
{
	float pw = 0;
	for (int n = 0; n < DAB_TU; n++) {
		const int16_t *s = ring_at(o, a + n);
		float xr = s[0] * (1.0f / 2048), xi = s[1] * (1.0f / 2048);
		pw += xr * xr + xi * xi;
		if (nco) {
			float cr = o->nco_re[n], ci = o->nco_im[n];
			o->fre[n] = xr * cr - xi * ci;
			o->fim[n] = xr * ci + xi * cr;
		} else {
			o->fre[n] = xr;
			o->fim[n] = xi;
		}
	}
	dab_fft2048(o->fre, o->fim, o->wre, o->wim);
	o->st.fft_frame++;
	return pw / DAB_TU;
}

static void nco_build(dab_ofdm_t *o)
{
	if (o->nco_cfo == o->cfo && o->nco_re[0] != 0)
		return;
	o->nco_cfo = o->cfo;
	for (int n = 0; n < DAB_TU; n++) {
		double s, c;
		dab_sincos(-2 * DAB_PI * o->cfo * n / DAB_FS, &s, &c);
		o->nco_re[n] = (float)c;
		o->nco_im[n] = (float)s;
	}
}

/* Y_i = F[bin_i] · exp(-2πj·cfo·a/FS) · exp(+2πj·k·δ/TU): NCO phase at a and window shifted δ samples earlier than ideal */
static void correct(dab_ofdm_t *o, int64_t a, double delta, float *yr, float *yi)
{
	double v = o->cfo * (double)a / DAB_FS;
	v -= dab_floor(v);
	double s, c, ws, wc;
	dab_sincos(2 * DAB_PI * delta / DAB_TU, &ws, &wc);
	for (int half = 0; half < 2; half++) {
		int k0 = half ? 1 : -768, i0 = half ? 768 : 0;
		dab_sincos(-2 * DAB_PI * v + 2 * DAB_PI * k0 * delta / DAB_TU, &s, &c);
		float zr = (float)c, zi = (float)s, wr = (float)wc, wi = (float)ws;
		for (int i = i0; i < i0 + 768; i++) {
			int b = dab_kidx_bin(i);
			float fr = o->fre[b], fi = o->fim[b];
			yr[i] = fr * zr - fi * zi;
			yi[i] = fr * zi + fi * zr;
			float t = zr * wr - zi * wi;
			zi = zr * wi + zi * wr;
			zr = t;
		}
	}
}

/* integer CFO (EN §14.3.2): differential correlation of the spectrum with the PRS, offsets ±DAB_CFO_INT_MAX carriers (V6: was ±20 —
   with the device reference at +197 ppm the offset at 205 MHz is −40 kHz: frames present, no ensemble) */
static int integer_cfo(const dab_ofdm_t *o)
{
	/* R4-r-2 (review R4r-4): the products of adjacent bins y[b+1]·conj(y[b]) are computed once for all offsets (2 048 instead of
	 * 129 × 1 535): the same terms in the same order — the result is bit-exact as before, the first acquisition work on A7 with a ±64 search —
	 * is as it was with ±20. A carrier pair across the zero carrier (non-adjacent bins) — computed directly. Memory — 21 KB (static). */
	static float pr[DAB_TU], pi[DAB_TU];
	double best = -1;
	int bm = 0;
	for (int b = 0; b < DAB_TU; b++) {
		int b1 = (b + 1) & (DAB_TU - 1);
		pr[b] = o->fre[b1] * o->fre[b] + o->fim[b1] * o->fim[b];
		pi[b] = o->fim[b1] * o->fre[b] - o->fre[b1] * o->fim[b];
	}
	static int16_t kb[DAB_K];            /* bin of carrier i; −(bin + 1) — the pair (i, i + 1) spans the zero carrier */
	static uint8_t phd[DAB_K];
	for (int i = 0; i + 1 < DAB_K; i++) {
		int k0 = dab_kidx_bin(i), k1 = dab_kidx_bin(i + 1);
		kb[i] = (int16_t)((((k0 + 1) & (DAB_TU - 1)) == k1) ? k0 : -(k0 + 1));
		phd[i] = (uint8_t)((dab_prs_ph[i] - dab_prs_ph[i + 1]) & 3);          /* conj(ref) = j^ph */
	}
	for (int m = -DAB_CFO_INT_MAX; m <= DAB_CFO_INT_MAX; m++) {
		double ar = 0, ai = 0;
		for (int i = 0; i + 1 < DAB_K; i++) {
			float dr, di;
			if (kb[i] >= 0) {
				int b0 = (kb[i] + m) & (DAB_TU - 1);
				dr = pr[b0];
				di = pi[b0];
			} else {
				int b0 = (-kb[i] - 1 + m) & (DAB_TU - 1), b1 = (dab_kidx_bin(i + 1) + m) & (DAB_TU - 1);
				float y0r = o->fre[b0], y0i = o->fim[b0], y1r = o->fre[b1], y1i = o->fim[b1];
				dr = y1r * y0r + y1i * y0i;
				di = y1i * y0r - y1r * y0i;                                     /* y1·conj(y0) */
			}
			int ph = phd[i];
			float rr = ph == 0 ? dr : ph == 1 ? -di : ph == 2 ? -dr : di;
			float ri = ph == 0 ? di : ph == 1 ? dr : ph == 2 ? -di : -dr;
			ar += rr;
			ai += ri;
		}
		double v = ar * ar + ai * ai;
		if (v > best) {
			best = v;
			bm = m;
		}
	}
	return bm;
}

/* CIR = IFFT(Y·conj(PRS)) over the raw spectrum in yr/yi (KIDX order); → fractional peak position (samples, signed) */
static double cir_peak(dab_ofdm_t *o, const float *yr, const float *yi)
{
	for (int n = 0; n < DAB_TU; n++)
		o->fre[n] = o->fim[n] = 0;
	for (int i = 0; i < DAB_K; i++) {
		int b = dab_kidx_bin(i), ph = dab_prs_ph[i];
		float a = yr[i], c = yi[i], hr, hi;               /* H = Y·j^-ph */
		if (ph == 0) { hr = a; hi = c; }
		else if (ph == 1) { hr = c; hi = -a; }
		else if (ph == 2) { hr = -a; hi = -c; }
		else { hr = -c; hi = a; }
		o->fre[b] = hr;
		o->fim[b] = -hi;                                  /* FFT(conj H) = N·conj(IFFT H): same magnitude */
	}
	dab_fft2048(o->fre, o->fim, o->wre, o->wim);
	o->st.fft_frame++;
	float mx = -1, sum = 0;
	int im = 0;
	for (int n = 0; n < DAB_TU; n++) {
		float p = o->fre[n] * o->fre[n] + o->fim[n] * o->fim[n];
		o->wre[n] = p;
		sum += p;
		if (p > mx) {
			mx = p;
			im = n;
		}
	}
	o->st.cir_q = mx / (sum / DAB_TU + 1e-30f);
	float y0 = dab_sqrtf(o->wre[(im - 1) & (DAB_TU - 1)]), y1 = dab_sqrtf(mx), y2 = dab_sqrtf(o->wre[(im + 1) & (DAB_TU - 1)]);
	float den = y0 - 2 * y1 + y2;
	double p = im + (den != 0 ? 0.5 * (y0 - y2) / den : 0.0);
	return p < DAB_TU / 2 ? p : p - DAB_TU;
}

/* Σ conj(x[s+n])·x[s+n+TU] over the CP of all 76 symbols of the frame (EN §14.2) */
static void cp_corr(const dab_ofdm_t *o, int64_t start, double *re, double *im)
{
	int64_t ar = 0, ai = 0;
	for (int l = 0; l < DAB_L; l++) {
		int64_t s = start + (int64_t)l * DAB_TS;
		int64_t lr = 0, li = 0;
		for (int n = 0; n < DAB_TG; n++) {
			const int16_t *a = ring_at(o, s + n), *b = ring_at(o, s + n + DAB_TU);
			lr += (int64_t)(a[0] * b[0]) + (int32_t)(a[1] * b[1]);
			li += (int64_t)(a[0] * b[1]) - (int32_t)(a[1] * b[0]);
		}
		ar += lr;
		ai += li;
	}
	*re = (double)ar;
	*im = (double)ai;
}

static void dqpsk(dab_ofdm_t *o, int prev, int cur)
{
	const float *pr = o->yre[prev], *pi = o->yim[prev], *cr = o->yre[cur], *ci = o->yim[cur];
	float l1 = 0;
	for (int n = 0; n < DAB_K; n++) {
		int i = dab_fmap_pos[n];
		float qr = cr[i] * pr[i] + ci[i] * pi[i], qi = ci[i] * pr[i] - cr[i] * pi[i];  /* z_l·conj(z_{l-1}) */
		o->fre[n] = qr;
		o->fim[n] = qi;
		l1 += (qr < 0 ? -qr : qr) + (qi < 0 ? -qi : qi);
	}
	float sc = l1 > 0 ? 64.0f * DAB_K / l1 : 0;          /* mean |Re| → 32 */
	double err = 0;
	for (int n = 0; n < DAB_K; n++) {
		float qr = o->fre[n], qi = o->fim[n];
		float vr = qr * sc, vi = qi * sc;
		int a = (int)(vr < 0 ? vr - 0.5f : vr + 0.5f), b = (int)(vi < 0 ? vi - 0.5f : vi + 0.5f);
		o->soft[n] = (int8_t)(a > 127 ? 127 : a < -127 ? -127 : a);
		o->soft[n + DAB_K] = (int8_t)(b > 127 ? 127 : b < -127 ? -127 : b);
		/* MER: normalised by the carrier's mean |q| (IIR), deviation from (±1±j)/√2 */
		float m = dab_sqrtf(qr * qr + qi * qi);
		if (o->amp[n] == 0)
			o->amp[n] = m;
		float A = o->amp[n];
		if (A > 0) {
			float er = qr / A - (qr < 0 ? -0.70710678f : 0.70710678f), ei = qi / A - (qi < 0 ? -0.70710678f : 0.70710678f);
			err += er * er + ei * ei;
		}
		o->amp[n] = A + 0.05f * (m - A);
	}
	o->st.mer_err += err;
	o->st.mer_n += DAB_K;
}

float dab_ofdm_mer_db(const dab_ofdm_t *o)
{
	return o->st.mer_err > 0 ? 10 * dab_log10f((float)(o->st.mer_n / o->st.mer_err)) : 99;
}

static float qselect(float *a, int n, int k)
{
	int lo = 0, hi = n - 1;
	while (lo < hi) {
		float p = a[(lo + hi) / 2];
		int i = lo, j = hi;
		while (i <= j) {
			while (a[i] < p) i++;
			while (a[j] > p) j--;
			if (i <= j) {
				float t = a[i]; a[i] = a[j]; a[j] = t;
				i++; j--;
			}
		}
		if (k <= j) hi = j;
		else if (k >= i) lo = i;
		else break;
	}
	return a[k];
}

float dab_ofdm_snr_db(dab_ofdm_t *o)
{
	if (!o->snr_n)
		return 0;
	double sd = 0;
	for (int i = 0; i < DAB_K; i++) {
		o->wre[i] = o->null_acc[i];
		sd += o->data_acc[i];
	}
	float med = qselect(o->wre, DAB_K, DAB_K / 2);   /* median: TII carriers do not interfere */
	float r = (float)(sd / DAB_K / (med + 1e-30f)) - 1;
	return r > 0 ? 10 * dab_log10f(r) : -99;
}

static void track(dab_ofdm_t *o, double t_meas)
{
	dab_ofdm_stat_t *st = &o->st;
	st->t_meas = t_meas;
	if (!o->have_t) {
		if (st->ls_n == 0)
			st->t_first = t_meas;
		o->t = t_meas;
		o->have_t = 1;
	} else {
		double e = t_meas - o->t_pred;
		o->t = o->t_pred + LOOP_A * e;
		o->slope += LOOP_B * e / DAB_TF;
		if (o->slope > 1 + 2e-4) o->slope = 1 + 2e-4;
		if (o->slope < 1 - 2e-4) o->slope = 1 - 2e-4;
	}
	double f = dab_floor((o->t - st->t_first) / DAB_TF + 0.5);
	o->frame = (uint32_t)f;
	double y = t_meas - st->t_first;
	st->ls_n += 1; st->ls_x += f; st->ls_y += y; st->ls_xx += f * f; st->ls_xy += f * y;
	double den = st->ls_n * st->ls_xx - st->ls_x * st->ls_x;
	if (den > 0)
		st->sco_fit_ppm = ((st->ls_n * st->ls_xy - st->ls_x * st->ls_y) / den / DAB_TF - 1) * 1e6;
	st->t = o->t;
	st->slope = o->slope;
}

static void refold(dab_ofdm_t *o)
{
	o->state = ST_FOLD;
	o->fold_start = o->fold_pos = o->n_in;
	o->fold_frames = 0;
	o->fold_target = 1;
	o->have_t = 0;
	o->cfo_init = 0;
	for (int j = 0; j < NB; j++)
		o->prof[j] = 0;
	o->st.refold++;
}

int dab_ofdm_step(dab_ofdm_t *o, dab_sym_t *ev)
{
	for (;;) {
		switch (o->state) {
		case ST_FOLD: {
			/* power in blocks of 256, folded over the frame period (as the model's find_nulls) */
			int64_t keep = DAB_RING - 8192;
			while (o->fold_pos + 256 <= o->n_in) {
				float p = 0;
				for (int n = 0; n < 256; n++) {
					const int16_t *s = ring_at(o, o->fold_pos + n);
					p += (float)((uint32_t)(s[0] * s[0]) + (uint32_t)(s[1] * s[1]));
				}
				int64_t blk = (o->fold_pos - o->fold_start) / 256;
				o->prof[blk % NB] += p;
				o->fold_pos += 256;
				o->tail = o->fold_pos > keep ? o->fold_pos - keep : 0;
				if (o->fold_pos - o->fold_start >= (int64_t)o->fold_target * DAB_TF)
					break;
			}
			if (o->fold_pos - o->fold_start < (int64_t)o->fold_target * DAB_TF)
				return 0;
			o->fold_frames = o->fold_target;
			double tot = 0, emin = 1e300;
			int jmin = 0;
			for (int j = 0; j < NB; j++) {
				double e = 0;
				tot += o->prof[j];
				for (int i = 0; i < DAB_TNULL / 256; i++)
					e += o->prof[(j + i) % NB];
				if (e < emin) {
					emin = e;
					jmin = j;
				}
			}
			double depth = tot / NB * (DAB_TNULL / 256) / (emin + 1e-30);
			if (depth < 2.0 && o->fold_target < 8) {   /* dip < 3 dB — accumulate one more frame */
				o->fold_target++;
				continue;
			}
			int64_t pos = o->fold_start + (int64_t)jmin * 256, oldest = o->tail;
			while ((pos - 512 > 0 ? pos - 512 : 0) < oldest)
				pos += DAB_TF;
			o->null_pos = pos;
			o->state = ST_NULL;
			o->tail = pos - 512 > 0 ? pos - 512 : 0;
			continue;
		}
		case ST_NULL: {
			int64_t lo = o->null_pos - 512 > 0 ? o->null_pos - 512 : 0, hi = o->null_pos + 512 + DAB_TNULL;
			if (o->n_in < hi)
				return 0;
			uint64_t e = 0, emin;
			int64_t jmin = lo;
			for (int64_t i = lo; i < lo + DAB_TNULL; i++) {
				const int16_t *s = ring_at(o, i);
				e += (uint32_t)(s[0] * s[0]) + (uint32_t)(s[1] * s[1]);
			}
			emin = e;
			for (int64_t j = lo + 1; j + DAB_TNULL <= hi; j++) {
				const int16_t *a = ring_at(o, j - 1), *b = ring_at(o, j + DAB_TNULL - 1);
				e += (uint32_t)(b[0] * b[0]) + (uint32_t)(b[1] * b[1]);
				e -= (uint32_t)(a[0] * a[0]) + (uint32_t)(a[1] * a[1]);
				if (e < emin) {
					emin = e;
					jmin = j;
				}
			}
			o->null_e = (float)emin / DAB_TNULL / (2048.0f * 2048.0f);
			o->s_prs = jmin + DAB_TNULL;
			if (!o->have_t)
				o->t_pred = (double)o->s_prs;
			else if (o->t_pred - (double)o->s_prs > 64 || (double)o->s_prs - o->t_pred > 64) {
				o->have_t = 0;                       /* prediction and null symbol disagree — start over */
				o->t_pred = (double)o->s_prs;
				o->st.resync++;
			}
			o->st.fft_frame = 0;
			o->state = o->cfo_init ? ST_PRS : ST_CFO0;
			continue;
		}
		case ST_CFO0: {                              /* first frame: fractional CFO from the CP of the whole frame */
			int64_t s = dab_lround(o->t_pred);
			if (o->n_in < s + (int64_t)DAB_L * DAB_TS)
				return 0;
			double re, im;
			cp_corr(o, s, &re, &im);
			double m = dab_sqrtf((float)(re * re + im * im)) + 1e-30;
			o->cp_re = re / m;
			o->cp_im = im / m;
			o->cfo_frac = dab_atan2(o->cp_im, o->cp_re) / (2 * DAB_PI) * 1000;
			o->cfo = o->cfo_frac;
			o->cfo_init = 1;
			o->int_pending = 1;
			o->state = ST_PRS;
			continue;
		}
		case ST_PRS: {
			int64_t a = (int64_t)dab_floor(o->t_pred + DAB_TG - DAB_ADV);
			int64_t need = a + DAB_TU;
			if (o->n_in < need)
				return 0;
			nco_build(o);
			float psig = load(o, a, 1);
			if (o->int_pending) {
				o->cfo_int = integer_cfo(o);
				o->int_pending = 0;
				if (o->cfo_int) {
					o->cfo = o->cfo_frac + 1000.0 * o->cfo_int;
					nco_build(o);
					load(o, a, 1);
				}
			}
			float *yr = o->yre[o->ycur], *yi = o->yim[o->ycur];
			for (int i = 0; i < DAB_K; i++) {
				int b = dab_kidx_bin(i);
				yr[i] = o->fre[b];
				yi[i] = o->fim[b];
			}
			double p = cir_peak(o, yr, yi);
			o->st.cfo_hz = o->cfo;
			o->st.depth_db = 10 * dab_log10f(psig / (o->null_e + 1e-30f));
			if (o->st.cir_q < 8) {
				if (++o->bad_cir >= 3) {          /* no PRS for three frames in a row — from the start */
					o->bad_cir = 0;
					refold(o);
					continue;
				}
			} else
				o->bad_cir = 0;
			track(o, (double)a + p - DAB_TG);
			double delta = o->t + DAB_TG - (double)a;
			if (delta < 4 || delta > 200) {          /* PRS window left the CP — re-read at the refined time */
				a = (int64_t)dab_floor(o->t + DAB_TG - DAB_ADV);
				load(o, a, 1);
				delta = o->t + DAB_TG - (double)a;
			} else {
				for (int i = 0; i < DAB_K; i++) {    /* restore the raw spectrum into fre/fim for correct() */
					int b = dab_kidx_bin(i);
					o->fre[b] = yr[i];
					o->fim[b] = yi[i];
				}
			}
			correct(o, a, delta, yr, yi);
			if (o->meas) {                           /* SNR: null symbol spectrum (as the model's measure()) */
				int64_t an = dab_lround(o->t) - DAB_TNULL + 600;
				load(o, an, 0);
				for (int i = 0; i < DAB_K; i++) {
					int b = dab_kidx_bin(i);
					o->null_acc[i] += o->fre[b] * o->fre[b] + o->fim[b] * o->fim[b];
				}
			}
			o->have_prev = 1;
			o->l = 2;
			o->state = ST_SYM;
			ev->frame = o->frame;
			ev->l = 1;
			ev->soft = 0;
			return 1;
		}
		case ST_SYM: {
			while (o->l <= DAB_L) {
				int l = o->l;
				if (!(o->sel[l] || o->sel[l + 1])) {
					o->have_prev = 0;
					o->l++;
					continue;
				}
				double ts = o->t + (l - 1) * (double)DAB_TS * o->slope + DAB_TG - DAB_ADV;
				int64_t a = (int64_t)dab_floor(ts);
				if (o->n_in < a + DAB_TU)
					return 0;
				load(o, a, 1);
				int nxt = o->ycur ^ 1;
				correct(o, a, ts + DAB_ADV - (double)a, o->yre[nxt], o->yim[nxt]);
				if (l == 2 && o->meas) {
					for (int i = 0; i < DAB_K; i++)
						o->data_acc[i] += o->yre[nxt][i] * o->yre[nxt][i] + o->yim[nxt][i] * o->yim[nxt][i];
					o->snr_n++;
				}
				int prev = o->ycur, hp = o->have_prev;
				o->ycur = nxt;
				o->have_prev = 1;
				o->l++;
				if (o->sel[l] && hp) {
					dqpsk(o, prev, nxt);
					ev->frame = o->frame;
					ev->l = l;
					ev->soft = o->soft;
					return 1;
				}
			}
			o->state = ST_END;
			continue;
		}
		case ST_END: {
			int64_t s = dab_lround(o->t);
			if (o->n_in < s + (int64_t)DAB_L * DAB_TS)
				return 0;
			double re, im;
			cp_corr(o, s, &re, &im);
			double m = dab_sqrtf((float)(re * re + im * im)) + 1e-30;
			o->cp_re = (1 - CP_ALPHA) * o->cp_re + CP_ALPHA * re / m;
			o->cp_im = (1 - CP_ALPHA) * o->cp_im + CP_ALPHA * im / m;
			o->cfo_frac = dab_atan2(o->cp_im, o->cp_re) / (2 * DAB_PI) * 1000;
			o->cfo = o->cfo_frac + 1000.0 * o->cfo_int;
			o->st.cfo_hz = o->cfo;
			o->st.cfo_int = o->cfo_int;
			o->st.frames++;
			o->st.fft_last = o->st.fft_frame;
			o->t_pred = o->t + (double)DAB_TF * o->slope;
			o->null_pos = dab_lround(o->t_pred) - DAB_TNULL;
			o->tail = o->null_pos - 512;
			o->state = ST_NULL;
			continue;
		}
		default:
			return 0;
		}
	}
}
