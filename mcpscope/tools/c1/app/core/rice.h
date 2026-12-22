/* Lossless block-Rice encoder for 8-bit samples, bit-exact with fpga/scope9/rice_ref.py and rice_enc.v
 * (stream format: fpga/scope9/rice_enc.md §2). One call = one packet: header word, up to 16 blocks of 64 samples,
 * END + zero pad to 32 bits. Packets are independent (predictor history 0 at the start), so a DPS2 block can carry
 * any whole number of them. No division, no tables. Vector pass per 64-sample block (NEON on the A7, rice.c header). */
#pragma once
#ifdef RICE_HOST
#include <stdint.h>
typedef uint8_t u8; typedef uint32_t u32; typedef uint64_t u64; typedef int32_t s32;
#else
#include "hw.h"
#endif

#define RICE_BLOCK        64u
#define RICE_PKT_SAMPLES  1024u           /* 16 blocks */
#define RICE_PKT_MAX      1040u           /* worst case: 32 + 16 × (4 + 64 × 8) + 4 bits = 1037 B, rounded to words */

struct rice_cfg {
	u32 bits;                             /* B, 4..8: output resolution (+half step, shift, saturate) */
	u32 order;                            /* predictor 0, 1, 2 */
	u32 mid;                              /* 8-bit middle subtracted after quantization (128 = centre; 0 = none) */
};

/* Encode n samples (1..RICE_PKT_SAMPLES) of x. seq: number of the first 64-sample block of this packet in the stream
 * (written mod 2^16 into the header). Writes big-endian 32-bit words to out (≥ RICE_PKT_MAX bytes); returns bytes. */
u32 rice_packet(const struct rice_cfg *c, const u8 *x, u32 n, u32 seq, u8 *out);

/* Same, but stop before the 64-sample block that would make the packet longer than max bytes: the packet then holds
 * fewer blocks (the format allows any number 1..16; the next packet restarts with history 0). *used = samples encoded,
 * 0 (and return 0) if not even the first block fits. out must have room for max + RICE_FIT_SLACK bytes. */
#define RICE_FIT_SLACK    136u            /* a block written and then taken back: ≤ 10 + 4 + 64 × 16 bits */
u32 rice_packet_fit(const struct rice_cfg *c, const u8 *x, u32 n, u32 seq, u8 *out, u32 max, u32 *used);

/* Enable the FPU/NEON (CPACR cp10/cp11, FPEXC.EN) when rice.c is built with NEON; no-op otherwise. Call once before use. */
void rice_simd_init(void);
