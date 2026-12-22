/* scope9: the agreed trigger description (docs/45 §0.3a, trig.h) → registers of block V (fpga_map_trig.h, docs/55 §2, §4).
 * Pure function (no bus, no other state): host/tests/test_trig_s9.py checks it against ref_blk.py. Block limits are refused
 * here with a reason; levels come in already converted (codes ×256, trig.c). */
#include "hw.h"
#include "proto.h"
#include "trig.h"
#include "fpga_map_trig.h"

#define TMO_MIN 15u                     /* timeout / «outside longer than T»: exact only for T ≥ 15 samples (docs/55 §2.2) */

static u8 code8(s32 q8) { s32 c = (q8 + 128) >> 8; return (u8)(c < 0 ? 0 : c > 255 ? 255 : c); }

/* ns → samples of the channel (rate per channel: full with one channel, half with two), rounded; 0 = too small */
static int samples(u32 ns, u32 ksps_ch, u32 *out, const char **why)
{
	u64 s = ((u64)ns * ksps_ch + 500000u) / 1000000u;
	if (!s) {
		*why = "time shorter than one sample at this rate";
		return E_RANGE;
	}
	if (s > 0xFFFFFFFFu) {
		*why = "time longer than 2^32 samples";
		return E_RANGE;
	}
	*out = (u32)s;
	return OK;
}

static u32 words(u64 ns, u32 ksps)                  /* ns → words of 16 full-rate samples, rounded up */
{
	u64 w = (ns * ksps + 16000000u - 1) / 16000000u;
	return w > 0xFFFFFFFFu ? 0xFFFFFFFFu : (u32)w;
}

static int cmp(const struct trig_cond *k, u32 ksps_ch, struct fm_trig_unit *u, const char **why)
{
	int e;
	switch (k->sub) {
	case TC_GT:
		u->cmode = 1;
		return samples(k->t1_ns, ksps_ch, &u->t1, why);
	case TC_LT:                                     /* the block takes "< T" from T2 */
		u->cmode = 2;
		return samples(k->t1_ns, ksps_ch, &u->t2, why);
	default:
		u->cmode = 3;
		if ((e = samples(k->t1_ns, ksps_ch, &u->t1, why)) || (e = samples(k->t2_ns, ksps_ch, &u->t2, why)))
			return e;
		if (u->t2 <= u->t1 + 1) {
			*why = "between: t2 must be at least 2 samples above t1 at this rate";
			return E_RANGE;
		}
		return OK;
	}
}

static int unit(const struct trig_cond *k, const s32 cv[4], u32 chmode, u32 ksps_ch, struct fm_trig_unit *u, const char **why)
{
	int e;

	memset(u, 0, sizeof *u);
	u->typ = k->type;
	u->src = chmode == 0 ? k->src : 0;              /* one channel: its samples are the block's "CH1" input */
	u->lu = code8(cv[0]);                           /* level a; two-level types below put it into L */
	u->hyst = code8(cv[2]);
	switch (k->type) {
	case TT_EDGE:
		u->esel = k->slope;
		return OK;
	case TT_WINDOW:
		u->ll = code8(cv[0]);
		u->lu = code8(cv[1]);
		if (k->sub == TW_INSIDE_T) {
			*why = "scope9: window «inside longer than T» is not in the block (enter, exit, outside longer than T)";
			return E_UNSUPPORTED;
		}
		u->sub = k->sub;
		if (k->sub == TW_OUTSIDE_T) {
			if ((e = samples(k->t1_ns, ksps_ch, &u->t1, why)))
				return e;
			if (u->t1 < TMO_MIN) {
				*why = "scope9: «outside longer than T» needs T >= 15 samples (docs/55 §2.2)";
				return E_RANGE;
			}
		}
		return OK;
	case TT_PULSE:
		if (k->slope == TS_ANY) {
			*why = "scope9: pulse polarity rise (positive) or fall (negative), not any";
			return E_UNSUPPORTED;
		}
		u->pol = k->slope == TS_FALL;
		return cmp(k, ksps_ch, u, why);
	case TT_RUNT:
	case TT_SLOPE:
		if (k->slope == TS_ANY) {
			*why = "scope9: runt / slope direction rise or fall, not any";
			return E_UNSUPPORTED;
		}
		u->pol = k->slope == TS_FALL;
		u->ll = code8(cv[0]);
		u->lu = code8(cv[1]);
		if (k->type == TT_RUNT && !k->t1_ns)
			return OK;                              /* cmode 0: no width condition */
		return cmp(k, ksps_ch, u, why);
	case TT_TIMEOUT:
		u->esel = k->slope;                         /* which edges restart the timer */
		if ((e = samples(k->t1_ns, ksps_ch, &u->t1, why)))
			return e;
		if (u->t1 < TMO_MIN) {
			*why = "scope9: timeout needs T >= 15 samples (docs/55 §2.2)";
			return E_RANGE;
		}
		return OK;
	case TT_LOGIC:
		/* a = source above U (st_src), b = other channel above Q (st_other); edge of U while q (sub 0) or q became true (1) */
		u->sub = k->slope == TS_NONE ? 1 : 0;
		u->esel = k->slope == TS_NONE ? 0 : k->slope;
		u->lgc = (u8)((k->st_src != TL_ANY) | (k->st_src == TL_BELOW) << 1 | (k->st_other != TL_ANY) << 2 |
		              (k->st_other == TL_BELOW) << 3 | (k->op ? 16 : 0));
		u->lq = code8(cv[3]);
		return OK;
	}
	*why = "unknown trigger type";
	return E_BAD_ARG;
}

int trig_s9_build(const struct trig_cfg *c, const s32 cv[8], u32 chmode, u32 rate_ksps, struct fm_trig_cfg *o, const char **why)
{
	u32 ksps_ch = chmode == 0 ? rate_ksps / 2 : rate_ksps;
	int e;

	memset(o, 0, sizeof *o);
	if (c->coupling != TCPL_DC) {
		*why = "scope9: trigger filter (LF/HF reject) is not in the block yet (docs/55 §2.3)";
		return E_UNSUPPORTED;
	}
	if (c->delay_ns) {
		*why = "scope9: delay after the trigger is the ring's (post-trigger, block Д) — not set from here yet";
		return E_UNSUPPORTED;
	}
	if ((e = unit(&c->a, cv, chmode, ksps_ch, &o->a, why)))
		return e;
	if (c->seq) {
		if ((e = unit(&c->b, cv + 4, chmode, ksps_ch, &o->b, why)))
			return e;
		if (c->b_delay_ns && c->b_count > 1) {
			*why = "scope9: A→B with a delay or the N-th B event, not both";
			return E_UNSUPPORTED;
		}
		o->seq = 1;
		o->seq_cnt = c->b_count > 1;
		o->seqd = o->seq_cnt ? c->b_count : words(c->b_delay_ns, rate_ksps);
	}
	if (c->holdoff_events) {
		o->hold_cnt = 1;
		o->hold = c->holdoff_events;
	} else
		o->hold = words(c->holdoff_ns, rate_ksps); /* the block keeps at least 12 words (≈ 200 ns) itself */
	return OK;
}
