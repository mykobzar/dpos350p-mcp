/* S1 test app: the mode modules of the former core are not in the build (list — mcpscope/tools/c1/app/SKIP: channels and
 * frequency analog.c with the clock chip ms5351.c, calibration cal_apply.c, frames p1frame.c/p4acc.c, deep record
 * p2rec.c, stream stream.c (replaced by the series stream series_stream.c, P-9 B1b), trigger, transforms, GET_CAPS caps.c and the cmds_v2.c parser). The remaining core files
 * (esp_link.c, events.c, usb_link.c, fpga_cmds.c) ask about them — the answers here are "not running, not busy, none". The commands of these
 * modules are cut off earlier by c1_cmd (c1_cmds.c); the parser below never reaches the device and answers "no such command".
 * Clock chip (PE20, PE21): since F1 ms5351.c is in the build (unchanged against fw/core) — only CLK0 by the TB_SET command
 * (fpga_cmds.c c1_tb_set, safety rule item 10); CLK1 (generator) is not called anywhere. */
#include "hw.h"
#include "proto.h"
#include "p2rec.h"
#include "stream.h"
#include "analog.h"
#include "cal_apply.h"
#include "ms5351.h"
#include "cmds_v2.h"

int p2_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r) { (void)cmd; (void)p; (void)n; (void)r; return E_UNKNOWN_CMD; }
void p2_poll(void) {}
int p2_recording(void) { return 0; }
int p2_has_record(void) { return 0; }

/* stream: series_stream.c (P-9 B1b, FAST series only) */

void analog_ch_get(int ch, struct an_ch *out) { (void)ch; memset(out, 0, sizeof *out); }
u32 analog_settings_seq(void) { return 0; }
u32 analog_rate_ksps(void) { return (ms5351_clk0() + 50u) / 100u; }   /* GET_STATUS "srate": the clock set by TB_SET (0 — not set) */

const struct cal_apply_res *cal_apply_result(void)
{
	static const struct cal_apply_res none;
	return &none;
}

int cmds_v2(u16 cmd, const u8 *p, u32 n, struct cmd_result *r) { (void)cmd; (void)p; (void)n; (void)r; return E_UNKNOWN_CMD; }
