/* R4-a. PC program: the whole C chain on a recording (IQ int16 → AU, DLS, DL+, slide), comparison with the model.
   dab_host [recording.cs16] [--sid D864] [--fc 190640000] [--live]
   Pass 1: FIC only (4 data FFTs per frame) → ensemble. Pass 2: the subchannel from the ensemble is set from the first frame
   (as in the model, which also knows the ensemble in advance); --live — a single pass: the programme is selected when its
   description arrives in the FIC (this is how it will be on the device without a saved scan).
   Output: AUs — dab_c_aus.bin (u16 LE length + bytes, as the reference aus.bin), slide — dab_c_slide.<ext>, WAV via
   the model's faad2 (dlopen, PC only) — dab_c_audio.wav; everything goes to the scratch dir. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <dlfcn.h>
#include "dab_rx.h"
#include "dab_tab.h"
#include "dab_math.h"
#include "dab_hostfmt.h"
#include "../model/build/faad2/include/neaacdec.h"

#define SCR "/tmp/radio-scratch"
#define REFD SCR "/dabc"
#ifndef FAAD
#define FAAD "../model/build/faad2/libfaad.so.2"   /* relative to radio/dab/c; override with -DFAAD=... */
#endif

static dab_rx_t rx;
static FILE *f_au;
static int n_au, n_slide, ndls;
static char dls_utf8[400];
static uint8_t dls_raw[128];
static int dls_raw_len, dls_cs;
static long t_au_bytes;

static void on_au(void *c, const uint8_t *au, int len)
{
	(void)c;
	uint8_t h[2] = {(uint8_t)len, (uint8_t)(len >> 8)};
	if (f_au) { fwrite(h, 1, 2, f_au); fwrite(au, 1, len, f_au); }
	n_au++;
	t_au_bytes += len;
}
static void on_dls(void *c, const uint8_t *raw, int n, int cs)
{
	(void)c;
	dab_text_utf8(raw, n, cs, dls_utf8, sizeof dls_utf8);
	memcpy(dls_raw, raw, n); dls_raw_len = n; dls_cs = cs;
	printf("DLS: «%s»\n", dls_utf8);
	ndls++;
}
static void on_dlp(void *c, const uint8_t (*t)[3], int n)
{
	(void)c;
	static int shown;
	if (shown++) return;
	for (int i = 0; i < n; i++) {
		const char *nm = t[i][0] == 1 ? "ITEM.TITLE" : t[i][0] == 4 ? "ITEM.ARTIST" : t[i][0] == 31 ? "STATIONNAME.LONG" : "?";
		char s[400];
		int st = t[i][1], ln = t[i][2] + 1;
		if (st + ln > dls_raw_len) ln = dls_raw_len - st;
		dab_text_utf8(dls_raw + st, ln > 0 ? ln : 0, dls_cs, s, sizeof s);
		printf("DL+: %s (%d) = «%s»\n", nm, t[i][0], s);
	}
}
static void on_slide(void *c, const char *name, int ct, int cs, const uint8_t *d, int n)
{
	(void)c;
	if (n_slide++) return;
	char p[256];
	snprintf(p, sizeof p, SCR "/dab_c_slide.%s", ct == 2 && cs == 1 ? "jpg" : ct == 2 && cs == 3 ? "png" : "bin");
	FILE *f = fopen(p, "wb");
	fwrite(d, 1, n, f);
	fclose(f);
	printf("slide: \"%s\", type %d/%d, %d bytes → %s\n", name, ct, cs, n, p);
}

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

static long run(const char *path)
{
	FILE *f = fopen(path, "rb");
	if (!f) { perror(path); exit(2); }
	static int16_t buf[2 * 65536];
	size_t have, off;
	long tot = 0;
	while ((have = fread(buf, 4, 65536, f)) > 0) {
		tot += (long)have;
		for (off = 0; off < have;) {
			off += dab_rx_feed(&rx, buf + 2 * off, have - off);
			dab_rx_run(&rx);
		}
	}
	fclose(f);
	return tot;
}

static int cmp_file(const char *a, const char *b)
{
	FILE *fa = fopen(a, "rb"), *fb = fopen(b, "rb");
	if (!fa || !fb) return -1;
	int r = 1, ca, cb;
	do { ca = getc(fa); cb = getc(fb); if (ca != cb) { r = 0; break; } } while (ca != EOF);
	fclose(fa); fclose(fb);
	return r;
}

/* AAC via the model's faad2 (dlopen): only an AU check on the PC, does not go to the device */
static void aac_check(const uint8_t *asc, int asc_len)
{
	void *h = dlopen(FAAD, RTLD_NOW);
	if (!h) { printf("faad2: missing %s\n", FAAD); return; }
	NeAACDecHandle (*Open)(void) = (NeAACDecHandle (*)(void))dlsym(h, "NeAACDecOpen");
	char (*Init2)(NeAACDecHandle, unsigned char *, unsigned long, unsigned long *, unsigned char *) =
		(char (*)(NeAACDecHandle, unsigned char *, unsigned long, unsigned long *, unsigned char *))dlsym(h, "NeAACDecInit2");
	void *(*Dec)(NeAACDecHandle, NeAACDecFrameInfo *, unsigned char *, unsigned long) =
		(void *(*)(NeAACDecHandle, NeAACDecFrameInfo *, unsigned char *, unsigned long))dlsym(h, "NeAACDecDecode");
	NeAACDecHandle d = Open();
	unsigned long sr; unsigned char ch;
	if (Init2(d, (unsigned char *)asc, (unsigned long)asc_len, &sr, &ch) < 0) { printf("faad2: init failed\n"); return; }
	FILE *fa = fopen(SCR "/dab_c_aus.bin", "rb"), *fw = fopen(SCR "/dab_c_audio.wav", "wb");
	uint8_t au[4096], hd[44] = {0};
	fwrite(hd, 1, 44, fw);
	int ok = 0, tot = 0, srate = 0, chn = 0;
	long samples = 0;
	unsigned char l2[2];
	while (fread(l2, 1, 2, fa) == 2) {
		int n = l2[0] | l2[1] << 8;
		if (fread(au, 1, n, fa) != (size_t)n) break;
		NeAACDecFrameInfo fi;
		int16_t *pcm = Dec(d, &fi, au, (unsigned long)n);
		tot++;
		if (!fi.error && pcm && fi.samples) {
			ok++; srate = (int)fi.samplerate; chn = fi.channels;
			fwrite(pcm, 2, fi.samples, fw); samples += (long)fi.samples;
		}
	}
	uint32_t db = (uint32_t)(samples * 2), v;
	memcpy(hd, "RIFF", 4); v = db + 36; memcpy(hd + 4, &v, 4); memcpy(hd + 8, "WAVEfmt ", 8);
	v = 16; memcpy(hd + 16, &v, 4); uint16_t s16 = 1; memcpy(hd + 20, &s16, 2); s16 = (uint16_t)chn; memcpy(hd + 22, &s16, 2);
	v = (uint32_t)srate; memcpy(hd + 24, &v, 4); v = (uint32_t)(srate * chn * 2); memcpy(hd + 28, &v, 4);
	s16 = (uint16_t)(chn * 2); memcpy(hd + 32, &s16, 2); s16 = 16; memcpy(hd + 34, &s16, 2); memcpy(hd + 36, "data", 4);
	memcpy(hd + 40, &db, 4);
	fseek(fw, 0, SEEK_SET); fwrite(hd, 1, 44, fw);
	fclose(fw); fclose(fa);
	printf("AAC (model faad2, PC only): %d/%d AU, %d Hz, %d ch., %.1f s → %s\n", ok, tot, srate, chn,
	       chn && srate ? (double)samples / chn / srate : 0.0, SCR "/dab_c_audio.wav");
}

int main(int argc, char **argv)
{
	const char *path = "recordings/dab_7B_190640.cs16";
	uint32_t sid = 0xD864;
	double fc = 190.640e6;
	int live = 0;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--sid") && i + 1 < argc) sid = (uint32_t)strtoul(argv[++i], 0, 16);
		else if (!strcmp(argv[i], "--fc") && i + 1 < argc) fc = atof(argv[++i]);
		else if (!strcmp(argv[i], "--live")) live = 1;
		else path = argv[i];
	}
	printf("sizeof(dab_rx_t) = %zu bytes (ofdm %zu, fic %zu, ens %zu, msc %zu, pad %zu)\n", sizeof rx, sizeof rx.ofdm,
	       sizeof rx.fic, sizeof rx.ens, sizeof rx.msc, sizeof rx.pad);
	dab_rx_cb_t cb = {0, on_au, 0, {0, on_dls, on_dlp, on_slide}};
	double t0 = now();
	long ns;
	if (!live) {
		dab_rx_init(&rx, &cb);
		ns = run(path);                                     /* pass 1: FIC */
		double t1 = now();
		printf("pass 1 (FIC): %.2f s for %.1f s of recording; frames %u, FIB CRC %u/%u, errors before Viterbi %u\n", t1 - t0,
		       ns / 2.048e6, rx.ofdm.st.frames, rx.fic.fib_ok, rx.fic.fib_total, rx.fic.previt_err);
		static char et[8192];
		FILE *m = fmemopen(et, sizeof et, "w");
		ens_print(m, &rx.ens);
		fclose(m);
		printf("ensemble (EId ECC LTO time-UTC label) and programmes (SId TMId ASCTy subchannel CU-start CU kbit/s PTY label):\n%s", et);
		long el;
		FILE *fr = fopen(REFD "/ens.txt", "rb");
		if (fr) {
			static char rt[8192];
			el = (long)fread(rt, 1, sizeof rt - 1, fr);
			rt[el] = 0;
			fclose(fr);
			printf("ensemble as in the model: %s\n", strcmp(rt, et) ? "NO" : "yes");
		}
		dab_service_t *s = dab_ens_find(&rx.ens, sid);
		if (!s || !s->has_comp) { printf("SId %X not in the ensemble\n", sid); return 1; }
		dab_subch_t sc = rx.ens.subch[s->comp[0].subch];
		dab_rx_init(&rx, &cb);
		if (dab_rx_select_subch(&rx, sc.start, sc.size, sc.opt, sc.level) != 1) { printf("subchannel not supported\n"); return 1; }
	} else {
		dab_rx_init(&rx, &cb);
		printf("select %X: %d (waiting for FIC)\n", sid, dab_rx_select(&rx, sid));
	}
	f_au = fopen(SCR "/dab_c_aus.bin", "wb");
	double t2 = now();
	ns = run(path);
	double t3 = now();
	fclose(f_au);
	dab_ofdm_t *o = &rx.ofdm;
	dab_msc_t *ms = &rx.msc;
	char lab[64] = "";
	dab_service_t *s = dab_ens_find(&rx.ens, sid);
	if (s && s->has_label) ens_label(s->label, s->charset, lab);
	printf("pass %s: %.2f s for %.1f s of recording (×%.0f real time on the PC)\n", live ? "single" : "2 (programme)",
	       t3 - t2, ns / 2.048e6, ns / 2.048e6 / (t3 - t2));
	printf("programme %X \"%s\": CU %u+%u, %u kbit/s, FFT/frame %u (incl. CIR and null symbol), symbols selected",
	       sid, lab, ms->start, ms->size, ms->rate, o->st.fft_last);
	for (int l = 0; l <= DAB_L; l++) if (o->sel[l]) printf(" %d", l);
	printf("\nsync: frames %u, CFO %+.1f Hz = %+.3f ppm (integer %d), SCO %+.3f ppm (LSQ; loop %+.3f), reacquisitions %u/%u\n",
	       o->st.frames, o->st.cfo_hz, o->st.cfo_hz / fc * 1e6, o->st.cfo_int, o->st.sco_fit_ppm, (o->st.slope - 1) * 1e6,
	       o->st.resync, o->st.refold);
	printf("quality: SNR (null symbol) %.1f dB, MER D-QPSK %.1f dB, null symbol dip %.1f dB; FIB CRC %u/%u; "
	       "errors before Viterbi MSC %u/%u\n", dab_ofdm_snr_db(o), dab_ofdm_mer_db(o), o->st.depth_db, rx.fic.fib_ok,
	       rx.fic.fib_total, ms->st.previt_err, ms->st.previt_bits);
	printf("time (FIG 0/10, UTC): %04d-%02d-%02d %02d:%02d:%02d.%03d, LTO %+.1f h\n", rx.ens.year, rx.ens.month, rx.ens.day,
	       rx.ens.hour, rx.ens.minute, rx.ens.second, rx.ens.ms, rx.ens.lto_half * 0.5);
	printf("DAB+: LF %u, superframes %u/%u, RS words %u (corrected bytes %u, failures %u), AU CRC %u/%u, ASC %02x%02x%02x%02x, "
	       "%.1f kbit/s AU\n", ms->st.lf, ms->st.sf_ok, ms->st.sf_total, ms->st.rs_cw, ms->st.rs_corr_bytes,
	       ms->st.rs_fail_cw, ms->st.au_crc_ok, ms->st.au_total, ms->hdr.asc[0], ms->hdr.asc[1], ms->hdr.asc[2],
	       ms->hdr.asc[3], t_au_bytes * 8 / (ns / 2.048e6) / 1000);
	printf("PAD: DLS CRC %u/%u, MOT DG %u/%u, slides %u\n", rx.pad.dls_crc_ok, rx.pad.dls_crc_ok + rx.pad.dls_crc_bad,
	       rx.pad.mot_dg_ok, rx.pad.mot_dg_ok + rx.pad.mot_dg_bad, rx.pad.slides);
	if (sid == 0xD864) {
		int a = cmp_file(SCR "/dab_c_aus.bin", REFD "/aus.bin"), b = cmp_file(SCR "/dab_c_slide.jpg", REFD "/slide.bin");
		printf("comparison with the model: %d AUs, AU file byte for byte: %s; slide: %s; DLS: %s\n", n_au,
		       a == 1 ? "yes" : a == 0 ? "NO" : "no reference", b == 1 ? "yes" : b == 0 ? "NO" : "no reference",
		       !strcmp(dls_utf8, "El condor pasa von Simon and Garfunkel") ? "yes" : "NO");
	}
	if (ms->have_hdr) aac_check(ms->hdr.asc, ms->hdr.asc_len);
	return 0;
}
