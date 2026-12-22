/* Analog front end and sample clock from the core (docs/51 stage 1.3, docs/53): channels on/off, V/div relays, probe factor
 * (set by the user, never guessed), coupling, bandwidth, offset (PWM), sample rate (MS5351M CLK0) and 1/2-channel mode;
 * autozero of the offset PWM by the mean ADC code. Register map: scope8 (stock-compatible 0x28..0x30, own PWM 0x71/0x72,
 * docs/12 §2.2, docs/46 §5, scope8.v:219-236, 290-293). scope9 (docs/46 §2 block 0x0300) — not mapped yet: E_UNSUPPORTED.
 * All FPGA writes go through here; rule C7 (docs/48): relays at most 5 changes per second (one gate for the whole device),
 * 60 ms settle after a change (docs/12 §2.2), CLK0 80..100 MHz (ms5351.c), rate 800000..1000000 kS/s, no flag
 * (analog_rate.h), the generator PWM 0x73/0x74 is never written. */
#pragma once
#include "hw.h"

#define AN_CH          2
#define AN_VDIV_N      13               /* 0..11 relays (20 V .. 5 mV/div at 1X), 12 = 2 mV: relays at 11 + digital ×2.5 */
#define AN_RELAY_GAP_MS 200u            /* C7: <= 5 relay changes per second */
#define AN_SETTLE_MS    60u             /* stock: 60 ms after a V/div change (docs/12 §2.2) */
#define AN_DUTY_MAX     4095u           /* 12-bit PWM (scope8 0x71/0x72) */

enum { AN_F_ON = 1, AN_F_VDIV = 2, AN_F_PROBE = 4, AN_F_AC = 8, AN_F_BW = 16, AN_F_OFFSET = 32, AN_F_DUTY = 64, AN_F_OFFSET_UV = 128 };

struct an_ch {
	u8 on, vdiv, probe, ac, bw;         /* probe 1/10/100: what the user said is on the probe; bw 0 full, 1 150 MHz, 2 20 MHz */
	u8 duty_raw;                        /* 1 = duty set directly (offset_codes meaningless) */
	u8 off_uv;                          /* 1 = offset given in volts (offset_uv), offset_codes follows V/div and probe */
	u8 nominal;                         /* 1 = volts → codes by the nominal scale (docs/38 D.1), no calibration loaded */
	s32 offset_codes;                   /* trace position in ADC codes from mid (via autozero zero/slope) */
	s32 offset_uv;                      /* 0 V of the input shown this many µV (at the probe tip) above mid; + = up */
	u32 duty;                           /* PWM 0..4095 as written */
};

struct an_req {                         /* CH_SET fields; mask says which are given */
	u32 mask;
	u8 on, vdiv, probe, ac, bw;
	s32 offset_codes;
	u32 duty;
	s32 offset_uv;
};

struct an_zero {                        /* autozero result for one (channel, V/div) */
	u8 valid;
	u32 duty;                           /* PWM giving mean code 128 */
	s32 slope_q16;                      /* codes per PWM unit, × 65536 */
	u32 code_q8;                        /* measured mean code at the end, × 256 */
};

struct an_az_stat {
	u8 state;                           /* 0 idle, 1 running, 2 done, 3 failed */
	u8 ch, vdiv, iter;
	u32 duty;
	s32 slope_q16;
	u32 code_q8;
	const char *why;                    /* on failure */
};

/* Ready for FPGA writes: an armed scope8 with a signature and the bus free. → 0 or a protocol error code, *why set. */
int analog_check(const char **why);
int analog_ch_set(int ch, const struct an_req *rq, const char **why);   /* → OK/E_* (proto.h) */
void analog_ch_get(int ch, struct an_ch *out);
u32 analog_ch_pending(int ch);          /* 1 = waits for the relay gate (applied in analog_poll) */
u32 analog_ready_in_ms(void);           /* until relays have settled (0 = settled) */
u32 analog_settings_seq(void);          /* +1 on every applied change (docs/45 §0.1) */
u32 analog_chmode(void);                /* 0 both, 1 CH1 only, 2 CH2 only (reg 0x2E) */
u32 analog_eff_bw(int ch);              /* bandwidth in effect: with two channels Full is 150 MHz in scope8 (scope8.v:233) */

/* Sample rate: 800000..1000000 kS/s, step 1 (CLK0 = rate · 100 Hz, one channel; half per channel with two); flags (TB_SET
 * byte 7) must be 0 (analog_rate.h, 2026-11-20). Changes only while no stream / R1 / R2 / R4 / autozero. */
int analog_rate_check(u32 ksps, const char **why);   /* value and busy checks only (TB_SET checks before applying anything) */
int analog_rate_set(u32 ksps, const char **why);
u32 analog_rate_ksps(void);             /* asked rate; 950000 until set (launcher leaves CLK0 = 95 MHz, fw/hw_state.md) */
/* FPGA_ARM of a design other than the armed one: clock not known → back to 950000 (OK, *why says so), or E_BUSY while
 * something acquires. ≤ 1000000: nothing (OK, *why untouched). */
int analog_rate_new_design(const char **why);
int analog_chmode_set(u32 mode, const char **why);

int analog_autozero_start(int ch, u32 lane_mask, u32 tol_q8, u32 steps, u32 settle_ms, const char **why);
void analog_autozero_stat(struct an_az_stat *s);
void analog_zero_get(int ch, int vdiv, struct an_zero *z);
/* From the calibration file (cal_apply.c): offset PWM giving code 128 and its slope for (ch, V/div), DC coupling.
 * → 0 set, 1 kept (an autozero of this session is there: it wins), -1 bad args */
int analog_zero_set(int ch, int vdiv, u32 duty, s32 slope_q16, u32 code_q8);

void analog_poll(u32 now_ms);           /* main loop: pending relay changes, autozero steps */
int analog_describe(char *buf, u32 size);   /* JSON of the current settings for the record description (docs/45 §0.4) */
int analog_caps(char *buf, u32 size);       /* JSON for GET_CAPS: inputs and clocks part (docs/45 §0.2) */
