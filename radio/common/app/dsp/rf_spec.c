/* RADIO, R4: spectra for the scan and the DIAG page (floating point — only in dsp/, rule of dsp.h).
 *   rfs_scan_*: windows of 256 IQ samples of the DDC output (Hann), power in the channel |f| ≤ 80 kHz against noise — the lowest mean
 *               of the 250…450 kHz bands on both sides (an adjacent station raises only its own band). Level — dBFS
 *               (full scale: complex sinusoid of amplitude 32 768), ratio — (C+N)/N − 1 → C/N, dB.
 *   rfs_raw:    raw CH2 snapshot (6 128 unsigned codes): first 4 096 without DC, Hann, FFT 4 096 → 2 048 bins
 *               0…fs_ch/2 in dBFS (full scale — sine ±128 codes), noise — median of bins, ADC peak — % of 128.
 * FFT — in-place radix 2, the twiddle table is computed once (fm_sincos, double). */
#include "radio.h"
#include "dsp.h"
#include "fm_math.h"

#define NMAX 4096
static float tw[NMAX];                   /* cos, −sin over half: tw[2k] = cos(2πk/N), tw[2k+1] = −sin(2πk/N), N = NMAX */
static int tw_ok;
static float re[NMAX], im[NMAX];
static float hann256[256], hann4k[NMAX];

static void init(void)
{
	if (tw_ok)
		return;
	for (int k = 0; k < NMAX / 2; k++) {
		double s, c;
		fm_sincos(2.0 * FM_PI * k / NMAX, &s, &c);
		tw[2 * k] = (float)c;
		tw[2 * k + 1] = (float)-s;
	}
	for (int i = 0; i < 256; i++)
		hann256[i] = (float)(0.5 - 0.5 * fm_cos(2.0 * FM_PI * i / 256));
	for (int i = 0; i < NMAX; i++)
		hann4k[i] = (float)(0.5 - 0.5 * fm_cos(2.0 * FM_PI * i / NMAX));
	tw_ok = 1;
}

static void fft(int n)                   /* n — power of 2, ≤ NMAX */
{
	int lg = 0, step;

	while ((1 << lg) < n)
		lg++;
	for (int i = 0, j = 0; i < n; i++) {
		if (i < j) {
			float t = re[i]; re[i] = re[j]; re[j] = t;
			t = im[i]; im[i] = im[j]; im[j] = t;
		}
		int m = n >> 1;
		while (m >= 1 && (j & m)) {
			j ^= m;
			m >>= 1;
		}
		j |= m;
	}
	for (int len = 2; len <= n; len <<= 1) {
		int h = len >> 1;
		step = NMAX / len;
		for (int i = 0; i < n; i += len)
			for (int k = 0; k < h; k++) {
				float wr = tw[2 * k * step], wi = tw[2 * k * step + 1];
				float xr = re[i + k + h] * wr - im[i + k + h] * wi, xi = re[i + k + h] * wi + im[i + k + h] * wr;
				re[i + k + h] = re[i + k] - xr;
				im[i + k + h] = im[i + k] - xi;
				re[i + k] += xr;
				im[i + k] += xi;
			}
	}
}

/* ---------------------------------------------------------------- scan */
static float acc[256];
static int nwin;

void rfs_scan_reset(void)
{
	init();
	for (int i = 0; i < 256; i++)
		acc[i] = 0;
	nwin = 0;
}

void rfs_scan_add(const s16 *iq, u32 n)
{
	for (u32 o = 0; o + 256 <= n; o += 256) {
		for (int i = 0; i < 256; i++) {
			re[i] = iq[2 * (o + i)] * hann256[i];
			im[i] = iq[2 * (o + i) + 1] * hann256[i];
		}
		fft(256);
		for (int i = 0; i < 256; i++)
			acc[i] += re[i] * re[i] + im[i] * im[i];
		nwin++;
	}
}

static s16 db10(float p)
{
	float d;
	if (p <= 1e-30f)
		return -1000;
	d = 100.0f * fm_log10f(p);
	if (d < -1000.0f)
		d = -1000.0f;
	if (d > 1000.0f)
		d = 1000.0f;
	return (s16)(d < 0 ? d - 0.5f : d + 0.5f);
}

void rfs_scan_result(u32 fo_hz, s16 *level_db10, s16 *snr_db10)
{
	float bw = (float)fo_hz / 256.0f, pin = 0, nmin = 1e30f, w2 = 0;
	int nin = 0;

	for (int i = 0; i < 256; i++)
		w2 += hann256[i] * hann256[i];
	if (!nwin) {
		*level_db10 = *snr_db10 = -1000;
		return;
	}
	for (int k = -128; k < 128; k++) {
		float f = (float)k * bw;
		if (f >= -80000.0f && f <= 80000.0f) {
			pin += acc[k & 255];
			nin++;
		}
	}
	for (int s = -1; s <= 1; s += 2)
		for (int b = 0; b < 4; b++) {     /* 250…300, 300…350, 350…400, 400…450 kHz */
			float lo = 250000.0f + 50000.0f * (float)b, hi = lo + 50000.0f, sum = 0;
			int n = 0;
			for (int k = -128; k < 128; k++) {
				float f = (float)(s * k) * bw;
				if (f >= lo && f < hi) {
					sum += acc[k & 255];
					n++;
				}
			}
			if (n && sum / (float)n < nmin)
				nmin = sum / (float)n;
		}
	/* signal power: Σ|X|² / (N·Σw²) per window; full scale — 32768² */
	*level_db10 = db10(pin / (256.0f * w2 * (float)nwin) / (32768.0f * 32768.0f));
	{
		float nn = nmin * (float)nin, r = nn > 0 ? pin / nn - 1.0f : 1e6f;
		*snr_db10 = r <= 1e-3f ? -300 : db10(r);
	}
}

/* ---------------------------------------------------------------- raw CH2 snapshot */
static u16 hist[512];
static float pwr[2048], lin[2048], acc2[2048];
static u32 clips, nacc, mean16, acpk;
/* V5b analysis: the same per CH2 lane (sample n — lane n mod 4): rare receive glitches (0/255 at the 127 ↔ 128 transition) sit on single lanes,
 * a real input overload is visible on all four — its measure: the smallest per-lane count of 0/255 and the smallest per-lane peak */
static u32 lclips[4], lpk[4];
u32 rfs_raw_lane_clips(u32 k) { return lclips[k & 3]; }
u32 rfs_raw_lane_pk(u32 k) { return lpk[k & 3]; }
u32 rfs_raw_clips_min(void) { u32 m = lclips[0]; for (int k = 1; k < 4; k++) if (lclips[k] < m) m = lclips[k]; return m; }
u32 rfs_raw_acpk_min(void) { u32 m = lpk[0]; for (int k = 1; k < 4; k++) if (lpk[k] < m) m = lpk[k]; return m; }
u32 rfs_raw_clips(void) { return clips; }
u32 rfs_raw_mean16(void) { return mean16; }   /* mean snapshot code ×16 (128·16 = mid-scale) — CH2 centring */
u32 rfs_raw_acpk(void) { return acpk; }       /* peak of the AC part: |code − mean of its lane (n mod 8)|, codes */
const float *rfs_raw_power(void) { return pwr; }

void rfs_raw(const u8 *raw, u32 n, s16 *out, s16 *noise_db10, u8 *peak_pct)
{
	float ref, pnorm, lm[8];
	u32 pk = 0, half, cnt, ls[8] = { 0 }, ln[8] = { 0 }, all = 0;
	int m = NMAX;

	init();
	if (n < NMAX)
		m = 1024;                        /* cannot happen: a type-5 frame = 6 128 */
	/* V2: mean of each lane (position n mod 8: ADC lane offsets give spurs at fs_ch/8·k) — subtracted before the FFT (no spurs on DIAG);
	 * overload — by the AC part (peak around the mean of its lane) and by real 0/255, not by the offset */
	for (u32 i = 0; i < n; i++) {
		ls[i & 7] += raw[i];
		ln[i & 7]++;
		all += raw[i];
	}
	for (int k = 0; k < 8; k++)
		lm[k] = ln[k] ? (float)ls[k] / (float)ln[k] : 128.0f;
	mean16 = n ? (all * 16u + n / 2u) / n : 128u * 16u;
	for (int k = 0; k < 4; k++)
		lclips[k] = lpk[k] = 0;
	for (u32 i = 0; i < n; i++) {
		u32 c = (u32)(lm[i & 7] + 0.5f), d = raw[i] >= c ? raw[i] - c : c - raw[i];
		if (d > pk)
			pk = d;
		if (d > lpk[i & 3])
			lpk[i & 3] = d;
	}
	acpk = pk;
	clips = 0;
	for (u32 i = 0; i < n; i++)
		if (raw[i] == 0 || raw[i] == 255) {
			clips++;
			lclips[i & 3]++;
		}
	pk = rfs_raw_acpk_min();             /* "ADC peak" display: by a lane without glitches (a receive glitch of one lane is not an overload) */
	*peak_pct = (u8)(pk >= 128 ? 100 : pk * 100u / 128u);
	for (int i = 0; i < m; i++) {
		re[i] = ((float)raw[i] - lm[i & 7]) * hann4k[i * (NMAX / m)];
		im[i] = 0;
	}
	fft(m);
	ref = 128.0f * (float)m / 4.0f;      /* sine ±128 codes, Hann: |X| = A·N/4 */
	{
		float w2 = 0;
		for (int i = 0; i < m; i++)
			w2 += hann4k[i * (NMAX / m)] * hann4k[i * (NMAX / m)];
		pnorm = 2.0f / ((float)m * w2) / 8192.0f;  /* power of a real signal: 2Σ|X|²/(N·Σw²); 0 dBFS = 128²/2 */
	}
	ref *= ref;
	for (int i = 0; i < 512; i++)
		hist[i] = 0;
	for (int k = 0; k < 2048; k++) {
		int kk = k * m / NMAX;
		float p = re[kk] * re[kk] + im[kk] * im[kk];
		s16 d = db10(p / ref);
		lin[k] = p / ref;                              /* for the power average (DIAG) */
		pwr[k] = p * pnorm;                            /* share of 8 192 codes² (full-scale sine): sum over a band = power */
		out[k] = d;
		{
			int h = (d + 1000) / 5;      /* 0.5 dB per cell, −100…+0 dBFS (and above — into the last one) */
			hist[h < 0 ? 0 : h > 511 ? 511 : h]++;
		}
	}
	half = 1024;
	cnt = 0;
	for (int h = 0; h < 512; h++) {
		cnt += hist[h];
		if (cnt >= half) {
			*noise_db10 = (s16)(h * 5 - 1000);
			break;
		}
	}
}

/* ---------------------------------------------------------------- power average of N snapshots (DIAG, V1 item 4) */
static s16 median_db10(const s16 *d)
{
	u32 cnt = 0;
	for (int i = 0; i < 512; i++)
		hist[i] = 0;
	for (int k = 0; k < 2048; k++) {
		int h = (d[k] + 1000) / 5;
		hist[h < 0 ? 0 : h > 511 ? 511 : h]++;
	}
	for (int h = 0; h < 512; h++) {
		cnt += hist[h];
		if (cnt >= 1024)
			return (s16)(h * 5 - 1000);
	}
	return -1000;
}

void rfs_avg_reset(void)
{
	for (int k = 0; k < 2048; k++)
		acc2[k] = 0;
	nacc = 0;
}

int rfs_avg_add(u32 n, s16 *out, s16 *noise_db10)
{
	for (int k = 0; k < 2048; k++)
		acc2[k] += lin[k];
	if (++nacc < n)
		return 0;
	for (int k = 0; k < 2048; k++)
		out[k] = db10(acc2[k] / (float)nacc);
	*noise_db10 = median_db10(out);
	rfs_avg_reset();
	return 1;
}
