/* R4-a. RS(120,110): syndromes, Berlekamp-Massey, Chien, Forney. Port of the model's dab_std.rs_decode. */
#include "dab_rs.h"

static uint8_t EXP[512];
static uint8_t LOG[256];

void dab_rs_init(void)
{
	int x = 1;
	for (int i = 0; i < 255; i++) {
		EXP[i] = (uint8_t)x;
		LOG[x] = (uint8_t)i;
		x <<= 1;
		if (x & 0x100)
			x ^= 0x11D;
	}
	for (int i = 255; i < 512; i++)
		EXP[i] = EXP[i - 255];
}

static uint8_t gmul(uint8_t a, uint8_t b) { return (a && b) ? EXP[LOG[a] + LOG[b]] : 0; }
static uint8_t gpow(int e) { e %= 255; if (e < 0) e += 255; return EXP[e]; }

int dab_rs_decode(uint8_t cw[120])
{
	enum { N = 120, R = 10 };
	uint8_t S[R];
	int any = 0;
	for (int j = 0; j < R; j++) {
		uint8_t s = 0;
		for (int p = 0; p < N; p++)              /* Horner: S_j = Σ c_p a^{j·(N-1-p)} */
			s = (uint8_t)(gmul(s, EXP[j]) ^ cw[p]);
		S[j] = s;
		any |= s;
	}
	if (!any)
		return 0;
	uint8_t lam[R + 2] = {1}, b[R + 2] = {1}, t[R + 2];
	int L = 0, m = 1;
	uint8_t bb = 1;
	for (int r = 0; r < R; r++) {
		uint8_t d = S[r];
		for (int i = 1; i <= L; i++)
			d ^= gmul(lam[i], S[r - i]);
		if (!d) {
			m++;
			continue;
		}
		uint8_t coef = gmul(d, EXP[255 - LOG[bb]]);
		for (int i = 0; i < R + 2; i++)
			t[i] = lam[i];
		for (int i = 0; i + m < R + 2; i++)
			t[i + m] ^= gmul(coef, b[i]);
		if (2 * L <= r) {
			for (int i = 0; i < R + 2; i++)
				b[i] = lam[i];
			L = r + 1 - L;
			bb = d;
			m = 1;
		} else
			m++;
		for (int i = 0; i < R + 2; i++)
			lam[i] = t[i];
	}
	if (L > R / 2)
		return -1;
	int errs[R], ne = 0;
	for (int p = 0; p < N; p++) {               /* Chien over the 120 real positions */
		int xinv = (255 - (N - 1 - p)) % 255;
		uint8_t v = 0;
		for (int i = 0; i <= L; i++)
			if (lam[i])
				v ^= gpow(LOG[lam[i]] + i * xinv);
		if (!v) {
			if (ne == R)
				return -1;
			errs[ne++] = p;
		}
	}
	if (ne != L)
		return -1;
	uint8_t om[R] = {0};
	for (int i = 0; i < R; i++)
		for (int j = 0; j <= L && i + j < R; j++)
			om[i + j] ^= gmul(S[i], lam[j]);
	for (int k = 0; k < ne; k++) {
		int p = errs[k], pos = N - 1 - p;
		int lxinv = (255 - pos) % 255;
		uint8_t num = 0, den = 0;
		for (int i = 0; i < R; i++)
			if (om[i])
				num ^= gmul(om[i], gpow(i * lxinv));
		for (int i = 1; i <= L; i += 2)
			if (lam[i])
				den ^= gmul(lam[i], gpow((i - 1) * lxinv));
		if (!den)
			return -1;
		uint8_t e = gmul(gmul(num, EXP[255 - LOG[den]]), EXP[pos]);
		cw[p] ^= e;
	}
	return ne;
}
