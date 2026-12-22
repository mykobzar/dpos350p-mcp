/* P-9 B1a: a FAST frame series on the PC — the real mcpscope/tools/c1/app/core/fpga_csi.c (series mode, csi_ring_start_series)
 * and series_acct.c (the app's frame accounting) in the bench world of irq.c (the handler preempts the consumer at random points, interrupt
 * latency 0…0.9 of a period, the CSI counts VSYNCs itself). The world writes the FPGA design's frame header at the frame start (number = base + design
 * frame number modulo 65 536, tag = the input word at the frame start), on request with a corrupted checksum; the design stops after N frames
 * (0x0654, first N). Checks of the world (independent of the app code):
 *   held_bad — the CSI took (VSYNC) a slot holding a frame the series must keep (first N: any written one; ring: any of the
 *     last N written);
 *   bad_no — the number in the header ≠ the design number for the ring number (wrong frame), except deliberately corrupted ones;
 *   writing — a frame handed out while the CSI is writing it; dup — a ring number handed out twice;
 *   kept_bad — the series table at the end ≠ the last N (first N) frames written by the world.
 * One JSON line per case (host/tests/test_series_level_pending.py, test_csi_ring_irq.py: a series of 10⁶ frames). */
#define IRQ_NO_MAIN
#include "irq.c"
#include "series_acct.h"

#define LOGN 4096u
static u32 hdr_base, corrupt_every, s_ring, s_n, s_nslots, s_fb, s_base, s_disc;
static u32 s_n1, s_base2, split_n1;              /* P-9 B1b: two chunks — slots 0 … n1 − 1 from s_base, the rest from s_base2 (split_n1 = 0: one) */
#define BASE2 0x42100000u                       /* second chunk (P-9-Z1 §3) */
static u32 sidx(u32 a) { return s_base2 && a >= s_base2 ? s_n1 + (a - s_base2) / s_fb : (a - s_base) / s_fb; }
static struct { u32 a, fn, no; } wlog[LOGN];     /* frames written into slots (world): address, design number, frame number */
static u32 wc_n, held_bad, corrupted, prev_latch;
static u8 sdone[CSI_SER_MAX];
static struct sa A;

static u32 fpga_no(u32 no) { return (hdr_base + no) & 0xFFFFu; }
static int corrupt_of(u32 no) { return corrupt_every && no % corrupt_every == corrupt_every / 2u; }

static void s_fd(u32 a, u32 no)
{
	u8 h[16], x = 0;
	u64 ts = (u64)no * 1000u + 7u;

	h[0] = 0x46; h[1] = 0x23; h[2] = 0x13; h[3] = 0;
	h[4] = (u8)fpga_no(no); h[5] = (u8)(fpga_no(no) >> 8);
	for (u32 i = 0; i < 5; i++)
		h[6 + i] = (u8)(ts >> (8 * i));
	h[11] = 0; h[12] = 0x10; h[13] = 0; h[14] = 0;
	for (u32 i = 0; i < 15; i++)
		x ^= h[i];
	h[15] = x;
	if (corrupt_of(no))
		h[15] ^= 0x5A;                          /* checksum byte 15 is wrong */
	memcpy((void *)(unsigned long)a, h, 16);
	if (a != s_disc) {
		wlog[wc_n % LOGN].a = a;
		wlog[wc_n % LOGN].fn = fpga_no(no);
		wlog[wc_n % LOGN].no = no;
		wc_n++;
		sdone[sidx(a)] = 1;
		if (corrupt_of(no))
			corrupted++;
	}
}

static void s_vs(u32 a, u32 no)
{
	(void)no;
	if (a == prev_latch)
		return;                                 /* merge (the interrupt was late by > a period): same slot — a loss, counted */
	prev_latch = a;
	if (a == s_disc)
		return;
	if (!s_ring) {
		if (sdone[sidx(a)])
			held_bad++;                         /* first N: a written frame is overwritten */
		return;
	}
	for (u32 k = 1; k <= s_n && k <= wc_n; k++)
		if (wlog[(wc_n - k) % LOGN].a == a)
			held_bad++;                         /* ring: one of the last N */
}

struct sres { u32 got, valid, reused, bad_no, writing, dup, kept_bad; };

static void take_all(struct sres *r, u32 *last_no, int *have_last, u32 budget)
{
	u32 slot, no, fl;
	u64 td;
	u8 h[16];

	for (u32 k = 0; k < budget; k++) {
		int g;
		in_ring = 1;
		g = csi_ser_take(&slot, &no, &fl, &td);
		in_ring = 0;
		if (!g)
			break;
		r->got++;
		if (*have_last && no == *last_no)
			r->dup++;
		*have_last = 1;
		*last_no = no;
		const u8 *hp = 0;
		if (!(fl & CSI_SER_REUSED)) {
			u32 a = csi_ser_addr(slot);
			memcpy(h, (void *)(unsigned long)a, 16);
			in_ring = 1;
			int v = csi_ser_valid(slot, no);
			in_ring = 0;
			if (v) {
				hp = h;
				r->valid++;
				if (writing && a == wr_addr)
					r->writing++;
				if (!corrupt_of(no) && (h[4] | (u32)h[5] << 8) != fpga_no(no))
					r->bad_no++;
			}
		}
		if (!hp)
			r->reused++;
		sa_frame(&A, slot, hp, no, fl & 0xFFu, td);
	}
}

/* name; total frames (ring) or N × repeats (first N); ring; N; lines; latency ‰; merges ‰; CSI counter; number base;
 * corrupt every k-th; the consumer takes once per lag passes; CNTBAD at frame */
static void sscen(const char *name, u32 frames, int ring, u32 n, u32 reps, u32 lines, u32 dmax, u32 pmerge, int cnt, u32 base,
                  u32 corr, u32 lag, u32 cntbad)
{
	struct sres R;
	struct csi_ring_stat rs;
	u32 lost = 0, missed = 0, gaps = 0, mism = 0, bad_hdr = 0, kept_tot = 0, total = 0, compl = 0, compl_disc = 0;
	u32 irqf = 0, vsr = 0, flags_or = 0, fdmin = ~0u, fdmax = 0, fdn = 0, bufa = 0, fpn = 0, fpmin = ~0u, fpmax = 0, reused_tot = 0, unrel = 0, marked_bad = 0;
	u32 order = 0, held_tot = 0, cor_tot = 0, fdz = 0, itz = 0, cntu = 0, misc_bad = 0, latt = 0;
	pthread_t th;

	memset(&R, 0, sizeof R);
	for (u32 rep = 0; rep < reps; rep++) {
		u32 last_no = 0, it = 0, last_take = 0;
		int have_last = 0;

		memset(regs, 0, sizeof regs);
		nregs = 0; shadow = stuck = 0; last_addr = 0; hw_acc = 0; hw_t_vs = now; cnt_on = (u32)cnt; cnt_bad_at = cntbad;
		*cell(CCU_MISC) = MISC_INIT;
		writing = 0; started = completed = completed_disc = real_merged = held_hit = 0; last_latched = 0; bufa_at_vs = 0;
		deliveries = irq_storm_loops = 0; n_held = 0; gic_dead = 0; line_on = 0; cpu_masked = 1; irq_fn = 0;
		var_mode = 0; dmax_x1000 = dmax; p_merge_x1000 = pmerge; stuck_at = 0;
		T = (u64)lines * CSI_LINE * 24000000u / 118750000u;
		s_ring = (u32)ring; s_n = n; s_nslots = ring ? n + 2u : n; s_fb = lines * CSI_LINE; s_base = CAP_BUF_LO;
		s_n1 = split_n1 && split_n1 < s_nslots ? split_n1 : s_nslots;
		s_base2 = s_n1 < s_nslots ? BASE2 : 0u;
		s_disc = s_base2 ? CAP_BUF_LO + s_n1 * s_fb : CAP_BUF_LO + s_nslots * s_fb;
		hdr_base = base; corrupt_every = corr; wc_n = 0; held_bad = 0; corrupted = 0; prev_latch = 0;
		memset(sdone, 0, sizeof sdone);
		fd_hook = s_fd; vs_hook = s_vs;
		w_stop_after = ring ? 0u : n;
		sa_init(&A, n, ring, 950000u);
		csi_ring_set_var(1);                    /* as series.c: the frame time is not constant (normal trigger mode) */
		csi_ring_set_rate(118750000u);
		if (s_base2 ? csi_ring_start_series2(lines, s_base, s_n1, s_base2, s_nslots, s_disc, ring)
		            : csi_ring_start_series(lines, s_base, s_nslots, s_disc, ring)) {
			printf("{\"case\":\"%s\",\"error\":\"start\"}\n", name);
			return;
		}
		run_gen = 1;
		pthread_create(&th, 0, gen, 0);
		for (;;) {
			if (ring ? completed + completed_disc >= frames : completed + completed_disc >= n && !writing)
				break;
			if (!lag || completed >= last_take + lag) {   /* lag: accounting takes frames no earlier than lag written frames later */
				take_all(&R, &last_no, &have_last, lag > 256u ? lag + 64u : 256u);   /* lag above 256: take everything accumulated */
				last_take = completed;
			}
			in_ring = 1;
			csi_ring_poll();
			in_ring = 0;
			it++;
			iter++;
		}
		run_gen = 0;
		pthread_join(th, 0);
		take_all(&R, &last_no, &have_last, ~0u);
		csi_ring_stat(&rs);
		csi_ring_stop();
		/* P-9 B: bit 31 of CCU 0x130 is set for the series (other bits as they were), after the stop — back to how it was before */
		misc_bad += rs.misc_before != MISC_INIT || rs.misc_after != (MISC_INIT | 0x80000000u) || *cell(CCU_MISC) != MISC_INIT;
		fdz += rs.fd_zero; itz += rs.itnl_zero; cntu += rs.cnt_used;
		if (rs.lat_max_ticks > latt)
			latt = rs.lat_max_ticks;
		if (rs.vs_bufa_max_us > bufa)
			bufa = rs.vs_bufa_max_us;
		take_all(&R, &last_no, &have_last, ~0u);
		/* series table = the last (ring) / first N frames written into slots by the world — by design number, in order */
		{
			/* world reference: frames still lying in their slots at the end (a merge overwrote a frame — it is gone), the last m */
			static u8 seen[CSI_SER_MAX];
			u32 m = A.kept, bad = 0, ref[CSI_SER_MAX], nr = 0;
			memset(seen, 0, sizeof seen);
			for (u32 k = wc_n; k > 0 && k + LOGN > wc_n && nr < m; k--) {
				u32 j = (k - 1u) % LOGN, si = sidx(wlog[j].a);
				if (!seen[si])
					ref[nr++] = j;
				seen[si] = 1;
			}
			if (nr != m)
				bad++;
			for (u32 i = 0; i < m && !bad; i++) {
				const struct sa_ent *e = sa_kept(&A, i);
				u32 j = ref[m - 1u - i];
				if (e->marks & SA_M_BADHDR) {
					marked_bad++;
					if (!corrupt_of(wlog[j].no))
						bad++;
				} else if (e->no != wlog[j].fn)
					bad++;
				if (csi_ser_addr(e->slot) != wlog[j].a)
					bad++;
			}
			R.kept_bad += bad;
		}
		lost += rs.lost; missed += rs.missed_vs; gaps += A.gaps; mism += A.mism; bad_hdr += A.bad_hdr; kept_tot += A.kept;
		total += A.total; compl += completed; compl_disc += completed_disc; irqf |= rs.irq_flags; vsr += rs.vs_resets;
		reused_tot += A.reused; order += A.order; held_tot += held_bad; cor_tot += corrupted;
		unrel += (A.mism || rs.vs_resets || (rs.irq_flags & (CSI_IRQ_NOCNT | CSI_IRQ_CNTBAD)) || A.order) ? 1u : 0u;
		flags_or |= rs.irq_flags;
		if (rs.fd_n) {
			fdn += rs.fd_n;
			if (rs.fd_min_ticks < fdmin)
				fdmin = rs.fd_min_ticks;
			if (rs.fd_max_ticks > fdmax)
				fdmax = rs.fd_max_ticks;
		}
		if (rs.fp_n) {
			fpn += rs.fp_n;
			if (rs.fp_min_ticks < fpmin)
				fpmin = rs.fp_min_ticks;
			if (rs.fp_max_ticks > fpmax)
				fpmax = rs.fp_max_ticks;
		}
	}
	fd_hook = 0; vs_hook = 0; w_stop_after = 0;
	printf("{\"case\":\"%s\",\"ring\":%d,\"n\":%u,\"reps\":%u,\"lines\":%u,\"frames\":%u,\"completed\":%u,\"completed_discard\":%u,"
	       "\"total\":%u,\"got\":%u,\"valid\":%u,\"reused\":%u,\"acct_reused\":%u,\"kept\":%u,\"lost\":%u,\"missed_vs\":%u,\"gaps\":%u,"
	       "\"mism\":%u,\"order\":%u,\"bad_hdr\":%u,\"corrupted\":%u,\"marked_bad\":%u,\"bad_no\":%u,\"writing\":%u,\"dup\":%u,"
	       "\"held_bad\":%u,\"kept_bad\":%u,\"irq_flags\":%u,\"vs_resets\":%u,\"unreliable_series\":%u,\"fd_n\":%u,"
	       "\"fd_min_ticks\":%u,\"fd_max_ticks\":%u,\"period_ticks\":%u,\"hang\":%u,\"cpu_masked_after\":%d,\"line_on_after\":%d,"
	       "\"fd_zero\":%u,\"itnl_zero\":%u,\"cnt_used\":%u,\"misc_bad\":%u,\"lat_max_ticks\":%u,\"fp_n\":%u,\"fp_min_ticks\":%u,\"fp_max_ticks\":%u,\"vs_bufa_max_us\":%u}\n",
	       name, ring, n, reps, lines, frames, compl, compl_disc, total, R.got, R.valid, R.reused, reused_tot, kept_tot, lost,
	       missed, gaps, mism, order, bad_hdr, cor_tot, marked_bad, R.bad_no, R.writing, R.dup, held_tot, R.kept_bad, irqf, vsr,
	       unrel, fdn, fdn ? fdmin : 0u, fdmax, (u32)T, irq_storm_loops, cpu_masked, line_on, fdz, itz, cntu, misc_bad, latt, fpn, fpn ? fpmin : 0u, fpmax, bufa);
	fflush(stdout);
}

int main(void)
{
	u32 big = getenv("FRAMES") ? (u32)strtoul(getenv("FRAMES"), 0, 0) : 1000000u;
	struct sigaction sa;
	cnt_div = 2;                                /* P-9v2: the device's CSI counter runs at 12 MHz */
	clk_gate = 1;                               /* P-9 B: ITNL only with bit 31 of CCU 0x130 set (as the device in P-9, N1) */
	void *m = mmap((void *)(unsigned long)CAP_BUF_LO, CAP_BUF_HI - CAP_BUF_LO + 0x10000u, PROT_READ | PROT_WRITE,   /* + discard */
	               MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
	if (m != (void *)(unsigned long)CAP_BUF_LO) {
		printf("{\"case\":\"mmap\",\"error\":\"no memory at CAP_BUF_LO\"}\n");
		return 2;
	}
	m = mmap((void *)(unsigned long)BASE2, 0xE00000u, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
	if (m != (void *)(unsigned long)BASE2) {
		printf("{\"case\":\"mmap\",\"error\":\"no memory at the second chunk\"}\n");
		return 2;
	}
	main_th = pthread_self();
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = world;
	sa.sa_flags = SA_RESTART;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGUSR1, &sa, 0);
	/* name, frames, ring, N, repeats, lines, latency ‰, merges ‰, counter, number base, corrupt k-th, lag, CNTBAD */
	sscen("ser_ring_long", big, 1, 8, 1, 16, 900, 0, 1, 0, 0, 0, 0);            /* ring, 10⁶ frames, latency 0…0.9 of a period */
	sscen("ser_first_long", 0, 0, 1000, big / 1000u ? big / 1000u : 1u, 1, 900, 0, 1, 0, 0, 0, 0);   /* first N × repeats */
	sscen("ser_first_full", 0, 0, 640, 3, 8, 900, 0, 1, 0, 0, 0, 0);           /* 640 full frames (8 lines) — the whole first chunk */
	sscen("ser_first_one", 0, 0, 1, 20, 8, 900, 0, 1, 0, 0, 0, 0);              /* N = 1 */
	sscen("ser_ring_lag", 20000, 1, 16, 1, 16, 900, 0, 1, 0, 0, 50, 0);         /* accounting lags: slots overwritten, ring — the last N */
	sscen("ser_wrap_merge", 30000, 1, 32, 1, 16, 900, 100, 1, 65536u - 300u, 0, 0, 0);   /* 65 535 → 0 and merges: a gap = losses */
	sscen("ser_corrupt", 0, 0, 1000, 3, 1, 900, 0, 1, 65000u, 97, 0, 0);       /* corrupted headers stay, marked */
	sscen("ser_cntbad", 20000, 1, 16, 1, 16, 900, 0, 1, 0, 0, 0, 5000);         /* the CSI count jumps: "count unreliable" for the series */
	split_n1 = 640;                                /* P-9 B1b: second chunk 0x42100000 (14 MiB = 298 frames of 8 lines) */
	sscen("ser_two_chunks", 0, 0, 938, 3, 8, 900, 0, 1, 0, 0, 0, 0);          /* the first 938 full frames: 640 + 298 */
	sscen("ser_two_ring", 20000, 1, 936, 1, 8, 900, 0, 1, 0, 0, 0, 0);       /* ring over two chunks (N + 2 = 938 slots) */
	sscen("ser_two_lag", 20000, 1, 700, 1, 8, 900, 0, 1, 0, 0, 1000, 0);      /* ring across the chunk boundary, accounting lags */
	split_n1 = 0;
	{                                              /* P-9 B1b: series chunks — not on the frame buffer, not on the app, not on each other */
		u32 fb = 8u * CSI_LINE, d = CAP_BUF_LO + 640u * fb;
		int r1 = csi_ring_start_series2(8, CAP_BUF_LO, 640, 0x41F00000u, 700, d, 0);   /* the second is on the frame buffer sections */
		int r2 = csi_ring_start_series2(8, CAP_BUF_LO, 640, 0x420F0000u, 700, d, 0);   /* the second runs into them from below */
		int r3 = csi_ring_start_series2(8, CAP_BUF_LO, 640, 0x437F0000u, 700, d, 0);   /* the second runs into the app image */
		int r4 = csi_ring_start_series2(8, CAP_BUF_LO, 640, CAP_BUF_LO + 100u * fb, 700, d, 0);   /* the chunks overlap */
		int r5 = csi_ring_start_series2(8, CAP_BUF_LO, 640, BASE2 + 32u, 700, d, 0);   /* not aligned to 64 */
		int r6 = csi_ring_start_series2(8, CAP_BUF_LO, 640, BASE2, 700, BASE2 + fb, 0);   /* spare slot in the second chunk */
		int r7 = csi_ring_start_series(8, CAP_BUF_LO, 700, CAP_BUF_LO + 700u * fb, 0);     /* one chunk across the frame buffer */
		int r8, r9;
		mm_deny_lo = BASE2;                                                           /* P-9 M N1: the second chunk is not in the R2 record */
		r8 = csi_ring_start_series2(8, CAP_BUF_LO, 640, BASE2, 700, d, 0);
		mm_deny_lo = 0;
		r9 = csi_ring_start_series2(8, CAP_BUF_LO, 640, BASE2, 700, d, 0);            /* in the record — accepted (checks that r8 is due to the record) */
		if (!r9)
			csi_ring_stop();
		printf("{\"case\":\"ser_args\",\"r\":[%d,%d,%d,%d,%d,%d,%d,%d],\"ok\":%d}\n", r1, r2, r3, r4, r5, r6, r7, r8, r9);
	}
	sscen("ser_nocnt", 20000, 1, 16, 1, 16, 900, 0, 0, 0, 0, 0, 0);             /* the CSI counter does not count: the series is marked */
	sscen("ser_noitnl", 20000, 1, 16, 1, 16, 900, 0, 2, 0, 0, 0, 0);            /* P-9 B: VSYNCs counted, ITNL = 0 (N4) */
	return 0;
}
