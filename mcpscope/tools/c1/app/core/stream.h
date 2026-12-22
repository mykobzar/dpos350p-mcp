/* Protocol-v2 data stream (dpos350p/docs/45 §2–3, fw/core/stream.md): DPS2 blocks, one UDP datagram each, over SPI frames of
 * type 6 to the ESP (0.11.0+), credit flow control, a RAM ring of sent blocks for STREAM_RESEND. */
#pragma once
#include "hw.h"
#include "proto.h"

#define C_STREAM2_OPEN   0x0020
#define C_STREAM2_CLOSE  0x0021
#define C_STREAM2_RESEND 0x0022
#define C_STREAM2_STAT   0x0023

int stream_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r);   /* E_UNKNOWN_CMD if not 0x0020..0x0023 */
int stream_running(void);
int stream_unstick_tail(void);           /* T-021b: drop USB data stuck 2 s when no stream runs (stream.c) */
int stream_uses_xform(void);                   /* an open stream runs through the conversions (XFORM_SET refused) */
int stream_esp_flow_on(void);                   /* an ESP stream with flow control (credit) is running */
int stream_on_usb(void);                        /* the open stream goes to USB EP1 (stepped by usb_link_poll) */                       /* blocks waiting to go (data, resends, end block) */
void stream_step(u32 budget_us);                /* from esp_poll(), between exchanges */
void stream_usb_gone(void);                     /* USB went off: end a USB stream at once (no ZLP), free the bus */
void stream_stop(void);
/* Kind-4 event mark at the current output position (45 §0.6): type 0x100+ = core events (0x101 battery warning, 0x102
 * settings changed, …); 1 = queued, 0 = no data stream or the queue (8) is full. */
int stream_mark(u32 type, u32 arg);
/* The same at byte byte_off of source frame frame_no (CSI ring or R2 record frame numbers; gaps counted): e.g. the trigger
 * frame of a record. */
int stream_mark_frame(u32 type, u32 arg, u32 frame_no, u32 byte_off);

/* R1 (docs/56 §3): stream a memory range (raw, zero copy on USB when 32-aligned) with an extra JSON part in the kind-1
 * block (desc writes `"key":{...}` without a leading comma, returns chars, ≤ cap) and a kind-5 block before each segment
 * (off = byte offset in the range, ascending). The segment list is copied. Returns as STREAM_OPEN (r->out = its reply). */
#define STREAM_SEG_MAX 640u
struct stream_seg { u32 off, len, no, frac256; u64 t48; };
typedef int (*stream_desc_fn)(char *buf, u32 cap);
int stream_open_mem(u8 id, u8 transport, u32 addr, u32 len, stream_desc_fn desc, const struct stream_seg *seg, u32 nseg,
		    struct cmd_result *r);
/* 1 = a stream (or its USB jobs still in flight) reads memory overlapping [addr, addr + len): capture into another part is fine */
int stream_mem_busy(u32 addr, u32 len);                         /* drop data still to be produced (another stream takes the bus) */

/* Data source for the stream: fills ≤ max payload bytes for samples starting at first_sample; returns bytes placed
 * (multiple of the sample size), *n_samples set; 0 = source exhausted. Built in: pattern and memory buffer. */
typedef u32 (*stream_fill_fn)(void *ctx, u8 *dst, u32 max, u64 first_sample, u32 *n_samples);
