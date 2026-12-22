/* R4-v. The whole receiver on model synthetic data (dump_ref.py): the same IQ → fm_rx → compared with the model's rx.FmRx:
   RDS fields one to one, measurements (C/N, pilot, offset, deviation, BS.412, multipath) within the test_rx.py tolerances,
   MPX (SNR of the difference ≥ 60 dB) and audio (SNR of the difference after delay alignment), separation, SINAD, RDS thresholds. */
#include "tutil.h"
#include "fm_rx.h"

static fm_rx_t rx;
static float *mpx_c;
static long mpx_n, mpx_cap;
static void on_mpx(void *ctx, const int16_t *m, int n)
{
	(void)ctx;
	for (int i = 0; i < n && mpx_n < mpx_cap; i++) mpx_c[mpx_n++] = m[i] / (float)FM_MPX_ONE;
}

typedef struct {
	fm_status_t st;
	float *aud;               /* mono or L,R */
	int naud, nch;
	double sec;
} res_t;

static char js[1 << 16];
static const char *M;          /* section "model" */

static void run(const char *name, int nhb, int stereo, int mode, int cic, res_t *r)
{
	char p[256];
	long len;
	snprintf(p, sizeof p, REF "/%s.json", name);
	char *j = readall(p, &len);
	snprintf(js, sizeof js, "%s", j);
	free(j);
	M = strstr(js, "\"model\"");
	if (!M) M = js;
	double fs = jnum(js, "fs");
	snprintf(p, sizeof p, REF "/%s.cs16", name);
	int16_t *iq = readall(p, &len);
	long n = len / 4;
	fm_rx_cfg_t c;
	fm_rx_default(&c, fs, nhb);
	c.stereo_out = stereo;
	c.stereo_mode = mode;
	c.cic_comp = cic;
	if (fm_rx_init(&rx, &c)) { printf("init %s\n", name); exit(1); }
	mpx_cap = n;
	mpx_c = realloc(mpx_c, sizeof(float) * n);
	mpx_n = 0;
	rx.on_mpx = on_mpx;
	r->nch = stereo ? 2 : 1;
	r->aud = malloc(sizeof(float) * r->nch * (n / 4 + 10000));
	r->naud = 0;
	int16_t ab[2 * FM_AUD_RING];
	const int CH = 1532;              /* FPGA CSI frame: 1 532 IQ samples */
	for (long i = 0; i < n; i += CH) {
		int k = n - i < CH ? (int)(n - i) : CH;
		fm_rx_feed(&rx, iq + 2 * i, k);
		int m;
		while ((m = fm_rx_audio(&rx, ab, FM_AUD_RING)) > 0)
		{
			for (int q = 0; q < m * r->nch; q++) r->aud[r->naud * r->nch + q] = ab[q] / (float)FM_AUD_ONE;
			r->naud += m;
		}
	}
	free(iq);
	fm_rx_status(&rx, &r->st);
	r->sec = n / fs;
}

static float *load_f32(const char *name, const char *ext, long *n)
{
	char p[256];
	long len;
	snprintf(p, sizeof p, REF "/%s.%s", name, ext);
	float *f = readall(p, &len);
	*n = len / 4;
	return f;
}

static void rds_str(char *o, int cap, const uint8_t *c, int n, int ok) { if (ok) fm_rds_utf8(o, cap, c, n); else snprintf(o, cap, "None"); }

/* RDS fields of the model (TRUTH gen.default_groups) */
static int rds_all_ok(int verbose)
{
	const fm_rds_t *d = &rx.rds;
	char ps[64], rt[256], a[64] = "", t[64] = "";
	rds_str(ps, sizeof ps, d->ps, 8, d->ps_ok);
	rds_str(rt, sizeof rt, d->rt, d->rt_len, d->rt_ok);
	int la, lt;
	const uint8_t *pa = fm_rds_rtp(d, 4, &la), *pt = fm_rds_rtp(d, 1, &lt);
	if (pa) fm_rds_utf8(a, sizeof a, pa, la);
	if (pt) fm_rds_utf8(t, sizeof t, pt, lt);
	int afok = 1;
	for (int cc = 1; cc <= 204; cc++) {
		int want = cc == 7 || cc == 108 || cc == 138;       /* 88,2 98,3 101,3 */
		afok &= ((d->af[cc >> 3] >> (cc & 7)) & 1) == want;
	}
	const fm_rds_ct_t *ct = &d->ct;
	int ctok = ct->valid && ct->y == 2026 && ct->mo == 12 && ct->d == 18 && ct->h == 14 && ct->mi == 37 && ct->lh == 15 && ct->lmi == 37 && ct->off_halfh == 2;
	int ok = d->pi == 0xD3A2 && !strcmp(ps, "FNIRS FM") && !strcmp(rt, "Kraftwerk - Das Model | Gruesse vom Oszilloskop, fnirsi-fm Test") &&
	         d->pty == 10 && d->tp == 1 && d->ta == 0 && afok && ctok && !strcmp(a, "Kraftwerk") && !strcmp(t, "Das Model");
	if (verbose || !ok)
		printf("    PI %04X PS \"%s\" RT \"%s\" PTY %d AF %s CT %s RT+ \"%s\"/\"%s\"\n", (unsigned)d->pi, ps, rt, d->pty, afok ? "ok" : "no",
		       ctok ? "ok" : "no", a, t);
	return ok;
}

static int ps_rt_ok(void)
{
	char ps[64], rt[256];
	rds_str(ps, sizeof ps, rx.rds.ps, 8, rx.rds.ps_ok);
	rds_str(rt, sizeof rt, rx.rds.rt, rx.rds.rt_len, rx.rds.rt_ok);
	return !strcmp(ps, "FNIRS FM") && !strcmp(rt, "Kraftwerk - Das Model | Gruesse vom Oszilloskop, fnirsi-fm Test");
}

static double rds_eff(double dur) { return 1 - (rx.rds.n_blocks - rx.rds.n_uncorr) / ((dur - 0.5) * FM_RDS_RATE / 26); }

static void line(const char *name, const res_t *r)
{
	const fm_meas_rep_t *m = &r->st.m;
	printf("  %-9s C/N %5.1f/%5.1f (model %5.1f/%5.1f)  pilot %4.1f%% %s  offset %+7.1f (%+7.1f) Hz  RDS BLER %.3f (%.3f)  PS %s\n", name,
	       m->cn_m2m4_db, m->cn_mpx_db, jnum(M, "cn_m2m4_db"), jnum(M, "cn_mpx_db"), m->pilot_pct, r->st.stereo ? "stereo" : "mono",
	       m->f_off_hz, jnum(M, "f_off_hz"), r->st.rds_bler, jnum(M, "rds_bler"), rx.rds.ps_ok ? "yes" : "no");
}

int main(int argc, char **argv)
{
	const char *only = argc > 1 ? argv[1] : NULL;
	res_t r;
#define CASE(nm) if (!only || !strcmp(only, nm))
	CASE("s20") {
		run("s20", 0, 0, 0, 0, &r);
		line("s20", &r);
		CHECK(rds_all_ok(1), "s20: RDS fields");
		CHECK(r.st.stereo && fabs(r.st.m.pilot_pct - 9) < 0.7, "pilot %.2f", r.st.m.pilot_pct);
		CHECK(fabs(r.st.m.cn_m2m4_db - 20) < 1.5 && fabs(r.st.m.cn_m2m4_db - jnum(M, "cn_m2m4_db")) < 0.3, "C/N");
		CHECK(fabs(r.st.m.cn_mpx_db - jnum(M, "cn_mpx_db")) < 0.3, "C/N MPX");
		CHECK(r.st.rds_bler < 0.02, "BLER %.3f", r.st.rds_bler);
		long nm;
		float *mr = load_f32("s20", "mpx.f32", &nm);
		double se = 0, ss = 0;
		long n = nm < mpx_n ? nm : mpx_n;
		for (long i = 0; i < n; i++) { double e = mpx_c[i] - mr[i]; se += e * e; ss += (double)mr[i] * mr[i]; }
		double snr = 10 * log10(ss / se);
		/* FM clicks: near the threshold arg(x·x*) is about ±π — different rounding gives a 2π jump in different directions (a single sample) */
		long ncl = 0;
		double se2 = 0;
		for (long i = 0; i < n; i++) {
			double e = mpx_c[i] - mr[i];
			if (fabs(e) > 0.5) ncl++;
			else se2 += e * e;
		}
		double snr2 = 10 * log10(ss / se2);
		printf("    MPX: C vs model, %ld samples: SNR of the difference %.1f dB; without %ld click samples (|Δ| > 0.5 = 37 kHz) %.1f dB\n", n, snr, ncl, snr2);
		CHECK(snr2 > 60 && ncl < 100, "MPX SNR %.1f", snr2);
		free(mr);
		long na;
		float *ar = load_f32("s20", "aud.f32", &na);
		int nn = (int)(na < r.naud ? na : r.naud);
		double d, g, s = align_snr(r.aud, ar, nn, 40, 24000, &d, &g);
		printf("    mono audio: %d samples 48 kHz, delay C − model %+.3f samples, gain %.4f, SNR of the difference %.1f dB\n", nn, d, g, s);
		CHECK(s > 35 && fabs(g - 1) < 0.01, "audio SNR %.1f", s);   /* MPX clicks (16 samples) pass into the audio */
		FILE *f = fopen(SCR "/fm_c_s20.wav", "wb");
		if (f) {   /* WAV mono 48 kHz int16 */
			uint32_t db = nn * 2, h[11] = {0x46464952, 36 + db, 0x45564157, 0x20746d66, 16, 0x00010001, 48000, 96000, 0x00100002, 0x61746164, db};
			fwrite(h, 4, 11, f);
			for (int i = 0; i < nn; i++) { int16_t v = (int16_t)lrintf(r.aud[i] * FM_AUD_ONE); fwrite(&v, 2, 1, f); }
			fclose(f);
		}
		free(ar);
		free(r.aud);
	}
	CASE("sep") {
		run("sep", 0, 1, FM_ST_FORCE, 0, &r);
		float *L = malloc(sizeof(float) * r.naud), *R = malloc(sizeof(float) * r.naud);
		for (int i = 0; i < r.naud; i++) { L[i] = r.aud[2 * i]; R[i] = r.aud[2 * i + 1]; }
		double sep = 20 * log10(tone_amp(L, r.naud, 48e3, 1000, 0.3) / tone_amp(R, r.naud, 48e3, 1000, 0.3));
		printf("  sep       stereo separation (C/N 45, L tone, R silence): %.1f dB (model %.1f); pilot %.2f kHz, %.2f Hz\n", sep, jnum(M, "sep_db"),
		       r.st.m.pilot_khz, r.st.pilot_hz);
		CHECK(sep > 40 && sep > jnum(M, "sep_db") - 1.5, "separation %.1f", sep);
		CHECK(rx.pll.locked && fabs(r.st.m.pilot_khz - 6.75) < 0.3 && fabs(r.st.pilot_hz - 19000) < 1, "pilot");
		long na;
		float *ar = load_f32("sep", "aud.f32", &na);
		na /= 2;
		int nn = (int)(na < r.naud ? na : r.naud);
		float *Lr = malloc(sizeof(float) * na);
		for (int i = 0; i < na; i++) Lr[i] = ar[2 * i];
		double d, g, s = align_snr(L, Lr, nn, 40, 24000, &d, &g);
		printf("    audio L: delay C − model %+.3f samples, gain %.4f, SNR of the difference %.1f dB\n", d, g, s);
		CHECK(s > 40, "audio L SNR %.1f", s);
		free(L); free(R); free(Lr); free(ar); free(r.aud);
	}
	CASE("sep_l20") {
		run("sep_l20", 0, 1, FM_ST_FORCE, 0, &r);
		float *L = malloc(sizeof(float) * r.naud);
		for (int i = 0; i < r.naud; i++) L[i] = r.aud[2 * i];
		double s = sinad(L, r.naud, 48e3, 1000, 0.3);
		printf("  sep_l20   stereo SINAD L at C/N 20: %.1f dB (model %.1f)\n", s, jnum(M, "sinad_l"));
		CHECK(s > 30 && fabs(s - jnum(M, "sinad_l")) < 1.5, "SINAD");
		free(L); free(r.aud);
	}
	const char *fo[2] = {"foffp", "foffm"};
	for (int k = 0; k < 2; k++) CASE(fo[k]) {
		run(fo[k], 0, 0, 0, 0, &r);
		double fexp = k ? -10e3 : 10e3, s = sinad(r.aud, r.naud, 48e3, 1000, 1.0);
		printf("  %-9s offset %+.1f Hz (model %+.1f), %+.2f ppm, SINAD %.1f dB (model %.1f), PS %s, CT %s\n", fo[k], r.st.m.f_off_hz,
		       jnum(M, "f_off_hz"), r.st.m.f_off_ppm, s, jnum(M, "sinad"), rx.rds.ps_ok ? "yes" : "no", rx.rds.ct.valid ? "yes" : "no");
		CHECK(rx.rds.ps_ok && !memcmp(rx.rds.ps, "FNIRS FM", 8) && rx.rds.ct.valid, "PS/CT");
		CHECK(fabs(r.st.m.f_off_hz - fexp) < 100 && fabs(r.st.m.f_off_ppm - fexp / 98.3) < 1.5, "offset");
		CHECK(s > 40, "SINAD %.1f", s);
		free(r.aud);
	}
	const char *fsn[2] = {"fs250", "fs400"};
	for (int k = 0; k < 2; k++) CASE(fsn[k]) {
		run(fsn[k], 0, 0, 0, 0, &r);
		line(fsn[k], &r);
		CHECK(ps_rt_ok(), "PS/RT");
		CHECK(fabs(r.naud - 6.0 * 48e3) < 0.02 * 6.0 * 48e3, "audio length %d", r.naud);
		free(r.aud);
	}
	CASE("quad") {
		run("quad", 0, 0, 0, 0, &r);
		printf("  quad      RDS in quadrature: phase %.1f° (model %.1f), PS/RT %s\n", r.st.rds_phase_deg, jnum(M, "rds_phase_deg"), ps_rt_ok() ? "yes" : "no");
		CHECK(ps_rt_ok() && fabs(r.st.rds_phase_deg - 90) < 10, "quadrature");
		free(r.aud);
	}
	CASE("mono") {
		run("mono", 0, 0, 0, 0, &r);
		printf("  mono      no pilot: stereo %d, PS/RT %s\n", r.st.stereo, ps_rt_ok() ? "yes" : "no");
		CHECK(!r.st.stereo && ps_rt_ok(), "mono station");
		free(r.aud);
	}
	CASE("bl_hi") {
		res_t r2;
		run("bl_hi", 0, 1, FM_ST_AUTO, 0, &r);
		double mb_hi = jnum(M, "blend");
		run("bl_lo", 0, 1, FM_ST_AUTO, 0, &r2);
		printf("  blend     C/N 45: %.2f (model %.2f); C/N 12: %.2f (model %.2f), stereo %d\n", r.st.blend, mb_hi, r2.st.blend, jnum(M, "blend"), r2.st.stereo);
		CHECK(r.st.blend > 0.9 && r2.st.blend == 0 && r2.st.stereo, "blend");
		free(r.aud); free(r2.aud);
	}
	CASE("mono_cn10") {
		run("mono_cn10", 0, 0, 0, 0, &r);
		double s = sinad(r.aud, r.naud, 48e3, 1000, 0.3);
		printf("  mono_cn10 mono SINAD at C/N 10: %.1f dB (model %.1f)\n", s, jnum(M, "sinad"));
		CHECK(s > 30 && fabs(s - jnum(M, "sinad")) < 1.5, "SINAD");
		free(r.aud);
	}
	CASE("mp") {
		res_t r2;
		run("mp_clean", 0, 0, 0, 0, &r);
		double mc = jnum(M, "multipath_pct");
		run("mp", 0, 0, 0, 0, &r2);
		printf("  multipath without/with reflection: %.1f%% / %.1f%% (model %.1f / %.1f)\n", r.st.m.multipath_pct, r2.st.m.multipath_pct, mc, jnum(M, "multipath_pct"));
		CHECK(r.st.m.multipath_pct < 2 && r2.st.m.multipath_pct > 5, "multipath");
		free(r.aud); free(r2.aud);
	}
	CASE("adj") {
		run("adj", 0, 0, 0, 0, &r);
		line("adj", &r);
		CHECK(ps_rt_ok(), "neighbours");
		free(r.aud);
	}
	CASE("cic") {
		run("cic", 0, 0, 0, 5, &r);
		line("cic", &r);
		CHECK(ps_rt_ok(), "CIC");
		free(r.aud);
	}
	CASE("adc") {
		run("adc", 0, 0, 0, 0, &r);
		line("adc", &r);
		CHECK(fabs(r.st.m.cn_m2m4_db - 32.7) < 1.5 && fabs(r.st.m.cn_mpx_db - 32.7) < 1.5 && rx.rds.ps_ok, "ADC");
		free(r.aud);
	}
	CASE("dev") {
		run("dev", 0, 0, 0, 0, &r);
		double A = 0.86 * hypot(1, 2 * M_PI * 1000 * 50e-6) / hypot(1, 1000.0 / 25e3);
		double edb = 10 * log10((A * 75e3) * (A * 75e3) / 2 / (19e3 * 19e3 / 2));
		printf("  dev       peak deviation %.1f kHz (exp. %.1f, model %.1f), BS.412 %.2f dBr (exp. %.2f, model %.2f)\n", r.st.m.dev_peak_khz, A * 75,
		       jnum(M, "dev_peak_khz"), r.st.m.mpx_power_dbr, edb, jnum(M, "mpx_power_dbr"));
		CHECK(fabs(r.st.m.dev_peak_khz - A * 75) < 2 && fabs(r.st.m.mpx_power_dbr - edb) < 0.5, "deviation/BS.412");
		free(r.aud);
	}
	const char *in6[2] = {"in600", "in600adj"};
	for (int k = 0; k < 2; k++) CASE(in6[k]) {
		run(in6[k], 1, 0, 0, 0, &r);
		line(in6[k], &r);
		if (k == 0) CHECK(rds_all_ok(0) && r.st.rds_bler < 0.02, "input 600k ÷2");
		else CHECK(ps_rt_ok(), "input 600k ÷2, neighbours +200 kHz 0 dB / −250 kHz +10 dB");
		free(r.aud);
	}
	CASE("thr") {
		int cns[] = {10, 12, 13, 14, 15, 17, 20};
		double ec[7], em[7];
		printf("  RDS thresholds (10 s, seed 7, noise programme): C/N → BLER eff. C (model)\n");
		for (int k = 0; k < 7; k++) {
			char nm[16];
			snprintf(nm, sizeof nm, "thr%d", cns[k]);
			run(nm, 0, 0, 0, 0, &r);
			ec[k] = rds_eff(10.0);
			em[k] = jnum(M, "rds_eff");
			printf("    %2d dB: %.3f (%.3f)  all fields %s\n", cns[k], ec[k], em[k], rds_all_ok(0) ? "yes" : "no");
			free(r.aud);
		}
		/* C/N at BLER 5 % — linear in log BLER */
		double thc = NAN, thm = NAN;
		for (int k = 0; k + 1 < 7; k++) {
			if (isnan(thc) && ec[k] >= 0.05 && ec[k + 1] < 0.05)
				thc = cns[k] + (cns[k + 1] - cns[k]) * log(ec[k] / 0.05) / log(ec[k] / fmax(ec[k + 1], 1e-4));
			if (isnan(thm) && em[k] >= 0.05 && em[k + 1] < 0.05)
				thm = cns[k] + (cns[k + 1] - cns[k]) * log(em[k] / 0.05) / log(em[k] / fmax(em[k + 1], 1e-4));
		}
		printf("    BLER 5 %% threshold: C %.1f dB, model %.1f dB (model sweep: 13.6)\n", thc, thm);
		CHECK(ec[5] < 0.05 && ec[0] > 0.05 && thc < thm + 1.0, "RDS threshold");
	}
	return t_done("t_rx");
}
