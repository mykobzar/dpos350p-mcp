/* R4-a, block 3. Viterbi against the model on test vectors; FIC from model soft bits → FIBs byte for byte;
   FIC from a recording through our own OFDM → the same FIBs and the same ensemble (ens.txt). */
#include "tutil.h"
#include "../dab_ofdm.h"
#include "../dab_fic.h"
#include "../dab_tab.h"
#include "../dab_vit.h"
#include "../dab_hostfmt.h"

static dab_ofdm_t o;
static dab_fic_t fic;
static dab_ens_t ens;

int main(void)
{
	long n;
	dab_tab_init();
	/* 1. Viterbi: identical integer soft values → identical decisions (including noisy cases with errors) */
	char *t = readall(REF "/viterbi.txt", &n), *q = t;
	static int8_t m[4 * 10000];
	static uint32_t dec[10000][2];
	static uint8_t out[2000];
	for (int c = 0; c < 3; c++) {
		int nb = (int)strtol(q, &q, 10), ns = (int)strtol(q, &q, 10), bad = 0;
		for (int i = 0; i < ns; i++) m[i] = (int8_t)strtol(q, &q, 10);
		dab_viterbi(m, ns / 4, dec, out);
		for (int i = 0; i < nb; i++) bad += (int)strtol(q, &q, 10) != ((out[i >> 3] >> (7 - (i & 7))) & 1);
		printf("  Viterbi %d bits: mismatches with the model %d\n", nb, bad);
		CHECK(!bad, "Viterbi %d", bad);
	}
	/* 2. FIC from model soft bits (float → int8 ×45) */
	float *fs = readall(REF "/fic_soft.f32", &n);
	uint8_t *fibs = readall(REF "/fibs.bin", &n);
	int nfr = (int)(n / (12 * 33));
	static int8_t soft[DAB_FIC_BITS];
	static uint8_t mf[12 * 32], ok[12];
	int bad = 0, crcok = 0;
	for (int f = 0; f < nfr; f++) {
		for (int i = 0; i < DAB_FIC_BITS; i++) {
			float v = fs[(long)f * DAB_FIC_BITS + i] * 45;
			soft[i] = (int8_t)(v > 127 ? 127 : v < -127 ? -127 : lrintf(v));
		}
		dab_fic_decode(&fic, soft, NULL, mf, ok);
		for (int b = 0; b < 12; b++) {
			const uint8_t *r = fibs + (f * 12 + b) * 33;
			bad += memcmp(r, mf + 32 * b, 32) != 0 || r[32] != ok[b];
			crcok += ok[b];
		}
	}
	printf("  FIC from model soft bits: frames %d, FIB CRC %d/%d, FIBs differing from the model: %d\n", nfr, crcok, nfr * 12, bad);
	CHECK(!bad && crcok == nfr * 12, "FIB");
	/* 3. from a recording: own OFDM → FIC → ensemble */
	FILE *f = fopen(REC, "rb");
	dab_ofdm_init(&o);
	uint8_t sel[77] = {0};
	sel[2] = sel[3] = sel[4] = 1;
	dab_ofdm_select(&o, sel);
	memset(&fic, 0, sizeof fic);
	static int16_t buf[2 * 65536];
	size_t have = 0, off = 0;
	dab_sym_t ev;
	int frames = 0;
	bad = 0;
	for (;;) {
		if (off == have) { have = fread(buf, 4, 65536, f); off = 0; if (!have) break; }
		off += dab_ofdm_feed(&o, buf + 2 * off, have - off);
		while (dab_ofdm_step(&o, &ev)) {
			if (ev.l < 2 || (int)ev.frame >= nfr) continue;
			memcpy(soft + (ev.l - 2) * 3072, ev.soft, 3072);
			if (ev.l != 4) continue;
			dab_fic_decode(&fic, soft, &ens, mf, ok);
			for (int b = 0; b < 12; b++) bad += memcmp(fibs + (ev.frame * 12 + b) * 33, mf + 32 * b, 32) != 0;
			frames++;
		}
	}
	printf("  from recording: frames %d, FIB CRC %u/%u, differing from the model %d, errors before Viterbi %u of %u\n", frames,
	       fic.fib_ok, fic.fib_total, bad, fic.previt_err, fic.previt_bits);
	CHECK(frames == nfr && fic.fib_ok == fic.fib_total && !bad, "FIC from recording");
	char *ref = readall(REF "/ens.txt", &n);
	static char mine[8192];
	FILE *mf2 = fmemopen(mine, sizeof mine, "w");
	ens_print(mf2, &ens);
	fclose(mf2);
	printf("%s", mine);
	CHECK(!strcmp(mine, ref), "ensemble differs from the model:\n%s", ref);
	return t_done("t_fic");
}
