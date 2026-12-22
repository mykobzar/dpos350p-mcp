/* R4-e, PC only: run of the dab_pipe chain on a stream of RADIO frames (mkradio) with a model of the main loop and the DAC queue,
   a reference (dab/c + faad2 directly on the 2.048 MS/s recording) and comparison.
     t_pipe ref IN.cs16 OUT [--sid X]                 → OUT.pcm (mono 48 kHz, (L+R)/2), OUT.aus (u16 length + AU)
     t_pipe run IN.rad FS R2 OUT [--sid X] [--ppmctl] [--unmute T] [--switch T:SID]… [--tick MS] [--wav F] [--nosco]
         main loop every --tick ms (1): frames that have arrived by this time → dab_pipe_frame; dab_pipe_work until DP_W_IDLE;
         every 5 ms — DAC queue refill as in common/app/radio/rf_aud.c (up to 1 440, series ≤ 960, mono → codes with volume,
         --ppmctl: ppm = −(fill − 1 080)); the 2 048 queue is read by the 48 kHz DAC in device time (= ADC clock).
         Output: F (WAV, what the app put into the queue, before volume), OUT.dec.pcm (tap: decoder mono before resampling), OUT.aus.
     t_pipe cmp A.pcm B.pcm [--skip S]                 → delay of B relative to A, SNR, share of equal samples */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "dab_pipe.h"
#include "aac_dab.h"

static dab_pipe_t P;
static dab_rx_t RX;
static FILE *f_aus, *f_dec;
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

static void wr_au(const uint8_t *au, int len)
{
	uint8_t h[2] = { (uint8_t)len, (uint8_t)(len >> 8) };
	fwrite(h, 1, 2, f_aus);
	fwrite(au, 1, (size_t)len, f_aus);
}

/* mono the same way as dp_aud (float, rounding away from zero) */
static void wr_mono(FILE *f, const int16_t *pcm, int n, int ch)
{
	static int16_t m[4096];
	for (int i = 0; i < n; i++) {
		float y = ch == 2 ? 0.5f * (float)(pcm[2 * i] + pcm[2 * i + 1]) : (float)pcm[i];
		m[i] = (int16_t)(int32_t)(y < 0 ? y - 0.5f : y + 0.5f);
	}
	fwrite(m, 2, (size_t)n, f);
}

static void wav_hdr(FILE *f, uint32_t n, uint32_t rate)
{
	uint8_t h[44];
	uint32_t db = n * 2, v;
	memcpy(h, "RIFF", 4); v = db + 36; memcpy(h + 4, &v, 4); memcpy(h + 8, "WAVEfmt ", 8);
	v = 16; memcpy(h + 16, &v, 4);
	uint16_t s = 1; memcpy(h + 20, &s, 2); memcpy(h + 22, &s, 2);
	memcpy(h + 24, &rate, 4); v = rate * 2; memcpy(h + 28, &v, 4); s = 2; memcpy(h + 32, &s, 2); s = 16; memcpy(h + 34, &s, 2);
	memcpy(h + 36, "data", 4); memcpy(h + 40, &db, 4);
	fseek(f, 0, SEEK_SET);
	fwrite(h, 1, 44, f);
}

/* ---------------------------------------------------------------- reference */
static void ref_au(void *ctx, const uint8_t *au, int len)
{
	(void)ctx;
	static int opened;
	static uint8_t asc[8];
	static int asc_len;
	aac_dab_info_t info;
	wr_au(au, len);
	const dab_sf_hdr_t *h = &RX.msc.hdr;
	if (!opened || h->asc_len != asc_len || memcmp(h->asc, asc, (size_t)asc_len)) {
		asc_len = h->asc_len;
		memcpy(asc, h->asc, 8);
		opened = aac_dab_open(asc, asc_len, &info) == 0;
	}
	const int16_t *pcm = aac_dab_decode(au, len, &info);
	if (pcm && !info.error)
		wr_mono(f_dec, pcm, (int)info.samples / (info.channels ? info.channels : 1), info.channels);
}

static int do_ref(int argc, char **argv)
{
	const char *in = argv[2], *out = argv[3];
	uint32_t sid = 0xD864;
	for (int i = 4; i + 1 < argc; i++)
		if (!strcmp(argv[i], "--sid")) sid = (uint32_t)strtoul(argv[i + 1], 0, 16);
	char fn[512];
	snprintf(fn, sizeof fn, "%s.aus", out); f_aus = fopen(fn, "wb");
	snprintf(fn, sizeof fn, "%s.pcm", out); f_dec = fopen(fn, "wb");
	dab_rx_cb_t cb = { 0, ref_au, 0, { 0, 0, 0, 0 } };
	dab_rx_init(&RX, &cb);
	dab_rx_select(&RX, sid);
	FILE *f = fopen(in, "rb");
	if (!f) { perror(in); return 1; }
	static int16_t buf[2 * 65536];
	size_t have;
	double t0 = now_s();
	while ((have = fread(buf, 4, 65536, f)) > 0) {
		size_t off = 0;
		while (off < have) {
			off += dab_rx_feed(&RX, buf + 2 * off, have - off);
			dab_rx_run(&RX);
		}
	}
	fclose(f);
	dab_rx_run(&RX);
	fclose(f_aus); fclose(f_dec);
	printf("reference (dab/c + faad2 port, 2.048 MS/s recording, %X): frames %u, AU CRC %u/%u, SCO %.3f ppm, %.1f s PC\n", sid,
	       RX.ofdm.st.frames, RX.msc.st.au_crc_ok, RX.msc.st.au_total, RX.ofdm.st.sco_fit_ppm, now_s() - t0);
	return 0;
}

/* ---------------------------------------------------------------- chain run */
static void on_au_tap(void *ctx, const uint8_t *au, int len) { (void)ctx; wr_au(au, len); }
static void on_pcm_tap(void *ctx, const int16_t *pcm, int n, int ch, uint32_t rate) { (void)ctx; (void)rate; wr_mono(f_dec, pcm, n, ch); }
static double t_ens = -1;
static double T;               /* device time, s */
static void on_ens(void *ctx, const dab_ens_t *e) { (void)ctx; (void)e; if (t_ens < 0) t_ens = T; }

enum { A_OFF, A_START, A_PLAY };

static int do_run(int argc, char **argv)
{
	/* R4-r-2 (review R4r-6): WAV by default — next to OUT ("OUT.wav"), not in another session's directory (without --wav the tool crashed) */
	static char wavdef[1024];
	const char *in = argv[2], *out = argv[5], *wavf = wavdef;
	snprintf(wavdef, sizeof wavdef, "%s.wav", out);
	uint32_t fs = (uint32_t)atof(argv[3]);
	int r2 = atoi(argv[4]), ppmctl = 0, nsw = 0, sco = 1, ff = 1;
	double t_unmute = 0, tick = 1e-3, sw_t[8];
	uint32_t sid = 0xD864, sw_sid[8];
	for (int i = 6; i < argc; i++) {
		if (!strcmp(argv[i], "--sid") && i + 1 < argc) sid = (uint32_t)strtoul(argv[++i], 0, 16);
		else if (!strcmp(argv[i], "--ppmctl")) ppmctl = 1;
		else if (!strcmp(argv[i], "--nosco")) sco = 0;
		else if (!strcmp(argv[i], "--noff")) ff = 0;
		else if (!strcmp(argv[i], "--unmute") && i + 1 < argc) t_unmute = atof(argv[++i]);
		else if (!strcmp(argv[i], "--tick") && i + 1 < argc) tick = atof(argv[++i]) * 1e-3;
		else if (!strcmp(argv[i], "--wav") && i + 1 < argc) wavf = argv[++i];
		else if (!strcmp(argv[i], "--switch") && i + 1 < argc && nsw < 8) {
			char *c = strchr(argv[++i], ':');
			sw_t[nsw] = atof(argv[i]);
			sw_sid[nsw++] = (uint32_t)strtoul(c + 1, 0, 16);
		}
	}
	char fn[512];
	snprintf(fn, sizeof fn, "%s.aus", out); f_aus = fopen(fn, "wb");
	snprintf(fn, sizeof fn, "%s.dec.pcm", out); f_dec = fopen(fn, "wb");
	FILE *fw = fopen(wavf, "wb");
	if (!fw) { fprintf(stderr, "t_pipe: cannot open WAV %s\n", wavf); return 2; }
	wav_hdr(fw, 0, 48000);
	dab_pipe_cfg_t cfg = { .fs_hz = fs, .r2 = r2, .sco_track = sco, .aud_ff = ff, .on_ens = on_ens, .on_au = on_au_tap, .on_pcm = on_pcm_tap };
	double t0 = now_s();
	dab_pipe_init(&P, &cfg);
	printf("sizeof(dab_pipe_t) = %zu bytes (dab_rx_t %zu, dp_rs_t %zu, dp_aud_t %zu, AU queue %u)\n", sizeof P, sizeof P.rx,
	       sizeof P.rs, sizeof P.aud, DP_AUQ);
	int sel = dab_pipe_select(&P, sid);
	printf("select %X: %d (0 — waiting for FIC)\n", sid, sel);
	FILE *f = fopen(in, "rb");
	if (!f) { perror(in); return 1; }
	double fo = fs / (16.0 * r2), tblk = 1532.0 / fo;
	static uint8_t fr[DP_FRAME];
	long nfr = 0;
	int eof = 0, ast = A_OFF, isw = 0;
	double t_next_aud = 0, drain_acc = 0, t_first_au = -1, t_first_pcm = -1, t_play = -1, t_sw = -1, t_sw_audio = -1;
	double cpu[5] = { 0 };
	uint32_t units[5] = { 0 }, fifo = 0, under = 0, under_sw = 0, fifo_ovf = 0, wav_n = 0, maxq = 0, idle_ticks_with_work = 0;
	int ppm_now = 0, under_state = 0, vmin = 99999, vmax = -99999;
	long clip = 0;
	double ppm_sum = 0, ppm_abs_max = 0, tot_avg = 0, tot_min = 1e9, tot_sum = 0, t_play_last = 0;
	long tot_n = 0;
	uint32_t nrebuf = 0;
	long ppm_n = 0;
	dp_ramp_t ramp = { 0 };
	static int16_t pcm[2048], v[2048];
	T = 0;
	while (!eof) {
		T += tick;
		/* frames that have arrived by T */
		double c0 = now_s();
		while (nfr * tblk <= T) {
			if (fread(fr, 1, DP_FRAME, f) != DP_FRAME) { eof = 1; break; }
			dab_pipe_frame(&P, fr, DP_FRAME);
			nfr++;
		}
		cpu[0] += now_s() - c0;
		if (isw < nsw && T >= sw_t[isw]) {
			int r = dab_pipe_select(&P, sw_sid[isw]);
			printf("t = %.2f s: programme change → %X: %d\n", T, sw_sid[isw], r);
			t_sw = T; t_sw_audio = -1;
			isw++;
		}
		int w, nw = 0;
		do {
			double c1 = now_s();
			w = dab_pipe_work(&P);
			cpu[w] += now_s() - c1;
			units[w]++;
			nw++;
		} while (w != DP_W_IDLE);
		(void)idle_ticks_with_work;
		if (P.st.au_in && t_first_au < 0) t_first_au = T;
		if (P.st.au_dec && t_first_pcm < 0) t_first_pcm = T;
		if (t_sw >= 0 && t_sw_audio < 0 && P.st.audio) t_sw_audio = T;
		/* the DAC reads the queue */
		drain_acc += 48000.0 * tick;
		uint32_t dn = (uint32_t)drain_acc;
		drain_acc -= dn;
		if (ast == A_PLAY) {
			if (!under_state) {
				if (fifo < dn) {
					if (t_sw >= 0 && T - t_sw < 3) under_sw++; else under++;
					under_state = 1;
					fifo = 0;
				} else
					fifo -= dn;
			} else if (fifo >= 240)
				under_state = 0;         /* RESUME */
		}
		/* app: refill every 5 ms (as rf_aud.c, but start and trimming based on the DAB reserve, dp_aud.h) */
		if (T >= t_next_aud) {
			t_next_aud = T + 5e-3;
			if (ast == A_OFF && T >= t_unmute) ast = A_START;   /* "audio button pressed" (RF-9 — user only) */
			uint32_t fill = fifo, n = 0, av = dab_pipe_audio_avail(&P);
			if (ast == A_PLAY && av == 0 && fill < 240) {
				ast = A_START;                   /* audio ran dry (programme change, loss) — build up the reserve again */
				nrebuf++;
			}
			if (ast == A_START && av >= DP_AUD_START) {
				n = 1440;
				ast = A_PLAY;
				t_play_last = T;
				if (t_play < 0) t_play = T;
				tot_avg = fill + av;
			} else if (ast == A_PLAY) {
				n = fill < 1440 ? 1440 - fill : 0;
				double tot = fill + av;
				tot_avg += (tot - tot_avg) * (5e-3 / 1.0);       /* smoothing ≈ 1 s (120 ms bursts) */
				if (T - t_play_last > 1 && tot < tot_min) tot_min = tot;
				if (ppmctl) {
					double e = tot_avg - DP_AUD_TARGET;
					ppm_now = (int)(-0.1 * e);
					ppm_now = ppm_now > 200 ? 200 : ppm_now < -200 ? -200 : ppm_now;
					dab_pipe_audio_ppm(&P, (float)ppm_now);
					if (T > 10) { ppm_sum += ppm_now; ppm_n++; if (abs(ppm_now) > ppm_abs_max) ppm_abs_max = abs(ppm_now); }
				}
				if (T > 10) { tot_sum += tot; tot_n++; }
			}
			while (n) {
				int k = dab_pipe_audio_read(&P, pcm, (int)(n > 960 ? 960 : n));
				if (k <= 0) break;
				clip += dp_dac_map(pcm, v, k, 100, &ramp, +1, 2400);
				for (int i = 0; i < k; i++) { if (v[i] < vmin) vmin = v[i]; if (v[i] > vmax) vmax = v[i]; }
				if (fifo + (uint32_t)k > 2048) fifo_ovf += fifo + (uint32_t)k - 2048, fifo = 2048; else fifo += (uint32_t)k;
				fwrite(pcm, 2, (size_t)k, fw);
				wav_n += (uint32_t)k;
				n -= (uint32_t)k;
			}
			if (fifo > maxq) maxq = fifo;
		}
	}
	fclose(f);
	dab_pipe_status_t s;
	dab_pipe_status(&P, &s);
	wav_hdr(fw, wav_n, 48000);
	fclose(fw); fclose(f_aus); fclose(f_dec);
	double wall = now_s() - t0;
	printf("device time %.2f s, frames %ld (Fo %.4f MS/s, block %.1f us); PC %.1f s (×%.1f real time)\n", T, nfr, fo / 1e6,
	       tblk * 1e6, wall, T / wall);
	printf("input: frames %u, bad %u/%u/%u/%u/%u, repeats %u, gaps %u (blocks %u, large %u), did not fit into the dab/c ring %u\n",
	       s.frames, s.bad[1], s.bad[2], s.bad[3], s.bad[4], s.bad[5], s.dup, s.gaps, s.lost_blocks, s.big_gaps, s.ring_drop);
	printf("sync: DAB frames %u, reacquisitions %u, CFO %+.1f Hz, clock correction %+.3f ppm (%s), SNR %.1f dB, MER %.1f dB\n",
	       s.sync_frames, s.resync, s.cfo_hz, s.sco_ppm, sco ? "in the resampler" : "estimate only", s.snr_db, dab_ofdm_mer_db(&P.rx.ofdm));
	printf("MSC: AU CRC %u/%u; queue: accepted %u, dropped %u; AAC: open %u (failures %u), decoded %u, errors %u; %u Hz, %u ch., SBR %u, PS %u\n",
	       P.rx.msc.st.au_crc_ok, P.rx.msc.st.au_total, s.au_in, s.au_drop, s.aac_open, s.aac_fail, s.au_dec, s.au_err, s.rate, s.ch, s.sbr, s.ps);
	printf("audio: output at 48 kHz %u, pushed out (not taken) %u, level %.1f dBFS; DAC: v %d…%d (codes 0x%04X…0x%04X), clipped at ±3000 %ld\n",
	       s.produced, s.overflow, s.level_db10 / 10.0, vmin, vmax, dp_dac_code((int16_t)vmin), dp_dac_code((int16_t)vmax), clip);
	printf("DAC queue: underruns %u (+%u within 3 s after a programme change), reserve rebuilds %u, overflows %u smp., max fill %u;\n"
	       "  reserve (queue + ring): min %.0f smp. (%.1f ms, from 1 s after start), mean after 10 s %.0f (target %u); audio ppm: app %s",
	       under, under_sw, nrebuf, fifo_ovf, maxq, tot_min, tot_min / 48, tot_n ? tot_sum / tot_n : 0, DP_AUD_TARGET,
	       ppmctl ? "" : "0 (no trimming)");
	if (ppmctl) printf("mean %+.1f, |max| %.0f (after 10 s)", ppm_n ? ppm_sum / ppm_n : 0, ppm_abs_max);
	printf(", clock correction %s (%+.2f)\n", ff ? "in audio" : "not in audio", s.sco_ppm);
	printf("times: ensemble %.2f s, first AU %.2f s, first PCM %.2f s, PLAY output %.2f s (button %.2f s)", t_ens, t_first_au,
	       t_first_pcm, t_play, t_unmute);
	if (t_sw >= 0) printf("; audio %.2f s after the last programme change", t_sw_audio >= 0 ? t_sw_audio - t_sw : -1);
	printf("\nwork units: DAB %u (%.2f s PC), AAC %u (%.2f s), open %u, reset %u; frames %.2f s PC; WAV %u samples → %s\n",
	       units[1], cpu[1], units[2], cpu[2], units[3], units[4], cpu[0], wav_n, wavf);
	return 0;
}

/* ---------------------------------------------------------------- comparison */
static int16_t *rd(const char *fn, long *n)
{
	FILE *f = fopen(fn, "rb");
	if (!f) { perror(fn); exit(1); }
	fseek(f, 0, SEEK_END);
	long b = ftell(f);
	fseek(f, 0, SEEK_SET);
	long hdr = (b > 44 && strstr(fn, ".wav")) ? 44 : 0;
	fseek(f, hdr, SEEK_SET);
	*n = (b - hdr) / 2;
	int16_t *x = malloc((size_t)*n * 2 + 2);
	if (fread(x, 2, (size_t)*n, f) != (size_t)*n) exit(1);
	fclose(f);
	return x;
}

static int do_cmp(int argc, char **argv)
{
	long na, nb;
	int16_t *a = rd(argv[2], &na), *b = rd(argv[3], &nb);
	double skip = 0;
	for (int i = 4; i + 1 < argc; i++)
		if (!strcmp(argv[i], "--skip")) skip = atof(argv[i + 1]);
	/* delay: a chunk of B (4096 from the 3rd second) is searched in A within ±4 s */
	long bs = 3 * 48000, L = 4096, best = 0;
	double bv = -1;
	for (long lag = -4 * 48000; lag <= 4 * 48000; lag++) {
		long as = bs + lag;
		if (as < 0 || as + L > na || bs + L > nb) continue;
		double c = 0, ea = 0;
		for (long i = 0; i < L; i += 1) {
			c += (double)a[as + i] * b[bs + i];
			ea += (double)a[as + i] * a[as + i];
		}
		double v = c / sqrt(ea + 1);
		if (v > bv) { bv = v; best = lag; }
	}
	/* B[i] ↔ A[i + best] */
	long i0 = (long)(skip * 48000), n = 0, eq = 0, dmax = 0;
	double es = 0, ed = 0;
	for (long i = i0; i < nb; i++) {
		long j = i + best;
		if (j < 0 || j >= na) continue;
		double d = (double)b[i] - a[j];
		es += (double)a[j] * a[j];
		ed += d * d;
		if (!d) eq++;
		if (fabs(d) > dmax) dmax = (long)fabs(d);
		n++;
	}
	printf("comparison %s ↔ %s: delay %+ld smp. (%+.2f ms), common %ld (%.2f s), equal %.3f %%, max |Δ| %ld, SNR %s",
	       argv[3], argv[2], best, best / 48.0, n, n / 48000.0, n ? 100.0 * eq / n : 0, dmax, ed == 0 ? "∞ (bit-exact)\n" : "");
	if (ed > 0) printf("%.1f dB\n", 10 * log10(es / ed));
	return 0;
}

/* hash of the resampler outputs (FNV-1a over int16 LE bytes) over the first N frames — as the A7 image's t_rs_hash */
static int do_rshash(char **argv)
{
	static dp_rs_t rs;
	static int16_t o[2 * DP_RS_OUT_MAX];
	static uint8_t fr[DP_FRAME];
	uint32_t h = 2166136261u;
	long n = atol(argv[5]), k = 0;
	dp_rs_init(&rs, (uint32_t)atof(argv[3]), atoi(argv[4]));
	FILE *f = fopen(argv[2], "rb");
	while (k < n && fread(fr, 1, DP_FRAME, f) == DP_FRAME) {
		int m = dp_rs_run(&rs, (const int16_t *)(const void *)(fr + 16), DP_NSMP, o, 0xFFFFFFFFu, 0);
		const uint8_t *b = (const uint8_t *)o;
		for (int i = 0; i < 4 * m; i++)
			h = (h ^ b[i]) * 16777619u;
		k++;
	}
	fclose(f);
	printf("rshash %ld frames: %08x\n", k, h);
	return 0;
}

int main(int argc, char **argv)
{
	if (argc >= 6 && !strcmp(argv[1], "rshash")) return do_rshash(argv);
	if (argc >= 4 && !strcmp(argv[1], "ref")) return do_ref(argc, argv);
	if (argc >= 6 && !strcmp(argv[1], "run")) return do_run(argc, argv);
	if (argc >= 4 && !strcmp(argv[1], "cmp")) return do_cmp(argc, argv);
	fprintf(stderr, "t_pipe ref|run|cmp … (see the t_pipe.c header)\n");
	return 2;
}
