/* Calibration of ADC lane zeros and gains in the device program (task F2-T; method — Ch-019 §5, format — section 2
 * "buscorr" of `D/54_cal_format.md` §3 with an unchanged layout, applied — variant 2: comparator thresholds per place 0x0460…0x047F; the PC corrects the frame by section 2).
 *
 *   lanecal_calc.c — pure computation (also built on the PC for tests): lane coefficients from sine fits, conversion to FPGA design registers
 *                    (like cal_apply.c corr_regs / calproc.buscorr_to_s9), the corrected code as in the FPGA design, section-2 entries of the file.
 *   lanecal.c      — device program: command LANECAL 0x0013 (taken at 850/950/1000, checked by a repeated measurement, written by the same
 *                    path as RXCAL), applying the exact-rate section after FPGA design admission and after every TB_SET.
 * Lane — the ADC lane number (0x0A01, 0x0108 + place), not the time place: the section is per lane, the FAST FPGA design thresholds are per place
 * (0x0460 + 2·place — T_hi, 0x0470 + 2·place — T_lo); conversion — by the order 0x0108…0x010F read when applying. */
#pragma once
#include "hw.h"
struct cmd_result;

#define C_LANECAL         0x0013    /* "calibrate lane zeros and gains": u8 op — 0 status, 1 start (u8 frames per lane 0 → 4 | 1…8), 2 stop */
#define LC_NRATES         3u        /* 850, 950, 1000 MS/s */
#define LC_FRAMES_DEF     4u
#define LC_FRAMES_MAX     8u
#define LC_SEC_TYPE       2u        /* D/54 §3: buscorr, 36 bytes, version 1 */
#define LC_SEC_VER        1u
#define LC_SEC_LEN        44u       /* Sh4: 36 bytes of D/54 §3 + link to RXCAL (number, duty); D/54 readers take the first 36 (cal.c min_len) */
#define LC_SEC_LEN_V1     36u       /* section before Sh4: without the link — not applied as valid */
#define LC_SPREAD_MAX_Q8  256       /* check: spread of corrected lane zeros ≤ 1 code (Ch-019 §5, task criterion) */
#define LC_GAIN_TOL_PPM   3000u     /* check: corrected lane amplitudes within ±0.3 % of the mean */
#define LC_GAIN_LIM_PPM   200000u   /* lane gain beyond ±20 % of the mean — not an ADC lane, refused (the device has ±2 %, F2-T §2) */
#define LC_OFF_LIM_Q8     (48 * 256)/* lane zero beyond ±48 codes of the mean — refused (the device has ±13, up to 20) */

struct lc_bus { short offset_q8; u16 gain_q14; };            /* y = 128 + (x − 128)·gain/16384 + offset/256 (cal.h cal_buscorr_bus) */
struct lc_sec { u32 rate_hz; struct lc_bus bus[8]; u32 rxcal_id; u8 duty, linked, res[2]; };   /* section 2, 44 bytes; linked = 1 — link present (byte 41) */
_Static_assert(sizeof(struct lc_sec) == LC_SEC_LEN, "lc_sec");

/* Coefficients from lane fits (amplitude and offset, codes × 256): all lanes are brought to the mean amplitude and the mean zero.
 * → 0; −1 — a lane amplitude is 0 or values are beyond LC_*_LIM (then *bad is the lane mask). */
int lanecal_coef(const s32 amp_q8[8], const s32 mean_q8[8], u32 rate_hz, struct lc_sec *s, u32 *bad);
/* Corrected code by section 2 (as the PC, D/54 §3): x_q8 and the result — codes × 256. */
s32 lanecal_cor_q8(s32 x_q8, const struct lc_bus *b);
/* FAST comparator threshold (0x0460…) for level L of the corrected code: the smallest raw x with corrected ≥ L; 256 — none. */
u32 lanecal_thr(u32 L, const struct lc_bus *b);
/* 16 place thresholds: th[p] — level of place p, th[8 + p] — max(level − hysteresis, 0); place[p] — lane coefficient of place p (NULL — no
 * correction: T = level, lo). */
void lanecal_thr16(u32 lvl, u32 hyst, const struct lc_bus *place[8], u16 th[16]);
/* Section 2 of the exact rate of a checked file → 1 and *s; 0 — none (or shorter than 36 bytes). A 36-byte section (before Sh4) — s->linked = 0. */
u32 lanecal_sec_get(const u8 *f, u32 len, u32 rate_hz, struct lc_sec *s);
/* New file: the previous one (0 — none) with the section-2 entries of the rates from s replaced; other sections — byte by byte and in the former order; without a previous one —
 * a new header (like rxcal_file_build). → 0 and *len; −1 does not fit. */
int lanecal_file_build(const u8 *old, u32 old_len, const u32 sid[4], u32 usercode, const struct lc_sec *s, u32 ns, u8 *out,
                       u32 cap, u32 *len);

/* ---- device (lanecal.c) ---- */
enum { LCS_IDLE = 0, LCS_RUN = 1, LCS_DONE = 2, LCS_FAIL = 3, LCS_STOPPED = 4 };
enum { LCA_NONE = 0, LCA_APPLIED = 1, LCA_NOT_CAL = 2, LCA_ERROR = 3, LCA_NO_BLOCK = 4 };
int lanecal_cmd(const u8 *p, u32 n, struct cmd_result *r);
int lanecal_busy(void);
void lanecal_poll(void);
void lanecal_abort(const char *why);
void lanecal_after_arm(void);
int lanecal_after_tb(u32 ksps);                            /* → 0; −1 — the values were not set */
int lanecal_apply_state(void);                             /* P-10 Z1: LCA_* of applying the place thresholds */
void lanecal_after_order(void);                            /* 0x0101/0x0102 written: the place order may have changed — apply again */
u32 lanecal_caps_json(char *buf, u32 size);                /* ,"lane_cal":{…} for GET_CAPS */
