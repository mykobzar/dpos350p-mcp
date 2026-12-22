/* R4-z. Host test of tii.c: table 26 of EN 300 401, synthetic data (all 24 × 70), recording 7B (null symbol from dab/c). */
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "tii.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("  ERROR: " __VA_ARGS__); printf("\n"); } } while (0)

static uint32_t rng = 1;
static float expo(void)   /* noise power of one carrier: exponential distribution, mean 1 */
{
	rng = rng * 1664525u + 1013904223u;
	return -logf(((rng >> 8) + 0.5f) / 16777216.0f);
}

static void synth(float *pw, int c, int p, float snr_db, int add)
{
	if (!add)
		for (int i = 0; i < TII_NCAR; i++) pw[i] = expo();
	int m = tii_pattern(p);
	static const int base[4] = {-768, -384, 1, 385};
	for (int b = 0; b < 8; b++)
		if (m >> b & 1)
			for (int q = 0; q < 4; q++) {
				int k = base[q] + 2 * c + 48 * b;
				pw[tii_k_to_i(k)] += powf(10, snr_db / 10) * expo();
				pw[tii_k_to_i(k + 1)] += powf(10, snr_db / 10) * expo();
			}
}

int main(void)
{
	printf("1. table 26 (EN 300 401 V2.2.1 §14.8.1)\n");
	int seen[256] = {0};
	for (int p = 0; p < 70; p++) {
		int m = tii_pattern(p);
		CHECK(__builtin_popcount(m) == 4, "p %d: not 4 pairs", p);
		CHECK(!seen[m], "p %d: pattern repeats", p);
		seen[m] = 1;
		CHECK(tii_main_id((uint8_t)m) == p, "inverse p %d", p);
		/* row b0…b7 as a binary number (b0 most significant) — ascending */
		if (p) {
			int a = 0, b = 0, m0 = tii_pattern(p - 1);
			for (int k = 0; k < 8; k++) { a = a << 1 | (m0 >> k & 1); b = b << 1 | (m >> k & 1); }
			CHECK(a < b, "p %d: table not ascending", p);
		}
	}
	CHECK(tii_pattern(70) == -1 && tii_main_id(0x0F | 0x10) == -1, "outside the table");
	for (int k = -768; k <= 768; k++)
		if (k) CHECK(tii_i_to_k(tii_k_to_i(k)) == k, "KIDX %d", k);

	printf("2. synthetic: all c 0…23 × p 0…69, pairs +12 dB over noise, 1 frame\n");
	static float pw[TII_NCAR];
	int ok = 0;
	for (int c = 0; c < 24; c++)
		for (int p = 0; p < 70; p++) {
			synth(pw, c, p, 12, 0);
			tii_hit_t h[4];
			int n = tii_decode(pw, 10, h, 4);
			int good = n >= 1 && h[0].sub_id == c && h[0].main_id == p;
			ok += good;
			CHECK(good, "c %d p %d → n %d c %d p %d nb %d", c, p, n, n ? h[0].sub_id : -1, n ? h[0].main_id : -1, n ? h[0].nb : -1);
		}
	printf("   correct %d of 1680\n", ok);
	int nref = 0;
	/* mean of 16 frames, TII in only half of them (CIF 0…3 mod 8), pairs +6 dB in "their" frames (+4.8 dB on average) */
	ok = 0;
	for (int c = 0; c < 24; c++)
		for (int p = 0; p < 70; p += 3) {
			static float acc[TII_NCAR];
			memset(acc, 0, sizeof acc);
			for (int fr = 0; fr < 16; fr++) {
				synth(pw, c, p, (fr & 4) ? -99 : 6, 0);
				for (int i = 0; i < TII_NCAR; i++) acc[i] += pw[i] / 16;
			}
			tii_hit_t h1[4];
			int n1 = tii_decode(acc, 3, h1, 4);   /* after averaging the group noise is ±0.4 dB — threshold 3 dB */
			int good = n1 >= 1 && h1[0].sub_id == c && h1[0].main_id == p;
			int wrong = n1 >= 1 && h1[0].main_id >= 0 && !good;     /* a wrong identifier is worse than a refusal (−1) */
			ok += good;
			nref += !good && !wrong;
			CHECK(!wrong, "16 frames: c %d p %d -> c %d p %d (false identifier)", c, p, h1[0].sub_id, h1[0].main_id);
		}
	CHECK(ok >= 24 * 24 * 99 / 100, "16 frames: only %d correct", ok);
	printf("   16 frames (TII in 8), pairs +6 dB, threshold 3 dB: correct %d of %d, refused (main_id −1) %d, false 0\n", ok, 24 * 24, nref);
	synth(pw, 3, 20, 15, 0);
	synth(pw, 11, 45, 9, 1);
	tii_hit_t h[4];
	int n = tii_decode(pw, 6, h, 4);
	CHECK(n == 2 && h[0].sub_id == 3 && h[0].main_id == 20 && h[1].sub_id == 11 && h[1].main_id == 45,
	      "two transmitters: n %d", n);
	synth(pw, 5, 0, 15, 0);
	synth(pw, 5, 69, 15, 1);         /* same c, different p: 8 pairs — the main identifier cannot be determined */
	n = tii_decode(pw, 10, h, 4);
	CHECK(n == 1 && h[0].sub_id == 5 && h[0].main_id == -1 && h[0].nb == 8, "overlap within one c");
	for (int i = 0; i < TII_NCAR; i++) pw[i] = expo();
	n = tii_decode(pw, 10, h, 4);
	CHECK(n == 0, "noise only: %d records", n);

	printf("3. recording dab_7B_190640 (20.1 s, 208 frames): null-symbol powers from dab/c (null_acc), make rec\n");
	FILE *f = fopen("data/dab_7B_null.f32", "rb");
	CHECK(f && fread(pw, sizeof(float), TII_NCAR, f) == TII_NCAR, "no data/dab_7B_null.f32");
	if (f) fclose(f);
	n = tii_decode(pw, 10, h, 4);
	for (int i = 0; i < n; i++) {
		printf("   SubId (c) %d, MainId (p) %d, pairs b:", h[i].sub_id, h[i].main_id);
		for (int b = 0; b < 8; b++) if (h[i].pattern >> b & 1) printf(" %d", b);
		printf(", groups above threshold %d, %.1f dB over noise\n", h[i].nb, h[i].snr_db);
	}
	CHECK(n == 1 && h[0].sub_id == 7 && h[0].main_id == 6 && h[0].pattern == ((1 << 2) | (1 << 4) | (1 << 6) | (1 << 7)),
	      "recording: expected c 7, p 6");
	/* carriers above 10 × median — as in the model (dab_run.py measure) */
	static float t[TII_NCAR];
	memcpy(t, pw, sizeof t);
	for (int i = 0; i < TII_NCAR; i++)
		for (int j = i + 1; j < TII_NCAR; j++) if (t[j] < t[i]) { float x = t[i]; t[i] = t[j]; t[j] = x; }
	float med = t[TII_NCAR / 2];
	printf("   carriers > 10·median:");
	int nk = 0;
	for (int i = 0; i < TII_NCAR; i++) if (pw[i] > 10 * med) { printf(" %d", tii_i_to_k(i)); nk++; }
	printf(" (%d)\n", nk);
	printf("t_tii: checks %d, errors %d — %s\n", checks, fails, fails ? "FAIL" : "pass");
	return fails != 0;
}
