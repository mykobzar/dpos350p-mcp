/* CH1/CH2 channel input for the family app (P-8 B1, F3 "channel input"): commands 0x0100…0x0105 (layout of
 * the former core fw/core/cmds_v2.c, cmds_v2.h), a single write check for 0x0300…0x03FF (c1_writable → chan_writable) and relay
 * accounting (safety rule item 11: at most 5 changes per second for the whole device, 60 ms settling). Admission — by the capability table of the running FPGA design
 * (A4.2): CH2 (0x0304…0x0306, 0x0312) — only with 0x0034 bit 5 "second channel". 0x0308 (channel mode), 0x0309 (pin 41),
 * 0x0314…0x0317 (generator PWM) are not written. All writes go through reg_write in fpga_cmds.c (need_armed, c1_writable,
 * fpga_bus_write_ok); the module itself does not write to the bus, it only reads its registers back. */
#pragma once
#include "hw.h"
#include "proto.h"

#define C_CH_SET        0x0100
#define C_CH_GET        0x0101
#define C_AUTOZERO      0x0102
#define C_AUTOZERO_STAT 0x0103
#define C_ZERO_GET      0x0104
#define C_SETTINGS_GET  0x0105

#define CHAN_N          2
#define CHAN_VDIV_MAX   11u            /* index 0…11 = 20 V…5 mV per division (2 mV — digital, not in the app) */
#define CHAN_BW_MAX     2u             /* 0 full, 1 150 MHz, 2 20 MHz */
#define CHAN_DUTY_MIN   200u           /* position (12-bit PWM): limits adopted in P-7 Z1b for 0x0310 */
#define CHAN_DUTY_MAX   3900u
#define CHAN_RELAY_GAP_MS 201u         /* safety rule item 11: at most 5 changes per second (200 ms + 1 for counting in whole ms) */
#define CHAN_SETTLE_MS    61u          /* safety rule item 11: 60 ms settling after a change */

int chan_is_cmd(u16 cmd);                                          /* 0x0100…0x0105 */
int chan_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r);   /* from c1_cmd (c1_cmds.c) */

/* The single check (called by c1_writable for everything touching 0x0300…0x03FF): → 0 allowed; otherwise the refusal text. */
const char *chan_writable(u32 a, u32 n, const u8 *d, const u8 caps[16]);
int chan_has_ch2(const u8 caps[16]);                               /* 0x0034 bit 5 */

/* From reg_write (fpga_cmds.c), after the check and bus admission, around the write itself:
 * chan_write_pre → 1 "the register already has this value — do not touch the relay, no write"; otherwise waits for the relay window (if it is a relay) and
 *   recognises the FPGA design again: 0 — write, −1 — the FPGA design changed during the wait (admission dropped, no write — E_STATE);
 * chan_write_post → accounting: mirror, relay change time, 60 ms settling, state number. */
int chan_write_pre(u32 a, u32 n, const u8 *d);
void chan_write_post(u32 a, u32 n, const u8 *d);
/* After FPGA design admission (FPGA_ARM): the relay mirror — by reading 0x0300…0x0306 (the FPGA design may have kept previous values). */
void chan_after_arm(const u8 caps[16]);
/* Safe state (fpga_gen_safe: exit, battery 10 %, client change): the V/div addresses of CH1 and (FPGA design with CH2) CH2 — always,
 * not by the mirror; → their count (1…2, 0 — not admitted). The caller writes them with its checked write (already 0 — not written). */
u32 chan_safe_list(u16 out[CHAN_N]);
/* Table of channel command parameter descriptions for GET_CAPS (format host/dpos2/mcp2/caps.py): '"CH_SET":{…},…' without
 * outer braces. → length, 0 — did not fit. Hooked into GET_CAPS — B3. */
u32 chan_caps_json(char *buf, u32 size);
/* P-10 Z1 (trig_fast.c): V/div, position PWM and probe of the channel — read back from the FPGA design (like CH_GET); channel state number. */
int chan_ctx(u32 ch, u32 *vdiv, u32 *duty, u32 *probe, struct cmd_result *r);
u32 chan_seq(void);
/* P-10 Z1 (Ch-037 §8): input snapshot at SERIES_ARM (read back, like CH_GET; → OK or E_*) and its values for the series description and SERIES_STAT. */
struct chan_snap { u8 vdiv, probe, ac, bw; u16 duty, vdiv_mv, bw_mhz; u32 seq; };
int chan_snapshot(struct cmd_result *r);
int chan_snap_get(u32 ch, struct chan_snap *o);   /* 1 — present */
