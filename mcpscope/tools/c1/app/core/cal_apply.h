/* Apply the device calibration (/cal, docs/54) to the FPGA and the core once the design is armed (docs/51 1.4: «the device
 * comes up by itself with its design and calibration»). Only when cal_load() said CAL_OK (SID and USERCODE of the file
 * matched) and the armed USERCODE is the file's. Through fpga_map (scope8 / scope9), read back where the design allows. */
#pragma once
#include "hw.h"

enum { CA_NONE = 0, CA_APPLIED = 1, CA_SKIPPED = 2, CA_ERROR = 3, CA_PARTIAL = 4 };
/* what was applied (bits) */
#define CA_PCLK       0x001u    /* PCLK delay = pclk_fifo of the CAL_PCLK section of the rate (else timing.pclk_fifo) */
#define CA_CLK_DLY    0x002u    /* clock delays of the 8 buses = timing.dly */
#define CA_ROT        0x004u    /* clock pattern shift = timing.rot */
#define CA_DUTY       0x008u    /* ADC clock duty = timing.duty_num/den */
#define CA_BUSCORR    0x010u    /* bus correction in the FPGA (scope9 s9_corr) */
#define CA_AUTOZERO   0x020u    /* offset PWM table per V/div → analog.c */
#define CA_LUT        0x040u    /* ADC LUT present for this rate (xform reads it) */
#define CA_SCALE      0x080u    /* volts scale present (analog/trig/xform read it) */
#define CA_RXDELAY    0x200u    /* data delays of the 8 buses + receive edge mask (section 8) */
#define CA_VERIFIED   0x100u    /* every written FPGA value was read back equal (scope9) */
#define CA_LANES_CPU  0x400u    /* scope8: bus correction on the CPU (buscorr / lut / lanes → cal_lane8; R4 sums, R1 label; T-055) */

struct cal_apply_res {
	u32 state;                  /* CA_* */
	u32 id;                     /* calibration id = file CRC */
	u32 usercode;               /* armed design */
	u32 done;                   /* CA_* bits applied */
	u32 failed;                 /* CA_* bits that failed (write or read-back) */
	u32 rate_hz;                /* sample rate the sections were taken for */
	u32 az_entries;
	const char *why;            /* skipped / error reason */
	u32 cal_rate_hz;            /* rate_hz of the sections used (timing, else rxdelay, buscorr, lut): 0 = «any», CAL_ANY = none */
	u32 other_rate;             /* 1: some section used was taken from another rate (no exact one; nearest, docs/54 §3) */
	u32 pclk_rate_hz;           /* rate_hz of the PCLK window used (CAL_PCLK, else timing): 0 = «any», CAL_ANY = none (T-038) */
	u32 pclk_other;             /* 1: the PCLK window is of another rate (no exact one: nearest) */
	u32 lanes_used;             /* CAL_L8_* of the CPU table (scope8): 1 buscorr, 2 lut, 4 lanes; 0 = off */
};

void cal_apply_poll(void);                      /* main loop: applies once per arming (new design / re-arm), when the bus is free */
int  cal_apply_now(void);                       /* → state; also from a command if wanted */
const struct cal_apply_res *cal_apply_result(void);
int  cal_apply_json(char *buf, u32 size);       /* ,"calibration_applied":{...} for the record description / GET_CAPS */
/* PCLK for the stream about to start: rice = FPGA Rice output (pclk_rice), else pclk_fifo — of the current rate's window. 0 ok / nothing, -1 failed.
 * stream.c calls it at STREAM_OPEN of source csi (before it takes the bus) and with rice = 0 when such a stream ends. */
int  cal_apply_pclk_mode(int rice);
