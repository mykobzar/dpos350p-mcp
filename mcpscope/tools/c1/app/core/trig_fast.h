/* P-10 Z1 (F6): TRIG_SET 0x0120 / TRIG_GET 0x0123 for the FAST FPGA design — layout per Ch-037 (the request of the former
 * core fw/core/trig.c, values allowed for FAST: edge ↑/↓/either on CH1, level and hysteresis in codes or uV by calibration).
 * The trigger state is the FPGA design registers 0x0410…0x0416 (also read by SERIES_ARM, FAST_FRAME and the PC record); the module remembers only
 * what the last TRIG_SET wrote (for "applied" and the uV recalculation after a channel change). The former core/trig.c (scope8/scope9) is in SKIP. */
#pragma once
#include "hw.h"
#include "proto.h"

#define C_TRIG_SET      0x0120
#define C_TRIG_GET      0x0123
#define TRIG_SET_LEN    64u
#define TRIG_OUT        128u

int  trig_fast_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r);
void trig_fast_reset(void);             /* new FPGA design admission (FPGA_ARM): the written TRIG_SET is gone */
void trig_fast_resync(void);            /* after a write to 0x0300…0x03FF or a probe change: recalculate and write the level in uV */
/* The "trigger":{…} object of the series description (Ch-037 §4) from registers 0x0400…0x047F read at arming. → characters, 0 — did not fit. */
int  trig_fast_desc_json(char *b, u32 cap, const u8 *r400);   /* r400: 128 bytes 0x0400…0x047F */
const char *trig_fast_cmd_desc(u16 cmd);       /* ","doc":…,"params":[…],"reply":[…]" for commands of GET_CAPS; 0 — not TRIG_SET/GET */

/* Pure computation (also on the PC, tests): uV → codes × 256 by the scale (codes_per_volt_q16, zero_q8, pwm) and the PWM slope (slope_q16, 0 — no
 * section); delta = 1 — a difference (hysteresis), without the zero. → 0 and *q8; −1 — the PWM differs and there is no slope. */
int  trig_fast_uv_q8(s32 uv, int delta, s32 cpv_q16, s32 zero_q8, u32 pwm, int have_slope, s32 slope_q16, u32 duty, u32 probe,
                     s32 *q8);
