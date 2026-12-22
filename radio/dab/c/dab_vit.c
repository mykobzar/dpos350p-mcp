/* R4-a. Viterbi (scalar; the "butterfly" layout is ready for NEON). Port of the model's dab_std.viterbi:
   state = last 6 input bits, new bit → bit 5; ns ← s0 = (ns&31)<<1 | {0,1}, input = ns>>5. */
#include "dab_vit.h"
#include "dab_tab.h"

void dab_viterbi(const int8_t *mother, int nsteps, uint32_t (*dec)[2], uint8_t *out)
{
	int16_t pm[64], npm[64];
	for (int s = 0; s < 64; s++)
		pm[s] = s ? -8192 : 0;              /* start from state 0; modulo headroom: 8192 + 6·1016 < 32768 */
	for (int t = 0; t < nsteps; t++) {
		const int8_t *y = mother + 4 * t;
		int16_t bm[16];                     /* branch metric for the 4 output bits c (b0 — most significant) */
		for (int c = 0; c < 16; c++)
			bm[c] = (int16_t)(((c & 8) ? -y[0] : y[0]) + ((c & 4) ? -y[1] : y[1]) +
			                  ((c & 2) ? -y[2] : y[2]) + ((c & 1) ? -y[3] : y[3]));
		uint32_t d0 = 0, d1 = 0;
		for (int ns = 0; ns < 64; ns++) {
			int s0 = (ns & 31) << 1, r0 = (ns >> 5) << 6 | s0;
			int16_t c0 = (int16_t)(pm[s0] + bm[dab_conv_out[r0]]);
			int16_t c1 = (int16_t)(pm[s0 | 1] + bm[dab_conv_out[r0 | 1]]);
			int d = (int16_t)(c1 - c0) > 0;
			npm[ns] = d ? c1 : c0;
			if (ns < 32)
				d0 |= (uint32_t)d << ns;
			else
				d1 |= (uint32_t)d << (ns - 32);
		}
		dec[t][0] = d0;
		dec[t][1] = d1;
		for (int s = 0; s < 64; s++)
			pm[s] = npm[s];
	}
	int nb = nsteps - 6;
	for (int i = 0; i < (nb + 7) / 8; i++)
		out[i] = 0;
	int st = 0;
	for (int t = nsteps - 1; t >= 0; t--) {
		if (t < nb && (st >> 5))
			out[t >> 3] |= (uint8_t)(0x80 >> (t & 7));
		int d = (st < 32 ? dec[t][0] >> st : dec[t][1] >> (st - 32)) & 1;
		st = ((st & 31) << 1) | d;
	}
}

int dab_previt_errors(const int8_t *mother, int nsteps, const uint8_t *bits, uint8_t *scratch)
{
	dab_conv_encode(bits, nsteps - 6, scratch);
	int e = 0;
	for (int i = 0; i < 4 * nsteps; i++)
		if (mother[i])
			e += scratch[i] != (mother[i] < 0);
	return e;
}
