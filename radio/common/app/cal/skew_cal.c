/* fnirsi-fm R4-d. Calibration of the CH2 ADC lane delays, method V — computation.
 * Build like dsp/ (-O3 -mfpu=neon-vfpv4 -mfloat-abi=softfp): VFP/NEON here. Interface — skew_cal.h (integers only).
 * Repeats estimate()/find_carriers()/taps_for() of the model common/model/skew/skewcal.py; block Nb = 2 048 (dab/c FFT, below).
 *
 * FFT and maths — the dab/c files are INCLUDED (not copied): names are renamed by macros so as not to clash at
 * link time if the app ever builds dab/c itself. FFT twiddle table (16 KB) — own copy in this file. */
#include "skew_cal.h"

#define dab_fft_init skc_fft_init_
#define dab_fft2048 skc_fft2048_
#define dab_sincos skc_sincos_
#define dab_atan2 skc_atan2_
#define dab_floor skc_floor_
#define dab_log10f skc_log10f_
#include "../../../dab/c/dab_math.c"
#include "../../../dab/c/dab_fft.c"

#define NB      DAB_TU                  /* 2 048 */
#define Q       (NB / 4)
#define HW      3                       /* bins around a carrier, ±3 (model hw = 3) */
#define MAXB    120                     /* bins of the FM band + 2·HW at fs_ch ≥ 380 MHz (RADIO: fs 800…950 → 400…475) */
#define STEP_NS 0.029                   /* IODELAY step, ns (29 ps) */
#define FMIN    87500000u
#define FMAX    108000000u
#define LVL_MIN_DB10  (-500)            /* strongest carrier below −50 dBFS → do not calibrate (method, step 3) */
#define LVL_WEAK_DB10 (-400)            /* below −40 dBFS → twice as many snapshots */
#define CLIP_MAX 6                      /* > 6 samples 0/255 in a snapshot → reject (saturation spoils the estimate) */

/* ---------------- working memory (one instance) */
static float win[NB], wsum2;
static float xr[NB], xi[NB], sr[NB], si[NB];
static float pacc[NB / 2 + 1];
static double num[MAXB][2][3][2];       /* [bin][sign +,−][k−1][re, im]: Σ X[±m + kQ]·X*[±m] */
static double den[MAXB][2];             /* Σ |X[±m]|² */
static double pim[MAXB][2][3];          /* Σ |X[±m + kQ]|² — interference at the image position (LSQ weight, below) */
static int b0, nbin, k0, k1, nblk;
static int ready;
static double est_d[4], est_g[4], prev_rms;

static int rnd(double x) { return (int)dab_floor(x + 0.5); }

static void acc_reset(void)
{
	for (int b = 0; b < MAXB; b++)
		for (int s = 0; s < 2; s++) {
			den[b][s] = 0;
			for (int k = 0; k < 3; k++)
				num[b][s][k][0] = num[b][s][k][1] = pim[b][s][k] = 0;
		}
	for (int i = 0; i <= NB / 2; i++)
		pacc[i] = 0;
	nblk = 0;
}

static void once(void)
{
	if (ready)
		return;
	dab_fft_init();
	const double a0 = 0.35875, a1 = 0.48829, a2 = 0.14128, a3 = 0.01168;   /* Blackman–Harris 4-term (model bh4) */
	double s2 = 0;
	for (int i = 0; i < NB; i++) {
		double s, c1, c2, c3;
		dab_sincos(2 * DAB_PI * i / NB, &s, &c1);
		dab_sincos(4 * DAB_PI * i / NB, &s, &c2);
		dab_sincos(6 * DAB_PI * i / NB, &s, &c3);
		double w = a0 - a1 * c1 + a2 * c2 - a3 * c3;
		win[i] = (float)w;
		s2 += w * w;
	}
	wsum2 = (float)s2;
	ready = 1;
}

/* one block of NB samples (unsigned) → FFT → sums */
static void block(const uint8_t *x)
{
	int sum = 0;
	for (int i = 0; i < NB; i++)
		sum += x[i];
	float mean = (float)sum * (1.0f / NB);
	for (int i = 0; i < NB; i++) {
		xr[i] = ((float)x[i] - mean) * win[i];
		xi[i] = 0;
	}
	dab_fft2048(xr, xi, sr, si);
	for (int i = 0; i <= NB / 2; i++)
		pacc[i] += xr[i] * xr[i] + xi[i] * xi[i];
	for (int b = 0; b < nbin; b++) {
		int m = b0 + b;
		for (int s = 0; s < 2; s++) {
			int mm = s ? (NB - m) & (NB - 1) : m;
			double ar = xr[mm], ai = xi[mm];
			den[b][s] += ar * ar + ai * ai;
			for (int k = 0; k < 3; k++) {
				int ii = (mm + (k + 1) * Q) & (NB - 1);
				double br = xr[ii], bi = xi[ii];
				num[b][s][k][0] += br * ar + bi * ai;     /* b · conj(a) */
				num[b][s][k][1] += bi * ar - br * ai;
				pim[b][s][k] += br * br + bi * bi;
			}
		}
	}
	nblk++;
}

/* ---------------- carrier search (model find_carriers + exclusion of j·NB/8) */
static float qsel(float *a, int n, int k)
{
	int lo = 0, hi = n - 1;
	while (lo < hi) {
		float p = a[(lo + hi) >> 1];
		int i = lo, j = hi;
		while (i <= j) {
			while (a[i] < p) i++;
			while (a[j] > p) j--;
			if (i <= j) { float t = a[i]; a[i] = a[j]; a[j] = t; i++; j--; }
		}
		if (k <= j) hi = j;
		else if (k >= i) lo = i;
		else break;
	}
	return a[k];
}

static int excluded(int m)
{
	for (int j = 0; j <= 4; j++) {
		int d = m - j * (NB / 8);
		if (d > -4 && d < 4)
			return 1;
	}
	return 0;
}

static void find_carriers(skew_cal_t *c)
{
	for (int i = 1; i < NB / 2; i++)
		sr[i - 1] = pacc[i];
	float floor_ = qsel(sr, NB / 2 - 1, (NB / 2 - 1) / 2);
	int n = k1 - k0, idx[MAXB];
	for (int i = 0; i < n; i++)
		idx[i] = k0 + i;
	for (int i = 1; i < n; i++) {                       /* by descending power */
		int t = idx[i], j = i;
		while (j > 0 && pacc[idx[j - 1]] < pacc[t]) { idx[j] = idx[j - 1]; j--; }
		idx[j] = t;
	}
	float top = -1;
	c->ncarr = 0;
	for (int i = 0; i < n && c->ncarr < SKC_MAX_CARR; i++) {
		int m = idx[i], near = 0;
		if (excluded(m))
			continue;
		if (top < 0)
			top = pacc[m];
		for (int j = 0; j < c->ncarr; j++)
			if (m - c->carr_bin[j] < 8 && c->carr_bin[j] - m < 8)
				near = 1;
		if (near)
			continue;
		if (pacc[m] < top * 0.0031622777f || pacc[m] < floor_ * 10.0f)     /* −25 dB from the strongest; 10 dB above the median */
			break;
		c->carr_bin[c->ncarr] = (uint16_t)m;
		c->carr_khz[c->ncarr] = (uint32_t)(((uint64_t)m * c->fs_ch_hz / NB + 500) / 1000);
		c->ncarr++;
	}
	if (c->ncarr) {                                      /* level of the strongest: power of ±HW bins → dBFS (full-scale sine 128) */
		int m = c->carr_bin[0];
		double p = 0;
		for (int i = m - HW; i <= m + HW; i++)
			p += pacc[i];
		double ms = 2 * p / nblk / ((double)NB * wsum2);
		c->carr_dbfs10 = (int16_t)rnd(100 * dab_log10f((float)(ms / 8192.0 + 1e-30)));
	}
}

/* ---------------- estimate (model estimate): 2×2 LSQ over the carriers for each k → G_k, D_k; then δ_l, g_l */
static void estimate(const skew_cal_t *c)
{
	double Dr[3], Di[3], Gr[3], Gi[3];
	for (int k = 0; k < 3; k++) {
		double a11 = 0, a12i = 0, a22 = 0, b1r = 0, b1i = 0, b2r = 0, b2i = 0;   /* a12 = j·a12i (purely imaginary) */
		for (int ci = 0; ci < c->ncarr; ci++) {
			int m0 = c->carr_bin[ci];
			double w_ = 2 * DAB_PI * ((double)m0 * c->fs_ch_hz / NB) * 1e-9;  /* ω, rad/ns */
			for (int s = 0; s < 2; s++) {
				double nr = 0, ni = 0, d = 0, pi_ = 0, sg = s ? -1 : 1;
				for (int m = m0 - HW; m <= m0 + HW; m++) {
					int b = m - b0;
					nr += num[b][s][k][0];
					ni += num[b][s][k][1];
					d += den[b][s];
					pi_ += pim[b][s][k];
				}
				/* c± = Σ/Σ|X|². Row weight — inverse variance: var(c) ≈ (power at the image position)/(carrier power),
				 * w = d/pi_ (the R1-Z model used w = d — the same when there is only noise at the image positions; differs when the image
				 * falls on another station, e.g. k = 2 at fs 800: 200 − 98.3 = 101.7 next to 101.3) */
				double cr = nr / d, cim = ni / d, w = d / (pi_ + 1e-30);
				/* row [1, sg·jω]: A^H W A, A^H W b */
				a11 += w;
				a12i += w * sg * w_;
				a22 += w * w_ * w_;
				b1r += w * cr;
				b1i += w * cim;
				/* conj(sg·jω)·c = −sg·jω·(cr + j·ci) = sg·ω·ci − j·sg·ω·cr */
				b2r += w * sg * w_ * cim;
				b2i -= w * sg * w_ * cr;
			}
		}
		/* [[a11, j·a12i], [−j·a12i, a22]] x = b → det = a11·a22 − a12i² */
		double det = a11 * a22 - a12i * a12i;
		/* x1 = (a22·b1 − j·a12i·b2)/det, x2 = (a11·b2 + j·a12i·b1)/det */
		Gr[k] = (a22 * b1r + a12i * b2i) / det;
		Gi[k] = (a22 * b1i - a12i * b2r) / det;
		Dr[k] = (a11 * b2r - a12i * b1i) / det;
		Di[k] = (a11 * b2i + a12i * b1r) / det;
	}
	double D1r = (Dr[0] + Dr[2]) / 2, D1i = (Di[0] - Di[2]) / 2;     /* D1 := (D1 + D3*)/2 */
	double G1r = (Gr[0] + Gr[2]) / 2, G1i = (Gi[0] - Gi[2]) / 2;
	/* δ_l = 2·Re(D1·e^{jπl/2}) + Re(D2)·(−1)^l */
	est_d[0] = 2 * D1r + Dr[1];
	est_d[1] = -2 * D1i - Dr[1];
	est_d[2] = -2 * D1r + Dr[1];
	est_d[3] = 2 * D1i - Dr[1];
	est_g[0] = 2 * G1r + Gr[1];
	est_g[1] = -2 * G1i - Gr[1];
	est_g[2] = -2 * G1r + Gr[1];
	est_g[3] = 2 * G1i - Gr[1];
}

/* image of tone f (Hz) for delays d (ns) and gains g: 20·lg(max_k |DFT_k(v)| / |v̄|), dBc × 10 */
static int16_t image_db10(const double *d, const double *g, double f)
{
	double vr[4], vi[4], c0r = 0, c0i = 0, mx = 0;
	for (int l = 0; l < 4; l++) {
		double s, co;
		dab_sincos(2 * DAB_PI * f * d[l] * 1e-9, &s, &co);
		vr[l] = (1 + g[l]) * co;
		vi[l] = (1 + g[l]) * s;
		c0r += vr[l];
		c0i += vi[l];
	}
	for (int k = 1; k < 4; k++) {
		double r = 0, i_ = 0;
		for (int l = 0; l < 4; l++) {
			double s, co;
			dab_sincos(-2 * DAB_PI * k * l / 4, &s, &co);
			r += vr[l] * co - vi[l] * s;
			i_ += vr[l] * s + vi[l] * co;
		}
		double a = r * r + i_ * i_;
		if (a > mx)
			mx = a;
	}
	return (int16_t)rnd(100 * dab_log10f((float)(mx / (c0r * c0r + c0i * c0i) + 1e-30)));
}

static void finish(skew_cal_t *c, int st, int why)
{
	c->status = (uint8_t)st;
	c->why = (uint8_t)why;
	c->action = SKC_DONE;
}

static int clamp16(double x) { return x > 32767 ? 32767 : x < -32768 ? -32768 : rnd(x); }

static void end_round(skew_cal_t *c)
{
	if (c->round == 1 && !c->ncarr) {
		find_carriers(c);
		if (!c->ncarr || c->carr_dbfs10 < LVL_MIN_DB10) {
			finish(c, SKC_ST_WEAK, SKC_WHY_NO_CARRIER);
			return;
		}
		if (c->carr_dbfs10 < LVL_WEAK_DB10 && c->snaps_need == SKC_SNAPS_ROUND) {
			c->snaps_need = 2 * SKC_SNAPS_ROUND;               /* weak carrier: accumulate twice as much */
			return;
		}
	}
	estimate(c);
	double gm = (est_g[0] + est_g[1] + est_g[2] + est_g[3]) / 4;
	int t[4], tm = 0, bad = 0, any = 0;
	for (int p = 0; p < 4; p++) {
		c->est_ps10[p] = (int16_t)clamp16(est_d[p] * 1e4);
		c->gain_ppm[p] = (int16_t)clamp16((est_g[p] - gm) * 1e6);
		if (c->round == 1)
			c->first_ps10[p] = c->est_ps10[p];
		t[p] = rnd(-est_d[p] / STEP_NS);
		tm += t[p];
	}
	double em = (est_d[0] + est_d[1] + est_d[2] + est_d[3]) / 4, e2 = 0;
	for (int p = 0; p < 4; p++)
		e2 += (est_d[p] - em) * (est_d[p] - em);
	e2 = dab_sqrtf((float)(e2 / 4));
	if (c->round == 1)
		c->img_before_db10 = image_db10(est_d, est_g, 100e6);
	else if (prev_rms > 3 * STEP_NS && e2 > 0.7 * prev_rms) {
		/* the round did not reduce the spread: the step sign or the place layout is wrong — write nothing more */
		for (int p = 0; p < 4; p++)
			c->steps[p] = 0;
		finish(c, SKC_ST_FAILED, SKC_WHY_NOCONV);
		return;
	}
	prev_rms = e2;
	int sh = rnd(tm / 4.0);                                     /* no common shift needed (model taps_for) */
	double rd[4], r2 = 0;
	for (int p = 0; p < 4; p++) {
		t[p] -= sh;
		int np = c->pos[p] + (c->invert ? -t[p] : t[p]);
		if (t[p] > SKC_MAX_STEPS || t[p] < -SKC_MAX_STEPS || np < SKC_POS_MIN || np > SKC_POS_MAX)
			bad = 1;
		if (t[p])
			any = 1;
		c->steps[p] = (int8_t)t[p];
		rd[p] = est_d[p] + t[p] * STEP_NS;
	}
	double rm = (rd[0] + rd[1] + rd[2] + rd[3]) / 4;
	for (int p = 0; p < 4; p++) {
		rd[p] -= rm;
		r2 += rd[p] * rd[p];
		c->resid_ps10[p] = (int16_t)clamp16(rd[p] * 1e4);
	}
	c->resid_rms_ps10 = (int16_t)clamp16(dab_sqrtf((float)(r2 / 4)) * 1e4);
	c->img_after_db10 = image_db10(rd, est_g, 100e6);
	c->img190_after_db10 = image_db10(rd, est_g, 190e6);
	if (bad) {
		for (int p = 0; p < 4; p++)
			c->steps[p] = 0;
		finish(c, SKC_ST_FAILED, SKC_WHY_RANGE);
		return;
	}
	if (!any) {
		finish(c, SKC_ST_OK, SKC_WHY_NONE);
		return;
	}
	c->action = SKC_NEED_WRITE;
}

/* ---------------- interface */
int skew_cal_start(skew_cal_t *c, uint32_t fs_ch_hz, const uint8_t bus[4], const uint8_t pos[4])
{
	uint8_t *z = (uint8_t *)c;
	for (unsigned i = 0; i < sizeof *c; i++)
		z[i] = 0;
	c->fs_ch_hz = fs_ch_hz;
	for (int p = 0; p < 4; p++) {
		c->bus[p] = bus[p] & 7;
		c->pos[p] = pos[p];
	}
	c->round = 1;
	c->snaps_need = SKC_SNAPS_ROUND;
	prev_rms = 0;
	once();
	if (fs_ch_hz < 380000000u || fs_ch_hz > 600000000u) {
		finish(c, SKC_ST_FAILED, SKC_WHY_BADARG);
		return -1;
	}
	k0 = (int)((uint64_t)FMIN * NB / fs_ch_hz);
	k1 = (int)((uint64_t)FMAX * NB / fs_ch_hz);
	b0 = k0 - HW;
	nbin = k1 - k0 + 2 * HW;
	if (nbin > MAXB || k1 + HW >= NB / 2) {
		finish(c, SKC_ST_FAILED, SKC_WHY_BADARG);
		return -1;
	}
	acc_reset();
	c->status = SKC_ST_RUN;
	c->action = SKC_NEED_SNAP;
	return 0;
}

int skew_cal_poll(const skew_cal_t *c)
{
	return c->action;
}

int skew_cal_feed(skew_cal_t *c, const uint8_t *raw, uint32_t n)
{
	if (c->action != SKC_NEED_SNAP)
		return 1;
	if (n < NB) {
		finish(c, SKC_ST_FAILED, SKC_WHY_BADARG);
		return 1;
	}
	uint32_t clip = 0;
	for (uint32_t i = 0; i < n; i++)
		clip += (raw[i] == 0) | (raw[i] == 255);
	if (clip > CLIP_MAX) {
		c->snaps_rejected++;
		if (c->snaps_rejected > 2 * SKC_SNAPS_ROUND)
			finish(c, SKC_ST_FAILED, SKC_WHY_CLIP);
		return 1;
	}
	/* blocks of NB: start a multiple of 4 (place 0); for 6 128 — 0, 2 040, 4 080 (overlap of 8 samples) */
	uint32_t nb = (n + 16) / NB, st = 0;
	if (nb > 1)
		st = ((n - NB) / (nb - 1)) & ~3u;
	for (uint32_t b = 0; b < nb; b++)
		block(raw + b * st);
	c->snaps++;
	c->snaps_total++;
	if (c->snaps >= c->snaps_need)
		end_round(c);
	return 0;
}

static uint32_t enc(const skew_cal_t *c, const int *t, uint8_t *out, uint32_t max)
{
	uint32_t n = 0;
	for (int p = 0; p < 4; p++) {
		uint8_t b = (uint8_t)((((t[p] > 0) ^ (c->invert != 0)) ? 0x80 : 0) | (c->bus[p] & 7));   /* bit 3 = 0: ADC clock */
		for (int i = 0; i < (t[p] < 0 ? -t[p] : t[p]) && n < max; i++)
			out[n++] = b;
	}
	return n;
}

uint32_t skew_cal_bytes(const skew_cal_t *c, uint8_t *out, uint32_t max)
{
	int t[4];
	if (c->action != SKC_NEED_WRITE)
		return 0;
	for (int p = 0; p < 4; p++)
		t[p] = c->steps[p];
	return enc(c, t, out, max);
}

uint32_t skew_cal_revert_bytes(const skew_cal_t *c, uint8_t *out, uint32_t max)
{
	int t[4];
	if (c->action != SKC_DONE)
		return 0;
	for (int p = 0; p < 4; p++)
		t[p] = -c->steps_total[p];
	return enc(c, t, out, max);
}

void skew_cal_applied(skew_cal_t *c, const uint8_t pos_now[4])
{
	if (c->action != SKC_NEED_WRITE)
		return;
	int mx = 0, bad = 0;
	for (int p = 0; p < 4; p++) {
		int t = c->steps[p];
		int exp_ = c->pos[p] + (c->invert ? -t : t);
		if (pos_now && pos_now[p] != exp_)
			bad = 1;
		c->pos[p] = pos_now ? pos_now[p] : (uint8_t)exp_;
		c->steps_total[p] = (int16_t)(c->steps_total[p] + t);
		if (t > mx) mx = t;
		if (-t > mx) mx = -t;
	}
	if (bad) {
		finish(c, SKC_ST_FAILED, SKC_WHY_READBACK);
		return;
	}
	if (c->round >= SKC_MAX_ROUNDS) {
		finish(c, mx <= 2 ? SKC_ST_OK : SKC_ST_FAILED, mx <= 2 ? SKC_WHY_NONE : SKC_WHY_NOCONV);
		return;
	}
	c->round++;
	c->snaps = 0;
	acc_reset();
	c->action = SKC_NEED_SNAP;
}

void skew_cal_abort(skew_cal_t *c)
{
	if (c->action != SKC_DONE)
		finish(c, SKC_ST_FAILED, SKC_WHY_ABORT);
}

const char *skew_cal_word(const skew_cal_t *c)
{
	switch (c->status) {
	case SKC_ST_OK: return "OK";
	case SKC_ST_WEAK: return "WEAK SIGNAL";
	case SKC_ST_FAILED: return "FAILED";
	default: return "RUNNING";
	}
}

const char *skew_cal_why(const skew_cal_t *c)
{
	static const char *const w[] = { "", "no carrier", "out of range", "readback", "not converged", "ADC clip", "bad input", "aborted" };
	return c->why < sizeof w / sizeof w[0] ? w[c->why] : "";
}
