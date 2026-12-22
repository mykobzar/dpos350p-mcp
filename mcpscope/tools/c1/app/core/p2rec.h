/* Mode R2 "deep record into CPU memory" (docs/51 1.6, protocol docs/45 §0.3 DEEP_*; memory docs/58).
 * The FPGA stream (scope8 >= 0xC2DA, CSI frames) goes into a ring of frames over every free piece of DRAM
 * (memmap_rec_claim); a trigger (now: DEEP_STOP / DEEP_TRIG; later an in-band mark of scope9) ends the pre-trigger part,
 * `post` more frames are written, the CSI stops and the record stays in memory. DEEP_READ uploads it as a DPS2 stream of
 * source 4 «rec» (stream.c, USB without copy / Wi-Fi as before); the record is kept, so STREAM_RESEND really resends. */
#pragma once
#include "hw.h"
#include "proto.h"

#define C_DEEP_START 0x0210
#define C_DEEP_STOP  0x0211
#define C_DEEP_STAT  0x0212
#define C_DEEP_READ  0x0213

#define SRC_REC 4u                              /* stream.c source for the upload */

/* T-057 (ANALYSIS-r8-ring §5): a stream over the ESP (pattern STREAM_START, BUF_STREAM, protocol-v2 stream on ESP UDP) runs
 * in esp_poll in slices of ESP_STREAM_SLICE_US = 60 ms with no poll of the CSI ring — 9–12 frame periods of a R2 record,
 * merged frames and a count of lost frames above the true one. So the record and an ESP stream never run together: the one
 * that comes second is refused with E_BUSY and a text that says why (the upload of a finished record, DEEP_READ, is not
 * concerned: no ring runs then). */
#define P2_NO_ESP_STREAM "Р2 recording: no ESP stream until it ends (DEEP_STOP 1)"   /* ≤ 64 B: proto.c send_error */

enum { P2_IDLE = 0, P2_ARMED = 1, P2_POST = 2, P2_DONE = 3, P2_ERROR = 4 };

int  p2_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r);   /* E_UNKNOWN_CMD if not 0x0210..0x0213 */
void p2_poll(void);                             /* main loop and esp_poll (T-041); a gap of one frame period already merges frames */
int  p2_recording(void);                        /* CSI busy with R2 (other users of the bus/CSI must wait) */
int  p2_has_record(void);
void p2_trigger(u32 frame_no);                  /* trigger in frame frame_no (now from DEEP_STOP; later in-band FPGA marks) */
void p2_drop(void);                             /* forget the record, give the memory back (memmap_rec_release) */

/* For stream.c, source SRC_REC (record order = frame number order; frame_no from 0 = the oldest frame kept). */
int  p2_frame_get(u32 *addr, u32 *len, u32 *frame_no);   /* next frame not taken yet (cache invalidated); 0 = end */
void p2_frame_release(void);                    /* oldest taken frame done (no-op: the record is kept) */
void p2_frame_rewind(void);                     /* upload again from the first frame */
u32  p2_frame_count(void);
u32  p2_frame_bytes(void);
u32  p2_rate_ksps(void);                         /* sample rate at DEEP_START, kS/s (0 = no record started) */
/* Real resend: stream.c tells which bytes each data block carried; locate gives them back. */
void p2_blocks_reset(void);                      /* forget block places (every upload opens fresh) */
void p2_note_block(u32 seq, u64 first, u32 plen);
int  p2_block_locate(u32 seq, const u8 **data, u32 *plen, u64 *first);   /* 1 = data block of the record */
/* JSON fields for the record description (kind 1): ,"rec":{...}; → bytes written. */
int  p2_desc_json(char *t, u32 cap);
u32  p2_codec(void);                             /* 0 raw, 3 FPGA Rice */
u32  p2_bits(void);
