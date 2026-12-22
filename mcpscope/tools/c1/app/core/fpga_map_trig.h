/* Trigger block V of scope9 (patch/fpga/scope9/blk/trig_blk.v, trig_unit.v; docs/55 §2, §4) through the register map:
 * base 0x0400, byte registers. Kept apart from fpga_map.c (same conventions: FM_UNSUPPORTED, fpga_map_kind()).
 * The block is not in scope9.v yet: FM_S9_TRIG = 0 → every call FM_UNSUPPORTED (as FM_S9_RING for the ring). scope8 has no
 * such block (its single level register 0x70 stays in trig.c). */
#pragma once
#include "hw.h"

#ifndef FM_S9_TRIG
#define FM_S9_TRIG 0
#endif
#define FM_TRIG_BASE 0x0400u

struct fm_trig_unit {                   /* one unit A or B: 0x10 + 16·u .. (docs/55 §4) */
	u8 typ;                             /* 0 edge, 1 window, 2 width, 3 runt, 4 timeout, 5 slope, 6 logic */
	u8 pol, esel, sub, src;             /* +1: bit0 pol, 2:1 esel (0 ↑ 1 ↓ 2 any), 4:3 sub, 5 src (1 = CH2 in two-channel mode) */
	u8 cmode;                           /* +2: 0 any, 1 > T1, 2 < T2, 3 T1 < w < T2 */
	u8 lgc;                             /* +3: 0 aen, 1 ainv, 2 ben, 3 binv, 4 OR */
	u8 lu, ll, hyst, lq;                /* +4..+7 codes */
	u32 t1, t2;                         /* +8, +12: samples of the channel, LE */
};
struct fm_trig_cfg {
	u8 seq, seq_cnt, hold_cnt;          /* ctrl bits 1, 2, 3 (bit 0 enable is set by fm_trig_set) */
	u32 hold;                           /* 0x30: words (≥ 12 effective) or events (hold_cnt) */
	u32 seqd;                           /* 0x34: A→B delay in words, or N (seq_cnt) */
	struct fm_trig_unit a, b;
};
struct fm_trig_res { u32 count, frac256, fv, forced; u64 samp; };

int fm_trig_caps(u32 *caps);            /* 0x50: bit0 unit A, bit1 unit B */
int fm_trig_set(const struct fm_trig_cfg *c);   /* disable, write A, B, hold, seqd, then enable */
int fm_trig_off(void);
int fm_trig_force(void);                /* 0x38: fire on the current word, no fraction, forced */
int fm_trig_read(struct fm_trig_res *r);  /* 0x40.. count (snapshot), 0x48 frac + 0x49.. sample + 0x4F flags (snapshot) */
