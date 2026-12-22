/* P-9 B1a: frame accounting of the FAST series (A8.4, A8.5; Ch-036 §3, §6, §13) — with no hardware access, so that
 * a PC test bench checks it together with the real CSI ring (fw/tools/csi_ring_host). Called from the app loop (series.c)
 * one frame at a time in order of receipt: csi_ser_take → (one-line cache) → 16-byte header → sa_frame.
 *   - header: marker 46 23, byte 2 = 0x13 (version 1, FAST frame), XOR of bytes 0…14 = byte 15; a corrupted one — the frame stays
 *     in the series with a mark, its number and timestamp are not used (A8.5);
 *   - numbers modulo 65 536 (after 65 535 — 0, not a gap); gap d − 1 (minus the frames without a valid number in between) — lost;
 *     the same number in a row — the frame was unloaded by the FPGA design again (B4 item 4); backwards — "out of order";
 *   - the CSI count (ring number: VSYNC, merges included) against the FPGA design numbers: mismatch — "count unreliable";
 *   - flags 3, 4, 6 are counted separately; "doubtful" (field 20 of SERIES_STAT, 2026-12-18) — flag 4
 *     or 6, corrupted header, CSI FIFO overflow, number out of order or repeated; flag 3 — only field 24;
 *   - the 40-bit timestamp is extended to 64 by the CPU clock (Ch-036 §7.2): the nearest to previous + Δt × rate / 16;
 *   - ring: the last N frames are kept (order of receipt), otherwise the first N. */
#pragma once
#include "hw.h"
#include "fpga_csi.h"

#define SA_M_BADHDR 1u      /* header corrupted (Ch-036 §6 bit 0) */
#define SA_M_FIFO   2u      /* CSI FIFO overflow while writing the frame */
#define SA_M_ORDER  4u      /* number out of order */
#define SA_M_DUP    8u      /* frame unloaded by the FPGA design again (same number) */
#define SA_M_UNSURE 16u     /* the CSI count around this frame does not match the numbers */
#define SA_M_NOMEAS 32u     /* no measurements (sa_frame always sets it; series.c marks_of clears it for a measured frame) */

/* ts — timestamp up to 64 bits; rno — CSI ring number; lost — frames lost by the FPGA design numbers right before this one (P-9 B1b: kind-3 block,
 * up to 65 535) */
struct sa_ent { u64 ts; u32 rno; u16 slot, no; u8 marks, hflags; u16 lost; };

struct sa {
	u32 n, ring, ksps;
	u32 total;                  /* frames delivered by the ring (received total, the ring may hold > N) */
	u32 kept, head;             /* frames in the table (≤ N), index of the oldest */
	u32 doubtful, bit3, bit4, bit6, bad_hdr, gaps, fifo, order, dup, reused, mism, over;
	u32 fpga_frames;            /* FPGA design frames from the first valid number to the last (by numbers, gaps included) */
	u32 have_prev, prev_no, prev_ring, skipped;
	u32 have_ts;
	u64 ts_prev, t_prev, ts_last;
	struct sa_ent ent[CSI_SER_MAX];
};

void sa_init(struct sa *a, u32 n, int ring, u32 ksps);
/* One frame from csi_ser_take: h — its header (16 bytes), 0 — the slot already holds a newer frame (ring, accounting was late);
 * ring_no — CSI ring number, csi_flags — csi_ser_take flags, t_done — "frame received" time (24 MHz). → frame marks. */
u32 sa_frame(struct sa *a, u32 slot, const u8 *h, u32 ring_no, u32 csi_flags, u64 t_done);
const struct sa_ent *sa_kept(const struct sa *a, u32 i);   /* the i-th in order (0 — the oldest), 0 — no such one */
int sa_header_ok(const u8 *h);                             /* 46 23, 0x13, checksum */
