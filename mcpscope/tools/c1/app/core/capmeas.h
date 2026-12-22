/* CAPTURE 0x0030 and MEAS_READ 0x0300 of docs/45 (§2 and §0.3), docs/53 §7. No own capture logic: CAPTURE = one R1 frame
 * (p1frame.c commands FRAME_ARM → FRAME_READ when ready), MEAS_READ = the CPU measurements p1frame.c made of a segment.
 * scope9: the measurement block Zh (docs/55 §4, 0x0800) is not in the scope9 base yet (docs/52) → E_UNSUPPORTED. */
#pragma once
#include "hw.h"
#include "proto.h"

#define C_CAPTURE_V2 0x0030             /* docs/45 §2 (not the service CAPTURE_STREAM 0x0F53 of fpga_cmds.c) */
#define C_MEAS_READ  0x0300             /* docs/45 §0.3 */

int  capmeas_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r);   /* E_UNKNOWN_CMD if not one of the two */
int  capmeas_pending(void);             /* CAPTURE armed, its frame stream not open yet */
void capmeas_poll(void);                /* main loop: opens the stream when the CAPTURE frame is ready */
extern const char capmeas_d_capture[], capmeas_d_meas[];   /* GET_CAPS command descriptors (caps.c) */
