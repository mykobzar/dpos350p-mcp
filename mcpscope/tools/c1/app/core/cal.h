/* Device calibration file C3 (dpos350p/docs/54_cal_format.md, 41 §5b): /cal/<SID>_<USERCODE>.cal, put on the device disk by
 * the PC (installation only, C7); the loader hands it over in RAM. The core only checks and reads it, never writes it.
 * Fixed point everywhere (no floats in the core). PC side: host/dpos2/calfile.py. */
#pragma once
#include "hw.h"

typedef signed short s16;

#define CAL_MAGIC0   0x534F5044u        /* "DPOS" */
#define CAL_MAGIC1   0x004C4143u        /* "CAL\0" */
#define CAL_VERSION  1u
#define CAL_HDR_SIZE 64u
#define CAL_MAX_SIZE (256u << 10)       /* sanity bound for a file in RAM */

enum cal_sec { CAL_TIMING = 1, CAL_BUSCORR = 2, CAL_AUTOZERO = 3, CAL_SCALE = 4, CAL_LUT = 5, CAL_METRICS = 6, CAL_NOTE = 7,
               CAL_RXDELAY = 8, CAL_PCLK = 9, CAL_LANES = 10 };

/* cal_state(): also the first byte of GET_CAL and of GET_STATUS-style reports */
enum cal_state { CAL_NONE = 0, CAL_OK = 1, CAL_BAD_FORMAT = 2, CAL_BAD_CRC = 3, CAL_SID_MISMATCH = 4, CAL_USERCODE_MISMATCH = 5 };

struct cal_hdr {                        /* 64 bytes, little-endian */
	u32 magic[2];
	u16 version, hdr_size;
	u32 total_len;
	u32 sid[4];
	u32 usercode;                       /* as FPGA_ARM: int.from_bytes(jtag(0x13, 32), 'little'), e.g. 0x0000C2DA */
	u32 created;                        /* unix time, UTC */
	u16 n_sections, flags;
	u32 reserved;
	char tool[12];
	u32 crc;                            /* CRC-32 (zlib) of the whole file with this field = 0; also the calibration id */
};

struct cal_timing {                     /* CAL_TIMING, 32 bytes */
	u32 rate_hz;                        /* 0 = any */
	u8 dly[8];                          /* bus receive delays (scope8 0x60.. / C1 block A) */
	u8 rot, duty_num, duty_den, channels;   /* clock shift in slots; duty 0/0 = default; 0 = any channel mode */
	u16 pclk_ring, pclk_fifo, pclk_win_lo, pclk_win_hi, pclk_rice, res0;
	u32 res1;
};

struct cal_rxdelay {                    /* CAL_RXDELAY, 16 bytes: bus data delays (steps from 0) and receive edge per bus */
	u32 rate_hz;
	u8 data_dly[8];
	u8 edge_mask, res[3];               /* bit per bus: 1 = the other edge (IDDR Q1; scope8 0x78, scope9 0x0100) */
};

/* CAL_PCLK, 16 bytes (T-038, docs/54 §3): PCLK window per sample rate (cal_q1.py pclk-rates). When the file has at least
 * one such section, the core takes PCLK only from them (exact / «any» / nearest rate, like every rate section) and ignores
 * timing.pclk_*; a file without it (one rate, before T-038) keeps timing.pclk_*. */
struct cal_pclk {
	u32 rate_hz;
	u16 pclk_fifo, win_lo, win_hi, pclk_rice, pclk_ring;
	u8 step, res;                       /* sweep step the window was found with (edge ± step) */
};

struct cal_buscorr_bus { s16 offset_q8; u16 gain_q14; };  /* y = 128 + (x - 128) * gain / 16384 + offset / 256 */
struct cal_buscorr { u32 rate_hz; struct cal_buscorr_bus bus[8]; };

/* CAL_LANES, 40 bytes (T-055, docs/54 §3): time places of the 8 buses of scope8 measured on R1 frames (calproc.lanes_from_frames).
 * order[k]: the bus whose samples fill time slot k of each 8 (flags bit1; else the design's 1, 4, 0, 7, 3, 6, 2, 5); cycles[l]:
 * bus l is late by that many of its own samples (8 full-rate samples each): its sample i stands at time 8·(i + cycles[l]) +
 * its slot, i.e. time index m reads its sample m − cycles[l] (|cycles| <= CAL_LANES_CYC_MAX). skew_q8: what is left after
 * that, full-rate samples × 256 (late > 0) — for the report and the bus clock delays (timing.dly); the core does not apply it.
 * flags bit0: cycles measured, bit1: order measured. frames: R1 frames the numbers came from. A section with cycles out of
 * range or an order that is not a permutation of 0..7 is not used. */
#define CAL_LANES_CYC_MAX 2
struct cal_lanes { u32 rate_hz; signed char cycles[8]; u8 order[8]; s16 skew_q8[8]; u16 flags, frames; };

/* scope8 bus correction on the CPU (T-055): one table per bus and parity of its sample index, out = corrected code × 16
 * (CAL_L8_Q = 4 fraction bits, 0..4080) = round(16·(128 + ((x·256 + lut − 32768)·gain_q14 / 16384 + offset_q8) / 256)),
 * lut = lut[bus][parity ^ flip][x] if the file has a LUT of the rate; cyc, ord = CAL_LANES cycles and order (0 and the
 * design's order without the section). The fraction is kept on purpose: rounded to whole codes, the offset fraction of a bus
 * and the steps of its gain stay in every frame the same (the ADC code is already an integer) and do not average out in R4
 * (r8 records: spread of the 8 corrected bus means 0.77 codes with whole codes, 0.03 with × 16). Built by cal_lane8_build (cal_apply at FPGA_ARM / TB_SET)
 * only from a buscorr and/or lanes section; a file without both → off (as before T-055). R4 sums tab values (32-bit sums),
 * R1 places the trigger label on them; the frames themselves stay raw (the PC applies the same table: calfile.lane_table). */
#define CAL_L8_Q       4u
struct cal_lane8 { signed char cyc[8]; u8 ord[8]; u16 tab[8][2][256]; };   /* ord[k]: bus of time slot k */
#define CAL_L8_BUSCORR 1u       /* cal_lane8_build: which sections went in */
#define CAL_L8_LUT     2u
#define CAL_L8_LANES   4u

struct cal_az_entry { u8 vdiv_idx, res; u16 pwm; s32 code_q8, slope_q16; };   /* 0 V in → code at pwm; codes per pwm step */
struct cal_sc_entry { u8 vdiv_idx, points; u16 pwm; s32 codes_per_volt_q16, zero_q8; u16 max_dev_q8, probe_used; };
struct cal_metrics { u32 rate_hz, test_freq_hz; u16 enob_x100, sfdr_x100, sinad_x100, amp_x100, skew_ps, lut_applied; u32 date; };

/* Read the chip SID: 4 words at 0x01C23800 (U-Boot sunxi_get_sid, cpu_sun4i.h: SUNXI_SID_BASE for everything but
 * A83T/H3/H5/A64; the V3s datasheet does not list it) 🟡 not yet read on the device. Read-only. */
void cal_sid_read(u32 sid[4]);

/* Check a file in RAM (p must stay valid and unchanged while used). sid/usercode: what this device and design are;
 * usercode 0 = do not check. → enum cal_state; on anything but CAL_OK the core runs "without calibration". */
int cal_load(const void *p, u32 len, const u32 sid[4], u32 usercode);
void cal_clear(void);
int cal_state(void);
const struct cal_hdr *cal_header(void); /* 0 unless CAL_OK */

/* Section payload by type: rate_hz/channel 0xFFFFFFFF = any (only sections that start with u32 rate_hz / u8 channel
 * are filtered by them). → payload and *len, or 0. */
#define CAL_ANY 0xFFFFFFFFu
/* Sections with u32 rate_hz first (timing, buscorr, lut, metrics, rxdelay, pclk): the exact rate, else one with rate 0 («any»),
 * else the nearest rate (a tie → the lower one) — 2026-11-14, docs/54 §3. Sections shorter than their struct and
 * pclk sections with an empty window (win_hi <= win_lo) are skipped (SEC-T-038). */
const void *cal_section(u16 type, u32 rate_hz, u32 channel, u32 *len);
/* rate_hz of the section cal_section(type, rate_hz, CAL_ANY) would give: 0 = «any», CAL_ANY = no such section. */
u32 cal_section_rate(u16 type, u32 rate_hz);

const struct cal_timing *cal_timing(u32 rate_hz);
const struct cal_buscorr *cal_buscorr(u32 rate_hz);
const struct cal_rxdelay *cal_rxdelay(u32 rate_hz);
const struct cal_pclk *cal_pclk(u32 rate_hz);  /* 0: no valid CAL_PCLK section (old format: timing.pclk_*) */
int cal_has_type(u16 type);                     /* 1: the file has a section of this type (any length / content) */
const struct cal_az_entry *cal_autozero(u32 channel, u32 vdiv_idx);
const struct cal_az_entry *cal_autozero_cpl(u32 channel, u32 coupling, u32 vdiv_idx);   /* 0 DC, 1 AC; «any» (255) if no exact */
const struct cal_sc_entry *cal_scale(u32 channel, u32 vdiv_idx);
const s16 *cal_lut(u32 rate_hz, u32 *flip);   /* corr_q8[8][2][256], added to the code */
const struct cal_lanes *cal_lanes(u32 rate_hz);   /* 0: none, short, or a cycles value out of range */

/* Build the scope8 CPU table for a rate (→ CAL_L8_* bits used, 0 = off: no buscorr and no lanes section, or no file);
 * cal_lane8() → the table while on, else 0; cal_lane8_off() drops it (another design, no file). */
u32 cal_lane8_build(u32 rate_hz);
const struct cal_lane8 *cal_lane8(void);
void cal_lane8_off(void);

/* GET_CAL 0x0011 payload: in u32 offset, u32 max_len (both optional) →
 * u8 state, u8 version, u16 hdr_size, u32 crc (calibration id), u32 total_len, u32 offset, u32 n, then n file bytes. */
#define CAL_GET_HDR 20u
u32 cal_get(const u8 *in, u32 in_len, u8 *out, u32 out_cap);
