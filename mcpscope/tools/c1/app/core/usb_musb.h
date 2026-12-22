/* Bare-metal USB 2.0 device driver for the Allwinner V3s/R11 MUSB OTG controller (dpos350p/docs/44, fw/core/usb_musb.md).
 * Polling only (no IRQ): usb_init() on demand (never at app start — it puts D+ on the bus), then usb_poll() often.
 * One vendor interface: bulk IN 0x81 / bulk OUT 0x01, 512 (HS) / 64 (FS). VID:PID 8888:2222.
 * No calls into the stock firmware. Uses only hw.h. */
#pragma once
#include "hw.h"

/* ---- usb_init() flags ---- */
#define USB_INIT_PHY_LINUX   (1u << 0)  /* PHY tuning as Linux phy-sun4i-usb (RES45 cal, TX ampl 0x14, disc thr 3), proper addresses */
#define USB_INIT_PHY_NONE    (1u << 1)  /* no PHY bit writes at all (reset defaults) */
                                        /* neither: exact replica of the stock firmware sequence (PHYCTL=2, its bit writes, PHYCTL=0) */
#define USB_INIT_NO_ROUTE    (1u << 2)  /* do not set OTGCTL bit 0 (PHY0 → MUSB); stock firmware never writes it, Linux does */
#define USB_INIT_PMU_SIDDQ   (1u << 3)  /* clear SIDDQ (bit 1) in PMU0 0x01C1A810 as Linux does; stock does not */
#define USB_INIT_FIFO_PROBE  (1u << 4)  /* CPU-only FIFO RAM size probe before the controller is set up (see usb_musb.md) */
#define USB_INIT_FS_ONLY     (1u << 5)  /* do not enable high speed (HSEnab = 0) */
#define USB_INIT_LATE_FADDR  (1u << 6)  /* FADDR after the SET_ADDRESS status stage (Linux) instead of before it (stock) */

/* ---- runtime options (usb_set_opts / 'MODE' command) ---- */
#define USB_OPT_DPB          (1u << 0)  /* (a) double-buffered EP1 TX FIFO */
#define USB_OPT_LDM          (1u << 1)  /* (b) FIFO writes from memory with LDM 8-word bursts + 8 STR (else plain word loop) */
#define USB_OPT_SPLIT        (1u << 2)  /* (c) bulk split: TXMAXP = 512 | (m-1) << 11, one TxPktRdy per m*512 */
#define USB_OPT_DMA          (1u << 3)  /* (d) pattern stream through DMA: inner DMA of the controller (default) or system DMA (SYSDMA) */
#define USB_OPT_AUTOSET      (1u << 4)  /* TXCSR AutoSet: hardware sets TxPktRdy when a full packet is in the FIFO */
#define USB_OPT_SRC_BUF      (1u << 5)  /* pattern stream: pattern_fill() into RAM, then copy to FIFO (else counter → FIFO directly) */
#define USB_OPT_DMA_BURST8   (1u << 6)  /* system DMA destination burst 8 (else 16) */
#define USB_OPT_SYSDMA       (1u << 7)  /* with USB_OPT_DMA: the system DMA (DRQ 17, max 38.9 MB/s) instead of the controller's own inner
                                           DMA (regs 0x500/0x540, BSP SW_UDC_DMA_INNER for sun8iw8 = V3s; 47 MB/s, 2026-11-08) */
#define USB_OPT_DEFAULT      (USB_OPT_DPB)

/* System DMA channel used by option (d); other drivers must not use it. */
#ifndef USB_DMA_CH
#define USB_DMA_CH 7
#endif

struct usb_stats {
	u32 opts, split_m;              /* options in effect */
	u32 hs, configured, suspended, streaming, stream_err;   /* stream_err: 1 stopped by reset/suspend, 2 DMA timeout */
	u64 stream_bytes;               /* pattern bytes loaded into the FIFO in the current/last stream */
	u64 stream_total;               /* requested, 0 = endless */
	u32 stream_units;               /* FIFO loads (packets, or m-packet groups with split) */
	u32 busy_polls;                 /* TX slot found busy while streaming ("stalls") */
	u64 stream_ticks;               /* first load → last load, 24 MHz ticks (time_ticks) */
	u32 dma_chunks, dma_timeouts;
	u32 bus_resets, suspends, resumes, setups, ep0_stalls;
	u32 rx_packets, rx_bytes, rx_nak_full, cmds, bad_cmds;
	u32 autoset_miss;               /* AutoSet did not set TxPktRdy after a full load; set by hand */
	u32 tx_ring_bytes;              /* bytes sent from usb_tx() */
	u32 fifo_ram;                   /* FIFO RAM size the layout assumes (4096 by default) */
	u32 fifo_probe;                 /* result of USB_INIT_FIFO_PROBE, see usb_musb.md */
	u32 fifo_probe_raw[4];
	u32 txfifo;                     /* TXFIFOSZ | TXFIFOADD << 8 of EP1 */
	u32 iscr, otgctl_before, devctl, power;
	u32 ctl_rx_bytes, ctl_tx_bytes;            /* EP2 control channel */
	u32 data_tx_bytes;                         /* EP1 IN data jobs (usb_data_send) */
};

int  usb_init(u32 init_flags);          /* 0 ok, -1 timeout in the reset/clock bring-up (never blocks > ~20 ms) */
void usb_deinit(void);                  /* soft disconnect (D+ released), DMA stopped, PHY and controller clocks off + reset */
#define usb_off usb_deinit
void usb_poll(void);                    /* call often; returns within the poll budget (default 1000 us) */

int  usb_ready(void);                   /* configured by a host and not suspended */
int  usb_set_opts(u32 opts, u32 split_m);   /* -1 if a stream is running; FIFO re-layout is applied when EP1 is idle */
void usb_set_poll_budget(u32 us);       /* max time usb_poll() keeps feeding the stream (<= 30000); 0 = one pass */
void usb_set_fifo_ram(u32 bytes);       /* 4096 or 8192 only (others ignored): limit for the FIFO layout */
void usb_set_serial(const char *s);     /* serial string (ASCII, <= 31 chars), before usb_init */
void usb_cmd_enable(int on);            /* bench commands on OUT ('STRT', ...), default on */
void usb_get_stats(struct usb_stats *s);
void usb_clear_stats(void);

/* Data API (non-blocking). usb_tx data is sent when no pattern stream is running. */
u32  usb_tx_space(void);
u32  usb_tx(const void *buf, u32 len);  /* returns bytes accepted */
void usb_tx_flush(void);                /* end the transfer: a ZLP after the queued data if its last packet is full */
u32  usb_rx(void *buf, u32 max);        /* returns bytes copied */

/* Control channel on EP2 (OUT 0x02 requests, IN 0x82 responses/events; docs/50). usb_ctl_send keeps the pointer: the buffer
 * must stay unchanged until usb_ctl_busy() == 0. */
u32  usb_ctl_rx(void *buf, u32 max);
int  usb_ctl_send(const void *p, u32 len);   /* 1 = taken, 0 = busy or not configured */
int  usb_ctl_busy(void);

/* Data up on EP1 IN through the inner DMA (protocol-v2 stream blocks). len: whole 512-byte packets (≤ 0x3FE00), 0 = ZLP.
 * The memory must stay unchanged until the job is done (usb_data_space grows again / usb_data_idle). */
int  usb_data_send(const void *p, u32 len);  /* 1 = queued */
u32  usb_data_space(void);
int  usb_data_idle(void);
void usb_data_service(void);            /* advance the DMA queue now (call between blocks in a busy loop) */
/* Zero-copy producers (stream.c, docs/51 1.1): the same job without the cache clean — only for memory a device wrote and the
 * CPU only read (no dirty line can exist there). Tickets: after a send, usb_data_queued() is the job's ticket; the memory is
 * free again when (s32)(usb_data_done() - ticket) >= 0 (jobs dropped by a USB reset count as done). */
int  usb_data_send_nc(const void *p, u32 len);
u32  usb_data_queued(void);
u32  usb_data_done(void);
u32  usb_data_stall_ms(void);           /* ms without progress while jobs wait (PC not reading EP1); 0 = idle */
void usb_data_drop(void);               /* drop all data jobs (they count as done); the DMA stops reading memory */
#define USB_DATA_STALL_MS 2000u
int  usb_data_unstick(void);            /* jobs waiting and no progress for 2 s (PC not reading) → dropped; 1 = dropped */
u32  usb_data_drops(void);              /* times usb_data_unstick dropped the queue */
u32  usb_data_idle_us(void);            /* total µs the inner DMA waited with a job queued (queue not serviced in time) */
u32  usb_data_late_us(void);            /* estimated µs between a job's real end and its notice while another job waited (T-005) */
void usb_data_est_reset(void);          /* T-016/T-022: [33] and [37] from zero (and no rate kept): STREAM_OPEN, queue idle */
/* P-9 Ts14: the USB interrupt (line 103) — the inner-DMA end of a job starts the next one (usb_musb.c usb_isr) */
u32  usb_data_irq_jobs(void);           /* jobs the handler started */
u32  usb_data_irq_n(void);              /* handler entries */
u32  usb_data_irq_parks(void);          /* entries for a cause it does not serve (line off until the next usb_poll) */
/* T-022 (r4, ANALYSIS-r3 §2.4): run-time switches for the A/B of the r3 USB speed regression (usb_pattern 47.1 → 44.4 MB/s).
 * 0 = r3 behaviour (default after boot); each set bit puts back what r2f did there. Read on every use (on the fly, mid-stream
 * too: every position is a valid way to run the queue); the stream format, CRC and block numbers do not depend on them.
 * Set by STREAM_STAT with 'TUNE' (stream.c, docs/45 «STREAM_STAT TUNE»), seen in STREAM_STAT [38]. */
#define USB_TUNE_NO_TAIL     (1u << 0)  /* stream.c usb_step: no wait for the end of the running job when the queue is full */
#define USB_TUNE_TAIL_CSI    (1u << 1)  /* … the wait only for the CSI source (pattern/buffer/synth/rec: none); NO_TAIL wins */
#define USB_TUNE_NO_LOOK     (1u << 2)  /* job_service: no read of U_IDMA_BC / time while a job moves ([37] then by rate) */
#define USB_TUNE_CRC16K      (1u << 3)  /* stream.c crc_svc: queue serviced every 16 KB of CRC (r3: 8 KB) */
#define USB_TUNE_NO_SHORT    (1u << 4)  /* job_service: no start wait (≤ USB_SHORT_SPIN_US) for short jobs */
#define USB_TUNE_MASK        0x1Fu
#define USB_TUNE_R2F         (USB_TUNE_NO_TAIL | USB_TUNE_NO_LOOK | USB_TUNE_CRC16K | USB_TUNE_NO_SHORT)
u32  usb_tune_get(void);
void usb_tune_set(u32 mask, u32 value); /* bits outside USB_TUNE_MASK are ignored (the caller refuses them) */
#define USB_DATA_MAX 0x3FE00u                   /* one job: the inner-DMA byte count is 18 bits (whole packets) */
#define USB_DATA_JOBS 32u                       /* jobs the queue holds (usb_data_space() when empty) */
/* T-005 (r3): header in place — the job [p, p+len) starts with a 32-byte block header that is written to p (32-aligned) only
 * when the job starts, after the job before it is done: there p holds the last 32 bytes of the previous block's payload (the
 * same CSI frame). The CPU never writes p otherwise; the rest of the job is as usb_data_send_nc (no cache clean). */
int  usb_data_send_hp(void *p, u32 len, const void *hdr32);
/* T-005b: that header is the only memory the driver writes for a job, and its only user is the CSI stream (stream.c): the
 * 32 bytes must lie inside the capture buffer (MEM_POOL0 = CAP_BUF of fpga_csi.h) and be 32-aligned, else usb_data_send_hp
 * refuses (returns 0: nothing queued, nothing written). Pure, host-tested (host/tests/test_usb_job_est.py). */
static inline int usb_hp_addr_ok(u32 a)
{
	return !(a & 31u) && a >= MEM_POOL0_LO && a <= MEM_POOL0_HI - 32u;
}
u32  usb_data_left(void);               /* bytes the running job still has to move (0 = none running) */
/* STREAM_STAT [37] (usb_data_late_us), T-005b: estimated end of a job in 24 MHz ticks, used when the CPU notices it is done.
 * The job started at t0 (len bytes). The CPU's last look at it: seen = 0 — none since the start; else at t_look with left
 * bytes still to move (left 0: it was done by then — the wait for a short job saw its end). Rate where no look covers the
 * job: tpb_q16 = ticks per byte (Q16), never below USB_TPB_Q16_MIN (47.2 MB/s, the inner DMA without CSI, usb_musb.md §0):
 * a faster rate would put the end earlier and the idle after it larger — the estimate leans to less idle, not more.
 *   seen, 0 < left < len, ≥ 64 KB moved: t_look + left × own rate so far (usb_job_tpb_q16)
 *   seen, 0 < left < len, less moved:  as left = len, from the look or from the start, whichever ends later
 *   seen, left = 0:       t_look (the end was at or before it)
 *   seen, left = len:     max(t_look + left × tpb, t0 + len × tpb) (nothing measurable moved yet)
 *   not seen:             t0 + len × tpb
 * and, when seen, never before t_look + left × 47.2 MB/s (what is left moves no faster).
 * T-005c (review SEC-T-005b № 1): BC may count the bytes the DMA has put into the FIFO (❓ usb_musb.md §13), so it can lead
 * the bus by up to USB_FIFO_LEAD (EP1 FIFO, 2 × 512 B) — right after the start too. The own rate takes the moved bytes less
 * that lead (a slower rate: the end later, the idle less), and a look with < 64 KB moved gives no rate of its own: before,
 * a look 1 µs after the start with 512 B already gone counted the job 20× too fast and nearly its whole length as idle.
 * The idle (the caller adds it only while another job waited) = now − end, 0 if the end is not before now. */
#define USB_TPB_Q16_MIN 33324u                  /* 24e6 / 47.2e6 × 65536, rounded up */
#define USB_FIFO_LEAD   1024u                   /* BC may lead the bus by the EP1 FIFO (double buffer 2 × 512 B) */
/* The rate (ticks per byte, Q16) a look shows for its job, when enough has moved to measure (≥ 64 KB); 0 = no measure.
 * The moved bytes are taken less USB_FIFO_LEAD (BC may count those still in the FIFO): the rate leans slower. */
static inline u32 usb_job_tpb_q16(u64 t0, u64 t_look, u32 left, u32 len)
{
	u64 moved = len > left ? len - left : 0, q;

	if (moved < 65536u || t_look <= t0)
		return 0;
	q = ((t_look - t0) << 16) / (moved - USB_FIFO_LEAD);
	return q > 0xFFFFFFFFu ? 0xFFFFFFFFu : (u32)q;
}
static inline u64 usb_job_end_est(u64 t0, int seen, u64 t_look, u32 left, u32 len, u32 tpb_q16)
{
	u64 e, lo;
	u32 q;

	if (tpb_q16 < USB_TPB_Q16_MIN)
		tpb_q16 = USB_TPB_Q16_MIN;
	if (!seen)
		return t0 + (((u64)len * tpb_q16) >> 16);
	if (!left)
		return t_look;
	if (left > len)
		left = len;
	q = usb_job_tpb_q16(t0, t_look, left, len);
	if (q) {                                     /* ≥ 64 KB moved: its own rate */
		e = t_look + (((u64)left * q) >> 16);
	} else {                                     /* too little moved to tell: the rate given, from the look or the start */
		e = t_look + (((u64)left * tpb_q16) >> 16);
		lo = t0 + (((u64)len * tpb_q16) >> 16);
		if (e < lo)
			e = lo;
	}
	lo = t_look + (((u64)left * USB_TPB_Q16_MIN) >> 16);   /* what is left moves no faster than 47.2 MB/s */
	return e < lo ? lo : e;
}
static inline u64 usb_job_late(u64 now, u64 end) { return now > end ? now - end : 0; }
/* The bookkeeping of job_service() for [33] and [37], as pure helpers (host-tested with the queue model of
 * fw/tools/stream_host, host/tests/test_stream_zc.py: two streams in a row). Times in 24 MHz ticks. */
struct usb_job_acct {
	u64 t_free;                         /* a job waits since (its queueing into an idle queue / the end of the one before); 0 none */
	u64 idle;                           /* [33]: Σ start − t_free */
	u64 t_start, t_busy;                /* the running job: started; the CPU's last look at it */
	u64 late;                           /* [37]: Σ estimated idle after a job's end, while another waited */
	u32 left_busy, seen, tpb_q16;       /* the last look: bytes left, 1 = there was one; the rate of the last job measured */
};
/* STREAM_OPEN (T-016): the sums and the rate kept from the stream before go; t_free too (the queue is idle then) */
static inline void usb_acct_reset(struct usb_job_acct *a)
{
	a->t_free = a->idle = a->late = 0;
	a->tpb_q16 = 0;
}
static inline void usb_acct_queued_idle(struct usb_job_acct *a, u64 now) { a->t_free = now; }
static inline void usb_acct_look(struct usb_job_acct *a, u64 now, u32 left)
{
	a->t_busy = now;
	a->left_busy = left;
	a->seen = 1;
}
static inline void usb_acct_start(struct usb_job_acct *a, u64 now)
{
	a->t_start = a->t_busy = now;
	a->left_busy = 0;
	a->seen = 0;
	if (a->t_free) {
		a->idle += now - a->t_free;
		a->t_free = 0;
	}
}
/* the CPU noticed the end of a job of len bytes at now; waiting = another job is queued behind it */
static inline void usb_acct_end(struct usb_job_acct *a, u64 now, u32 len, int waiting)
{
	if (a->seen) {                          /* the rate for jobs nobody looks at: the last one measured */
		u32 q = usb_job_tpb_q16(a->t_start, a->t_busy, a->left_busy, len);
		if (q)
			a->tpb_q16 = q;
	}
	if (waiting)                            /* a job waits: estimate when this one really ended */
		a->late += usb_job_late(now, usb_job_end_est(a->t_start, a->seen, a->t_busy, a->left_busy, len, a->tpb_q16));
	a->t_free = waiting ? now : 0;          /* the next job waits from now */
}
#define USB_SHORT_JOB     2048u         /* jobs up to this long are waited for at their start (≈ 4 packets) … */
#define USB_SHORT_SPIN_US 60u           /* … at most this long; then the next one starts at once */

/* Pattern source (docs/44 test stream: u32 LE counter from 0). */
void usb_stream_start(u64 total_bytes); /* 0 = endless */
void usb_stream_stop(void);

/* Bench command opcodes: first 4 bytes of an OUT packet of 4..16 bytes, ASCII, little-endian u32. */
#define USB_CMD(a, b, c, d) ((u32)(a) | (u32)(b) << 8 | (u32)(c) << 16 | (u32)(d) << 24)
#define USB_CMD_STRT USB_CMD('S', 'T', 'R', 'T')  /* [u32 total_lo] [u32 total_hi] — start stream, 0/absent = endless */
#define USB_CMD_STOP USB_CMD('S', 'T', 'O', 'P')  /* stop now (DMA too), ZLP if the last packet was full (not after DMA) */
#define USB_CMD_STAT USB_CMD('S', 'T', 'A', 'T')  /* reply: 144-byte status (struct usb_stat_reply), sent when no stream runs */
#define USB_CMD_MODE USB_CMD('M', 'O', 'D', 'E')  /* u32 opts [u32 split_m] [u32 poll_budget_us <= 30000] */
#define USB_CMD_FPRB USB_CMD('F', 'P', 'R', 'B')  /* u32 off1, u32 off2 — FIFO RAM alias probe, reply 512 bytes */
#define USB_CMD_RSET USB_CMD('R', 'S', 'E', 'T')  /* clear statistics */
#define USB_CMD_DPAR USB_CMD('D', 'P', 'A', 'R')  /* u32 para, u32 cfg (0 = computed) [, u32 chunk bytes] — DMA experiments; clears usb_dma_t */

#define USB_STAT_MAGIC USB_CMD('S', 'T', 'A', 'T')
struct usb_stat_reply {                 /* 36 x u32 LE = 144 bytes */
	u32 magic, version, opts, flags;    /* flags: split_m | hs<<8 | configured<<9 | streaming<<10 | stream_err<<12 */
	u32 bytes_lo, bytes_hi, units, busy_polls;
	u32 ticks_lo, ticks_hi, dma_chunks, dma_timeouts;   /* ticks: 24 MHz, first → last FIFO load */
	u32 bus_resets, suspends, setups, ep0_stalls;
	u32 rx_packets, rx_bytes, cmds, bad_cmds;
	u32 fifo_ram, fifo_probe, txfifo, iscr;
	u32 otgctl_before, devctl, power, tx_ring_bytes;
	u32 total_lo, total_hi, rx_nak_full, poll_budget;
	u32 autoset_miss, fifo_probe_raw[3];  /* 36 words = 144 bytes in all */
};
