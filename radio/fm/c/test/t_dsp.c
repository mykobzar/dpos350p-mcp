/* R4-v. Filter computation at start-up = the model's scipy (channel firwin2, MPX noise firwin, RDS matched filter, C/N constants);
   frequency response of the half-band ÷2 input stages and of the 48 kHz resampler — with tones through the blocks themselves (int16). */
#include "tutil.h"
#include "fm_math.h"
#include "fm_front.h"
#include "fm_meas.h"
#include "fm_rdsdem.h"
#include "fm_audio.h"

static double cmp(const char *what, double fs, const double *ref, int n, const double *got)
{
	double e = 0, m = 0;
	for (int i = 0; i < n; i++) {
		e = fmax(e, fabs(ref[i] - got[i]));
		m = fmax(m, fabs(ref[i]));
	}
	printf("  %-7s fs %8.0f  %3d taps  max deviation %.2e (rel. %.1e)\n", what, fs, n, e, e / m);
	return e / m;
}

static fm_front_t fe;
static fm_meas_t me;
static fm_rdsdem_t rd;
static fm_rds_t rds;
static fm_resamp_t rs;

/* tone f through the resampler fs → 48k: amplitude at the output / at the input, dB */
static double rs_gain(double fs, double f)
{
	if (fm_resamp_init(&rs, fs, 48000)) {
		CHECK(0, "fm_resamp_init(%.0f)", fs);
		return 0;
	}
	int n = (int)(fs * 0.5);
	int16_t in[FM_FRAME], o[FM_FRAME];
	float *y = malloc(sizeof(float) * 48000);
	int ny = 0;
	for (int k = 0; k < n; k += FM_FRAME) {
		for (int i = 0; i < FM_FRAME; i++) in[i] = (int16_t)lrint(10000 * sin(2 * M_PI * f * (k + i) / fs));
		int16_t *const pi[2] = {in, in}, *const po[2] = {o, o};
		int m = fm_resamp_run(&rs, 1, pi, FM_FRAME, po);
		for (int i = 0; i < m && ny < 48000; i++) y[ny++] = o[i];
	}
	/* amplitude at frequency f (or its mirror if f > 24k — alias) */
	double fa = fmod(f, 48000);
	if (fa > 24000) fa = 48000 - fa;
	double a = tone_amp(y, ny, 48000, fa, 0.1);
	free(y);
	return 20 * log10(a / 10000 + 1e-12);
}

/* tone f (complex) through B0 fs_in → fs: dB */
static double hb_gain(double fs_in, int nhb, double f)
{
	fm_front_init(&fe, fs_in, nhb, 31, 0);
	int n = (int)(fs_in * 0.05);
	static int16_t x[2 * FM_IN_BLK], y[2 * FM_IN_BLK];
	double p = 0;
	int m = 0, tot = 0;
	for (int k = 0; k < n; k += FM_IN_BLK) {
		for (int i = 0; i < FM_IN_BLK; i++) {
			double w = 2 * M_PI * f * (k + i) / fs_in;
			x[2 * i] = (int16_t)lrint(10000 * cos(w));
			x[2 * i + 1] = (int16_t)lrint(10000 * sin(w));
		}
		int ny = fm_front_decim(&fe, x, FM_IN_BLK, y);
		for (int i = 0; i < ny; i++, tot++)
			if (tot > 200) { p += (double)y[2 * i] * y[2 * i] + (double)y[2 * i + 1] * y[2 * i + 1]; m++; }
	}
	return 10 * log10(p / m / 1e8 + 1e-15);
}

int main(void)
{
	long len;
	char *txt = readall(REF "/taps.txt", &len);
	double ref[4096], got[4096];
	fm_dsp_init();
	for (char *p = txt; *p;) {
		char kind[16];
		double fs;
		int off;
		sscanf(p, "%15s %lf%n", kind, &fs, &off);
		char *e = strchr(p, '\n');
		*e = 0;
		char *q = p + off;
		int n = 0;
		while (*q) { char *z; double v = strtod(q, &z); if (z == q) break; ref[n++] = v; q = z; }
		p = e + 1;
		if (!strcmp(kind, "ch") || !strcmp(kind, "chcic5")) {
			fm_front_init(&fe, fs, 0, 31, kind[2] ? 5 : 0);
			CHECK(cmp(kind, fs, ref, n, fe.h_ch) < 1e-9 && n == fe.nch, "channel FIR");
		} else if (!strcmp(kind, "bp") || !strcmp(kind, "lp")) {
			double f2 = fmin(85e3, 0.30 * fs);
			if (kind[0] == 'b') fm_firwin(got, 63, f2 - 20e3, f2, fs, 6.0);
			else fm_firwin(got, 15, 0, fmin(70e3, 0.45 * fs), fs, -1);
			CHECK(cmp(kind, fs, ref, n, got) < 1e-9, "%s", kind);
		} else if (!strcmp(kind, "K")) {
			fm_front_init(&fe, fs, 0, 31, 0);
			fm_meas_init(&me, fs, fe.h_ch, fe.nch, 50e-6);
			double r[4] = {ref[0], ref[1], ref[2], ref[3]}, g[4] = {me.Kbp, me.Km, me.Ks, me.bn};
			for (int i = 0; i < 4; i++) {
				double db = 10 * log10(g[i] / r[i]);
				CHECK(fabs(db) < 0.01, "constant %d: %.6g vs %.6g (%.4f dB)", i, g[i], r[i], db);
			}
			printf("  K       fs %8.0f  Kbp/Km/Ks/Bn = model ±%.4f dB\n", fs,
			       fmax(fmax(fabs(10 * log10(g[0] / r[0])), fabs(10 * log10(g[1] / r[1]))), fmax(fabs(10 * log10(g[2] / r[2])), fabs(10 * log10(g[3] / r[3])))));
		} else if (!strcmp(kind, "mf")) {
			fm_rdsdem_init(&rd, 300e3, &rds);
			for (int i = 0; i < rd.nmf; i++) got[i] = rd.mf[i];
			CHECK(rd.nmf == n && cmp(kind, rd.fs_r, ref, n, got) < 1e-6, "matched filter: %d taps vs %d", rd.nmf, n);
		} else if (!strcmp(kind, "r1")) {
			for (int i = 0; i < rd.n1; i++) got[i] = rd.h1[i] / 32768.0;
			CHECK(rd.n1 == n && cmp(kind, fs, ref, n, got) < 1e-3, "FIR R1 Q15");
		}
	}
	/* 48 kHz resampler: frequency response */
	double fss[] = {250e3, 260416.67, 300e3, 325520.8, 333333.33, 400e3, 500e3};
	for (int k = 0; k < 7; k++) {
		double g1 = rs_gain(fss[k], 1000), g15 = rs_gain(fss[k], 15000), g19 = rs_gain(fss[k], 19000);
		double g38 = rs_gain(fss[k], 38000 + 1000), g57 = rs_gain(fss[k], 57000 + 1000);
		fm_resamp_init(&rs, fss[k], 48000);
		printf("  resampler %6.1fk→48k: ÷2×%d + %3d taps/phase; 1 kHz %+.3f, 15 kHz %+.3f, 19 kHz %.1f, 39 kHz %.1f, 58 kHz %.1f dB; delay %.3f ms\n",
		       fss[k] / 1e3, rs.nhb, rs.L, g1, g15, g19, g38, g57, fm_resamp_delay(&rs) * 1e3);
		CHECK(fabs(g1) < 0.02 && fabs(g15) < 0.05, "passband");
		CHECK(g19 < -59 && g38 < -59 && g57 < -59, "rejection");
	}
	/* input: ÷2, ÷4 of the DDC rate */
	struct { double fs; int nhb; } in[] = {{600e3, 1}, {1e6, 2}, {1041666.7, 2}, {1302083.3, 2}};
	for (int k = 0; k < 4; k++) {
		double fs = in[k].fs / (1 << in[k].nhb), pass = fmin(0.4 * fs, 110e3);
		double g0 = hb_gain(in[k].fs, in[k].nhb, 10e3), gp = hb_gain(in[k].fs, in[k].nhb, pass);
		double ga = hb_gain(in[k].fs, in[k].nhb, fs - pass + 1e3), g200 = hb_gain(in[k].fs, in[k].nhb, 200e3);
		printf("  input %7.1fk ÷%d → %5.1fk: taps %d/%d; 10 kHz %+.3f, %3.0f kHz %+.3f, fold-back from %3.0f kHz %.1f, neighbour 200 kHz %.1f dB\n",
		       in[k].fs / 1e3, 1 << in[k].nhb, fs / 1e3, fe.hb_n[0], in[k].nhb > 1 ? fe.hb_n[1] : 0, g0, pass / 1e3, gp,
		       (fs - pass) / 1e3, ga, g200);
		CHECK(fabs(g0) < 0.02 && fabs(gp) < 0.1 && ga < -65, "half-band");
	}
	/* DAC codes: 1.0 (8192) at vol 256 → +3000; window 0x2000 ± 3000 */
	{
		int16_t a[5] = {0, 8192, -8192, 4096, 32767};
		uint16_t dac[5];
		fm_dac_map(a, 5, 256, dac);
		CHECK(dac[0] == 0x2000 && dac[1] == 0x2000 + 3000 && dac[2] == 0x2000 - 3000 && dac[3] == 0x2000 + 1500 && dac[4] == 0x2000 + 3000,
		      "DAC %u %u %u %u %u", dac[0], dac[1], dac[2], dac[3], dac[4]);
		fm_dac_map(a, 5, 64, dac);
		CHECK(dac[1] == 0x2000 + 750, "volume 1/4: %u", dac[1]);
		printf("  DAC: 0 → 0x%04X, +1.0 → 0x%04X, −1.0 → 0x%04X, saturation 0x%04X (vol 256)\n", 0x2000, 0x2000 + 3000, 0x2000 - 3000, 0x2000 + 3000);
	}
	/* resampler rate trim: +100 ppm → 100 ppm more outputs */
	{
		long cnt[2] = {0, 0};
		int16_t in[FM_FRAME], o[FM_FRAME];
		for (int i = 0; i < FM_FRAME; i++) in[i] = 0;
		for (int k = 0; k < 2; k++) {
			fm_resamp_init(&rs, 325520.8, 48000);
			if (k) fm_resamp_ppm(&rs, 100);
			int16_t *const pi[2] = {in, in}, *const po[2] = {o, o};
			for (int f = 0; f < 2000; f++) cnt[k] += fm_resamp_run(&rs, 1, pi, FM_FRAME, po);
		}
		double ppm = (cnt[1] - cnt[0]) * 1e6 / cnt[0];
		printf("  resampler: %ld outputs, with +100 ppm trim: %+.1f ppm\n", cnt[0], ppm);
		CHECK(fabs(ppm - 100) < 5, "ppm %.1f", ppm);
	}
	/* V3: weak signal (|x| a few codes, as CH2 on the coarse range) — C/N M2M4 must not hit a ceiling (it was 121.7 dB):
	 * Gaussian noise → about 0 (−∞…+3 dB), carrier with 10 dB noise → ≈ 10 dB, the same for amplitudes 3 and 3000 */
	{
		fm_front_init(&fe, 300e3, 0, 31, 0);
		double cn[2][2];
		for (int a = 0; a < 2; a++)
			for (int c = 0; c < 2; c++) {
				fm_meas_init(&me, 300e3, fe.h_ch, fe.nch, 50e-6);
				double amp = a ? 3000 : 3, car = c ? amp * sqrt(10.0) : 0;
				int16_t x[2 * 2048];
				unsigned r = 12345;
				for (int f = 0; f < 200; f++) {
					for (int i = 0; i < 2048; i++) {
						double g[2];
						for (int j = 0; j < 2; j++) {     /* sum of 12 uniform — nearly Gaussian, σ = 1 */
							double v = -6;
							for (int k = 0; k < 12; k++) { r = r * 1103515245u + 12345u; v += (r >> 8 & 0xffff) / 65536.0; }
							g[j] = v * amp / sqrt(2.0);
						}
						x[2 * i] = (int16_t)lrint(car + g[0]);
						x[2 * i + 1] = (int16_t)lrint(g[1]);
					}
					fm_meas_env(&me, x, 2048);
				}
				cn[a][c] = 10 * log10(fm_meas_snr_ch(&me) + 1e-30);
			}
		printf("  M2M4 channel SNR: noise %.1f / %.1f dB, carrier+noise 10 dB: %.1f / %.1f dB (amplitude 3 / 3000)\n", cn[0][0], cn[1][0], cn[0][1], cn[1][1]);
		CHECK(cn[0][0] < 6 && cn[1][0] < 6, "noise gives SNR %.1f / %.1f", cn[0][0], cn[1][0]);
		CHECK(fabs(cn[0][1] - 10) < 2.5 && fabs(cn[1][1] - 10) < 1, "carrier 10 dB: %.1f / %.1f", cn[0][1], cn[1][1]);
	}
	return t_done("t_dsp");
}
