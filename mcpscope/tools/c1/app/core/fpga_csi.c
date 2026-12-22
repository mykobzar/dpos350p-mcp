/* CSI1 receiver + DMA for the FPGA stream. Port of the firmware path without calling it (dpos_named.c:56440-57000, docs/12 §1.4):
 *   csi_clk_init 0x40065f48, csi_init 0x400660c8 (module enable toggle FUN_40065c68), csi_set_frame_width 0x40065fa8
 *   (IF_CFG via FUN_400658fc/FUN_40065954, CH0_CFG via FUN_400659d0, sizes via FUN_40065b70/FUN_40065ae8),
 *   csi_set_dma_addr 0x40066030 (FUN_40065a60: +0x50 = addr >> 2), csi_start_capture 0x400660ac (+0x08 = 1),
 *   csi_irq_handler 0x40065eb0 (+0x74 bit1 = frame done, cleared by writing 2), fpga_read_lane 0x40040638 (order of steps).
 * Single frame: the interrupt (GIC 116) stays off, the status bit is polled; INT_EN bit1 is set as the firmware does (so
 * the status latches exactly as there). The ring (below) is served by GIC 116 (T-065). Sizes for the long stream frame are the ones the old plugin used on the device (probe.c
 * C_PROBE_STREAM, docs/36 §31: up to 1160 lines × 6144 checked). */
#include "fpga_csi.h"
#include "fpga_bus.h"
#include "memmap.h"

#define CSI       0x01CB4000u
#define CSI_EN    (CSI + 0x00)
#define CSI_IF    (CSI + 0x04)
#define CSI_CAP   (CSI + 0x08)
#define CH_CFG    (CSI + 0x44)
#define CH_BUFA   (CSI + 0x50)
#define CH_BUFSTA (CSI + 0x6C)
#define CH_INTEN  (CSI + 0x70)
#define CH_INTSTA (CSI + 0x74)
#define CH_HSIZE  (CSI + 0x80)
#define CH_VSIZE  (CSI + 0x84)
#define CH_BUFLEN (CSI + 0x88)
#define CH_ACC    (CSI + 0x94)                  /* ACC_ITNL_CLK_CNT (V3s datasheet 6.1.4.24): 31:24 VSYNCs counted (with
                                                   CSI_EN bit 3), 23:0 ticks since the last one. P-9v2:
                                                   the counter runs at 12 MHz (period by the design's frame label = 12.00 ticks/µs
                                                   on all steps), NOT 24: CSI_CNT_X CPU ticks per counter tick */
#define CSI_CNT_X 2u                            /* 24 MHz CPU ticks (time_ticks) per tick of ITNL / FRM_CLK_CNT (12 MHz, P-9v2) */
#define EN_CLK_CNT     (1u << 2)                /* CSI_EN: clock counter per frame on (6.1.4.1) */
#define EN_CLK_CNT_SPL (1u << 3)                /* CSI_EN: sample it at every VSYNC (0: at frame done) */
#define CSI_FRM_CLK (CSI + 0x90)                /* FRM_CLK_CNT 23:0 (6.1.4.23): 12 MHz ticks (P-9v2) between the last two samples */

#define CCU_PLL_ISP  0x01C2002Cu
#define CCU_BUS_GATE1 0x01C20064u
#define CCU_DRAM_GATE 0x01C20100u
#define CCU_CSI_CLK  0x01C20134u
/* P-9 B: CSI_MISC_CLK, CCU 0x130 bit 31 = SCLK gating of OSC24M for the CSI ("csi-misc", Linux
 * ccu-sun8i-v3s.c:358; V3s datasheet 4.3.5.31, reset 0). The frame clock counter (ITNL_CLK_CNT 23:0,
 * FRM_CLK_CNT) runs on — P-9 read 23:0 as 0 while 31:24 counted. On only while the ring runs (as the BSP: vfe.c switches
 * misc_clk with the capture); read-modify-write of bit 31 only (bit 15 / 10:8 / 4:0 = CSI0_MCLK, a pin — untouched). */
#define CCU_CSI_MISC 0x01C20130u
#define CSI_MISC_ON  (1u << 31)
#define CCU_BUS_RST1 0x01C202C4u

static int inited;

static int clocks(void)
{
	u32 t0;

	/* FUN_40042914(0xc885888): bus gate 0x064 bit 8, reset 0x2C4 bit 8 (only set, as the firmware), then 100 us */
	if (!(REG32(CCU_BUS_GATE1) & (1u << 8)) || !(REG32(CCU_BUS_RST1) & (1u << 8))) {
		REG32(CCU_BUS_GATE1) |= 1u << 8;
		REG32(CCU_BUS_RST1) |= 1u << 8;
		delay_us(100);
	}
	REG32(CCU_DRAM_GATE) |= 2u;                 /* DRAM gate for CSI */
	if (!(REG32(CCU_PLL_ISP) & 0x80000000u))
		REG32(CCU_PLL_ISP) |= 0x80000000u;
	for (t0 = time_us(); !(REG32(CCU_PLL_ISP) & 0x10000000u);)   /* lock */
		if (time_us() - t0 > 10000)
			return -1;
	if (REG32(CCU_CSI_CLK) != 0x81008000u)
		REG32(CCU_CSI_CLK) = 0x81008000u;
	return 0;
}

int csi_setup(u32 line_bytes, u32 lines)
{
	if (!line_bytes || line_bytes > 8191 || !lines || lines > CSI_MAX_LINES)
		return 2;
	if (clocks())
		return 3;
	if (!inited) {
		REG32(CSI_EN) &= ~1u;                   /* FUN_40065c68: off, on */
		REG32(CSI_EN) |= 1u;
		inited = 1;
	}
	REG32(CSI_EN) |= 1u;
	/* IF_CFG: bit21 progressive 0, CSI_IF (4:0) 0, data width (9:8) 8 bit, CLK_POL (16) 0, HREF_POL (17) 1, VREF_POL (18) 1,
	 * FIELD (19) 0 — the firmware's structure 0x42e5549c = {0, 1, 1, 0} */
	REG32(CSI_IF) = (REG32(CSI_IF) & ~(0x00200000u | 0x0000001fu | 0x00000300u | 0x000f0000u)) | 0x00060000u;
	/* CH0_CFG: input format (23:20) raw 0, output (19:16) 0 = pass-through, field select (11:10) 2 = either; 9:8 kept */
	REG32(CH_CFG) = (REG32(CH_CFG) & ~(0x00f00000u | 0x000f0000u | 0x00000c00u)) | 0x00000800u;
	REG32(CH_HSIZE) = line_bytes << 16;          /* length (28:16), start 0 */
	REG32(CH_VSIZE) = lines << 16;
	REG32(CH_BUFLEN) = line_bytes;               /* luma line stride; chroma 0 */
	REG32(CH_INTEN) |= 2u;                       /* frame done (GIC line stays masked) */
	return 0;
}

/* flush_all = 0: the caller has cleaned + invalidated [dst, dst + lines·CSI_LINE) itself (by address, before the capture) —
 * R1 does it once per segment of 8 lanes instead of a full set/way pass (L1 + L2) per lane (docs/56 §4, 405 → ≥ 450/s). */
static int capture(void *dst, u32 lines, u32 timeout_ms, struct csi_result *res, int flush_all);

int csi_capture(void *dst, u32 lines, u32 timeout_ms, struct csi_result *res)
{
	return capture(dst, lines, timeout_ms, res, 1);
}

int csi_capture_ranged(void *dst, u32 lines, u32 timeout_ms, struct csi_result *res)
{
	return capture(dst, lines, timeout_ms, res, 0);
}

static int capture(void *dst, u32 lines, u32 timeout_ms, struct csi_result *res, int flush_all)
{
	u32 a = (u32)dst, len = lines * CSI_LINE, t0, sta = 0;
	u64 tk0;
	int e;

	memset(res, 0, sizeof(*res));
	res->addr = a;
	res->lines = lines;
	if ((a & 63) || a < DRAM_LO || a >= DRAM_HI || !lines || lines > CSI_MAX_LINES || len > DRAM_HI - a)
		return res->err = 2;
	res->len = len;
	e = csi_setup(CSI_LINE, lines);
	if (e)
		return res->err = (u32)e;
	if (!timeout_ms)
		timeout_ms = 3000;
	/* C1: lines per frame (0x0A02/03) and output enable (0x0A00) are written by the caller (fpga_cmds.c CAPTURE) — family map */
	/* nothing of the buffer may stay dirty in the caches (an eviction would land on top of the DMA data) */
	if (flush_all)
		dcache_clean_invalidate_all();
	REG32(CH_BUFA) = a >> 2;
	REG32(CH_INTSTA) = 0xffu;                    /* write-1-to-clear */
	fpga_bus_csi();
	REG32(CSI_CAP) = 1;                          /* single frame */
	tk0 = time_ticks();
	fpga_stream(1);
	for (t0 = time_ms();;) {
		sta = REG32(CH_INTSTA);
		if (sta & 2u)
			break;
		if (time_ms() - t0 > timeout_ms) {
			res->err = 1;
			break;
		}
	}
	res->ticks = (u32)(time_ticks() - tk0);
	fpga_bus_gpio();                            /* PE1 drops inside, after the pins are held (no stray strobe) */
	res->int_sta = sta;
	res->buf_sta = REG32(CH_BUFSTA);
	REG32(CSI_CAP) = 0;
	REG32(CH_INTSTA) = 0xffu;
	if (res->err)
		inited = 0;                              /* next capture toggles the module enable (resets its FIFO state) */
	dcache_invalidate(dst, len);                /* speculative fills during the DMA */
	return res->err;
}

/* ---- continuous video capture into a ring of frames (docs/50 item 2, scope8 >= 0xC2DA cuts the FIFO stream into frames,
 * reg 0x56). The CSI latches the buffer address at frame start (VSYNC): on each VSYNC the next free slot is written to
 * BUFA, so software has a whole frame to react (Linux sun6i_csi.c: VS → capture_sync → next buffer). No free slot → the
 * frame goes to the discard slot and is counted as lost; the consumer sees the jump in frame numbers.
 * T-065 (r9): served by the CSI interrupt, GIC 116, as the stock firmware used it (csi_irq_setup 0x40066054, level, the
 * handler csi_irq_handler 0x40065eb0). The slot for the frame after next (cand) is chosen in advance, so the handler's first
 * action after the status read is the BUFA write; the bookkeeping (64-bit time, the merge rule) comes after it. CPU IRQs
 * are open only while the ring runs (csi_irq_attach in ring_go, csi_irq_detach in csi_ring_stop before the CSI stops).
 * Who writes what in `cr` (the rest is written only at start/stop, with the line off):
 *   handler (or the poll when there is no interrupt): latched, pending, cand, cand_bufa, started, latched_no, st[] FREE →
 *     NEXT → WRITING → READY, no[], q[qh], qh, bad[], lost, of_err, polls_late, all time bounds and counters;
 *   consumer (csi_ring_get / release, under csi_irq_lock): qg, qt, st[] READY (taken) → FREE, cand/cand_bufa when cand
 *     was the discard slot, last_flags, bad_frames (only the consumer).
 * Every consumer access to fields the handler writes is under csi_irq_lock (a few dozen instructions: the IRQ waits that
 * long at most); the cache invalidation of a taken frame (up to ms) is outside. */
enum { RS_FREE = 0, RS_WRITING, RS_READY, RS_NEXT };   /* RS_NEXT: in BUFA now, latched at the next VSYNC */
static struct {
	u32 on, lines, fbytes, nslots, base, discard;
	u32 latched, pending, cand, cand_bufa;      /* slot indices (nslots = the discard slot); cand_bufa = BUFA value of cand */
	u32 started;                                /* frames begun (VSYNC count) */
	u32 latched_no;                             /* frame number of the latched (being written) frame */
	u8 st[CSI_SER_MAX];
	u32 no[CSI_SER_MAX];
	u32 q[CSI_QLEN], qh, qg, qt;                /* READY slots in order: qt..qg taken by the consumer, qg..qh not yet */
	u32 stride;                                 /* CSI_PREFIX + fbytes */
	u32 use_tab, sb[CSI_RING_MAX + 1];          /* csi_ring_start_slots: slot bases (prefix start), [nslots] = discard */
	u32 lost, of_err, polls_late;
	u64 t_last_vs;
	/* late polls (review of R2, № 1): a poll later than a frame merges two VSYNCs and the CSI writes both frames into one
	 * slot — the VSYNC interval against the expected frame time (fbytes / rate) finds the missed ones. With the interrupt the
	 * "poll" is every status read of the handler (the read at its end too), so the gap before a VSYNC is the handler delay. */
	u64 period, t_last_poll, gap_max;           /* 24 MHz ticks */
	u32 missed_vs;
	/* W-3 (r7): when the last VSYNC seen came, (t_vs_lo, t_vs_hi] — within the gap of the poll that saw it, narrowed by the
	 * one before ± the periods that can lie between (csi_ring_missed); t_last_vs stays the poll moment (csi_ring_now,
	 * csi_ring_vs_ticks as before) */
	u64 t_vs_lo, t_vs_hi, t_start;
	u32 vs_resets, vs_bad;                      /* bounds did not fit the period ± tol (SEC 2); this frame already counted */
	u32 first_vs_us;
	u8 bad[CSI_SER_MAX + 1];                    /* CSI FIFO overflow while this slot was written (№ 9) */
	u32 last_flags, bad_frames;
	/* T-065: interrupt */
	u32 irq, attached, irq_flags;               /* irq: served by the interrupt now (0: polled); attached: CPU IRQs open */
	u32 irq_n, vs_irq;
	u64 lat_max, vs_gap_max;                    /* ticks: VSYNC → BUFA (upper bound), between VSYNCs handled */
	u64 t_sw, sw_ticks;                         /* storm window start, its length */
	u32 sw_n, sw_lim;                           /* interrupts in the window, the limit */
	u64 t_dead;                                 /* csi_ring_poll: since when a status bit stands with irq_n = dead_n */
	u32 dead_n;
	/* the CSI's own VSYNC counter (CH_ACC): exact number of VSYNCs between two services and the exact VSYNC time */
	u32 cnt_ok, cnt_r, acc_last, cnt_ahead;     /* cnt_ok: counting checked so far; cnt_r: CH_ACC read with the status */
	u32 cnt_used, cnt_unsure;
	/* P-9 B1a: series (csi_ring_start_series). ser: 0 — the stream ring above; 1 — first N, then the discard slot; 2 — cyclic.
	 * Written by the handler: tfd[], fd_*, q_drop (and qg when the queue wraps — series only, the consumer reads it locked). */
	u32 ser;
	u64 tfd[CSI_SER_MAX];                       /* time of the frame done of the frame in this slot (24 MHz) */
	u32 qno[CSI_QLEN];                          /* frame number of each queue entry (cyclic: the slot may hold a newer one) */
	u32 fd_r, fd_ok;                            /* CH_ACC read with a frame done (no VSYNC in that status), valid */
	u32 fd_min, fd_max, fd_n, q_drop;           /* fd_*: CSI counter ticks (12 MHz) */
	u32 fp_min, fp_max, fp_n;                   /* P-9 M: fd minus ITNL at the VSYNC of the same frame (the upload alone), CSI ticks */
	u32 wr;                                     /* a VSYNC seen and its frame done not yet */
	u32 n1, base2;                              /* P-9 B1b: series slots 0 … n1 − 1 at base, n1 … nslots − 1 at base2 */
	/* P-9 B: ITNL = 0 is "no measurement" (the CSI counter does not run), never an exact value; raw registers for the PC */
	u32 itnl_zero, fd_zero;                     /* counted VSYNCs / frame-done reads with ITNL = 0 */
	u32 misc_before, misc_after, csi_en, frm_clk;   /* CCU 0x130 around the write (ring_go); CSI_EN, FRM_CLK_CNT (stat/stop) */
} cr;
static u32 ring_rate = 118750000u;              /* stream bytes per second (scope8 stream at 950 MS/s, one lane) */

/* No interrupt glue linked (x86 harnesses): the ring is polled as before T-065. irq.c has the real ones. */
__attribute__((weak)) int csi_irq_attach(void (*fn)(void)) { (void)fn; return 0; }
__attribute__((weak)) void csi_irq_detach(void) { }
__attribute__((weak)) void csi_irq_line_off(void) { }
__attribute__((weak)) u32 csi_irq_lock(void) { return 0; }
__attribute__((weak)) void csi_irq_unlock(u32 s) { (void)s; }

#define ST_VS     0x80u                         /* CH_INT_STA: VSYNC (frame start) */
#define ST_FD     0x02u                         /* frame done */
#define ST_OF     0x1Cu                         /* FIFO overflow (bits 2-4) */
#define ST_RING   0x9Eu                         /* what the ring handles and clears */
#define ST_IRQ    (ST_VS | ST_FD)               /* what raises the line (CH_INT_EN) */
#define DEAD_TICKS (2u * 24000u)                /* a status bit standing 2 ms with no interrupt taken: the line is dead */
#define IRQ_LOOP  4u                            /* status re-reads in one handler run (the rest: the line fires again) */
#define CNT_WIN   48u                           /* 2 µs: a VSYNC that recent may have come after the status read (the
                                                   reads between are a few bus accesses, well under it) */
#define ITNL_MAX  0xE00000u                     /* ITNL (24 bit) trusted below 0.6 s */

static int ring_rate_known = 1;                 /* W-3 ESK: 0 — rate assumed (clock not known): stat period_us = 0 */
void csi_ring_set_rate(u32 bytes_per_s)
{
	ring_rate = bytes_per_s ? bytes_per_s : 118750000u;
	ring_rate_known = bytes_per_s != 0;
}
static int ring_var;                            /* T-021: frame time not constant (FPGA Rice): fpga_csi.h csi_ring_missed */
void csi_ring_set_var(int var) { ring_var = var != 0; }
u32 csi_ring_last_flags(void) { return cr.last_flags; }

u64 csi_ring_vs_ticks(void)                     /* last VSYNC seen (24 MHz ticks; 0 = none yet) */
{
	u32 s = csi_irq_lock();
	u64 t = cr.t_last_vs;

	csi_irq_unlock(s);
	return t;
}

int csi_ring_now(u32 *frame_no, u32 *byte_off)
{
	u32 s = csi_irq_lock(), on = cr.on, latched = cr.latched, no = cr.latched_no;
	u64 b, tv = cr.t_last_vs;

	csi_irq_unlock(s);
	if (!on || !tv || latched >= cr.nslots + 1)
		return 0;
	b = (time_ticks() - tv) * ring_rate / 24000000u;
	*frame_no = no;
	*byte_off = b >= cr.fbytes ? cr.fbytes - 1 : (u32)b;
	return 1;
}

static u32 slot_addr(u32 i)
{
	if (cr.ser)                                 /* series: no prefix, two contiguous chunks; the discard slot apart */
		return i >= cr.nslots ? cr.discard : i < cr.n1 ? cr.base + i * cr.fbytes : cr.base2 + (i - cr.n1) * cr.fbytes;
	if (cr.use_tab)
		return cr.sb[i >= cr.nslots ? cr.nslots : i] + CSI_PREFIX;
	return (i >= cr.nslots ? cr.discard : cr.base + i * cr.stride) + CSI_PREFIX;
}

static u32 ring_bytes(u32 fb, u32 nslots) { return (nslots + 1) * (CSI_PREFIX + fb) + CSI_PREFIX; }

u32 csi_ring_slots_fit(u32 lines)
{
	u32 fb = lines * CSI_LINE, n;

	if (!lines || lines > CSI_MAX_LINES)
		return 0;
	n = (CAP_BUF_HI - CAP_BUF_LO - CSI_PREFIX) / (CSI_PREFIX + fb);
	n = n ? n - 1 : 0;                          /* the discard slot */
	return n > CSI_RING_MAX ? CSI_RING_MAX : n;
}

/* The first FREE slot after `from` (round robin; from = the discard slot: from slot 0); none → the discard slot. NEXT and
 * WRITING are not free, so the slot in BUFA and the one being written are never chosen. No division (handler path). */
static u32 next_free(u32 from)
{
	u32 i = from >= cr.nslots ? 0 : from + 1;

	for (u32 k = 0; k < cr.nslots; k++, i++) {
		if (i >= cr.nslots)
			i = 0;
		if (cr.st[i] == RS_FREE)
			return i;
	}
	return cr.nslots;
}

/* The slot after `from` for the frame after next. Series: the next in order — no search in the handler;
 * first N: after the last slot the discard slot; cyclic: wraps (nslots ≥ 3, so never the latched or the pending slot). */
static u32 next_slot(u32 from)
{
	if (cr.ser == 1)
		return from + 1u < cr.nslots ? from + 1u : cr.nslots;
	if (cr.ser == 2)
		return from + 1u < cr.nslots ? from + 1u : 0u;
	return next_free(from);
}

static void set_cand(u32 i)
{
	cr.cand = i;
	cr.cand_bufa = slot_addr(i) >> 2;
}

static int ring_go(u32 lines);
static void csi_irq(void);

int csi_ring_start(u32 lines, u32 nslots)
{
	u32 fb = lines * CSI_LINE;

	if (cr.on || !lines || lines > CSI_MAX_LINES || nslots < 2 || nslots > CSI_RING_MAX ||
	    (u64)ring_bytes(fb, nslots) > CAP_BUF_HI - CAP_BUF_LO)
		return 2;
	memset(&cr, 0, sizeof cr);
	cr.lines = lines;
	cr.fbytes = fb;
	cr.nslots = nslots;
	cr.stride = CSI_PREFIX + fb;
	cr.base = CAP_BUF_LO;
	cr.discard = CAP_BUF_LO + nslots * cr.stride;
	for (u32 i = 0; i <= nslots + 1; i++)      /* prefixes + the tail after the last slot: zeros (block padding) */
		memset((void *)(cr.base + i * cr.stride), 0, CSI_PREFIX);
	return ring_go(lines);
}

/* The same ring over slots anywhere in DRAM (R2, fw/core/p2rec.c): slot[i] = slot base, CSI_PREFIX + lines × CSI_LINE
 * + CSI_PREFIX bytes each (prefix, frame, zero tail), 64-byte aligned, not overlapping; slot[nslots] = the discard slot. */
int csi_ring_start_slots(u32 lines, const u32 *slot, u32 nslots)
{
	u32 fb = lines * CSI_LINE;

	if (cr.on || !lines || lines > CSI_MAX_LINES || nslots < 2 || nslots > CSI_RING_MAX)
		return 2;
	for (u32 i = 0; i <= nslots; i++)
		if ((slot[i] & 63) || slot[i] < DRAM_LO || slot[i] > DRAM_HI - 2 * CSI_PREFIX - fb ||
		    !memmap_in_rec(slot[i], 2 * CSI_PREFIX + fb))      /* № 10: the whole slot (prefix, frame, tail) in the record */
			return 2;
	memset(&cr, 0, sizeof cr);
	cr.lines = lines;
	cr.fbytes = fb;
	cr.nslots = nslots;
	cr.stride = CSI_PREFIX + fb;
	cr.use_tab = 1;
	for (u32 i = 0; i <= nslots; i++) {
		cr.sb[i] = slot[i];
		memset((void *)slot[i], 0, CSI_PREFIX);
		memset((void *)(slot[i] + CSI_PREFIX + fb), 0, CSI_PREFIX);
	}
	cr.base = slot[0];
	cr.discard = slot[nslots];
	return ring_go(lines);
}

/* P-9 B1b: where series slots may lie (fpga_csi.h csi_ring_start_series2): DRAM below the app (pool 1 end = app image, then
 * its BSS, heap, crash record — app.ld, hw.h MEM_POOL1_HI), never on the framebuffer sections (memmap.c FB_SEC_LO/HI, mmu.c
 * non-cacheable) and never below pool 0 (the stock image, kept out). The discard slot is checked apart (it is in the BSS). */
#define SER_MEM_LO   MEM_POOL0_LO
#define SER_MEM_HI   0x43800000u                /* = MEM_POOL1_HI: the app image starts here (app.ld) */
#define SER_FB_LO    0x41F00000u
#define SER_FB_HI    0x42100000u
static int ser_chunk_ok(u32 base, u32 n, u32 fb)
{
	u64 end = (u64)base + (u64)n * fb;

	if (!n)
		return 1;
	return !(base & 63) && base >= SER_MEM_LO && end <= SER_MEM_HI && !(base < SER_FB_HI && end > SER_FB_LO);
}

static int ser_apart(u64 a0, u64 a1, u64 b0, u64 b1) { return a1 <= b0 || b1 <= a0; }

/* P-9 B1a/B1b: the series ring (fpga_csi.h). No prefix and no zeroing of the slots (the frame header is the frame's first word). */
int csi_ring_start_series(u32 lines, u32 base, u32 nslots, u32 discard, int ring)
{
	return csi_ring_start_series2(lines, base, nslots, 0, nslots, discard, ring);
}

int csi_ring_start_series2(u32 lines, u32 base, u32 n1, u32 base2, u32 nslots, u32 discard, int ring)
{
	u32 fb = lines * CSI_LINE;
	u64 e1, e2;

	if (cr.on || !lines || lines > CSI_MAX_LINES || !nslots || nslots > CSI_SER_MAX || (ring && nslots < 3) || n1 > nslots ||
	    !n1 || (discard & 63) || discard < DRAM_LO || (u64)discard + fb > DRAM_HI)
		return 2;
	e1 = (u64)base + (u64)n1 * fb;
	e2 = (u64)base2 + (u64)(nslots - n1) * fb;
	if (!ser_chunk_ok(base, n1, fb) || !ser_chunk_ok(base2, nslots - n1, fb) ||
	    !ser_apart(discard, (u64)discard + fb, base, e1) ||
	    (nslots > n1 && (!ser_apart(base, e1, base2, e2) || !ser_apart(discard, (u64)discard + fb, base2, e2) ||
	                     !memmap_in_rec(base2, (nslots - n1) * fb))))   /* second chunk entirely inside the R2 recording area (issued pool, not the loader) */
		return 2;
	memset(&cr, 0, sizeof cr);
	cr.lines = lines;
	cr.fbytes = fb;
	cr.nslots = nslots;
	cr.stride = fb;
	cr.base = base;
	cr.n1 = n1;
	cr.base2 = nslots > n1 ? base2 : 0;
	cr.discard = discard;
	cr.ser = ring ? 2u : 1u;
	return ring_go(lines);
}

int csi_ser_take(u32 *slot, u32 *frame_no, u32 *flags, u64 *t_done)
{
	u32 s, i;

	csi_ring_poll();
	s = csi_irq_lock();
	if (!cr.ser || cr.qg == cr.qh) {
		csi_irq_unlock(s);
		return 0;
	}
	i = cr.q[cr.qg % CSI_QLEN];
	*frame_no = cr.qno[cr.qg % CSI_QLEN];
	cr.qg++;
	cr.qt = cr.qg;                              /* nothing is held: a series frame stays where it is */
	*slot = i;
	if (cr.st[i] == RS_READY && cr.no[i] == *frame_no) {
		*flags = cr.bad[i];
		*t_done = cr.tfd[i];
	} else {                                    /* cyclic: the slot was reused before this frame was taken */
		*flags = CSI_SER_REUSED;
		*t_done = 0;
	}
	csi_irq_unlock(s);
	return 1;
}

int csi_ser_valid(u32 slot, u32 frame_no)
{
	u32 s = csi_irq_lock();
	int ok = cr.ser && slot < cr.nslots && cr.st[slot] == RS_READY && cr.no[slot] == frame_no;

	csi_irq_unlock(s);
	return ok;
}

u32 csi_ser_addr(u32 slot) { return slot_addr(slot); }

int csi_ring_idle(void)
{
	u32 s = csi_irq_lock();
	int idle = cr.on && !cr.wr;

	csi_irq_unlock(s);
	return idle;
}

static int ring_go(u32 lines)
{
	u32 e;
	u64 fast;

	e = (u32)csi_setup(CSI_LINE, lines);
	if (e)
		return (int)e;
	REG32(CH_INTEN) |= ST_IRQ;                  /* VSYNC and frame done latch in INT_STA and raise GIC 116 */
	dcache_clean_invalidate_all();              /* also puts the zero prefixes in memory */
	cr.latched = cr.nslots;                     /* nothing yet */
	cr.pending = 0;
	cr.st[0] = RS_NEXT;
	set_cand(next_slot(0));
	cr.misc_before = REG32(CCU_CSI_MISC);       /* P-9 B: the counter's clock, 12 MHz at the CSI (see CCU_CSI_MISC) on for the ring */
	if (!(cr.misc_before & CSI_MISC_ON))
		REG32(CCU_CSI_MISC) = cr.misc_before | CSI_MISC_ON;
	cr.misc_after = REG32(CCU_CSI_MISC);
	REG32(CSI_EN) |= EN_CLK_CNT | EN_CLK_CNT_SPL;   /* the CSI counts VSYNCs (checked at each one: service) */
	REG32(CH_ACC) = 0;                          /* the datasheet calls the field read-only but "cleared by writing 0": */
	cr.acc_last = REG32(CH_ACC) >> 24;          /* whatever it holds now is the start (SEC-T-065 № 1) */
	cr.cnt_ok = 1;
	cr.period = (u64)cr.fbytes * 24000000u / ring_rate;
	/* storm rule: more interrupts in a window than two per frame at twice the assumed rate (+ 16) → the line goes off. The
	 * window is 1 ms or one period, whichever is longer. Rice frames are only longer (fewer interrupts). */
	cr.sw_ticks = cr.period > 24000u ? cr.period : 24000u;
	fast = cr.period / 2u ? cr.period / 2u : 1u;
	cr.sw_lim = (u32)(2u * (cr.sw_ticks / fast) + 16u);
	REG32(CH_BUFA) = slot_addr(0) >> 2;
	REG32(CH_INTSTA) = 0xffu;
	fpga_bus_csi();
	REG32(CSI_CAP) = 2;                         /* video capture: every frame */
	cr.t_start = cr.t_last_poll = time_ticks();   /* W-3: the first poll's gap is from here (a late first poll is a loss); */
	cr.t_sw = cr.t_start;
	cr.on = 1;                                  /* before the stream is on: no VSYNC can come before t_start (SEC 4) */
	cr.irq = 1;                                 /* before the CPU IRQs open (SEC-T-065 № 4): an early interrupt is ours */
	if (csi_irq_attach(csi_irq)) {              /* T-065: line 116 on, CPU IRQs open — from here the handler owns `cr` */
		cr.attached = 1;
		cr.irq_flags = CSI_IRQ_ON;
	} else
		cr.irq = 0;                             /* no interrupt glue: polled as before */
	fpga_stream(1);
	cr.csi_en = REG32(CSI_EN);
	return 0;
}

/* The status read of the handler and of the poll: BUFA first (VSYNC), then write-1-to-clear what the ring handles. */
static inline u32 take_status(void)
{
	u32 sta = REG32(CH_INTSTA);

	if (sta & ST_VS)
		REG32(CH_BUFA) = cr.cand_bufa;          /* the address for the frame after this one (a whole frame of margin) */
	if (sta & ST_RING)
		REG32(CH_INTSTA) = sta & ST_RING;
	if ((sta & ST_VS) && cr.cnt_ok)
		cr.cnt_r = REG32(CH_ACC);               /* VSYNCs counted by the CSI, ticks since the last (after the clear) */
	cr.fd_ok = 0;
	if (cr.ser && (sta & (ST_FD | ST_VS)) == ST_FD && cr.cnt_ok) {
		cr.fd_r = REG32(CH_ACC);                /* P-9 B1a, Ts-5: ticks VSYNC → this frame done (upload + the read delay) */
		cr.fd_ok = 1;
	}
	return sta;
}

/* One status read: sta = what CH_INT_STA showed, tp = the time with it (the poll: read just before; the handler: just after
 * the BUFA write — CSI_VS_SLACK covers both). The caller has ALREADY written BUFA = cr.cand_bufa (with a VSYNC in sta: the
 * first thing after the read) and then cleared sta (write 1: an event of the same kind between the read and that store
 * is cleared unseen — the window is two stores, inside CSI_VS_SLACK, and a VSYNC can only fall there when the read is
 * about a period late, which the merge rule counts); here the bookkeeping follows. */
static void service(u32 sta, u64 tp)
{
	u64 poll_dt = cr.t_last_poll ? tp - cr.t_last_poll : 0;

	if (!cr.irq && poll_dt > cr.gap_max)        /* polled: longest time between polls (main loop period while streaming); */
		cr.gap_max = poll_dt;                   /* interrupt: the longest VSYNC → BUFA (below) — the time the ring was
		                                           not served after a VSYNC, which is what a merge needs (> a period) */
	cr.t_last_poll = tp;
	if (!(sta & ST_VS) && !ring_var && cr.t_last_vs) {
		/* SEC 3: no VSYNC by now, so the next one comes after tp and the last one seen came after tp − pmax: a poll
		 * without a VSYNC narrows the bound the next count starts from (fewer false losses at polls near the period) */
		u64 l2 = tp - csi_period_max(cr.period) - CSI_VS_SLACK;
		if (l2 > cr.t_vs_lo && tp > csi_period_max(cr.period) + CSI_VS_SLACK) {
			if (l2 < cr.t_vs_hi)
				cr.t_vs_lo = l2;
			else if (!cr.vs_bad) {          /* the frame is longer than pmax: the bounds say nothing, the count may be low */
				cr.vs_bad = 1;
				cr.vs_resets++;
			}
		}
	}
	if (!(sta & ST_RING))
		return;
	if (sta & ST_OF) {
		cr.of_err++;                            /* CSI FIFO overflow: data in that frame is suspect */
		cr.bad[cr.latched < cr.nslots ? cr.latched : cr.nslots] = 1;
	}
	if (sta & ST_FD) {                          /* frame done: the latched frame is complete */
		cr.wr = 0;
		if (cr.latched < cr.nslots) {
			if (cr.st[cr.latched] == RS_WRITING) {
				cr.st[cr.latched] = RS_READY;
				cr.no[cr.latched] = cr.latched_no;
				if (cr.ser) {                   /* series: time of the frame done; the queue never blocks the handler */
					cr.tfd[cr.latched] = tp;
					if (cr.qh - cr.qg >= CSI_QLEN) {
						cr.qg++;                /* the consumer is CSI_QLEN frames behind: the oldest entry is dropped, */
						cr.q_drop++;            /* counted (ring only: first N never has more than CSI_SER_MAX) */
					}
					if (cr.fd_ok && cr.cnt_ok) {
						u32 d = cr.fd_r & 0xFFFFFFu;
						if (!d) {               /* P-9 B: the CSI counter does not run — not measured */
							cr.fd_zero++;
							cr.irq_flags |= CSI_IRQ_NOITNL;
						} else {
							if (!cr.fd_n || d < cr.fd_min)
								cr.fd_min = d;
							if (d > cr.fd_max)
								cr.fd_max = d;
							cr.fd_n++;
							{
								u32 iv = cr.cnt_r & 0xFFFFFFu;   /* ITNL read at the VSYNC of this frame: the handler's delay */
								if (iv && iv < d) {
									u32 pu = d - iv;
									if (!cr.fp_n || pu < cr.fp_min)
										cr.fp_min = pu;
									if (pu > cr.fp_max)
										cr.fp_max = pu;
									cr.fp_n++;
								}
							}
						}
					}
				}
				cr.q[cr.qh % CSI_QLEN] = cr.latched;
				cr.qno[cr.qh % CSI_QLEN] = cr.latched_no;
				cr.qh++;
			}
		} else if (cr.started) {
			cr.lost++;
		}
	}
	if (sta & ST_VS) {                          /* VSYNC: the pending address is now in use; the next one is in BUFA already */
		u64 now = tp, tq = tp - poll_dt - CSI_VS_SLACK, lo = tq, hi = now + CSI_VS_SLACK;   /* this VSYNC came in (tq, hi]:
		                                                   after the poll before (± the status latch, CSI_VS_SLACK) */
		if (cr.t_last_vs && cr.latched < cr.nslots && cr.st[cr.latched] == RS_WRITING) {
			/* no frame done for the frame being written (poll too slow, or the CSI did not end it): frame boundaries
			 * unsure, the slot holds no complete frame — free it and count the frame lost (before T-065 it stayed
			 * WRITING for good and the ring shrank by one slot) */
			cr.polls_late++;
			cr.st[cr.latched] = RS_FREE;
			cr.lost++;
		}
		u32 miss = csi_ring_missed(cr.t_last_vs ? hi - cr.t_vs_lo : 0, ring_var ? poll_dt : hi - tq, cr.period, ring_var);
		u64 kmin = 1, lat = 0;
		if (!ring_var && cr.t_last_vs) {        /* k = miss + 1 at most, kmin at least VSYNCs since (t_vs_lo, t_vs_hi] */
			u64 pmin = csi_period_min(cr.period), pmax = csi_period_max(cr.period), l2, h2;
			if (tq >= cr.t_vs_hi + pmax)
				kmin = (tq - cr.t_vs_hi) / pmax + 1;   /* the first one after the last seen came after tq */
			l2 = cr.t_vs_lo + kmin * pmin;
			h2 = cr.t_vs_hi + (u64)(miss + 1) * pmax;
			if (l2 > lo)
				lo = l2;
			if (h2 < hi)
				hi = h2;
			if (kmin > miss + 1u || lo >= hi) { /* not consistent (period far off): the poll gap only */
				lo = tq;
				hi = now + CSI_VS_SLACK;
				if (!cr.vs_bad)
					cr.vs_resets++;             /* SEC 2: the count may be low around here — DEEP_STAT says so */
			}
		}
		lat = now - lo;                         /* VSYNC → BUFA, upper bound from the timing */
		if (cr.cnt_ok) {
			/* T-065: the CSI counts VSYNCs itself (ACC_CLK_CNT, 8 bit, never cleared during the ring: differences mod
			 * 256) — the exact number since the service before, so a merge is counted exactly and a late interrupt
			 * (< 1 period) is never taken for one. The timing bounds stay as the check: a count outside them (or none at
			 * a VSYNC) means the counter does not do what the datasheet says → back to the timing rule, marked. */
			u32 acc = cr.cnt_r >> 24, itnl_c = cr.cnt_r & 0xFFFFFFu, itnl = itnl_c * CSI_CNT_X, n = (acc - cr.acc_last) & 0xFFu;
			cr.acc_last = acc;
			if (!n && cr.cnt_ahead)
				n = 1;                          /* counted already by the read before (it came within CNT_WIN of it) */
			if (!n) {
				cr.cnt_ok = 0;                  /* no count at a VSYNC: the counter is off / not as described */
				cr.irq_flags |= CSI_IRQ_NOCNT;
			} else if (n - 1u > miss || n < kmin) {
				cr.cnt_ok = 0;                  /* outside the timing bounds: not trusted from now on */
				cr.irq_flags |= CSI_IRQ_CNTBAD;
				cr.vs_resets++;
			} else {
				miss = n - 1u;                  /* exact */
				cr.cnt_used++;
				if (!itnl_c) {                  /* P-9 B: 23:0 at 0 — the CSI counter does not run (the read is at least
					                           the handler's entry after the VSYNC): no exact time, the timing bound stays */
					cr.itnl_zero++;
					cr.irq_flags |= CSI_IRQ_NOITNL;
				} else if (itnl_c < ITNL_MAX && itnl <= now) {   /* the VSYNC time itself (± the reads around it), in CPU ticks (24 MHz) */
					lo = now - itnl - CSI_VS_SLACK;
					hi = now - itnl + CSI_VS_SLACK;
					lat = itnl;
				}
			}
			/* two or more counted and the last one that recent: it may have come after the status read (frame k + 1 in
			 * the next slot already, not a merge) — only possible when the interrupt is about a period late; the
			 * numbering may be one off here: marked. One counted is always the VSYNC whose bit was read. */
			cr.cnt_ahead = cr.cnt_ok && n >= 2u && itnl < CNT_WIN;
			if (cr.cnt_ahead) {
				cr.cnt_unsure++;
				cr.vs_resets++;
			}
		}
		if (cr.irq) {                           /* T-065: VSYNC → BUFA (exact with the counter, else an upper bound), time
		                                           between VSYNCs handled */
			cr.vs_irq++;
			if (lat > cr.lat_max)
				cr.lat_max = lat;
			if (lat > cr.gap_max)
				cr.gap_max = lat;
			if (cr.t_last_vs && now - cr.t_last_vs > cr.vs_gap_max)
				cr.vs_gap_max = now - cr.t_last_vs;
		}
		cr.t_vs_lo = lo;
		cr.t_vs_hi = hi;
		cr.vs_bad = 0;
		if (!cr.t_last_vs)
			cr.first_vs_us = (u32)((now - cr.t_start) / 24u);   /* upper bound: the VSYNC came within this poll gap */
		if (miss) {
			cr.started += miss;                 /* frames that went into the slot under the merged VSYNC: lost, and the */
			cr.lost += miss;                    /* consumer sees the jump in frame numbers (a gap block, not a silent join) */
			cr.missed_vs += miss;
		}
		cr.t_last_vs = now;
		cr.wr = 1;
		cr.latched = cr.pending;                /* the CSI writes this frame there now */
		cr.latched_no = cr.started++;
		/* after a storm the status cannot be trusted (a bit that does not clear: frame done may stand for good) — every
		 * frame from then on carries the flag (bit 0: data suspect), not only the count */
		cr.bad[cr.latched < cr.nslots ? cr.latched : cr.nslots] = (cr.irq_flags & CSI_IRQ_STORM) ? 1u : 0u;
		if (cr.latched < cr.nslots)
			cr.st[cr.latched] = RS_WRITING;
		cr.pending = cr.cand;                   /* written to BUFA by the caller: latched at the next VSYNC */
		if (cr.pending < cr.nslots)
			cr.st[cr.pending] = RS_NEXT;
		set_cand(next_slot(cr.pending));        /* for the VSYNC after: ready before it comes */
	}
}

/* Line 116 is given up (storm in the handler, or dead): the ring is polled from now on, marked in irq_flags and vs_resets
 * (the PC's csi_lost_reliable is then False). The CPU IRQs are closed by the next csi_ring_poll (main context). */
static void irq_give_up(u32 why)
{
	csi_irq_line_off();
	cr.irq = 0;
	cr.irq_flags |= why;
	cr.vs_resets++;
	if (why & CSI_IRQ_STORM) {                  /* the frames not taken yet came under that status too: flagged */
		for (u32 k = cr.qg; k != cr.qh; k++)
			cr.bad[cr.q[k % CSI_QLEN]] = 1;
		cr.bad[cr.latched < cr.nslots ? cr.latched : cr.nslots] = 1;
	}
}

/* GIC 116 (level, CH_INT_EN = VSYNC | frame done). Integer only; see the header of the ring for what it owns. */
static void csi_irq(void)
{
	u32 sta;
	u64 t;

	if (!cr.irq) {
		/* a late one after the line was given up / the ring stopped (the line is off before that, so not expected):
		 * the status is left to the poll */
		csi_irq_line_off();
		return;
	}
	sta = take_status();                        /* FIRST: status read, BUFA (VSYNC), clear */
	t = time_ticks();
	cr.irq_n++;
	for (u32 n = 0;; n++) {
		service(sta, t);                        /* a read without a VSYNC too: the next one comes after t (lower bound) */
		if (!(sta & ST_IRQ) || n == IRQ_LOOP)   /* bits standing after IRQ_LOOP reads: the level line fires again */
			break;
		t = time_ticks();
		sta = take_status();                    /* anything new meanwhile */
	}
	/* storm: more interrupts in the window than frames can explain → line off, the ring polled, marked */
	if (t - cr.t_sw >= cr.sw_ticks) {
		cr.t_sw = t;
		cr.sw_n = 0;
	}
	if (++cr.sw_n > cr.sw_lim)
		irq_give_up(CSI_IRQ_STORM);
}

void csi_ring_poll(void)
{
	u32 sta;
	u64 tp;

	if (!cr.on)
		return;
	if (cr.irq) {                               /* served by the interrupt: only check that it is delivered */
		u32 s = csi_irq_lock(), n = cr.irq_n;
		sta = REG32(CH_INTSTA) & ST_IRQ;
		tp = time_ticks();
		if (!sta || n != cr.dead_n || !cr.t_dead) {
			cr.t_dead = sta ? tp : 0;           /* (t_dead = 0: nothing standing) */
			cr.dead_n = n;
		} else if (tp - cr.t_dead > DEAD_TICKS) {
			irq_give_up(CSI_IRQ_DEAD);          /* standing 2 ms, no interrupt taken: GIC 116 does not reach the CPU */
		}
		csi_irq_unlock(s);
		if (cr.irq)
			return;
	}
	if (cr.attached) {                          /* given up (storm / dead): close the CPU IRQs as before the ring, poll */
		csi_irq_detach();
		cr.attached = 0;
	}
	tp = time_ticks();
	sta = take_status();                        /* BUFA right after the read (before T-065: after the bookkeeping, № 9) */
	service(sta, tp);
}

int csi_ring_get(u32 *addr, u32 *len, u32 *frame_no)
{
	u32 i, s, a, f;

	csi_ring_poll();
	s = csi_irq_lock();
	if (cr.qg == cr.qh) {
		csi_irq_unlock(s);
		return 0;
	}
	i = cr.q[cr.qg % CSI_QLEN];
	cr.qg++;
	*frame_no = cr.no[i];
	f = cr.bad[i];
	csi_irq_unlock(s);
	a = slot_addr(i);                           /* READY and taken: the handler never touches this slot until released */
	*addr = a;
	*len = cr.fbytes;
	cr.last_flags = f;
	cr.bad_frames += f;
	dcache_invalidate((void *)a, cr.fbytes);
	return 1;
}

void csi_ring_release(void)
{
	u32 s = csi_irq_lock(), i;

	if (cr.qt != cr.qg) {
		i = cr.q[cr.qt % CSI_QLEN];
		cr.st[i] = RS_FREE;
		cr.qt++;
		if (cr.on && !cr.ser && cr.cand >= cr.nslots)   /* the next-but-one frame was going to the discard slot: give it this one */
			set_cand(i);
	}
	csi_irq_unlock(s);
}

void csi_ring_stop(void)
{
	if (!cr.on)
		return;
	if (cr.attached)
		csi_irq_detach();                       /* T-065: CPU IRQs masked, line 116 off — before the CSI stops */
	cr.irq = cr.attached = 0;
	REG32(CSI_CAP) = 0;
	fpga_bus_gpio();                            /* PE1 drops inside, after the pins are held (no stray strobe) */
	REG32(CH_INTSTA) = 0xffu;
	cr.csi_en = REG32(CSI_EN);                  /* P-9 B: as the ring ran (SERIES_STAT after the stop) */
	cr.frm_clk = REG32(CSI_FRM_CLK);
	REG32(CSI_EN) &= ~(EN_CLK_CNT | EN_CLK_CNT_SPL);   /* as before the ring (single capture never used them) */
	if (!(cr.misc_before & CSI_MISC_ON))        /* the counter's clock off again, only if ring_go switched it on */
		REG32(CCU_CSI_MISC) &= ~CSI_MISC_ON;
	cr.on = 0;
	inited = 0;
}

int csi_ring_running(void) { return cr.on; }

void csi_ring_stat(struct csi_ring_stat *s)
{
	u32 k = csi_irq_lock();
	u64 gap = cr.gap_max, lat = cr.lat_max, vg = cr.vs_gap_max;

	s->on = cr.on; s->lines = cr.lines; s->fbytes = cr.fbytes; s->nslots = cr.nslots;
	s->started = cr.started; s->lost = cr.lost; s->of_err = cr.of_err; s->polls_late = cr.polls_late;
	s->ready = cr.qh - cr.qg;
	s->missed_vs = cr.missed_vs;
	s->bad_frames = cr.bad_frames;
	s->first_vs_us = cr.first_vs_us;
	s->vs_resets = cr.vs_resets;
	s->taken = cr.qg - cr.qt;
	s->irq_n = cr.irq_n;
	s->vs_irq = cr.vs_irq;
	s->irq_flags = cr.irq_flags;
	s->fd_min_ticks = cr.fd_min;
	s->fd_max_ticks = cr.fd_max;
	s->fd_n = cr.fd_n;
	s->q_drop = cr.q_drop;
	if (cr.on) {                                /* P-9 B: raw registers now (after the stop: as at the stop) */
		cr.csi_en = REG32(CSI_EN);
		cr.frm_clk = REG32(CSI_FRM_CLK);
	}
	s->lat_max_ticks = (lat / CSI_CNT_X) > 0xFFFFFFFFull ? 0xFFFFFFFFu : (u32)(lat / CSI_CNT_X);   /* CSI counter ticks (12 MHz) */
	s->fp_min_ticks = cr.fp_min;
	s->fp_max_ticks = cr.fp_max;
	s->fp_n = cr.fp_n;
	s->cnt_used = cr.cnt_used;
	s->itnl_zero = cr.itnl_zero;
	s->fd_zero = cr.fd_zero;
	s->cnt_raw = cr.cnt_r;
	s->fd_raw = cr.fd_r;
	s->misc_before = cr.misc_before;
	s->misc_after = cr.misc_after;
	s->csi_en = cr.csi_en;
	s->frm_clk_cnt = cr.frm_clk;
	csi_irq_unlock(k);
	s->poll_gap_max_us = (u32)(gap / 24u);
	s->period_us = ring_rate_known && !ring_var ? (u32)(cr.period / 24u) : 0u;   /* W-3 ESK: Rice — no frame period */
	s->vs_bufa_max_us = (u32)(lat / 24u);
	s->vs_gap_max_us = (u32)(vg / 24u);
}
