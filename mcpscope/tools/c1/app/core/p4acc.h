/* Mode R4 "accumulation" (docs/51 1.8, protocol C2 docs/45 §0.3: 0x0230..0x0232; ACCUM_STOP 0x0233 added, docs/59): the sum of N
 * triggered frames aligned on the trigger, for noise down without losing bandwidth on a repetitive signal.
 *   scope8: no accumulator in the FPGA → on the CPU over R1 frames (p1frame.c through its own commands, no changes there):
 *           batches of segments, each frame with a rising crossing of the trigger level at the comparator's place is
 *           added at that crossing (to one full-rate sample; R1 finds it in the data, p1frame.c place8, T-049); frames with
 *           a fall there are rejected and counted (ACCUM_STAT +40); one segment per p4_poll().
 *           One-channel mode only (two-channel lane order is not known).
 *   scope9: accumulator in block D (docs/46 §2a; registers in docs/55 when the FPGA side has them) → E_UNSUPPORTED.
 * Equivalent-time sampling (flag in ACCUM_START): interface only — needs the fractional trigger time from the FPGA
 * (block V, 1/256 sample), which no design has yet → E_UNSUPPORTED with the reason. */
#pragma once
#include "hw.h"
#include "proto.h"

#define C_ACCUM_START 0x0230
#define C_ACCUM_STAT  0x0231
#define C_ACCUM_READ  0x0232
#define C_ACCUM_STOP  0x0233            /* added, not in docs/45: for agreement */

#define P4_FLAG_ET    1u                /* equivalent-time sampling: not yet */
#define P4_FLAG_RAW   2u                /* sum raw codes even when the scope8 bus correction is on (cal_lane8, T-055) */
#define P4_BE_LANES   0x80u             /* ACCUM_START reply +13 / ACCUM_STAT +6: backend | this = sums of corrected codes */

enum { P4_IDLE = 0, P4_WAIT = 1, P4_ACC = 2, P4_DONE = 3, P4_TIMEOUT = 4, P4_ERROR = 5, P4_STOPPED = 6 };

int  p4_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r);   /* E_UNKNOWN_CMD if not 0x0230..0x0233 */
void p4_poll(void);                     /* main loop, after p1_poll() */
int  p4_busy(void);
int  p4_caps(char *buf, u32 size);      /* GET_CAPS part "p4" (JSON object) for caps.c */
