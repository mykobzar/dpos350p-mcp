/* S1 test app: command set, GET_INFO, GET_CAPS (c1_cmds.c); admission of a family FPGA design (fpga_cmds.c). */
#pragma once
#include "hw.h"
#include "proto.h"

#define C1_APP_NAME     "mcpscope C1 test app"
#define C1_APP_VERSION  "0.2.0"
#define C1_VERSION_WORD 0x00020000u     /* major << 24 | minor << 16 | patch (like the loader version) */
#define C1_BUILD        "mcpscope-c1t"  /* GET_INFO +16, 16 bytes */

int c1_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r);   /* E_UNKNOWN_CMD — then the common parser */
int c1_cmd_allowed(u16 cmd);
u32 c1_caps_build(char *buf, u32 size);
void c1_cal_boot_load(void);                                       /* once at start: the calibration file from the loader → cal_load (GET_CAL, DESIGN_*, GET_STATUS byte 56) */
/* fpga_cmds.c */
int c1_design(u8 caps[16], u8 st[2], u32 *build, u8 *map);        /* 1 — a family FPGA design is admitted; its table and state */
int c1_family_listed(u32 build);
const char *c1_writable(u32 a, u32 n, const u8 *d, const u8 caps[16]); /* 0 — the register is writable by the test app */
int c1_caps_ok(const u8 caps[16]);
/* P-8 B1 (chan.c): register write and read by the same path as FPGA_REGW16 / FPGA_REGR16 (need_armed, c1_writable, bus). */
int c1_reg_write(u32 a, const u8 *d, u32 k, struct cmd_result *r);
int c1_reg_read(u32 a, u32 k, u8 *o, struct cmd_result *r);
int c1_design_same(void);                                         /* P-8 B1 return: the FPGA design has not changed (recognised again) */
/* P-9 B1a (series.c): FAST admission for a series (Ch-036 §9: no FPGA_ARM — E_STATE; not FAST — E_UNSUPPORTED 0x0202; same FPGA design —
 * recognised again), write n (1…4) bytes little-endian by the c1_writable rule of the admitted FPGA design, read n (1…4) bytes. */
int c1_series_admit(u8 caps[16], struct cmd_result *r);
int c1_wr(u16 a, u32 v, u32 n);                                    /* 0 written; −2 c1_writable rule / not admitted; −1 bus */
int c1_rd(u16 a, u32 n, u32 *v);
/* P-9 B1b: the series' own right to stop — after an ESP client change (admission dropped) the series runs on and at the end itself writes EXACTLY
 * 0x0A00 = 0, 0x0600 = 4, 0x0900 = 0 and reads 0x0650, 0x0A2C, 0x0041 — only with the same FPGA design as at arming (fpga_cmds.c). */
void c1_series_hold(int on);           /* 1 — at arming (remember the FPGA design), 0 — the series ended */
int  c1_series_same(void);             /* the same FPGA design on the bus as at arming (recognition) */
int  c1_series_stop_wr(u16 a, u32 v);  /* 0 written; −2 not allowed; −1 bus */
int  c1_series_rd(u16 a, u32 n, u32 *v);
int  c1_gen_on(void);
int  c1_armed(void);
u32 c1_tb_ksps(void);
/* F1 (fpga_cmds.c) */
enum { C1_TB_OK = 0, C1_TB_NOCOUNT = 1, C1_TB_NOSTART = 2, C1_TB_LOST = 3, C1_TB_SAFE95 = 4, C1_TB_UNKNOWN = 5,
       C1_TB_UNSTEADY = 6 };   /* F1.1-B: started, but did not settle within 100 ms (rollback) */
int c1_tb_set(u32 ksps, u8 *o, struct cmd_result *r);              /* TB_SET: ADC clock, waiting for the clock start */
int c1_tb_get(u8 *o, struct cmd_result *r);
int c1_fast_write(u32 a, const u8 *d, u32 k, u8 *o, struct cmd_result *r);   /* BUS_TEST: 0x0020…0x0025 by fast write */
int c1_power_probe01(const char **why);                            /* screen: 0x01 → 0x0003 to a family FPGA design */
int c1_stock_now(void);                                            /* 1 — the stock FPGA design is in the chip (Loader, REBOOT) */
