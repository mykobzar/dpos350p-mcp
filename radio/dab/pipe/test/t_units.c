/* R4-e, PC: checks of the dp_iq block (IQ resampling → 2.048 MS/s) and the dp_aud block (audio → 48 kHz, DAC codes). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dp_iq.h"
#include "dp_aud.h"

static dp_rs_t rs;
static dp_aud_t au;
static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("  ERROR: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* tone f (Hz) at input rate Fo, amplitude A → output 2.048: tone amplitude and residual (everything except the tone) */
static void tone_iq(double fin, double f, double amp, double ppm, double *g_db, double *snr_db, double *fout_meas)
{
	static int16_t in[2 * DP_NSMP], out[2 * DP_RS_OUT_MAX];
	static double yr[400000], yi[400000];
	long m = 0, k = 0;
	dp_rs_reset(&rs);
	dp_rs_set_ppm(&rs, ppm);
	while (m < 300000) {
		for (int j = 0; j < (int)DP_NSMP; j++, k++) {
			double ph = 2 * M_PI * f * k / fin;
			in[2 * j] = (int16_t)lround(amp * cos(ph));
			in[2 * j + 1] = (int16_t)lround(amp * sin(ph));
		}
		int n = dp_rs_run(&rs, in, DP_NSMP, out, 0xFFFFFFFFu, 0);
		for (int j = 0; j < n && m < 400000; j++, m++) {
			yr[m] = out[2 * j];
			yi[m] = out[2 * j + 1];
		}
	}
	/* output frequency: f on the 2.048 MHz scale × (1 + ppm) — no LSQ phase estimate needed: projection onto the known frequency */
	double fo = f * (1 + ppm * 1e-6) * 2048000.0 / 2048000.0, re = 0, im = 0, e = 0;
	long a = 2000, b = m;
	for (long i = a; i < b; i++) {
		double ph = -2 * M_PI * fo * i / 2048000.0;
		re += yr[i] * cos(ph) - yi[i] * sin(ph);
		im += yr[i] * sin(ph) + yi[i] * cos(ph);
	}
	re /= (b - a); im /= (b - a);
	for (long i = a; i < b; i++) {
		double ph = 2 * M_PI * fo * i / 2048000.0;
		double dr = yr[i] - (re * cos(ph) - im * sin(ph)), di = yi[i] - (re * sin(ph) + im * cos(ph));
		e += dr * dr + di * di;
	}
	double A = sqrt(re * re + im * im);
	*g_db = 20 * log10(A / amp + 1e-30);
	*snr_db = 10 * log10(A * A / (e / (b - a)) + 1e-30);
	if (fout_meas) *fout_meas = fo;
}

/* total output power for an out-of-band tone: rejection = input / output */
static double reject_db(double fin, double f, double amp)
{
	static int16_t in[2 * DP_NSMP], out[2 * DP_RS_OUT_MAX];
	double p = 0;
	long m = 0, k = 0;
	dp_rs_reset(&rs);
	dp_rs_set_ppm(&rs, 0);
	while (m < 200000) {
		for (int j = 0; j < (int)DP_NSMP; j++, k++) {
			double ph = 2 * M_PI * f * k / fin;
			in[2 * j] = (int16_t)lround(amp * cos(ph));
			in[2 * j + 1] = (int16_t)lround(amp * sin(ph));
		}
		int n = dp_rs_run(&rs, in, DP_NSMP, out, 0xFFFFFFFFu, 0);
		for (int j = 0; j < n; j++, m++)
			if (m > 2000) p += (double)out[2 * j] * out[2 * j] + (double)out[2 * j + 1] * out[2 * j + 1];
	}
	p /= (m - 2001);
	return 10 * log10(amp * amp / (p + 1e-30));
}

static void t_iq(uint32_t fs, int r2)
{
	double fin = fs / (16.0 * r2);
	dp_rs_init(&rs, fs, r2);
	printf("dp_iq: fs %.3f MS/s, R2 %d → Fo %.4f MS/s, step %.9f (32.32 %llu)\n", fs / 1e6, r2, fin / 1e6,
	       (double)rs.step0 / 4294967296.0, (unsigned long long)rs.step0);
	double g, snr, gmin = 0, gmax = -99, smin = 999;
	for (double f = -768e3; f <= 768e3; f += 64e3) {
		tone_iq(fin, f, 8000, 0, &g, &snr, 0);
		if (g < gmin) gmin = g;
		if (g > gmax) gmax = g;
		if (snr < smin) smin = snr;
	}
	printf("  band ±768 kHz (25 tones): gain %+.3f…%+.3f dB, worst tone SNR %.1f dB\n", gmin, gmax, smin);
	CHECK(gmin > -1.0 && gmax < 0.3, "passband ripple");
	CHECK(smin > 50, "in-band tone SNR");
	tone_iq(fin, 500e3, 8000, 50, &g, &snr, 0);
	printf("  500 kHz tone with +50 ppm correction: %+.3f dB, SNR %.1f dB (output frequency ×(1+50e-6))\n", g, snr);
	CHECK(snr > 50, "ppm");
	/* what lands in the ±768 kHz band after 2.048: input frequencies 1.28…Fo/2 (their image 2.048 − f) */
	double wmin = 999, wf = 0;
	for (double f = 1.28e6; f < fin / 2; f += 40e3) {
		double r = reject_db(fin, f, 8000);
		if (r < wmin) { wmin = r; wf = f; }
		r = reject_db(fin, -f, 8000);
		if (r < wmin) { wmin = r; wf = -f; }
	}
	printf("  rejection 1.28 MHz…Fo/2 (images into the DAB band): at least %.1f dB (worst at %+.0f kHz)\n", wmin, wf / 1e3);
	CHECK(wmin > 40, "image rejection");
	double r1 = reject_db(fin, 1.0e6, 8000);
	printf("  at 1.0 MHz (transition, image outside the DAB band): %.1f dB\n", r1);
}

static void t_aud(void)
{
	static int16_t pcm[2 * 2048], got[DP_AUD_RING];
	int fails0 = fails;
	/* 48 → 48 kHz, ppm 0: identity (mono = (L+R)/2 rounded away from zero), delay 12 samples */
	dp_aud_init(&au);
	dp_aud_rate(&au, 48000);
	srand(1);
	static int16_t ref[48000];
	int nr = 0, ng = 0;
	for (int b = 0; b < 20; b++) {
		for (int i = 0; i < 1920; i++) {
			pcm[2 * i] = (int16_t)(rand() % 65536 - 32768);
			pcm[2 * i + 1] = (int16_t)(rand() % 65536 - 32768);
			float y = 0.5f * (float)(pcm[2 * i] + pcm[2 * i + 1]);
			if (nr < 48000) ref[nr++] = (int16_t)(int32_t)(y < 0 ? y - 0.5f : y + 0.5f);
		}
		dp_aud_put(&au, pcm, 1920, 2);
		ng += dp_aud_read(&au, got + 0, 0);
	}
	int n = (int)dp_aud_avail(&au), bad = 0;
	if (n > (int)DP_AUD_RING) n = (int)DP_AUD_RING;
	(void)ng;
	/* ring 8192 has overflowed: compare the last n */
	uint32_t total = au.produced;
	n = dp_aud_read(&au, got, n);
	for (int i = 0; i < n; i++) {
		long j = (long)(total - (uint32_t)n) + i - 12;
		if (j >= 0 && j < nr && got[i] != ref[j]) bad++;
	}
	printf("dp_aud: 48→48 kHz, ppm 0: output %u (ring pushed out %u), mismatches with (L+R)/2: %d of %d\n", total,
	       au.overflow, bad, n);
	CHECK(bad == 0 && total == 20 * 1920, "48 kHz identity");
	/* tones: 32 → 48 kHz and 48 → 48 with ±500 ppm */
	struct { uint32_t rate; float ppm; double f; } tc[] = { {32000, 0, 1000}, {32000, 0, 12000}, {48000, 500, 1000},
		{48000, -500, 15000}, {24000, 0, 9000}, {16000, 0, 5000} };
	for (unsigned c = 0; c < sizeof tc / sizeof tc[0]; c++) {
		dp_aud_init(&au);
		dp_aud_rate(&au, tc[c].rate);
		dp_aud_ppm(&au, tc[c].ppm);
		static float y[60000];
		int m = 0;
		long k = 0;
		while (m < 50000) {
			for (int i = 0; i < 960; i++, k++)
				pcm[i] = (int16_t)lround(16000 * sin(2 * M_PI * tc[c].f * k / tc[c].rate));
			dp_aud_put(&au, pcm, 960, 1);
			int r = dp_aud_read(&au, got, 8192);
			for (int i = 0; i < r && m < 60000; i++) y[m++] = got[i];
		}
		/* estimate: output frequency f·(1 − ppm), LSQ projection (sin/cos + constant phase) */
		double fo = tc[c].f / (1 + tc[c].ppm * 1e-6), sc = 0, ss = 0, e = 0;
		int a = 1000, b = m;
		for (int i = a; i < b; i++) {
			sc += y[i] * cos(2 * M_PI * fo * i / 48000);
			ss += y[i] * sin(2 * M_PI * fo * i / 48000);
		}
		sc *= 2.0 / (b - a); ss *= 2.0 / (b - a);
		for (int i = a; i < b; i++) {
			double d = y[i] - sc * cos(2 * M_PI * fo * i / 48000) - ss * sin(2 * M_PI * fo * i / 48000);
			e += d * d;
		}
		double A = sqrt(sc * sc + ss * ss), snr = 10 * log10(A * A / 2 / (e / (b - a)));
		double rate_meas = (double)au.produced / ((double)k / tc[c].rate);
		printf("  %5u Hz → 48 kHz, %+5.0f ppm, tone %5.0f Hz: amplitude %.4f, SNR %.1f dB, outputs/s %.2f\n", tc[c].rate,
		       tc[c].ppm, tc[c].f, A / 16000, snr, rate_meas);
		CHECK(snr > 60 && fabs(A / 16000 - 1) < 0.05, "audio tone");
	}
	/* DAC codes: window, volume, ramp */
	dp_ramp_t rp = { 0 };
	int16_t v[4800], x[4800];
	for (int i = 0; i < 4800; i++) x[i] = i % 2 ? 32767 : -32768;
	int clip = dp_dac_map(x, v, 4800, 100, &rp, +1, 2400);
	int vmin = 99999, vmax = -99999;
	for (int i = 0; i < 4800; i++) { if (v[i] < vmin) vmin = v[i]; if (v[i] > vmax) vmax = v[i]; }
	printf("dp_dac_map: full scale, 100 %%, ramp 50 ms: v %d…%d (codes 0x%04X…0x%04X), clipped %d, g = %d; "
	       "first |v|: %d %d %d\n", vmin, vmax, dp_dac_code((int16_t)vmin), dp_dac_code((int16_t)vmax), clip, rp.g,
	       v[0], v[1], v[2]);
	CHECK(vmin >= -3000 && vmax <= 3000 && rp.g == 32768 && abs(v[0]) < 5, "DAC window");
	dp_dac_map(x, v, 960, 10, &rp, -1, 960);
	printf("  ramp-down 20 ms at 10 %%: last %d, g = %d\n", v[959], rp.g);
	CHECK(rp.g == 0 && v[959] == 0, "ramp-down");
	if (fails == fails0) printf("  dp_aud OK\n");
}

int main(void)
{
	uint32_t fsl[] = { 800000000u, 833000000u, 848000000u, 854000000u, 855000000u, 925000000u, 926000000u, 950000000u };
	for (unsigned i = 0; i < sizeof fsl / sizeof fsl[0]; i++) {
		int r2 = dp_r2_for_fs(fsl[i]);
		printf("fs %u → R2 %d, S %d\n", fsl[i] / 1000000u, r2, dp_s_for_r2(r2));
		t_iq(fsl[i], r2);
	}
	t_aud();
	printf(fails ? "RESULT: errors %d\n" : "RESULT: OK\n", fails);
	return fails != 0;
}
