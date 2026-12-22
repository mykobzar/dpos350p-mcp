/* P-9 B1a: frame accounting of the FAST series — see series_acct.h. Integers only, no hardware. */
#include "series_acct.h"

#define M40 ((1ull << 40) - 1u)

void sa_init(struct sa *a, u32 n, int ring, u32 ksps)
{
	memset(a, 0, sizeof *a);
	a->n = n > CSI_SER_MAX ? CSI_SER_MAX : n;
	a->ring = ring != 0;
	a->ksps = ksps;
}

int sa_header_ok(const u8 *h)
{
	u8 x = 0;

	for (u32 i = 0; i < 15; i++)
		x ^= h[i];
	return h[0] == 0x46 && h[1] == 0x23 && h[2] == 0x13 && x == h[15];
}

/* 40-bit timestamp → 64-bit: the one nearest to the expected (previous + CPU time between frames × input words per 24 MHz tick:
 * ksps × 1000 / 16 / 24 000 000 = ksps / 384 000). The first frame — as is (upper bits 0: the app does not know the start
 * of the FPGA design count 🟡). Without a frequency (TB_SET not set) — the nearest to the previous. */
static u64 extend(struct sa *a, u64 t40, u64 t_done)
{
	u64 e, x;

	if (!a->have_ts) {
		a->have_ts = 1;
		x = t40;
	} else {
		e = a->ts_prev;
		if (a->ksps && t_done && a->t_prev && t_done > a->t_prev)
			e += (t_done - a->t_prev) * a->ksps / 384000u;
		x = (e & ~M40) | t40;
		if (x > e && x - e > (1ull << 39) && x >= (1ull << 40))
			x -= 1ull << 40;
		else if (e > x && e - x > (1ull << 39))
			x += 1ull << 40;
	}
	a->ts_prev = x;
	if (t_done)
		a->t_prev = t_done;
	return x;
}

static void keep(struct sa *a, u32 slot, const u8 *h, u32 marks, u64 ts, u32 rno, u32 lost)
{
	struct sa_ent *e;

	if (!a->n)
		return;
	if (a->kept < a->n)
		e = &a->ent[(a->head + a->kept++) % a->n];
	else if (a->ring) {
		e = &a->ent[a->head];
		a->head = (a->head + 1u) % a->n;
	} else {
		a->over++;                              /* first N: an extra frame (the FPGA design did not stop after N) — not stored */
		return;
	}
	e->ts = ts;
	e->slot = (u16)slot;
	e->rno = rno;
	e->no = h ? (u16)(h[4] | h[5] << 8) : 0;
	e->hflags = h ? h[3] : 0;
	e->marks = (u8)marks;
	e->lost = (u16)(lost > 0xFFFFu ? 0xFFFFu : lost);
}

u32 sa_frame(struct sa *a, u32 slot, const u8 *h, u32 ring_no, u32 csi_flags, u64 t_done)
{
	u32 m = SA_M_NOMEAS, no, d, rd, lost = 0;

	a->total++;
	if (!h) {                                   /* ring: the slot already holds a newer frame — the frame is gone (and is not among the last N) */
		a->reused++;
		a->skipped++;
		return 0;
	}
	if (csi_flags & 1u) {
		m |= SA_M_FIFO;
		a->fifo++;
	}
	if (!sa_header_ok(h)) {                     /* A8.5: stays in the series with a mark; its number and timestamp are not used */
		m |= SA_M_BADHDR;
		a->bad_hdr++;
		a->doubtful++;
		a->skipped++;
		keep(a, slot, h, m, 0, ring_no, 0);
		return m;
	}
	no = h[4] | (u32)h[5] << 8;
	if (h[3] & 0x08)
		a->bit3++;
	if (h[3] & 0x10)
		a->bit4++;
	if (h[3] & 0x40)
		a->bit6++;
	if (!a->have_prev) {
		a->have_prev = 1;
		a->fpga_frames = 1;
	} else {
		d = (no - a->prev_no) & 0xFFFFu;
		rd = ring_no - a->prev_ring;
		if (!d) {                               /* the same segment unloaded again (B4 item 4): extra VSYNC, same number */
			m |= SA_M_DUP;
			a->dup++;
			a->prev_ring = ring_no;
			a->skipped = 0;
			goto counted;
		}
		if (d >= 0x8000u) {                     /* backwards: number out of order — count again from it */
			m |= SA_M_ORDER | SA_M_UNSURE;
			a->order++;
			a->mism++;
		} else {
			a->fpga_frames += d;
			if (d - 1u >= a->skipped) {
				lost = d - 1u - a->skipped;
				a->gaps += lost;                /* lost between the FPGA design and the CPU (merge, spare slot, bus) */
			}
			else {
				m |= SA_M_UNSURE;               /* more frames without a number than the gap: the count does not add up */
				a->mism++;
			}
			if (rd != d) {                      /* CSI count (VSYNC) ≠ the FPGA design numbers */
				m |= SA_M_UNSURE;
				a->mism++;
			}
		}
	}
	a->prev_no = no;
	a->prev_ring = ring_no;
	a->skipped = 0;
counted:
	if ((h[3] & 0x50) || (m & (SA_M_FIFO | SA_M_ORDER | SA_M_DUP)))
		a->doubtful++;
	{
		u64 t40 = 0;
		for (u32 i = 0; i < 5; i++)
			t40 |= (u64)h[6 + i] << (8 * i);
		a->ts_last = extend(a, t40, t_done);
	}
	keep(a, slot, h, m, a->ts_last, ring_no, lost);
	return m;
}

const struct sa_ent *sa_kept(const struct sa *a, u32 i)
{
	return i < a->kept ? &a->ent[(a->head + i) % a->n] : 0;
}
