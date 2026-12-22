/* P-9 B1a (F4, part 1): a series of FAST frames by the CSI interrupt into the first chunk of CPU memory — SERIES_ARM 0x0240,
 * SERIES_STAT 0x0241, SERIES_STOP 0x0243 (layout per Ch-036 §2, §3, §5, §8, §9, §13). SERIES_READ,
 * SERIES_TABLE, the stream and the second chunk — B1b (series_stream.c, series_mem.c). */
#pragma once
#include "hw.h"
#include "proto.h"

#define C_SERIES_ARM   0x0240
#define C_SERIES_STAT  0x0241
#define C_SERIES_STOP  0x0243
#define C_SERIES_READ  0x0242
#define C_SERIES_TABLE 0x0244
#define SERIES_READ_LEN 12u
#define SERIES_ARM_LEN  32u
#define SERIES_ARM_OUT  44u        /* P-10 Z1: + u32 pause 0x0A30 (Ch-037 §9) */
#define SER_PAUSE_DEF   32u        /* Ch-037 §9: default pause between frames, SCLK cycles (F4) */
#define SER_PAUSE_MIN   32u
#define SERIES_STAT_OUT 176u        /* 96 per Ch-036 §3 + tail P-9 B (bytes 96…139) + P-9 M (140 not measured, 144 measured) + P-9 M (148/152 fd − ITNL min/max, 156 frames); fields 80, 84, 96, 148, 152 — 12 MHz CSI cycles; P-10 Z1: 160…175 CH1 input at arming (Ch-037 §8) */
#define EV_SERIES_FRAME 0x0E10  /* u32 series, u32 ready, u32 received total, u32 doubtful */
#define EV_SERIES_DONE  0x0E11  /* u32 series, u32 ready, u32 doubtful, u32 missed triggers (0x0650) */
#define EV_SERIES_STOP  0x0E12  /* u32 series, u8 state, u8 reason, u16 0, u32 ready, u32 doubtful */

enum { SER_NONE = 0, SER_WAIT, SER_RUN, SER_DONE, SER_LIMIT, SER_STOPPED, SER_ERROR };   /* field 4 of SERIES_STAT */
enum { SR_NONE = 0, SR_COUNT, SR_STOP, SR_LIMIT, SR_BATTERY, SR_BUS, SR_INTERNAL };      /* field 5 */

int  series_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r);
void series_poll(void);             /* app loop: accounting of received frames, series end, events */
int  series_running(void);          /* armed or running: the bus belongs to CSI (PE1 = 1) */
const u8 *series_r400(void);        /* P-10 Z1: registers 0x0400…0x047F at arming, while the series runs; otherwise 0 */
int  series_holds_mem(void);        /* series memory is in use (running, or frames kept until SERIES_STOP 1 / a new ARM) */
/* Mode 5 (start by PC command): FPGA_REGW16 0x0438 = 1 during a series — lower PE1, write, raise (fpga_cmds.c). */
int  series_manual_start(u8 v, struct cmd_result *r);
/* Stop a running series (ring stop, PE1 = 0, 0x0A00 = 0, 0x0600 = 4 — by the series' own right, c1_series_stop_wr): CPU reset
 * and battery 1/10 (fpga_gen_safe). An ESP client change does NOT stop the series (P-9 B1b). Without a series — nothing. */
void series_abort(u32 reason);

/* P-9 B1b: frame i (in the order of series sid) for the stream (series_stream.c). → 0: no such frame (another series, memory released). */
struct ser_frame { u32 addr, len, nsamp, marks, lost, no, prev_no, k; u64 first; };   /* k: channel samples per word (16 / 8) */
int  series_frame(u32 sid, u32 i, struct ser_frame *f);
int  series_desc_json(char *b, u32 cap, u32 first, u32 count);   /* "series":{…} (Ch-036 §7.1) → characters, 0 — did not fit */
int  series_end_json(char *b, u32 cap, u32 sent);                /* "series":{…} (Ch-036 §7.4) */
u32  series_rate_sps(void);                                      /* samples/s at arming */
/* series_stream.c: series stream (USB) */
int  series_stream_open(u8 id, u8 transport, u32 sid, u32 first, u32 count, u32 frame_len, struct cmd_result *r);
int  series_stream_busy(void);                                   /* the stream or its USB jobs still read the series memory */
