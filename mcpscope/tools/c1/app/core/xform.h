/* Stage 1.10 (docs/51): conversions on the CPU, each switched on separately, all off by default (docs/61_xform.md).
 *   LUT    ADC non-linearity table by bus × sample parity (calibration file, cal.h CAL_LUT): code + corr → code×16 (Q4)
 *   DECIM  rate reduction by N: pick every N-th / min+max pair / mean (mean keeps Q4 → more resolution)
 *   VOLTS  codes → int16 µV/k at the BNC input (cal.h CAL_SCALE, zero moved by CAL_AUTOZERO for the current PWM)
 *   RICE   lossless block-Rice of the 8-bit result (rice.c, NEON) — the CPU codec 1 of the stream as a conversion
 * Order: LUT → DECIM → VOLTS → RICE. Output: RICE → Rice packets; VOLTS → i16 µV/k; LUT or mean → i16 code×16; else u8.
 * Budget: CPU cycles per input sample per stage (ARM PMU cycle counter), reported by XFORM_STAT and GET_CAPS.
 * The stream uses it through xform_run() (hook for stream.c: docs/61 §4); nothing here touches the stream itself. */
#pragma once
#include "hw.h"
#include "proto.h"

#define C_XFORM_SET  0x0310             /* docs/45 §0.2 */
#define C_XFORM_STAT 0x0311             /* new (pending approval, docs/61 §3) */

#define XF_LUT   1u
#define XF_DECIM 2u
#define XF_VOLTS 4u
#define XF_RICE  8u
#define XF_ALL   15u
enum { XD_PICK = 0, XD_MINMAX = 1, XD_MEAN = 2 };
enum { XO_U8 = 0, XO_Q4 = 1, XO_UV = 2, XO_RICE = 3 };   /* output format */

#define XF_CHUNK  4096u                 /* samples per xform_run call at most */
#define XF_PERIOD 16u                   /* sample → bus/parity map period */

struct xform_cfg {
	u32 flags;                          /* XF_* */
	u8 decim_mode, channel;             /* XD_*; input channel 0/1 (for VOLTS) */
	u16 decim_n;                        /* 1..4096 */
	u32 uv_per_lsb;                     /* VOLTS: output = µV / this (≥ 1) */
	u8 rice_bits, rice_order, rice_mid, res;
	u32 rate_hz;                        /* sample rate: which LUT (0 = analog_rate) */
};

/* Which bus and parity each input sample has: sample i → map[(i + phase) % period]. Default: period 2, bus 0, parity 0/1
 * (one lane of scope8, 0x7E lane 0). The stream sets it from its mode (docs/61 §4). */
struct xform_layout { u8 period, res[3]; u8 bus[XF_PERIOD], par[XF_PERIOD]; };

void xform_init(void);                  /* PMU cycle counter on; registers XFORM_SET/STAT and the GET_CAPS part "xform" */
int  xform_set(const struct xform_cfg *c, const char **why);   /* checks and looks up calibration → OK / E_* */
void xform_get(struct xform_cfg *c);
void xform_layout_set(const struct xform_layout *l);
int  xform_active(void);                /* any conversion on */
u32  xform_out_format(void);            /* XO_* */
u32  xform_out_max(u32 n);              /* worst-case output bytes for n input samples */
void xform_reset(void);                 /* new stream: decimator carry and Rice block counter cleared */

/* Convert n ≤ XF_CHUNK input samples (8-bit codes) starting at stream sample index first (for the bus/parity map).
 * out must hold xform_out_max(n). → output bytes; *out_samples = output samples (RICE: samples inside the packets).
 * n > XF_CHUNK → nothing done, 0 returned (the caller splits). first = index of the INPUT sample of the source
 * (bus/parity map), not of the output. LUT/VOLTS constants follow analog_settings_seq (recomputed on a change). */
u32  xform_run(const u8 *in, u32 n, u64 first, void *out, u32 *out_samples);

int  xform_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r);   /* 0x0310/0x0311, else E_UNKNOWN_CMD */
int  xform_caps(char *buf, u32 size);   /* GET_CAPS part "xform" */
int  xform_describe(char *buf, u32 size);   /* JSON for the record description (stream kind 1) */

/* stages 0 LUT, 1 DECIM, 2 VOLTS, 3 RICE, 4 fill (no LUT), 5 pack to u8 */
struct xform_stat { u64 cycles[6], samples[6], out_bytes; u32 runs, cpu_hz; };
const char *xform_error(void);          /* non-0: a settings change left LUT/VOLTS without calibration, output stopped */
void xform_stat(struct xform_stat *s);
