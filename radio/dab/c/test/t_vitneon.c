/* R4-g. NEON Viterbi (dab_vit_neon.c) against the scalar one (dab_vit.c): model vectors viterbi.txt and random
   long sequences with saturated soft values (±127, erasures, noise) — the metrics wrap through 2^16 many times. */
#include "tutil.h"
#include "../dab_tab.h"
#include "../dab_vit.h"
#include "../dab_vit_neon.h"

#define NMAX 60000
static int8_t m[4 * NMAX];
static uint32_t d1[NMAX][2], d2[NMAX][2];
static uint8_t o1[NMAX / 8 + 1], o2[NMAX / 8 + 1];

static int same(int ns)
{
	dab_viterbi(m, ns, d1, o1);
	dab_viterbi_neon(m, ns, d2, o2);
	return !memcmp(d1, d2, sizeof(d1[0]) * (size_t)ns) && !memcmp(o1, o2, (size_t)(ns - 6 + 7) / 8);
}

int main(void)
{
	long n;
	dab_tab_init();
	char *t = readall(REF "/viterbi.txt", &n), *q = t;
	for (int c = 0; c < 3; c++) {
		int nb = (int)strtol(q, &q, 10), ns = (int)strtol(q, &q, 10), bad = 0;
		for (int i = 0; i < ns; i++) m[i] = (int8_t)strtol(q, &q, 10);
		int ok = same(ns / 4);
		for (int i = 0; i < nb; i++) bad += (int)strtol(q, &q, 10) != ((o2[i >> 3] >> (7 - (i & 7))) & 1);
		printf("  vector %d (%d bits): NEON = scalar: %s, NEON mismatches with the model %d\n", c, nb, ok ? "yes" : "NO", bad);
		CHECK(ok && !bad, "vector %d", c);
	}
	uint32_t s = 12345;
	int nbad = 0, ncase = 0;
	for (int c = 0; c < 40; c++) {
		int ns = 100 + (int)((s = s * 1103515245u + 12345u) >> 8) % (NMAX - 100);
		int mode = c % 4;                              /* 0: clean ±127, 1: noise, 2: erasures, 3: random */
		for (int i = 0; i < 4 * ns; i++) {
			s = s * 1103515245u + 12345u;
			int r = (int)(s >> 16 & 0xFF) - 128;
			int bit = s >> 30 & 1;
			m[i] = (int8_t)(mode == 0 ? (bit ? -127 : 127) : mode == 1 ? (r < -127 ? -127 : r)
			              : mode == 2 ? ((s >> 9 & 3) ? 0 : (bit ? -100 : 100)) : (r / 3));
		}
		for (int i = 4 * (ns - 6); i < 4 * ns; i++) m[i] = 0;
		ncase++;
		nbad += !same(ns);
	}
	printf("  random: %d sequences of up to %d steps, mismatches %d\n", ncase, NMAX, nbad);
	CHECK(!nbad, "random %d", nbad);
	return t_done("t_vitneon");
}
