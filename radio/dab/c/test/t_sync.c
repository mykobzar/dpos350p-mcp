/* R4-a, block 1. Synchronisation on a recording against the model (acquire): PRS position per frame, CFO, SCO.
   The stream is fed in chunks of 37 000 samples (not a multiple of a frame/symbol); only FIC symbols are selected. */
#include "tutil.h"
#include "../dab_ofdm.h"
#include "../dab_tab.h"
#include "../dab_fic.h"

static dab_ofdm_t o;
static dab_fic_t fic;

/* frequency shift +df Hz and start from sample skip (mid-frame): integer CFO, acquisition not from a frame start */
static void shifted(double df, long skip)
{
	FILE *f = fopen(REC, "rb");
	fseek(f, skip * 4, SEEK_SET);
	dab_ofdm_init(&o);
	memset(&fic, 0, sizeof fic);
	uint8_t sel[77] = {0};
	sel[2] = sel[3] = sel[4] = 1;
	dab_ofdm_select(&o, sel);
	static int16_t buf[2 * 30011];
	static int8_t soft[DAB_FIC_BITS];
	size_t have = 0, off = 0;
	long pos = 0;
	dab_sym_t ev;
	for (;;) {
		if (off == have) {
			have = fread(buf, 4, 30011, f);
			off = 0;
			if (!have) break;
			for (size_t i = 0; i < have; i++, pos++) {
				double ph = 2 * M_PI * df * pos / 2048000.0, c = cos(ph), s = sin(ph), x = buf[2 * i], y = buf[2 * i + 1];
				buf[2 * i] = (int16_t)lrint(x * c - y * s);
				buf[2 * i + 1] = (int16_t)lrint(x * s + y * c);
			}
		}
		off += dab_ofdm_feed(&o, buf + 2 * off, have - off);
		while (dab_ofdm_step(&o, &ev)) {
			if (ev.l < 2) continue;
			memcpy(soft + (ev.l - 2) * 3072, ev.soft, 3072);
			if (ev.l == 4) dab_fic_decode(&fic, soft, NULL, NULL, NULL);
		}
	}
	fclose(f);
	double want = 115.5 + df;
	printf("  shift %+.1f Hz, start at %ld: frames %u, CFO %.1f Hz (expected ≈ %.1f), integer %d, FIB CRC %u/%u, reacquisitions %u/%u\n",
	       df, skip, o.st.frames, o.st.cfo_hz, want, o.st.cfo_int, fic.fib_ok, fic.fib_total, o.st.resync, o.st.refold);
	CHECK(fabs(o.st.cfo_hz - want) < 2 && o.st.frames >= 206 && fic.fib_ok == fic.fib_total, "shift %.1f", df);
}

int main(void)
{
	long n;
	dab_tab_init();
	char *t = readall(REF "/sync.txt", &n), *q = t;
	double cfo = strtod(q, &q), sco = strtod(q, &q), t0 = strtod(q, &q), slope = strtod(q, &q), depth = strtod(q, &q);
	int nf = (int)strtol(q, &q, 10);
	double *tp = malloc(nf * sizeof(double));
	for (int i = 0; i < nf; i++) { strtol(q, &q, 10); tp[i] = strtod(q, &q); }
	(void)depth;
	FILE *f = fopen(REC, "rb");
	dab_ofdm_init(&o);
	uint8_t sel[77] = {0};
	sel[2] = sel[3] = sel[4] = 1;
	dab_ofdm_select(&o, sel);
	static int16_t buf[2 * 37000];
	size_t have = 0, off = 0;
	int frames = 0;
	double e_meas = 0, e_trk = 0, e_max = 0;
	dab_sym_t ev;
	for (;;) {
		if (off == have) {
			have = fread(buf, 4, 37000, f);
			off = 0;
			if (!have) break;
		}
		off += dab_ofdm_feed(&o, buf + 2 * off, have - off);
		while (dab_ofdm_step(&o, &ev)) {
			if (ev.l != 1) continue;
			int fr = (int)ev.frame;
			if (fr >= nf) {   /* the model skips an incomplete last frame; the stream starts it — acceptable */
				printf("  frame %d: incomplete at the end of the recording (absent in the model)\n", fr);
				CHECK(fr == nf, "extra frame %d", fr);
				continue;
			}
			double d = o.st.t_meas - tp[fr];
			double dl = o.st.t - (t0 + fr * (double)DAB_TF * slope);   /* against the model's straight line */
			e_meas += d * d; e_trk += dl * dl;
			if (fabs(dl) > e_max) e_max = fabs(dl);
			if (frames < 3 || fr == nf - 1)
				printf("  frame %3d: PRS C %.3f, model %.3f (Δ %+.3f), loop Δ %+.3f; CFO %.2f Hz, dip %.1f dB, CIR peak/mean %.0f\n",
				       fr, o.st.t_meas, tp[fr], d, dl, o.st.cfo_hz, o.st.depth_db, o.st.cir_q);
			CHECK(fr == frames, "frame number %d, expected %d", fr, frames);
			frames++;
		}
	}
	double rm = sqrt(e_meas / frames), rt = sqrt(e_trk / frames);
	printf("  frames %d (model %d); PRS: Δ rms %.3f smp.; loop against the model line: rms %.3f, max %.3f smp.\n",
	       frames, nf, rm, rt, e_max);
	printf("  CFO C %.2f Hz (model %.2f), integer %d; SCO LSQ %.3f ppm, loop %.3f ppm (model %.3f); reacquisitions %u/%u\n",
	       o.st.cfo_hz, cfo, o.st.cfo_int, o.st.sco_fit_ppm, (o.st.slope - 1) * 1e6, sco, o.st.resync, o.st.refold);
	printf("  MER %.2f dB, SNR(null symbol) %.2f dB, FFT/frame %u\n", dab_ofdm_mer_db(&o), dab_ofdm_snr_db(&o), o.st.fft_frame);
	CHECK(frames == nf, "frames %d instead of %d", frames, nf);
	CHECK(rm < 0.05, "PRS rms %.3f", rm);
	CHECK(e_max < 0.5, "loop max %.3f", e_max);
	CHECK(fabs(o.st.cfo_hz - cfo) < 1.0, "CFO %.2f", o.st.cfo_hz);
	CHECK(fabs(o.st.sco_fit_ppm - sco) < 0.02, "SCO %.3f", o.st.sco_fit_ppm);
	CHECK(o.st.resync == 0 && o.st.refold == 0, "reacquisitions");
	shifted(3300.7, 100000);
	shifted(-7480.2, 333333);
	/* V6 / R4-r-2 (review R4r-5): offset beyond ±20 kHz — the device reference at +197 ppm gives −40.3 kHz at 204.64 MHz; with the old ±20
	 * carrier search there were frames but not a single FIB. Search limits ±DAB_CFO_INT_MAX (64) */
	shifted(-40312.4, 100000);
	shifted(47520.6, 333333);
	shifted(-63388.8, 50000);
	return t_done("t_sync");
}
