/* Decimation of a CSI frame in place on the CPU (R3 automatic decimation, stream.c decimate; docs/51 1.6): N = 2^sh bytes →
 * one (the first, or the mean rounded). r2b: the byte loop took ~1 ms per 258 KB frame — at 460 frames/s half of the CPU, and
 * the stream overflowed after the rate settled. Here 16 outputs per step with GCC generic vectors (byte shuffles = vtbl;
 * u16 shuffles are avoided — GCC lowers them to scalar code on ARMv7; the mean adds offset picks widened to u16, N ≥ 16 sums
 * with 32-bit words) (NEON on the device,
 * built with -mfpu=neon like rice.c; SSE on the PC for the host test, host/tests/test_decim.py) — every input byte is
 * still read once (the DRAM read is the floor), the work per byte is a few vector instructions instead of a loop.
 * In place is safe: output i is written after inputs [16·2^sh·(i/16), …) of its own step were loaded, and i < input index. */
#include "hw.h"
#include "decim.h"

typedef u8 v16 __attribute__((vector_size(16)));
typedef u16 w16 __attribute__((vector_size(32)));     /* 16 × u16 (two q registers) */

static inline v16 ld(const u8 *p) { v16 v; __builtin_memcpy(&v, p, 16); return v; }
static inline void st16(u8 *p, v16 v) { __builtin_memcpy(p, &v, 16); }

static const v16 EV = { 0, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 22, 24, 26, 28, 30 };
static const v16 OD = { 1, 3, 5, 7, 9, 11, 13, 15, 17, 19, 21, 23, 25, 27, 29, 31 };

/* bytes r, r + 2^sh, r + 2·2^sh … (16 of them) of 16·2^sh bytes at p (sh 1..4): halving stages, each takes the evens or the
 * odds by one bit of r — only byte shuffles of 16 lanes (one vtbl each on NEON) */
static v16 pick_off(const u8 *p, u32 sh, u32 r)
{
	v16 a[16];
	u32 n = 1u << sh, i, k, bit = 0;

	for (i = 0; i < n; i++)
		a[i] = ld(p + 16 * i);
	for (k = n; k > 1; k >>= 1, bit++)
		for (i = 0; i < k / 2; i++)
			a[i] = (r >> bit) & 1 ? __builtin_shuffle(a[2 * i], a[2 * i + 1], OD) : __builtin_shuffle(a[2 * i], a[2 * i + 1], EV);
	return a[0];
}

/* sum of 2^sh consecutive bytes (sh ≥ 4) with 32-bit words: two 16-bit lanes per word */
static u32 sum_swar(const u8 *p, u32 n)
{
	u32 acc = 0, i, w;

	for (i = 0; i < n; i += 4) {
		__builtin_memcpy(&w, p + i, 4);
		acc += (w & 0x00FF00FFu) + ((w >> 8) & 0x00FF00FFu);
	}
	return (acc & 0xFFFFu) + (acc >> 16);
}

u32 decim_inplace(u8 *d, u32 len, u32 sh, int pick)
{
	u32 n = len >> sh, k = 1u << sh, o = 0, j;

	if (!sh)
		return len;
	if (pick && sh <= 4)
		for (; (o + 16) * k <= len; o += 16)
			st16(d + o, pick_off(d + o * k, sh, 0));
	else if (!pick && sh <= 3) {                /* sums of the 2^sh offset picks, widened to u16 (no u16 shuffles) */
		for (; (o + 16) * k <= len; o += 16) {
			w16 acc = (w16){ 0 } + (u16)(k >> 1);
			for (u32 r = 0; r < k; r++)
				acc += __builtin_convertvector(pick_off(d + o * k, sh, r), w16);
			st16(d + o, __builtin_convertvector(acc >> sh, v16));
		}
	} else if (!pick && sh <= 8) {              /* N 16…256: word sums — each 16-bit lane gets N/2 bytes: ≤ 128 × 255 = 32 640 */
		for (; o < n; o++)
			d[o] = (u8)((sum_swar(d + (o << sh), k) + (k >> 1)) >> sh);
	}
	for (; o < n; o++) {                        /* the rest (and N > 16 pick / N > 256 mean): plain loop */
		if (pick)
			d[o] = d[o << sh];
		else {
			u32 a = 0;
			for (j = 0; j < k; j++)
				a += d[(o << sh) + j];
			d[o] = (u8)((a + (k >> 1)) >> sh);
		}
	}
	return n;
}
