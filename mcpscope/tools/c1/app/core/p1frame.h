/* Mode R1 "frame from the FPGA" (docs/51 1.5, protocol C2 docs/45 §0.2, §0.6): arm → triggered frame in the FPGA ring →
 * read out through CSI into the capture buffer → measurements → next segment; FRAME_READ sends the frames to the PC as
 * DPS2 blocks through the existing stream (source buffer, zero copy on USB). Formats: docs/56_p1_frame.md.
 *
 * Backends:
 *   scope8 (now): ring 3070 words × 16 samples (8 lanes × 6140 samples, scope8.v:164-191), fixed pre/post (post 1536 words),
 *     arm reg 0x0F, done 0x0A, hit 0x18, trigger word 0x14/0x15; read out lane by lane (reg 0x1F lane, 0x22 length,
 *     PE1 → CSI, scope8.v:380-413) — one CSI line of 6144 bytes per lane. Measurements on the CPU.
 *   scope9: ring/trigger/measure blocks D/V/Zh (docs/46 §2a; registers in docs/55 when the FPGA side has them) → E_UNSUPPORTED.
 * Everything here runs in the main loop: p1_poll() advances the state machine; nothing blocks longer than one segment read. */
#pragma once
#include "hw.h"
#include "proto.h"

#define C_FRAME_ARM   0x0200
#define C_FRAME_STAT  0x0201
#define C_FRAME_READ  0x0202
#define C_FRAME_STOP  0x0203            /* new: stop an armed/running sequence (keeps what is done) */

#define P1_LANES      8u
#define P1_LANE_SAMP  6140u             /* scope8: 3070 words × 2 samples per lane */
#define P1_LANE_STRIDE 6144u            /* one CSI line per lane in the buffer (4 tail bytes per lane are not samples) */
#define P1_SEG_BYTES  (P1_LANES * P1_LANE_STRIDE)   /* 49152, 64-aligned */
#define P1_SEG_INFO   32u               /* bytes per segment in FRAME_STAT */

/* FRAME_ARM flags */
#define P1F_NO_MEASURE 1u                /* no CPU measurements */
#define P1F_RING       2u                /* ring of N segments: re-arm until FRAME_STOP or the time limit, oldest overwritten */

/* FRAME_STAT segment flags (u16; bits 0..2 as before: CPU time, CPU measurements, FPGA measurements). scope8, a hit and
 * an applied TRIG_SET level: the core checks the comparator's place in the data (docs/56 §1e) */
#define P1SF_PLACE     0x08u            /* the place was checked */
#define P1SF_RISE      0x10u            /* rising crossing of the level there: label (time order, t = 8·i + slot of lane) =
                                           trel·16 + tpos + (s8)(flags >> 8) */
#define P1SF_FALL      0x20u            /* falling crossing there: scope8's comparator fired on a fall (not the set slope) */
#define P1SF_LCAL      0x40u            /* the place was found on bus-corrected codes (cal_lane8: zeros, gains, cycles; T-055) */
#define P1_EDGE_WIN    32u              /* ± samples around the comparator's place searched for the crossing */

enum { P1_IDLE = 0, P1_ARMED = 1, P1_READING = 2, P1_READY = 3, P1_TIMEOUT = 4, P1_ERROR = 5, P1_STOPPED = 6 };

int  p1_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r);   /* E_UNKNOWN_CMD if not 0x0200..0x0203 */
void p1_poll(void);                     /* from the main loop, every pass */
int  p1_busy(void);                     /* armed or reading: holds the FPGA bus between steps */
int  p1_cmd_from_p4(u16 cmd, const u8 *p, u32 n, struct cmd_result *r);   /* p4acc only: R1 inside R4 (nesting) */
int  p1_cmd_from_cap(u16 cmd, const u8 *p, u32 n, struct cmd_result *r);  /* capmeas only: R1 inside CAPTURE */
u32  p1_frame_samples(void);             /* samples per frame of the loaded design: scope8 49120, scope9 49152 */
int  p1_lane_major(void);               /* 1: segment = 8 lanes × 6144 B (scope8); 0: samples in time order (scope9) */
void p1_release_hold(void);             /* drop held segments, as FRAME_STOP 1 (R4 after summing) */
int  p1_holds_buffer(void);             /* taken segments still in the capture buffer (FRAME_STOP 1 releases) */
void p1_stop(void);
