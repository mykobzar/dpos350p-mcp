/* R4-g. Viterbi K=7, 64 states, rate 1/4, soft input int8 — NEON. Bit-exact = dab_viterbi (dab_vit.c):
   the same int16 metrics modulo 2^16 (instead of renormalisation: metric spread < 2^15, see dab_vit.c — the comparison
   (int16)(c1 − c0) > 0 is correct even on overflow), the same tie rule (c0 is taken), the same traceback.
   "Butterfly": ns = j and ns = j+32 (j = 0…31) come from predecessors 2j and 2j+1. For the DAB code (133,171,145,133) all 4 polynomials
   have taps on the outermost bits, so the branch outputs r^1 and r^64 are the inverse of the outputs of r, the branch metric changes sign:
     c0(j) = pm[2j] + B[j],  c1(j) = pm[2j+1] − B[j],  c0(j+32) = pm[2j] − B[j],  c1(j+32) = pm[2j+1] + B[j],
   B[j] = Σ_k ±y_k over the output of branch 2j. This is checked against dab_conv_out on every call (otherwise — the scalar path).
   8 states per int16x8 vector: 4 vectors per half, per step ≈ 16 vmla (B) + 8×(2 add/sub, sub, cgt, bsl) + packing
   of decisions (vmovn/vand/vpadd → 8 bytes = dec[t][0..1]). Metrics are in memory (L1), the vld2 load directly separates
   even/odd states (no vuzp and no register spills). */
#include "dab_vit_neon.h"
#include "dab_vit.h"
#include "dab_tab.h"
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#else
#include "neon_host.h"
#endif

void dab_viterbi_neon(const int8_t *mother, int nsteps, uint32_t (*dec)[2], uint8_t *out)
{
	int16_t sg[4][32] __attribute__((aligned(16)));          /* sign ±1 of bit k of the output of branch 2j */
	for (int j = 0; j < 32; j++) {
		int o = dab_conv_out[2 * j];
		if (dab_conv_out[2 * j + 1] != (o ^ 15) || dab_conv_out[64 + 2 * j] != (o ^ 15) ||
		    dab_conv_out[64 + 2 * j + 1] != o) {
			dab_viterbi(mother, nsteps, dec, out);            /* different code structure — not our case */
			return;
		}
		for (int k = 0; k < 4; k++)
			sg[k][j] = (o >> (3 - k) & 1) ? -1 : 1;
	}
	static const uint8_t wbits[8] = {1, 2, 4, 8, 16, 32, 64, 128};
	const uint8x8_t w = vld1_u8(wbits);
	const int16x8_t zero = vdupq_n_s16(0);
	int16_t pmA[64] __attribute__((aligned(16))), pmB[64] __attribute__((aligned(16)));
	int16_t *pm = pmA, *npm = pmB;
	for (int s = 0; s < 64; s++)
		pm[s] = s ? -8192 : 0;                                /* start from state 0 (as dab_vit.c) */
	for (int t = 0; t < nsteps; t++) {
		const int8_t *y = mother + 4 * t;
		const int16x8_t y0 = vdupq_n_s16(y[0]), y1 = vdupq_n_s16(y[1]), y2 = vdupq_n_s16(y[2]), y3 = vdupq_n_s16(y[3]);
		uint8x8_t ml[4], mh[4];
		for (int k = 0; k < 4; k++) {                         /* 8 "butterflies": j = 8k…8k+7 */
			int16x8x2_t p = vld2q_s16(pm + 16 * k);           /* val[0] = pm[2j], val[1] = pm[2j+1] */
			int16x8_t b = vmulq_s16(vld1q_s16(sg[0] + 8 * k), y0);
			b = vmlaq_s16(b, vld1q_s16(sg[1] + 8 * k), y1);
			b = vmlaq_s16(b, vld1q_s16(sg[2] + 8 * k), y2);
			b = vmlaq_s16(b, vld1q_s16(sg[3] + 8 * k), y3);
			int16x8_t c0 = vaddq_s16(p.val[0], b), c1 = vsubq_s16(p.val[1], b);
			uint16x8_t d = vcgtq_s16(vsubq_s16(c1, c0), zero);
			vst1q_s16(npm + 8 * k, vbslq_s16(d, c1, c0));
			ml[k] = vand_u8(vmovn_u16(d), w);
			c0 = vsubq_s16(p.val[0], b);
			c1 = vaddq_s16(p.val[1], b);
			d = vcgtq_s16(vsubq_s16(c1, c0), zero);
			vst1q_s16(npm + 32 + 8 * k, vbslq_s16(d, c1, c0));
			mh[k] = vand_u8(vmovn_u16(d), w);
		}
		uint8x8_t ql = vpadd_u8(vpadd_u8(ml[0], ml[1]), vpadd_u8(ml[2], ml[3]));
		uint8x8_t qh = vpadd_u8(vpadd_u8(mh[0], mh[1]), vpadd_u8(mh[2], mh[3]));
		vst1_u8((uint8_t *)dec[t], vpadd_u8(ql, qh));          /* bytes 0-3 → dec[t][0], 4-7 → dec[t][1] (LE) */
		int16_t *tp = pm;
		pm = npm;
		npm = tp;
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
