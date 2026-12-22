/* R4-a, block 4. RS against the model; subchannel hr4 Rhein-Main (CU 552+66, EEP 3-A):
   (a) from the model's CIF soft bits → LFs and AUs byte for byte; (b) from a recording through our own OFDM → AUs byte for byte. */
#include "tutil.h"
#include "../dab_ofdm.h"
#include "../dab_msc.h"
#include "../dab_rs.h"

static dab_ofdm_t o;
static dab_msc_t msc;
static uint8_t *ref_lf, *ref_au;
static long ref_lf_n, ref_au_n, au_pos;
static int n_lf, lf_bad, n_au, au_bad;

static void on_lf(void *ctx, const uint8_t *lf, int len)
{
	(void)ctx;
	if ((long)(n_lf + 1) * len <= ref_lf_n) lf_bad += memcmp(ref_lf + (long)n_lf * len, lf, len) != 0;
	n_lf++;
}

static void on_au(void *ctx, const uint8_t *au, int len)
{
	(void)ctx;
	if (au_pos + 2 <= ref_au_n) {
		int rl = ref_au[au_pos] | ref_au[au_pos + 1] << 8;
		au_bad += rl != len || memcmp(ref_au + au_pos + 2, au, len) != 0;
		au_pos += 2 + rl;
	} else
		au_bad++;
	n_au++;
}

static void reset(void)
{
	n_lf = lf_bad = n_au = au_bad = 0;
	au_pos = 0;
	CHECK(!dab_msc_config(&msc, 552, 66, 0, 2, on_au, NULL), "config");
	msc.on_lf = on_lf;
}

int main(void)
{
	long n;
	dab_tab_init();
	dab_rs_init();
	/* RS */
	char *t = readall(REF "/rs.txt", &n), *q = t;
	for (int c = 0; c < 6; c++) {
		int ne = (int)strtol(q, &q, 10), ret = (int)strtol(q, &q, 10);
		uint8_t good[120], bad[120], fixed[120];
		for (int i = 0; i < 120; i++) good[i] = (uint8_t)strtol(q, &q, 10);
		for (int i = 0; i < 120; i++) bad[i] = (uint8_t)strtol(q, &q, 10);
		for (int i = 0; i < 120; i++) fixed[i] = (uint8_t)strtol(q, &q, 10);
		int r = dab_rs_decode(bad);
		int same = !memcmp(bad, fixed, 120), ok = !memcmp(bad, good, 120);
		printf("  RS %d errors: C → %d, model → %d; result as in the model: %s, correct: %s\n", ne, r, ret,
		       same ? "yes" : "no", ok ? "yes" : "no");
		CHECK(r == ret && same, "RS %d", ne);
	}
	ref_lf = readall(REF "/lf.bin", &ref_lf_n);
	ref_au = readall(REF "/aus.bin", &ref_au_n);
	/* (a) model CIF soft bits → symbols 11, 12 of every CIF → own MSC */
	float *cs = readall(REF "/cif_soft.f32", &n);
	int ncif = (int)(n / 4 / 4224);
	reset();
	static int8_t sym[3072];
	for (int c = 0; c < ncif; c++) {
		for (int j = msc.sym0; j <= msc.sym1; j++) {
			memset(sym, 0, sizeof sym);
			for (int b = 3072 * j; b < 3072 * (j + 1); b++) {
				int k = b - 64 * 552;
				if (k < 0 || k >= 4224) continue;
				float v = cs[(long)c * 4224 + k] * 45;
				sym[b - 3072 * j] = (int8_t)(v > 127 ? 127 : v < -127 ? -127 : lrintf(v));
			}
			dab_msc_symbol(&msc, (uint32_t)(c / 4), 5 + 18 * (c % 4) + j, sym);
		}
	}
	printf("  (a) from model soft bits: CIF %d, LF %d (model %ld), mismatched %d; superframes %u/%u; AU %d (model 489), "
	       "mismatched %d; RS corrected %u, failed %u\n", ncif, n_lf, ref_lf_n / 264, lf_bad, msc.st.sf_ok, msc.st.sf_total,
	       n_au, au_bad, msc.st.rs_corr_bytes, msc.st.rs_fail_cw);
	CHECK(n_lf == ref_lf_n / 264 && !lf_bad && n_au == 489 && !au_bad, "MSC from model soft bits");
	/* (b) from a recording */
	reset();
	FILE *f = fopen(REC, "rb");
	dab_ofdm_init(&o);
	uint8_t sel[77];
	dab_msc_symbols(&msc, sel);
	dab_ofdm_select(&o, sel);
	static int16_t buf[2 * 65536];
	size_t have = 0, off = 0;
	dab_sym_t ev;
	for (;;) {
		if (off == have) { have = fread(buf, 4, 65536, f); off = 0; if (!have) break; }
		off += dab_ofdm_feed(&o, buf + 2 * off, have - off);
		while (dab_ofdm_step(&o, &ev))
			if (ev.l >= 5 && ev.frame < 208) dab_msc_symbol(&msc, ev.frame, ev.l, ev.soft);
	}
	printf("  (b) from recording: LF %d, mismatched %d; AU %d, CRC %u/%u, mismatched %d; RS %u words, corrected %u, failed %u; "
	       "errors before Viterbi %u/%u (%.1e)\n", n_lf, lf_bad, n_au, msc.st.au_crc_ok, msc.st.au_total, au_bad, msc.st.rs_cw,
	       msc.st.rs_corr_bytes, msc.st.rs_fail_cw, msc.st.previt_err, msc.st.previt_bits,
	       (double)msc.st.previt_err / msc.st.previt_bits);
	printf("  ASC %02x%02x%02x%02x (model 2b118a00), AU per superframe %d\n", msc.hdr.asc[0], msc.hdr.asc[1], msc.hdr.asc[2],
	       msc.hdr.asc[3], msc.hdr.num_au);
	CHECK(n_lf == ref_lf_n / 264 && !lf_bad && n_au == 489 && !au_bad, "MSC from recording");
	CHECK(msc.hdr.asc_len == 4 && !memcmp(msc.hdr.asc, "\x2b\x11\x8a\x00", 4), "ASC");
	return t_done("t_msc");
}
