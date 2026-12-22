/* R4-z. DAB TII, mode I (see tii.h). Table — ETSI EN 300 401 V2.2.1 (2026-06), §14.8.1, table 26. */
#include "tii.h"

/* table 26 "TII pattern for transmission mode I": a row is a_b(p) for b = 0,1,…,7 from left to right (as in the standard) */
static const char *const PAT[70] = {
	"00001111", "00010111", "00011011", "00011101", "00011110", "00100111", "00101011", "00101101", "00101110", "00110011",
	"00110101", "00110110", "00111001", "00111010", "00111100", "01000111", "01001011", "01001101", "01001110", "01010011",
	"01010101", "01010110", "01011001", "01011010", "01011100", "01100011", "01100101", "01100110", "01101001", "01101010",
	"01101100", "01110001", "01110010", "01110100", "01111000", "10000111", "10001011", "10001101", "10001110", "10010011",
	"10010101", "10010110", "10011001", "10011010", "10011100", "10100011", "10100101", "10100110", "10101001", "10101010",
	"10101100", "10110001", "10110010", "10110100", "10111000", "11000011", "11000101", "11000110", "11001001", "11001010",
	"11001100", "11010001", "11010010", "11010100", "11011000", "11100001", "11100010", "11100100", "11101000", "11110000",
};

int tii_pattern(int p)
{
	if (p < 0 || p >= 70)
		return -1;
	int m = 0;
	for (int b = 0; b < 8; b++)
		if (PAT[p][b] == '1')
			m |= 1 << b;
	return m;
}

int tii_main_id(uint8_t pattern)
{
	for (int p = 0; p < 70; p++)
		if (tii_pattern(p) == pattern)
			return p;
	return -1;
}

/* first carrier of repeat pair q (0…3) for (c, b) */
static int tii_k0(int q, int c, int b)
{
	static const int base[4] = {-768, -384, 1, 385};
	return base[q] + 2 * c + 48 * b;
}

static float sel_buf[TII_NCAR];

static float median(const float *x)
{
	for (int i = 0; i < TII_NCAR; i++)
		sel_buf[i] = x[i];
	int lo = 0, hi = TII_NCAR - 1, k = TII_NCAR / 2;
	float *a = sel_buf;
	while (lo < hi) {
		float piv = a[(lo + hi) >> 1];
		int i = lo, j = hi;
		while (i <= j) {
			while (a[i] < piv) i++;
			while (a[j] > piv) j--;
			if (i <= j) {
				float t = a[i]; a[i] = a[j]; a[j] = t;
				i++; j--;
			}
		}
		if (k <= j) hi = j;
		else if (k >= i) lo = i;
		else break;
	}
	return a[k];
}

/* 10·log10(x) without libm: log2 from the float exponent + polynomial on [1, 2) (error < 0.01 dB) */
static float db10(float x)
{
	if (!(x > 0))
		return -99.0f;
	union { float f; uint32_t u; } v = {x};
	int e = (int)((v.u >> 23) & 0xFF) - 127;
	v.u = (v.u & 0x007FFFFFu) | 0x3F800000u;
	float m = v.f, t = (m - 1) / (m + 1), t2 = t * t;
	float l2 = e + 2.8853900818f * t * (1 + t2 * (1.0f / 3 + t2 * (1.0f / 5 + t2 * (1.0f / 7))));
	return 3.0102999566f * l2;
}

int tii_decode(const float *pw, float thr_db, tii_hit_t *out, int max)
{
	float nz = median(pw);
	if (!(nz > 0))
		return 0;
	/* threshold as a ratio: 10^(thr/10) by repeated multiplication (thr_db ≥ 0, step 0.1 dB ≈ ×1.0233) */
	float thr = 1.0f;
	for (float d = 0; d < thr_db - 0.05f; d += 0.1f)
		thr *= 1.0232929923f;
	int n = 0;
	for (int c = 0; c < 24; c++) {
		float e[8];
		uint8_t m = 0;
		int nb = 0;
		float on = 0;
		for (int b = 0; b < 8; b++) {
			float s = 0;
			for (int q = 0; q < 4; q++) {
				int k = tii_k0(q, c, b);
				s += pw[tii_k_to_i(k)] + pw[tii_k_to_i(k + 1)];
			}
			e[b] = s / 8;
			if (e[b] >= thr * nz) {
				m |= (uint8_t)(1 << b);
				nb++;
				on += e[b];
			}
		}
		if (!nb)
			continue;
		/* main identifier: the 4 strongest groups, if the 4th is ≥ threshold − 6 dB and ≥ the 5th + 3 dB (otherwise not exactly 4 pairs) */
		float s4[8];
		int ix[8];
		for (int b = 0; b < 8; b++) {
			int j = b;
			while (j > 0 && s4[j - 1] < e[b]) { s4[j] = s4[j - 1]; ix[j] = ix[j - 1]; j--; }
			s4[j] = e[b];
			ix[j] = b;
		}
		int pid = -1;
		uint8_t m4 = 0;
		if (s4[3] >= 0.25f * thr * nz && s4[3] >= 2.0f * s4[4]) {
			for (int j = 0; j < 4; j++) m4 |= (uint8_t)(1 << ix[j]);
			pid = tii_main_id(m4);
			m = m4;
			on = s4[0] + s4[1] + s4[2] + s4[3];
		}
		tii_hit_t h = {c, pid, m, nb, db10(on / (pid >= 0 ? 4 : nb) / nz)};
		/* insert in descending snr_db order */
		int pos = n < max ? n : max;
		while (pos > 0 && out[pos - 1].snr_db < h.snr_db) {
			if (pos < max)
				out[pos] = out[pos - 1];
			pos--;
		}
		if (pos < max) {
			out[pos] = h;
			if (n < max)
				n++;
		}
	}
	return n;
}
