/* R4-v. Measurements — port of meas.py (RxMeas). The MPX noise → C/N conversion constants are computed at start-up (as the model). */
#include "fm_meas.h"
#include "fm_math.h"

#define BREF 200e3
#define H_RF 1
#define H_ENV 2
#define H_BP 4
#define H_PM 8
#define H_RES 16

static float lp(int have, float old, float v, float a) { return have ? old + a * (v - old) : v; }

void fm_meas_init(fm_meas_t *m, double fs, const double *h_ch, int nch, double tau)
{
	uint8_t *p = (uint8_t *)m;
	for (size_t i = 0; i < sizeof *m; i++)
		p[i] = 0;
	m->fs = fs;
	m->af = 0.1f;
	double s1 = 0, s2 = 0;
	for (int i = 0; i < nch; i++) {
		s1 += h_ch[i];
		s2 += h_ch[i] * h_ch[i];
	}
	m->bn = fs * s2 / (s1 * s1);
	double f2 = 0.30 * fs < 85e3 ? 0.30 * fs : 85e3, f1 = f2 - 20e3;
	double hb[63], hl[15];
	fm_firwin(hb, 63, f1, f2, fs, 6.0);
	fm_firwin(hl, 15, 0, 0.45 * fs < 70e3 ? 0.45 * fs : 70e3, fs, -1);   /* firwin default — Hamming */
	fm_q15(m->h_bp, hb, 63, 1.0);
	fm_q15(m->h_lp, hl, 15, 1.0);
	/* Kbp = ∫ |Hb|²·Sphi df, Sphi = g2·4 sin²(πf/fs)·|Hc|²/2 (×N0/C); grid of 8193 points on [-fs/2, fs/2], trapezoids */
	const int NF = 8193;
	double g2 = (fs / (2 * FM_PI * FM_DEV)) * (fs / (2 * FM_PI * FM_DEV)), df = fs / (NF - 1), kbp = 0;
	for (int i = 0; i < NF; i++) {
		double f = -fs / 2 + i * df, s = fm_sin(FM_PI * f / fs);
		double v = fm_fir_pow(hb, 63, f, fs) * g2 * 4 * s * s * fm_fir_pow(h_ch, nch, f, fs) / 2;
		kbp += (i == 0 || i == NF - 1) ? v / 2 : v;
	}
	m->Kbp = kbp * df;
	/* Km = ∫ Sy·D2 over ±15 kHz, Ks — the same for f ± 38 kHz (Sy is computed exactly, not by grid interpolation — difference < 0.01 dB) */
	const int NA = 3001;
	double km = 0, ks = 0, da = 30e3 / (NA - 1);
	for (int i = 0; i < NA; i++) {
		double fa = -15e3 + i * da, w = (i == 0 || i == NA - 1) ? 0.5 : 1;
		double d2 = 1 / (1 + (2 * FM_PI * fa * tau) * (2 * FM_PI * fa * tau));
		double sy[3];
		double ff[3] = {fa, fa - 38e3, fa + 38e3};
		for (int k = 0; k < 3; k++) {
			double s = fm_sin(FM_PI * ff[k] / fs);
			sy[k] = g2 * 4 * s * s * fm_fir_pow(h_ch, nch, ff[k], fs) / 2;
		}
		km += w * sy[0] * d2;
		ks += w * (sy[1] + sy[2]) * d2;
	}
	m->Km = km * da;
	m->Ks = ks * da;
	m->nwin = (int)((fs + FM_FRAME - 1) / FM_FRAME);
	if (m->nwin > FM_PEAK_WIN)
		m->nwin = FM_PEAK_WIN;
}

void fm_meas_rf(fm_meas_t *m, const int16_t *x, int n)
{
	int64_t s = 0;
	for (int i = 0; i < 2 * n; i++)
		s += x[i] * x[i];
	m->rf_p = lp(m->have & H_RF, m->rf_p, (float)s / n, m->af);
	m->have |= H_RF;
}

void fm_meas_env(fm_meas_t *m, const int16_t *x, int n)
{
	int64_t s2 = 0;
	double s4 = 0;                       /* V3: was (u>>8)² — with |x|² < 256 (weak signal) M4 = 0 and C/N was stuck at 121.7 dB */
	float ea_s = 0, ea_ss = 0;
	int k = n / 16;
	for (int b = 0; b < k; b++) {
		float es = 0;
		for (int i = 16 * b; i < 16 * b + 16; i++) {
			uint32_t u = (uint32_t)(x[2 * i] * x[2 * i]) + (uint32_t)(x[2 * i + 1] * x[2 * i + 1]);  /* ≤ 2^31 */
			s2 += u;
			s4 += (double)u * (double)u;
			es += fm_sqrtf((float)u);
		}
		es /= 16;
		ea_s += es;
		ea_ss += es * es;
	}
	float m2 = (float)s2 / n, m4 = (float)(s4 / n);
	m->m2 = lp(m->have & H_ENV, m->m2, m2, m->af);
	m->m4 = lp(m->have & H_ENV, m->m4, m4, m->af);
	float mean = ea_s / k, var = ea_ss / k - mean * mean;
	if (var < 0)
		var = 0;
	m->mp_var = lp(m->have & H_ENV, m->mp_var, mean > 0 ? var / (mean * mean) : 0, m->af);
	m->have |= H_ENV;
}

void fm_meas_offset(fm_meas_t *m, float f_corr, float resid_hz)
{
	m->nfr++;
	if (m->nfr > 8) {
		m->resid = lp(m->have & H_RES, m->resid, resid_hz, 0.01f);
		m->have |= H_RES;
	}
	m->f_off = f_corr + ((m->have & H_RES) ? m->resid : 0.0f);
}

void fm_meas_mpx(fm_meas_t *m, const int16_t *x, int n)
{
	/* band-pass 63: only outputs 0, 8, 16, … of the frame (n a multiple of 8) */
	for (int i = 0; i < n; i++)
		m->bp_hist[62 + i] = x[i];
	double acc = 0;
	for (int i = 0; i < n; i += 8) {
		float y = (float)fm_dot16(m->bp_hist + i, m->h_bp, 63) * (1.0f / (32768.0f * FM_MPX_ONE));
		acc += y * y;
	}
	for (int i = 0; i < 62; i++)
		m->bp_hist[i] = m->bp_hist[n + i];
	m->bp_p = lp(m->have & H_BP, m->bp_p, (float)(acc / (n / 8)), m->af);
	m->have |= H_BP;
	/* low-pass 15: peak |z| and power */
	for (int i = 0; i < n; i++)
		m->lp_hist[14 + i] = x[i];
	int32_t pk = 0;
	double pw = 0;
	int32_t zb[256];                          /* FIR in chunks (fm_fir16_blk — NEON 4 outputs at a time), same sum */
	for (int i0 = 0; i0 < n; i0 += 256) {
		int k = n - i0 < 256 ? n - i0 : 256;
		fm_fir16_blk(m->lp_hist + i0, m->h_lp, 15, k, zb);
		for (int i = 0; i < k; i++) {
			int32_t z = zb[i];
			int32_t az = z < 0 ? -z : z;
			if (az > pk)
				pk = az;
			float zf = (float)z * (1.0f / (32768.0f * FM_MPX_ONE));
			pw += zf * zf;
		}
	}
	for (int i = 0; i < 14; i++)
		m->lp_hist[i] = m->lp_hist[n + i];
	m->peak[m->ipeak] = (float)pk * (1.0f / (32768.0f * FM_MPX_ONE));
	m->ipeak = (m->ipeak + 1) % m->nwin;
	if (m->npeak < m->nwin)
		m->npeak++;
	float p = (float)(pw / n);
	m->p_mpx = lp(m->have & H_PM, m->p_mpx, p, m->af);
	m->have |= H_PM;
	m->sec_acc += (double)p * n;
	m->sec_n += n;
	if (m->sec_n >= m->fs) {
		float v = (float)(m->sec_acc / m->sec_n);
		if (m->nsec == 60) {
			for (int i = 1; i < 60; i++)
				m->sec_pow[i - 1] = m->sec_pow[i];
			m->nsec--;
		}
		m->sec_pow[m->nsec++] = v;
		m->sec_acc = 0;
		m->sec_n = 0;
	}
}

float fm_meas_snr_ch(const fm_meas_t *m)
{
	float d = 2 * m->m2 * m->m2 - m->m4;
	float s = fm_sqrtf(d > 0 ? d : 0), nn = m->m2 - s;
	if (nn < 1e-12f * m->m2)
		nn = 1e-12f * m->m2;
	return s / nn;
}

float fm_meas_cn_m2m4(const fm_meas_t *m)
{
	if (!(m->have & H_ENV) || m->m2 <= 0)
		return -100;
	return fm_db10((float)(fm_meas_snr_ch(m) * m->bn / BREF));
}

float fm_meas_cn_mpx(const fm_meas_t *m)
{
	if (!(m->have & H_BP))
		return -1e30f;
	float b = m->bp_p > 1e-30f ? m->bp_p : 1e-30f;
	return fm_db10((float)(m->Kbp / (b * BREF)));
}

void fm_meas_report(const fm_meas_t *m, fm_meas_rep_t *r)
{
	float cn = fm_meas_cn_mpx(m);
	double n0c = fm_exp(-cn / 10 * 2.302585092994046) / BREF;
	double snr_m = 0.5 / (n0c * m->Km), snr_s = 0.5 / (n0c * (m->Km + m->Ks));
	double sc = fm_meas_snr_ch(m);
	double q = (m->fs / 32) / m->bn;
	double noise_rel = (1 / (sc > 1e-30 ? sc : 1e-30)) / 2 * (q < 1 ? q : 1);
	double mv = m->mp_var - noise_rel;
	r->rf_dbfs = fm_db10(m->rf_p / (32768.0f * 32768.0f));
	r->cn_m2m4_db = fm_meas_cn_m2m4(m);
	r->cn_mpx_db = cn;
	r->f_off_hz = m->f_off;
	r->f_off_ppm = m->f_tune > 0 ? (float)(m->f_off / m->f_tune * 1e6) : 0;
	float pk = 0;
	for (int i = 0; i < m->npeak; i++)
		if (m->peak[i] > pk)
			pk = m->peak[i];
	r->dev_peak_khz = pk * (float)FM_DEV / 1e3f;
	double pm = m->p_mpx;
	if (m->nsec) {
		pm = 0;
		for (int i = 0; i < m->nsec; i++)
			pm += m->sec_pow[i];
		pm /= m->nsec;
	}
	r->mpx_power_dbr = fm_db10((float)(pm * FM_DEV * FM_DEV / (FM_FP * FM_FP / 2)));
	r->mpx_power_s = m->nsec;
	r->pilot_khz = m->pilot_lvl * (float)FM_DEV / 1e3f;
	r->pilot_pct = m->pilot_lvl * 100;
	r->snr_mono_est_db = fm_db10((float)snr_m);
	r->snr_stereo_est_db = fm_db10((float)snr_s);
	r->multipath_pct = 100 * fm_sqrtf((float)(mv > 0 ? mv : 0));
}
