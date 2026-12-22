/* R4-v. PC only: runs a PlutoSDR recording (cs16, 1 MS/s, station at +250 kHz) through fm_rx.
   Emulation of the FPGA DDC output: shift −250 kHz (×(−j)^n, exact), ×16 (±2048 → int16), then
     --R 1 (default): 1 MS/s stream as from the DDC (R2 = 50 at fs_ch 400 MS/s) → fm_rx itself ÷4 (half-band) → 250k;
     --R 3 / --R 4: FIR (firwin(32R+1, 0.5·fs/R, Kaiser 8), as real.py) and ÷R here → 333.3k / 250k, fm_rx without ÷2.
   Prints: progress per second, final fields, measurements, time per block; audio → mono WAV 48 kHz (scratchpad).
   fm_host [--R n] [--wav file] [--check bob|stereo] [--stereo] recording.cs16 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include "fm_rx.h"

uint64_t fm_prof_now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000000u + t.tv_nsec;
}

static fm_rx_t rx;

/* load estimate per block (1 op = MAC / add / multiply / table lookup), as the model's rx.cost_table() */
static void cost(double fs_in, int nhb)
{
	fm_rx_cfg_t c;
	fm_rx_default(&c, fs_in, nhb);
	if (fm_rx_init(&rx, &c)) { printf("fs out of range\n"); return; }
	const double fs = rx.fs, fa = 48000, fr = rx.rd.fs_r;
	double b0 = 0;
	for (int k = 0; k < rx.fe.nhb; k++) b0 += 2 * (2 * ((rx.fe.hb_n[k] + 1) / 4) + 1) * fs_in / (2 << k);
	double b9 = 0;
	for (int k = 0; k < rx.rs.nhb; k++) b9 += (2 * ((rx.rs.hb_n[k] + 1) / 4) + 1) * fs / (2 << k);
	b9 += rx.rs.L * fa;
	struct { const char *nm; double ops; int neon; double st; } t[] = {
		{"B0 ÷2 half-band (complex)", b0, 1, 0},
		{"B1 AFC mixer", 6 * fs, 1, 0},
		{"B2 channel FIR (complex)", 2.0 * rx.fe.nch * fs, 1, 0},
		{"B3 envelope, M2M4 (+ vsqrt)", 7 * fs, 0, 0},
		{"B4 detector (atan polynomial, float)", 20 * fs, 0, 0},
		{"B5+M AFC, MPX noise (FIR 63, every 8th), peak (FIR 15)", (2 + 63.0 / 8 + 15 + 4) * fs, 1, 0},
		{"B6 pilot PLL", 5 * fs + 40 * fs / 64, 0, 0},
		{"R1 shift 57k + CIC³ ÷4 + FIR ÷D2", 10 * fs + 6 * fs / 4 + 2.0 * rx.rd.n1 * fr, 1, 0},
		{"R2 matched filter + clock/phase (float)", 2.0 * rx.rd.nmf * fr + 300 * FM_RDS_RATE, 0, 0},
		{"R3 syndromes/groups", 60 * FM_RDS_RATE, 0, 0},
		{"B7 stereo S (stereo only)", 0, 0, 3 * fs},
		{"B8 de-emphasis", 2 * fs, 0, 2 * fs},
		{"B9 resampling → 48k (÷2… + polyphase)", b9, 1, b9},
		{"B10 matrix/blend/DC", 8 * fa, 0, 8 * fa},
	};
	int n = sizeof t / sizeof t[0];
	double tot = 0, tots = 0, cyc_s = 0, cyc_n = 0;
	printf("load: input %.1f kS/s ÷%d → fs %.1f kS/s; channel FIR %d, ÷2: %d/%d taps; R1: FIR %d ÷%d → %.2f kS/s, MF %d; resampler ÷2×%d + %d taps\n",
	       fs_in / 1e3, 1 << nhb, fs / 1e3, rx.fe.nch, rx.fe.hb_n[0], rx.fe.hb_n[1], rx.rd.n1, rx.rd.D2, fr / 1e3, rx.rd.nmf, rx.rs.nhb, rx.rs.L);
	printf("  %-52s %8s %8s\n", "block", "mono", "stereo");
	for (int i = 0; i < n; i++) {
		double st = t[i].ops + t[i].st;
		printf("  %-52s %8.2f %8.2f  Mop/s%s\n", t[i].nm, t[i].ops / 1e6, st / 1e6, t[i].neon ? "  int16, for NEON" : "");
		tot += t[i].ops;
		tots += st;
		cyc_s += 1.5 * t[i].ops;                         /* scalar A7: ≈ 1.5 cycles/op 🟡 */
		cyc_n += (t[i].neon ? 0.5 : 1.5) * t[i].ops;    /* NEON vmlal.s16: ≈ 2 MAC/cycle 🟡 */
	}
	printf("  %-52s %8.2f %8.2f  Mop/s\n", "total", tot / 1e6, tots / 1e6);
	printf("  A7 1152 MHz (mono) 🟡: scalar C ≈ %.0f M cycles/s (%.1f %%), with NEON FIR kernels ≈ %.0f (%.1f %%)\n", cyc_s / 1e6,
	       cyc_s / 1152e6 * 100, cyc_n / 1e6, cyc_n / 1152e6 * 100);
}

static void str(char *o, int cap, const uint8_t *c, int n, int ok) { if (ok) fm_rds_utf8(o, cap, c, n); else snprintf(o, cap, "—"); }

int main(int argc, char **argv)
{
	int R = 1, stereo = 0;
	const char *wav = NULL, *check = NULL, *path = NULL;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--R") && i + 1 < argc) R = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--wav") && i + 1 < argc) wav = argv[++i];
		else if (!strcmp(argv[i], "--check") && i + 1 < argc) check = argv[++i];
		else if (!strcmp(argv[i], "--stereo")) stereo = 1;
		else if (!strcmp(argv[i], "--cost") && i + 2 < argc) { cost(atof(argv[i + 1]), atoi(argv[i + 2])); return 0; }
		else path = argv[i];
	}
	if (!path) { fprintf(stderr, "fm_host [--R 1|3|4] [--wav out.wav] [--check bob|stereo] [--stereo] rec.cs16\n"); return 2; }
	FILE *f = fopen(path, "rb");
	if (!f) { perror(path); return 2; }
	fseek(f, 0, SEEK_END);
	long n = ftell(f) / 4;
	fseek(f, 0, SEEK_SET);
	int16_t *raw = malloc(n * 4);
	if (fread(raw, 4, n, f) != (size_t)n) return 2;
	fclose(f);
	double f_tune = 0;
	{   /* station frequency from the .json next to it */
		char jp[512];
		snprintf(jp, sizeof jp, "%.*s.json", (int)(strlen(path) - 5), path);
		FILE *j = fopen(jp, "r");
		if (j) {
			char b[4096];
			size_t k = fread(b, 1, sizeof b - 1, j);
			b[k] = 0;
			char *p = strstr(b, "\"f_signal_hz\":");
			if (p) f_tune = atof(p + 14);
			fclose(j);
		}
	}
	/* DDC: −250 kHz, ×16 */
	const double fs0 = 1e6;
	int16_t *iq;
	long m;
	if (R == 1) {
		iq = raw;
		for (long i = 0; i < n; i++) {
			int32_t xr = raw[2 * i] * 16, xi = raw[2 * i + 1] * 16, yr, yi;
			switch (i & 3) {
			case 0: yr = xr; yi = xi; break;
			case 1: yr = xi; yi = -xr; break;
			case 2: yr = -xr; yi = -xi; break;
			default: yr = -xi; yi = xr; break;
			}
			iq[2 * i] = (int16_t)(yr > 32767 ? 32767 : yr < -32768 ? -32768 : yr);
			iq[2 * i + 1] = (int16_t)(yi > 32767 ? 32767 : yi < -32768 ? -32768 : yi);
		}
		m = n;
	} else {
		int nt = 32 * R + 1;
		double *h = malloc(sizeof(double) * nt), fc = 0.5 * fs0 / R / (fs0 / 2), s = 0, i0b = 0;
		{   /* I0(8) */
			double q = 16, tt = 1;
			for (int k = 0; k < 60; k++) { i0b += tt; tt *= q / ((k + 1.0) * (k + 1.0)); }
		}
		for (int k = 0; k < nt; k++) {
			double mm = k - (nt - 1) / 2.0, r = 2.0 * k / (nt - 1) - 1, w = 0, q = 16 * (1 - r * r), tt = 1;
			for (int j = 0; j < 60; j++) { w += tt; tt *= q / ((j + 1.0) * (j + 1.0)); }
			h[k] = (mm == 0 ? fc : sin(M_PI * fc * mm) / (M_PI * mm)) * w / i0b;
			s += h[k];
		}
		m = n / R;
		iq = malloc(m * 4);
		for (long o = 0; o < m; o++) {
			double ar = 0, ai = 0;
			long c = o * R;
			for (int k = 0; k < nt; k++) {
				long i = c - k;
				if (i < 0) break;
				double xr = raw[2 * i], xi = raw[2 * i + 1], yr, yi;
				switch (i & 3) {
				case 0: yr = xr; yi = xi; break;
				case 1: yr = xi; yi = -xr; break;
				case 2: yr = -xr; yi = -xi; break;
				default: yr = -xi; yi = xr; break;
				}
				ar += h[k] / s * yr;
				ai += h[k] / s * yi;
			}
			ar = round(ar * 16);
			ai = round(ai * 16);
			iq[2 * o] = (int16_t)fmax(-32768, fmin(32767, ar));
			iq[2 * o + 1] = (int16_t)fmax(-32768, fmin(32767, ai));
		}
		free(h);
	}
	double fs_in = R == 1 ? fs0 : fs0 / R;
	fm_rx_cfg_t c;
	fm_rx_default(&c, fs_in, R == 1 ? 2 : 0);
	c.f_tune = f_tune;
	c.stereo_out = stereo;
	if (fm_rx_init(&rx, &c)) { fprintf(stderr, "fm_rx_init\n"); return 2; }
	printf("%s: %.2f s, input %.1f kS/s (%s), receiver fs %.1f kS/s, frame %d\n", path, n / fs0, fs_in / 1e3,
	       R == 1 ? "as from the DDC, ÷4 in C" : "÷R in the DDC emulation", rx.fs / 1e3, FM_FRAME);
	int nc = stereo ? 2 : 1;
	int16_t *aud = malloc(sizeof(int16_t) * nc * (m / 4 + 100000));
	long na = 0;
	const int CH = 1532;
	double t_ps = -1, t_st = -1, t_rt = -1, next = 1.0;
	uint64_t t0 = fm_prof_now();
	for (long i = 0; i < m; i += CH) {
		int k = m - i < CH ? (int)(m - i) : CH;
		fm_rx_feed(&rx, iq + 2 * i, k);
		na += fm_rx_audio(&rx, aud + nc * na, 1 << 20);
		double t = (i + k) / fs_in;
		if (t_ps < 0 && rx.rds.ps_ok) t_ps = t;
		if (t_rt < 0 && rx.rds.rt_ok) t_rt = t;
		if (t_st < 0 && rx.pll.locked) t_st = t;
		if (t >= next) {
			fm_status_t st;
			fm_rx_status(&rx, &st);
			char ps[32];
			str(ps, sizeof ps, rx.rds.ps, 8, rx.rds.ps_ok);
			printf("  %4.1f s  PI %04X  PS %-8s  sync %d  stereo %d  C/N %5.1f  offset %+7.1f Hz\n", t, rx.rds.pi < 0 ? 0 : (unsigned)rx.rds.pi, ps,
			       st.rds_sync, st.stereo, st.m.cn_m2m4_db, st.m.f_off_hz);
			next += 1.0;
		}
	}
	uint64_t t1 = fm_prof_now();
	fm_status_t st;
	fm_rx_status(&rx, &st);
	const fm_rds_t *d = &rx.rds;
	char ps[64], rt[256], a[128] = "—", ti[128] = "—";
	str(ps, sizeof ps, d->ps, 8, d->ps_ok);
	str(rt, sizeof rt, d->rt, d->rt_len, d->rt_ok);
	int la, lt;
	const uint8_t *pa = fm_rds_rtp(d, 4, &la), *pt = fm_rds_rtp(d, 1, &lt);
	if (pa) fm_rds_utf8(a, sizeof a, pa, la);
	if (pt) fm_rds_utf8(ti, sizeof ti, pt, lt);
	double nb = n / fs0 * FM_RDS_RATE / 26;
	printf("result: PI %04X  PS \"%s\" (%.1f s)  PTY %d  TP %d  TA %d  RT \"%s\" (%.1f s, A/B %d)\n", d->pi < 0 ? 0 : (unsigned)d->pi, ps, t_ps, d->pty, d->tp,
	       d->ta, rt, t_rt, d->rt_ab);
	printf("  RT+ ARTIST «%s», TITLE «%s»;  ODA:", a, ti);
	for (int g = 0; g < 16; g++) if (d->oda_aid[g]) printf(" %dA→%04X", g, d->oda_aid[g]);
	printf(";  CT %s;  groups:", d->ct.valid ? "yes" : "no");
	int naf = 0;
	for (int k = 1; k <= 204; k++) naf += (d->af[k >> 3] >> (k & 7)) & 1;
	for (int g = 0; g < 16; g++) for (int v = 0; v < 2; v++) if (d->groups_seen[g][v]) printf(" %d%c:%u", g, "AB"[v], d->groups_seen[g][v]);
	printf("\n  AF: %d frequencies;  RDS: blocks %u (exp. %.0f), BLER before/after correction %.3f/%.3f, eff. %.3f;  phase %.1f°, symbol SNR %.1f dB\n", naf,
	       d->n_blocks, nb, st.rds_bler_raw, st.rds_bler, 1 - (d->n_blocks - d->n_uncorr) / nb, st.rds_phase_deg, st.rds_snr_db);
	printf("  RF %.1f dBFS, C/N M2M4 %.1f / MPX %.1f dB, offset %+.1f Hz (%+.2f ppm), pilot %.1f%% (%.2f kHz, %.2f Hz), stereo %d (from %.2f s), blend %.2f\n",
	       st.m.rf_dbfs, st.m.cn_m2m4_db, st.m.cn_mpx_db, st.m.f_off_hz, st.m.f_off_ppm, st.m.pilot_pct, st.m.pilot_khz, st.pilot_hz, st.stereo, t_st, st.blend);
	printf("  peak deviation %.1f kHz, MPX BS.412 %.2f dBr (%d s), audio SNR mono/stereo (estimate) %.1f/%.1f dB, multipath %.1f%%\n", st.m.dev_peak_khz,
	       st.m.mpx_power_dbr, st.m.mpx_power_s, st.m.snr_mono_est_db, st.m.snr_stereo_est_db, st.m.multipath_pct);
	double sec = (t1 - t0) * 1e-9, rms = 0;
	for (long i = 48000 * nc; i < na * nc; i++) rms += (double)aud[i] * aud[i];
	rms = sqrt(rms / (na * nc - 48000 * nc));
	printf("  audio: %ld samples 48 kHz (%.2f s), rms %.1f dBFS, ring losses %u;  PC: %.3f s, ×%.0f real time\n", na, na / 48000.0,
	       20 * log10(rms / 32768 + 1e-12), st.aud_drop, sec, n / fs0 / sec);
	static const char *pn[FM_PROF_N] = {"B0 ÷2", "B1+B2", "B3", "B4", "B5+M", "B6", "R1+R2", "B7+B8", "B9", "B10"};
	uint64_t tot = 0;
	for (int k = 0; k < FM_PROF_N; k++) tot += rx.prof[k];
	if (tot) {
		printf("  time per block (PC), %%:");
		for (int k = 0; k < FM_PROF_N; k++) printf(" %s %.1f", pn[k], 100.0 * rx.prof[k] / tot);
		printf("\n");
	}
	if (wav) {
		FILE *w = fopen(wav, "wb");
		if (w) {
			uint32_t db = na * 2 * nc;
			uint32_t h[11] = {0x46464952, 36 + db, 0x45564157, 0x20746d66, 16, 0x00010001u + ((uint32_t)(nc - 1) << 16), 48000, 96000u * nc,
			                  0x00100000u | (uint32_t)(2 * nc), 0x61746164, db};
			fwrite(h, 4, 11, w);
			fwrite(aud, 2, na * nc, w);
			fclose(w);
			printf("  WAV: %s\n", wav);
		}
	}
	int bad = 0;
	if (check && !strcmp(check, "bob")) {
		bad = !(d->pi == 0xD46A && !strcmp(ps, "RADIOBOB") && d->rt_ok && strstr(rt, "Asia") && pa && pt && strlen(a) > 0 && strlen(ti) > 0);
		printf("BOB check (PI D46A, PS RADIOBOB, RT with \"Asia\", RT+ ARTIST/TITLE): %s\n", bad ? "FAIL" : "OK");
	} else if (check && !strcmp(check, "stereo")) {
		bad = !st.stereo;
		printf("check: stereo detected — %s\n", bad ? "FAIL" : "OK");
	}
	return bad;
}
