/* R3 automatic decimation: decisions (flowctl.h). Pure C, no hardware: also built on x86 by the model
 * fw/tools/csi_ring_host (host/tests/test_csi_ring_var.py). */
#include "flowctl.h"

u64 fc_worst(const struct fc_cfg *c, u32 k)
{
	if (c->g_n)                                 /* G: ≤ 2 bytes per element out of the Rice coder (16-bit elements) */
		return (u64)c->src * 2u / ((u64)c->g_n << k);
	return (u64)c->src >> k;                    /* raw: every N-th byte (or the mean of N), any input */
}

static int fits(const struct fc_cfg *c, u32 k, u32 cap)
{
	return fc_worst(c, k) * 100u <= (u64)cap * FC_FIT_PCT;
}

u32 fc_start_log2(const struct fc_cfg *c, u32 start_log2)
{
	u32 k = start_log2;

	while (k < c->max_log2 && !fits(c, k, c->cap0))
		k++;
	return k;
}

void fc_init(struct fc *f, const struct fc_cfg *c, u32 start_log2, u32 now)
{
	*f = (struct fc){ 0 };
	f->c = *c;
	f->log2 = fc_start_log2(c, start_log2);
	f->up_hold_ms = FC_UP_HOLD_MS;
	f->cap = c->cap0;
	f->t_change = f->t_busy = now;
}

/* 1-s window: the channel capacity (what went out while the channel was the bottleneck most of the window; otherwise it
 * only raises the estimate) and the CPU share. A lowered estimate goes back to the start value after 45 s. */
static void window(struct fc *f, const struct fc_in *in)
{
	u32 now = in->now, dt = now - f->w_t0, bps;

	if (dt < 1000u)
		return;
	bps = (u32)((u64)(in->bytes - f->w_bytes) * 1000u / dt);
	if (f->w_t0) {
		if (f->w_busy * 2 > f->w_n) {
			if (bps < f->cap)
				f->t_cap_low = now ? now : 1u;   /* not now | 1: one past now, and now − t wrapped (restored at once, the bug before T-035) */
			f->cap = bps;
		} else if (bps > f->cap)
			f->cap = bps;
		if (f->t_cap_low && f->cap < f->c.cap0 && now - f->t_cap_low >= FC_CAP_RESTORE_MS) {
			f->cap = f->c.cap0;
			f->t_cap_low = 0;
		}
	}
	f->cpu_pm = (u32)((u64)(in->cpu_us - f->w_cpu) / dt);
	f->w_t0 = now;
	f->w_bytes = in->bytes;
	f->w_cpu = in->cpu_us;
	f->w_busy = f->w_n = 0;
}

void fc_ring_restart(struct fc *f, u32 sent)
{
	f->b_down = 0;
	f->old_until = sent;
	f->lost = 0;                                /* csi_ring_start counts lost frames from 0 again */
}

int fc_step(struct fc *f, const struct fc_in *in)
{
	u32 now = in->now, occ, thr, b, eff, lost_new;
	int d = 0;

	/* the backlog: frames captured and not sent yet (waiting + taken by the sender). The ring loses the next frame when at a
	 * VSYNC it has no free slot besides the one being written: backlog nslots − 1. One frame of margin before that. */
	b = in->ready + in->taken;
	thr = in->nslots >= 4 ? in->nslots - 2 : in->nslots > 1 ? in->nslots - 1 : 1;
	lost_new = (s32)(in->lost - f->lost) > 0;   /* a G restart starts the ring (and its count) again: not a loss */
	f->lost = in->lost;
	eff = lost_new ? in->nslots : b;            /* a lost frame: the ring was full */
	if (b < f->b_down)
		f->b_down = b;                          /* the backlog went down after the last step: a new rise counts again */
	/* the channel is the bottleneck: a whole frame waits behind the one being sent (backlog ≥ 2), or the waiting frames fill
	 * most of the free slots (the rule before T-035; with the earlier step down the ready frames alone rarely get there) */
	occ = in->nslots > in->taken ? in->nslots - in->taken : 1;
	f->w_n++;
	if (b >= 2 || in->ready * 2 > occ) {
		f->t_busy = now;
		f->w_busy++;
	}
	if (!f->w_t0) {                             /* the first check starts the first window */
		f->w_t0 = now ? now : 1u;
		f->w_bytes = in->bytes;
		f->w_cpu = in->cpu_us;
	}
	window(f, in);
	if (f->up_hold_ms > FC_UP_HOLD_MS && now - f->t_change >= 4 * f->up_hold_ms && eff < thr) {
		f->up_hold_ms /= 2;                     /* long calm since the last change: let it try upward sooner again */
		f->t_change = now - f->up_hold_ms;
	}
	if (eff >= thr && (eff > f->b_down || lost_new) && (s32)(in->sent - f->old_until) >= 0) {
		if (f->log2 < f->c.max_log2) {
			u64 w = fc_worst(&f->c, f->log2);
			if (f->last_up && now - f->t_change < f->up_hold_ms && f->up_hold_ms < FC_UP_HOLD_MAX)
				f->up_hold_ms *= 2;             /* the last step up was too much */
			if (w < f->cap) {                   /* the old N did not go through: the channel carries less */
				f->cap = (u32)w;
				f->t_cap_low = now ? now : 1u;   /* not now | 1: one past now, and now − t wrapped (restored at once, the bug before T-035) */
			}
			f->log2++;
			f->last_up = 0;
			d = 1;
		}
		f->b_down = eff;                        /* also at the largest N: the next step needs a further rise */
		f->old_until = in->sent + in->taken;    /* the frames taken so far went at the old N */
	} else if (eff < thr && f->log2 && now - f->t_busy >= f->up_hold_ms && now - f->t_change >= f->up_hold_ms &&
		   fits(&f->c, f->log2 - 1, f->cap) && (f->c.g_n || f->cpu_pm * 2u <= FC_CPU_UP_PM)) {
		f->log2--;
		f->last_up = 1;
		f->b_down = 0;
		d = -1;
	}
	if (d) {
		f->t_change = now;
		f->t_busy = now;
	}
	return d;
}
