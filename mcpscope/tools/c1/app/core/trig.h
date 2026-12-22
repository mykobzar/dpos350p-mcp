/* Trigger control from the core (docs/45 §0.3a, agreed 2026-11-08; docs/53 §6). Validates and keeps the full trigger
 * description (all types of §0.3a), converts levels given in volts through the calibration (cal.h CAL_SCALE) and writes
 * what the loaded FPGA design can do:
 *   scope8: only a rising edge at an integer code level (reg 0x70, scope8.v:124-139), auto mode (the ring end fires when there
 *           is no crossing, scope8.v:183), one channel digitized (the comparator sees all 16 samples of a clock), no
 *           hysteresis, pre/post fixed 1534/1536 of 3070 words; everything else → E_UNSUPPORTED with the reason;
 *   scope9: trigger block 0x0400 (docs/46 §2/§2a; registers in docs/55 when the FPGA side has them) — not mapped yet.
 * Arming and reading the frame is stage 1.5 (FRAME_ARM); here only the settings, TRIG_FORCE and TRIG_STAT. */
#pragma once
#include "hw.h"
#include "proto.h"

#define C_TRIG_SET   0x0120             /* docs/45 §0.3 */
#define C_TRIG_FORCE 0x0121
#define C_TRIG_STAT  0x0122
#define C_TRIG_GET   0x0123

enum { TT_EDGE = 0, TT_WINDOW = 1, TT_PULSE = 2, TT_RUNT = 3, TT_TIMEOUT = 4, TT_SLOPE = 5, TT_LOGIC = 6, TT_N };
enum { TS_RISE = 0, TS_FALL = 1, TS_ANY = 2, TS_NONE = 3 };          /* slope / edge; TS_NONE: logic without an edge */
enum { TC_GT = 0, TC_LT = 1, TC_BETWEEN = 2 };                        /* pulse width / transition time / runt width */
enum { TW_ENTER = 0, TW_EXIT = 1, TW_OUTSIDE_T = 2, TW_INSIDE_T = 3 }; /* window */
enum { TM_AUTO = 0, TM_NORMAL = 1, TM_SINGLE = 2 };
enum { TCPL_DC = 0, TCPL_LF_REJECT = 1, TCPL_HF_REJECT = 2 };           /* digital filter in the FPGA 🟡 */
enum { TL_ANY = 0, TL_ABOVE = 1, TL_BELOW = 2 };                       /* logic: channel state */
enum { TU_CODE_Q8 = 0, TU_MICROVOLT = 1 };

struct trig_cond {                      /* 32 bytes on the wire (docs/53 §6) */
	u8 type, src, slope, sub;           /* sub: TC_* (pulse, slope, runt width) or TW_* (window) */
	u8 op, st_src, st_other, res;       /* logic: op 0 AND / 1 OR; states of the source / the other channel (TL_*) */
	s32 lvl_a, lvl_b;                   /* source levels (unit from trig_cfg.unit); window/runt/slope: a < b */
	u32 hyst;                           /* same unit, ≥ 0 */
	u32 t1_ns, t2_ns;                   /* pulse/slope/runt/window/timeout times */
	s32 lvl_other;                      /* logic: level of the other channel */
};

struct trig_cfg {
	u8 mode, coupling, seq, unit;       /* seq 0: A only, 1: A arms, B fires */
	u16 pre_permille, res;              /* share of the record before the trigger (0..1000) */
	u32 holdoff_ns, holdoff_events;     /* at most one of them */
	u64 delay_ns;                       /* after the trigger, may be longer than the record */
	u32 b_delay_ns, b_count;            /* A→B: B counts after A (delay, then the b_count-th B event) */
	struct trig_cond a, b;
};

/* Check, convert, keep and apply. → OK or E_* with *why. */
int trig_set(const struct trig_cfg *c, const char **why);
void trig_get(struct trig_cfg *c, s32 code_q8[4]);   /* as set; code_q8: a.lvl_a, a.lvl_b, b.lvl_a, b.lvl_b in codes ×256 */
int trig_s8_level(u32 *code);           /* scope8 comparator level (integer code) of an applied rising edge → 1; none → 0 */
int trig_force(const char **why);
struct trig_stat { u8 state, backend, applied, res; u32 count; u64 t_samples; u32 frac256, settings_seq; };
int trig_stat(struct trig_stat *s, const char **why);
void trig_poll(u32 now_ms);             /* re-converts volt levels after V/div/offset/clock changes (analog_settings_seq) */
int trig_caps(char *buf, u32 size);     /* GET_CAPS part "trigger" (JSON object) for caps.c */
int trig_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r);
struct fm_trig_cfg;
/* scope9 (trig_s9.c, pure): description + converted codes ×256 (A: lvl_a, lvl_b, hyst, other; B: the same) → block V
 * registers; chmode 0 two channels / 1 / 2; rate in kS/s (one channel). → OK or E_* with *why (block limits). */
int trig_s9_build(const struct trig_cfg *c, const s32 cv[8], u32 chmode, u32 rate_ksps, struct fm_trig_cfg *o, const char **why);   /* 0x0120..0x0123 (wire formats docs/53 §6) */
