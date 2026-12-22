/* R4-a, block 2. OFDM: soft bits of all 75 data symbols of frames 0..2 against the model (demod_frames):
   sign agreement (hard decisions) and value correlation; then selective demodulation (FIC + hr4 R-M). */
#include "tutil.h"
#include "../dab_ofdm.h"
#include "../dab_tab.h"

static dab_ofdm_t o;

static int run(const uint8_t *sel, int maxframe, float *ref, long *agree, long *tot, double *corr, int *fft)
{
	FILE *f = fopen(REC, "rb");
	dab_ofdm_init(&o);
	dab_ofdm_select(&o, sel);
	static int16_t buf[2 * 50000];
	size_t have = 0, off = 0;
	double sxy = 0, sxx = 0, syy = 0;
	int nsym = 0;
	dab_sym_t ev;
	for (;;) {
		if (off == have) {
			have = fread(buf, 4, 50000, f);
			off = 0;
			if (!have) break;
		}
		off += dab_ofdm_feed(&o, buf + 2 * off, have - off);
		while (dab_ofdm_step(&o, &ev)) {
			if (ev.l == 1) { if (ev.frame == 2) *fft = (int)o.st.fft_last; continue; }
			if ((int)ev.frame >= maxframe) goto done;
			nsym++;
			if (!ref) continue;
			const float *r = ref + ((long)ev.frame * 75 + ev.l - 2) * 3072;
			for (int i = 0; i < 3072; i++) {
				*agree += (ev.soft[i] > 0) == (r[i] > 0);
				(*tot)++;
				sxy += ev.soft[i] * r[i]; sxx += (double)ev.soft[i] * ev.soft[i]; syy += r[i] * r[i];
			}
		}
	}
done:
	fclose(f);
	if (ref) *corr = sxy / sqrt(sxx * syy);
	return nsym;
}

int main(void)
{
	long n, agree = 0, tot = 0;
	dab_tab_init();
	float *ref = readall(REF "/soft3.f32", &n);
	double corr = 0;
	int fft = 0;
	int ns = run(NULL, 3, ref, &agree, &tot, &corr, &fft);
	printf("  all symbols, frames 0..2: %d symbols, signs agree %ld/%ld (%.5f %%), correlation %.4f, MER %.2f dB\n",
	       ns, agree, tot, 100.0 * agree / tot, corr, dab_ofdm_mer_db(&o));
	CHECK(ns == 3 * 75, "symbols %d", ns);
	CHECK(agree >= tot - 3, "signs mismatched %ld", tot - agree);
	CHECK(corr > 0.995, "correlation %.4f", corr);
	/* selective: FIC (2..4) + subchannel CU 552+66 (hr4 Rhein-Main) — symbols as the model's needed_symbols() */
	uint8_t sel[77] = {0};
	sel[2] = sel[3] = sel[4] = 1;
	for (int c = 0; c < 4; c++)
		for (int j = 552 / 48; j <= (552 + 66 - 1) / 48; j++) sel[5 + 18 * c + j] = 1;
	int nsel = 0;
	for (int l = 0; l < 77; l++) nsel += sel[l];
	ns = run(sel, 208, NULL, &agree, &tot, &corr, &fft);
	printf("  selective: %d symbols per frame, total %d; FFT/frame %d (16 as in the model + CIR + null symbol for SNR)\n",
	       nsel, ns, fft);
	CHECK(ns == 208 * nsel, "symbols %d", ns);
	CHECK(fft == 18, "FFT/frame %d", fft);
	return t_done("t_ofdm");
}
