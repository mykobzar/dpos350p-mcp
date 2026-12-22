/* RADIO, R4-e: frequency plan by levels (rule R1-I; reference common/model/fplan2/fplan2.py).
 * For the wanted channel W (f, ±h) and fs: N+I within band W at the ADC input (dBFS):
 *   N — ADC noise 1.2 codes rms, white over 0…fs_ch/2: 1.44/8192 · 2h/(fs_ch/2);
 *   I — Σ over the signal table: aliasing (k = 0, only f > fs_ch/2 and not W itself) + interleaving images k·fs_ch/4 ± f (k = 1…3)
 *       with rejection R(f) (cal / cal95 / uncal, ⊕ −48 dBc of the gains), each — the share of the interferer band inside band W; + lane
 *       offset tones at 0, fs_ch/4, fs_ch/2. Self-aliasing (band W crosses 0 or fs_ch/2) — fs unusable.
 * Signal table (≤ 64) — dBFS levels at the ADC input (after the low-pass): only from a measurement on the device from raw CH2 snapshots at
 * three fs (fp2_meas_*: minimum candidate level over three fs); before the measurement — empty (fp2_default; the app has no local data). Arithmetic — double (VFP), only in dsp/ (rule of dsp.h);
 * radio/ receives integers (dB × 10). */
#include "radio.h"
#include "dsp.h"
#include "fm_math.h"

#define LN10 2.302585092994046
static double db2lin(double d) { return fm_exp(d * (LN10 / 10.0)); }
static double lin2db(double x) { return 10.0 * fm_log(x) / LN10; }

struct sig { double f, hw, lvl, p, pimg; };
static struct sig T[FP2_MAX];
static int nt, mode = FP2_UNCAL, measured;
static double tone_db[3] = { -40.0, -40.0, -40.0 };   /* lane offset tones (fplan2 OFFSET_TONE_DBFS); k = 1, 2 — measured */

static const double IMG[3][2][2] = { { { 100.0, -42.0 }, { 190.0, -39.0 } },     /* cal — lane skew calibration, M16 medians */
                                     { { 100.0, -39.3 }, { 190.0, -36.3 } },     /* cal95 */
                                     { { 100.0, -18.0 }, { 190.0, -12.0 } } };   /* uncal — 01_ddc_study §8 */

static double img_dbc(double f, int m)                /* fplan2.img_dbc */
{
	double g = db2lin(-48.0), s1, s2, s, f1 = IMG[m][0][0], f2 = IMG[m][1][0];
	double v1 = db2lin(IMG[m][0][1]) - g, v2 = db2lin(IMG[m][1][1]) - g;
	s1 = lin2db(v1 > 1e-12 ? v1 : 1e-12);
	s2 = lin2db(v2 > 1e-12 ? v2 : 1e-12);
	if (f <= f1)
		s = s1 + 20.0 * fm_log(f / f1) / LN10;
	else if (f >= f2)
		s = s2 + 20.0 * fm_log(f / f2) / LN10;
	else
		s = s1 + (s2 - s1) * fm_log(f / f1) / fm_log(f2 / f1);
	return lin2db(db2lin(s) + g);
}

static void prep(void)
{
	for (int i = 0; i < nt; i++) {
		T[i].p = db2lin(T[i].lvl);
		T[i].pimg = db2lin(T[i].lvl + img_dbc(T[i].f, mode));
	}
}

/* R4-r-2: the app has no pre-known frequencies or levels of stations of any location. Before the measurement
 * (and if the measurement found no signal) the table is EMPTY: only the general models remain in the computation — ADC noise and lane offset tones
 * (−40 dBFS before the measurement); all fs are equal, the choice — by the tie rule (current fs, otherwise the higher one). The table is filled only
 * by a measurement on the device (fp2_meas_*: raw CH2 snapshots at three fs; candidates — standard grids: FM 87.5…108 in 100 kHz steps,
 * DAB Band III blocks, DVB-T channels K21…K48). PC checks supply their own table via fp2_load. */
void fp2_default(void)
{
	nt = 0;
	measured = 0;
	tone_db[0] = tone_db[1] = tone_db[2] = -40.0;
	prep();
}

/* PC checks only (host/t_fplan2.c): table from the fplan2.py reference at full precision (MHz, MHz, dBFS) */
void fp2_load(int n, const double *f, const double *hw, const double *lvl)
{
	nt = n < FP2_MAX ? n : FP2_MAX;
	for (int i = 0; i < nt; i++) {
		T[i].f = f[i];
		T[i].hw = hw[i];
		T[i].lvl = lvl[i];
	}
	tone_db[0] = tone_db[1] = tone_db[2] = -40.0;
	prep();
}

void fp2_mode(int m)
{
	if (m < FP2_CAL || m > FP2_UNCAL)
		m = FP2_UNCAL;
	if (m != mode) {
		mode = m;
		prep();
	}
}
int fp2_get_mode(void) { return mode; }
int fp2_count(int *meas) { if (meas) *meas = measured; return nt; }

static double alias(double f, double fc)              /* f mod fs_ch, folded into 0…fs_ch/2 */
{
	f -= fm_floor(f / fc) * fc;
	return f > fc * 0.5 ? fc - f : f;
}

static double overlap(double p, double hj, double c, double hw)
{
	double lo, hi;
	if (hj <= 0)
		return p - c <= hw && c - p <= hw ? 1.0 : 0.0;
	lo = p - hj > c - hw ? p - hj : c - hw;
	hi = p + hj < c + hw ? p + hj : c + hw;
	return hi > lo ? (hi - lo) / (2.0 * hj) : 0.0;
}

/* N+I in band (fc ± hw) at fs, dBFS; 99 — self-aliasing (fplan2.evaluate with lvl_w = None) */
double fp2_ni(double fc, double hw, double fs)
{
	double fch = fs * 0.5, ny = fch * 0.5, q = fch * 0.25, a = alias(fc, fch), s;

	if (a - hw < 0 || a + hw > ny)
		return 99.0;
	s = 1.44 / 8192.0 * (2.0 * hw) / ny;
	for (int k = 0; k <= 2; k++) {
		double p = alias(k * q, fch);
		if (p - a <= hw && a - p <= hw)
			s += db2lin(tone_db[k]);
	}
	for (int j = 0; j < nt; j++) {
		const struct sig *g = &T[j];
		double d = g->f - fc;
		int own = d < 1e-6 && d > -1e-6;
		double ov;
		if (g->f > ny && !own && (ov = overlap(alias(g->f, fch), g->hw, a, hw)) > 0)
			s += g->p * ov;
		for (int k = 1; k <= 3; k++) {
			if ((ov = overlap(alias(k * q + g->f, fch), g->hw, a, hw)) > 0)
				s += g->pimg * ov;
			if ((ov = overlap(alias(k * q - g->f, fch), g->hw, a, hw)) > 0)
				s += g->pimg * ov;
		}
	}
	return lin2db(s);
}

double fp2_n0(double hw, double fs) { return lin2db(1.44 / 8192.0 * (2.0 * hw) / (fs * 0.25)); }

static int db10(double v) { return (int)(v < 0 ? v * 10.0 - 0.5 : v * 10.0 + 0.5); }

/* rise of the floor above ADC noise, dB×10 (10 000 — fs unusable) */
s32 fp2_rise_db10(u32 f_khz, u32 hw_khz, u32 fs_hz)
{
	double fs = fs_hz / 1e6, hw = hw_khz / 1000.0, ni = fp2_ni(f_khz / 1000.0, hw, fs);
	return ni >= 98.0 ? 10000 : db10(ni - fp2_n0(hw, fs));
}

int fp2_level(u32 f_khz, s16 *lvl_db10)
{
	for (int i = 0; i < nt; i++) {
		double d = T[i].f - f_khz / 1000.0;
		if (d < 1e-6 && d > -1e-6) {
			*lvl_db10 = (s16)db10(T[i].lvl);
			return 1;
		}
	}
	return 0;
}

/* Choice of fs for a station: largest margin = level − (N+I) − required C/N; tie ±1 dB — current fs, otherwise
 * the higher one. Station level — from the table; if absent — choice by N+I only (margin unknown: *known = 0). → fs, Hz (0 — none). */
u32 fp2_best(u32 f_khz, u32 hw_khz, s32 cn_req_db10, u32 fs_cur, u32 fs_max, s16 *margin_db10, s16 *cni_db10, int *known)
{
	static double m[RF_NFS];
	double fc = f_khz / 1000.0, hw = hw_khz / 1000.0, lvl, top = -1e9;
	s16 l10;
	u32 n = 0, best = 0;
	int k = fp2_level(f_khz, &l10), ic = -1;

	lvl = k ? l10 / 10.0 : 0.0;
	for (u32 i = 0; i < RF_NFS; i++) {
		u32 fs = RF_FS_MIN + i * RF_FS_STEP;
		if (fs > fs_max)
			break;
		m[i] = RF_FS_RX_OK(fs) ? lvl - fp2_ni(fc, hw, fs / 1e6) - cn_req_db10 / 10.0 : -1e9;   /* V5b: an fs without receive settings is not used */
		if (m[i] > top)
			top = m[i];
		if (fs == fs_cur)
			ic = (int)i;
		n = i + 1;
	}
	if (!n || top < -90.0)
		return 0;
	if (ic >= 0 && m[ic] >= top - 1.0)
		best = (u32)ic;
	else
		for (u32 i = 0; i < n; i++)
			if (m[i] >= top - 1.0)
				best = i;
	if (margin_db10)
		*margin_db10 = (s16)db10(m[best]);
	if (cni_db10)
		*cni_db10 = (s16)db10(m[best] + cn_req_db10 / 10.0);
	if (known)
		*known = k;
	return RF_FS_MIN + best * RF_FS_STEP;
}

/* forecast at the ACHIEVED fs (V1: 949 999 970 instead of 950 000 000) — for display and the margin of the tuned station */
void fp2_at(u32 f_khz, u32 hw_khz, s32 cn_req_db10, u32 fs_hz, s16 *margin_db10, s16 *cni_db10, int *known)
{
	s16 l10;
	int k = fp2_level(f_khz, &l10);
	double ni = fp2_ni(f_khz / 1000.0, hw_khz / 1000.0, fs_hz / 1e6), lvl = k ? l10 / 10.0 : 0.0;

	if (margin_db10)
		*margin_db10 = (s16)db10(lvl - ni - cn_req_db10 / 10.0);
	if (cni_db10)
		*cni_db10 = (s16)db10(lvl - ni);
	if (known)
		*known = k;
}

/* ---------------------------------------------------------------- measuring the table from raw CH2 snapshots */
#define NCAND (206 + 41 + 28)
static float cand_lvl[NCAND];
static u8 cand_seen[NCAND];
static u8 cand_ok[NCAND];                          /* at every measurement fs the level is ≥ band noise + 3 dB */
static const u32 DAB_KHZ[41] = { 174928, 176640, 178352, 180064, 181936, 183648, 185360, 187072, 188928, 190640, 192352,
	194064, 195936, 197648, 199360, 201072, 202928, 204640, 206352, 208064, 209936, 210096, 211648, 213360, 215072, 216928,
	217088, 218640, 220352, 222064, 223936, 224096, 225648, 227360, 229072, 230784, 232496, 234208, 235776, 237488, 239200 };

static void cand(int i, double *f, double *hw)
{
	if (i < 206) { *f = 87.5 + 0.1 * i; *hw = 0.100; }
	else if (i < 247) { *f = DAB_KHZ[i - 206] / 1000.0; *hw = 0.768; }
	else { *f = 306.0 + 8.0 * (21 + i - 247); *hw = 3.805; }       /* DVB-T K21…K48 */
}

void fp2_meas_begin(void)
{
	for (int i = 0; i < NCAND; i++) {
		cand_lvl[i] = 1e30f;
		cand_seen[i] = 0;
		cand_ok[i] = 1;
	}
	tone_db[1] = tone_db[2] = -200.0;
}

/* pw[2048] — bin power (rfs_raw_power: share of 8192 codes², sum over a band = signal power), fs_ch, Hz */
void fp2_meas_add(const float *pw, u32 fs_ch_hz)
{
	double fch = fs_ch_hz / 1e6, df = fch / 4096.0;
	static float tmp[2048];
	float med;
	int lo = 0, hi = 2047, kk = 1024;

	for (int k = 0; k < 2048; k++)
		tmp[k] = pw[k];
	while (lo < hi) {                                 /* median of bins (Lomuto selection) — noise per bin */
		float pv = tmp[hi], t;
		int st = lo;
		for (int i = lo; i < hi; i++)
			if (tmp[i] < pv) { t = tmp[i]; tmp[i] = tmp[st]; tmp[st] = t; st++; }
		t = tmp[st]; tmp[st] = tmp[hi]; tmp[hi] = t;
		if (st == kk) break;
		if (st < kk) lo = st + 1; else hi = st - 1;
	}
	med = tmp[kk];
	for (int i = 0; i < NCAND; i++) {
		double f, hw, a, s = 0;
		int b0, b1;
		cand(i, &f, &hw);
		a = alias(f, fch);
		if (a - hw < df || a + hw > fch * 0.5 - df)
			continue;                                 /* at the zone edge — not measured at this fs */
		b0 = (int)((a - hw) / df + 0.5);
		b1 = (int)((a + hw) / df + 0.5);
		if (b1 <= b0)
			b1 = b0 + 1;
		for (int b = b0; b < b1 && b < 2048; b++)
			s += pw[b];
		if (s < 2.0 * (b1 - b0) * med)
			cand_ok[i] = 0;
		if (s < cand_lvl[i])
			cand_lvl[i] = (float)s;
		cand_seen[i] = 1;
	}
	for (int k = 1; k <= 2; k++) {                    /* lane offset tones: bin fs_ch/4 (512·…) and fs_ch/2 (the last) */
		int b = k == 1 ? 1024 : 2046;
		double t = pw[b - 1] + pw[b] + pw[b + 1], v = lin2db(t > 1e-20 ? t : 1e-20);
		if (v > tone_db[k])
			tone_db[k] = v;
	}
}

/* → number of signals in the table; 0 — the measurement found nothing (the default table remains) */
int fp2_meas_end(void)
{
	int idx[NCAND], n = 0;

	for (int i = 0; i < NCAND; i++)
		if (cand_seen[i] && cand_ok[i] && cand_lvl[i] < 1e29f)
			idx[n++] = i;
	for (int a = 1; a < n; a++)                       /* by descending level */
		for (int b = a; b > 0 && cand_lvl[idx[b]] > cand_lvl[idx[b - 1]]; b--) {
			int t = idx[b]; idx[b] = idx[b - 1]; idx[b - 1] = t;
		}
	if (!n) {                                         /* measurement empty (or failed): table empty, tones — as before the measurement */
		nt = 0;
		tone_db[0] = tone_db[1] = tone_db[2] = -40.0;
		prep();
		return 0;
	}
	nt = 0;
	for (int k = 0; k < n && nt < FP2_MAX; k++, nt++) {
		double f, hw;
		cand(idx[k], &f, &hw);
		T[nt].f = f;
		T[nt].hw = hw;
		T[nt].lvl = lin2db(cand_lvl[idx[k]]);
	}
	tone_db[0] = -40.0;                               /* the constant (k = 0) is not measured from a snapshot (the mean is subtracted) */
	for (int k = 1; k <= 2; k++)
		if (tone_db[k] < -120.0)
			tone_db[k] = -40.0;
	measured = 1;
	prep();
	return nt;
}

int fp2_tone_db10(int k) { return db10(tone_db[k < 0 ? 0 : k > 2 ? 2 : k]); }
