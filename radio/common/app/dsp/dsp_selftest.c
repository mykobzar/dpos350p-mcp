/* RADIO: self-test of the mixed build (soft + softfp/NEON). Complex multiply-accumulate (cmac) on NEON —
 * circular correlation of 64 complex samples x with 64 coefficients h, 8 outputs:
 *     y[m] = Σ_k x[(k + m) mod 64] · h[k],   m = 0…7.
 * Data — multiples of 1/16 in [−1, 1]: all products and sums are exactly representable in float32, so the result does not depend on
 * the order of additions, fused multiply-add (vmla/vfma) or NEON denormal flushing — it can be computed exactly on the PC
 * (check/dsp_ref.py) and compared. Checksum — FNV-1a over 16 integers 256·Re/Im y[m].
 * Check: NEON = scalar computation (same file, VFP) and = DSP_SELFTEST_EXPECT. */
#include <arm_neon.h>
#include "dsp.h"

#define N 64
#define M 8

static float xr[N], xi[N], hr[N], hi[N];

/* values −16…16 → /16; integer formulas, the same in dsp_ref.py */
static void fill(void)
{
	for (int k = 0; k < N; k++) {
		xr[k] = (float)((k * 7 + 3) % 33 - 16) / 16.0f;
		xi[k] = (float)((k * 11 + 5) % 33 - 16) / 16.0f;
		hr[k] = (float)((k * 13 + 1) % 33 - 16) / 16.0f;
		hi[k] = (float)((k * 5 + 9) % 33 - 16) / 16.0f;
	}
}

static void cmac_neon(int m, float *yr, float *yi)
{
	float32x4_t ar = vdupq_n_f32(0.0f), ai = vdupq_n_f32(0.0f);
	float tr[4], ti[4];

	for (int k = 0; k < N; k += 4) {
		for (int j = 0; j < 4; j++) {                    /* x shifted by m (circularly) — into a linear buffer */
			tr[j] = xr[(k + j + m) & (N - 1)];
			ti[j] = xi[(k + j + m) & (N - 1)];
		}
		float32x4_t a = vld1q_f32(tr), b = vld1q_f32(ti);
		float32x4_t c = vld1q_f32(&hr[k]), d = vld1q_f32(&hi[k]);
		ar = vmlaq_f32(ar, a, c);                        /* Re += xr·hr − xi·hi */
		ar = vmlsq_f32(ar, b, d);
		ai = vmlaq_f32(ai, a, d);                        /* Im += xr·hi + xi·hr */
		ai = vmlaq_f32(ai, b, c);
	}
	float32x2_t sr = vadd_f32(vget_low_f32(ar), vget_high_f32(ar));
	float32x2_t si = vadd_f32(vget_low_f32(ai), vget_high_f32(ai));
	*yr = vget_lane_f32(vpadd_f32(sr, sr), 0);
	*yi = vget_lane_f32(vpadd_f32(si, si), 0);
}

static void cmac_scalar(int m, float *yr, float *yi)
{
	float r = 0.0f, i = 0.0f;

	for (int k = 0; k < N; k++) {
		float a = xr[(k + m) & (N - 1)], b = xi[(k + m) & (N - 1)];
		r += a * hr[k] - b * hi[k];
		i += a * hi[k] + b * hr[k];
	}
	*yr = r;
	*yi = i;
}

static u32 fnv(u32 h, s32 v)
{
	for (int s = 0; s < 32; s += 8) {
		h ^= ((u32)v >> s) & 0xffu;
		h *= 16777619u;
	}
	return h;
}

int dsp_selftest(u32 *checksum)
{
	u32 h = 2166136261u;
	int same = 1;

	fill();
	for (int m = 0; m < M; m++) {
		float nr, ni, sr, si;
		cmac_neon(m, &nr, &ni);
		cmac_scalar(m, &sr, &si);
		if (nr != sr || ni != si)
			same = 0;
		h = fnv(h, (s32)(nr * 256.0f));
		h = fnv(h, (s32)(ni * 256.0f));
	}
	*checksum = h;
	return same && h == DSP_SELFTEST_EXPECT;
}
