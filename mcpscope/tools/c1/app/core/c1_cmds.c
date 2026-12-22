/* Command set of the S1 test app.
 * Called first in proto_cmd (esp_link.c) — for both USB and Wi-Fi:
 *   - admits only the test app's commands: the common PING, GET_INFO, GET_STATUS, GET_LINK_STATS, GET_CAPS,
 *     GET_CAL, MEM_READ, REBOOT, USB_MODE, TB_SET/TB_GET (F1: ADC clock, c1_tb_set) and the FPGA service commands 0x0F50…0x0F5E (F2: FAST_FRAME — one FAST frame);
 *   - REBOOT — only if the stock FPGA design is in the chip (Ch-009 §4, No. 133: otherwise the stock firmware hangs; the way out is power-off). Modes of the former core (channels, rate, trigger,
 *     frames, deep record, accumulation, stream, ESP channel probes) — E_UNSUPPORTED: the test app does not have them, and their
 *     code was written for the scope8/scope9 maps (the family map is different), so it must not run with any FPGA design;
 *   - answers GET_INFO (build string, version) and GET_CAPS (FPGA design info — from its capability table, not from
 *     a table in the code; no modes; "transports" — not measured, no field).
 * The rest (E_UNKNOWN_CMD) — the common parser of esp_link.c. */
#include "hw.h"
#include "proto.h"
#include "c1_cmds.h"
#include "fpga_cmds.h"
#include "fpga_bus.h"
#include "rxcal.h"
#include "lanecal.h"
#include "chan.h"
#include "design.h"
#include "cal.h"
#include "series.h"
#include "stream.h"
#include "trig_fast.h"
#include "cmd_desc.h"

#define C_GET_CAPS  0x0010
#define C_GET_CAL   0x0011
#define C_REBOOT    0x0512
#define C_USB_MODE  0x0513
#define C_TB_SET    0x0110
#define C_TB_GET    0x0111

static const struct { u16 cmd; const char *name; } allowed[] = {
	{ 0x0001, "PING" }, { 0x0002, "GET_INFO" }, { 0x0003, "GET_STATUS" }, { 0x0004, "GET_LINK_STATS" },
	{ 0x0010, "GET_CAPS" }, { 0x0011, "GET_CAL" }, { C_RXCAL, "RXCAL" }, { C_LANECAL, "LANECAL" }, { 0x0110, "TB_SET" }, { 0x0111, "TB_GET" }, { 0x0F10, "MEM_READ" }, { 0x0512, "REBOOT" }, { 0x0513, "USB_MODE" },
	{ 0x0F50, "FPGA_ARM" }, { 0x0F51, "FPGA_REGW" }, { 0x0F52, "FPGA_REGR" }, { 0x0F53, "CAPTURE" },
	{ 0x0F54, "BUF_STREAM" }, { 0x0F55, "BUF_STAT" }, { 0x0F56, "FPGA_STATUS" }, { 0x0F57, "BUF_WRITE" },
	{ 0x0F58, "BUS_TEST" }, { 0x0F59, "FPGA_REGW16" }, { 0x0F5A, "FPGA_REGR16" }, { 0x0F5B, "GEN_OFF" },
	{ 0x0F5C, "GEN_CLK1" }, { 0x0F5D, "GEN_SINE" }, { 0x0F5E, "FAST_FRAME" },
	{ C_DESIGN_GET, "DESIGN_GET" }, { C_DESIGN_LIST, "DESIGN_LIST" }, { C_DESIGN_SWITCH, "DESIGN_SWITCH" },   /* P-8 B3 */
	{ C_SERIES_ARM, "SERIES_ARM" }, { C_SERIES_STAT, "SERIES_STAT" }, { C_SERIES_STOP, "SERIES_STOP" },   /* P-9 B1a (Ch-036) */
	{ C_SERIES_READ, "SERIES_READ" }, { C_SERIES_TABLE, "SERIES_TABLE" },                                  /* P-9 B1b */
	{ C_TRIG_SET, "TRIG_SET" }, { C_TRIG_GET, "TRIG_GET" },                                                 /* P-10 Z1 (Ch-037) */
	{ C_STREAM2_CLOSE, "STREAM_CLOSE" }, { C_STREAM2_RESEND, "STREAM_RESEND" }, { C_STREAM2_STAT, "STREAM_STAT" },   /* series stream */
};
#define N_ALLOWED (sizeof allowed / sizeof allowed[0])

int c1_cmd_allowed(u16 cmd)
{
	for (u32 i = 0; i < N_ALLOWED; i++)
		if (allowed[i].cmd == cmd)
			return 1;
	return 0;
}

static void put32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }

struct w { char *b; u32 size, n, over; };
static void ws(struct w *w, const char *s)
{
	while (*s) {
		if (w->n + 1 >= w->size) {
			w->over = 1;
			return;
		}
		w->b[w->n++] = *s++;
	}
	w->b[w->n] = 0;
}
static void wf(struct w *w, const char *fmt, u32 a, u32 b)
{
	char t[96];
	ksnprintf(t, sizeof t, fmt, a, b);
	ws(w, t);
}

/* GET_CAPS of the test app. → JSON length (without NUL), 0 — did not fit. */
u32 c1_caps_build(char *buf, u32 size)
{
	static const char *const kinds[] = { "?", "BASE", "FAST", "STREAM", "MID", "GENERATOR" };
	struct w w = { buf, size, 0, 0 };
	u8 c[16], st[2], map = 0, i;
	u32 build = 0;

	if (!size)
		return 0;
	buf[0] = 0;
	ws(&w, "{\"v\":1,\"app\":\"" C1_APP_NAME "\",\"app_version\":\"" C1_APP_VERSION "\",\"core\":\"" CORE_VERSION "\"");
	wf(&w, ",\"proto\":\"%u.%u\"", PROTO_MAJOR, PROTO_MINOR);
	if (c1_design(c, st, &build, &map)) {
		wf(&w, ",\"design\":{\"admitted\":true,\"build\":\"0x%04X\",\"map\":\"0x%02X\"", build, map);
		wf(&w, ",\"kind\":%u,\"part_version\":%u", c[1], c[2]);
		ws(&w, ",\"kind_name\":\"");
		ws(&w, c[1] <= 5 ? kinds[c[1]] : "?");
		ws(&w, "\",\"caps_raw\":\"");
		for (i = 0; i < 16; i++)
			wf(&w, "%02X", c[i], 0);
		wf(&w, "\",\"state_raw\":\"%02X%02X\",\"caps\":{", st[0], st[1]);
		wf(&w, "\"adc_clock_max_mhz\":%u,\"common_blocks\":%u", c[3], c[4]);
		wf(&w, ",\"part_blocks\":%u,\"frame_words\":%u", c[5], c[6] | (u32)c[7] << 8);
		wf(&w, ",\"segments_max\":%u,\"trigger_kinds\":%u", c[8], c[9]);
		wf(&w, ",\"gen_len_log2\":%u,\"sample_bits\":%u", c[10], c[11]);
		wf(&w, ",\"event_sources\":%u", c[12], 0);
		{                                       /* P-8 B3: decoding of table A4.2 (design.caps) */
			static char dt[1024];
			if (design_caps_fragment(c, dt, sizeof dt))
				ws(&w, dt);
		}
		ws(&w, "}}");
	} else {
		static const char *const why[] = { "family", "port E bus not usable", "no ID at 0x0001", "signature checksum",
		                                   "stock design or not S9", "map version not supported" };
		ws(&w, ",\"design\":{\"admitted\":false,\"why\":\"");
		ws(&w, fpga_why < 6 ? why[fpga_why] : "?");
		ws(&w, "\",\"note\":\"FPGA_ARM 0x0F50 admits a family design (S1 A4); none admitted: registers are not written\"}");
	}
	{                                           /* F1.4-E: receive delay calibration (rxcal.c) */
		static char t[RXCAL_CAPS_LEN];             /* review F2-U5: the worst case of the block — rxcal.h */
		if (rxcal_caps_json(t, sizeof t))
			ws(&w, t);
	}
	{                                           /* F2-T: lane zeros and gains (lanecal.c) — place thresholds and section 2 for correction on the PC */
		static char t[900];
		if (lanecal_caps_json(t, sizeof t))
			ws(&w, t);
	}
	{                                           /* P-8 B3: sample_rates, modes; designs_available is not given — there is one FPGA design (Ch-034 §10 item 3) */
		static char dt[1024];
		struct design_env e;
		u8 tb[16];
		int adm = c1_design(tb, 0, 0, 0);

		c1_design_env(&e);
		if (design_sample_rates_json(adm ? tb : 0, &e, dt, sizeof dt))
			ws(&w, dt);
		if (design_modes_json(adm ? tb : 0, dt, sizeof dt))
			ws(&w, dt);
	}
	ws(&w, ",\"battery\":{\"status_level_byte\":16,\"status_guard_byte\":17,\"of\":10,\"guard\":[\"ok\",\"low\",\"streams_stopped\"]}");
	ws(&w, ",\"commands\":{");
	for (u32 k = 0; k < N_ALLOWED; k++) {
		ws(&w, k ? ",\"" : "\"");
		ws(&w, allowed[k].name);
		wf(&w, "\":{\"cmd\":%u", allowed[k].cmd, 0);
		{
			const char *d = design_cmd_desc(allowed[k].cmd);   /* P-8 B3: parameter descriptions of DESIGN_* */
			if (!d)                                            /* P-10 Z1: TB_*, SERIES_*, TRIG_* (Ch-037 §6, §6a) */
				d = c1_cmd_desc(allowed[k].cmd);
			if (d)
				ws(&w, d);
		}
		ws(&w, "}");
	}
	{                                               /* P-8: channel commands 0x0100…0x0105 (outside allowed[]) — descriptions from the channel module */
		static char cj[4096];   /* the channel description is 2830 bytes; was 2048 — GET_CAPS did not fit (merge) */
		if (chan_caps_json(cj, sizeof cj)) {
			ws(&w, ",");
			ws(&w, cj);
		} else
			w.over = 1;
	}
	ws(&w, "}}");
	return w.over ? 0 : w.n;
}

int c1_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r)
{
	u8 *o = r->out;

	(void)p;
	if (!c1_cmd_allowed(cmd) && !chan_is_cmd(cmd)) {   /* P-8 B1: 0x0100…0x0105 — channel module (in GET_CAPS — B3) */
		r->text = "not in the C1 test app (scope modes of the old core are not part of it)";
		return E_UNSUPPORTED;
	}
	if (cmd >= C_DESIGN_GET && cmd <= C_DESIGN_SWITCH)   /* P-8 B3: never E_BUSY/E_STATE — this is the way to find out what is with the FPGA design (Ch-034 §2) */
		return design_cmd(cmd, p, n, r);
	if (cmd >= C_SERIES_ARM && cmd <= C_SERIES_TABLE)   /* P-9 B1a, B1b: series of FAST frames (series.c) */
		return series_cmd(cmd, p, n, r);
	if (cmd >= C_STREAM2_CLOSE && cmd <= C_STREAM2_STAT)   /* P-9 B1b: series stream (series_stream.c) */
		return stream_cmd(cmd, p, n, r);
	if (series_running() && ((chan_is_cmd(cmd) && cmd != C_CH_GET && cmd != C_SETTINGS_GET) || cmd == C_TB_SET || cmd == C_RXCAL ||
	                         cmd == C_LANECAL)) {   /* P-10 Z1 (Ch-037 §8): CH_GET/SETTINGS_GET — arming snapshot (chan.c) */
		r->text = "series running (the bus is with the CSI): SERIES_STOP first";   /* P-9 B1a: the bus and the clock belong to the series */
		return E_BUSY;
	}
	if (lanecal_busy() && (cmd == 0x0F5B || (cmd == 0x0F5D && n == 1 && !p[0])))
		lanecal_abort("stopped: generator off by command (GEN_OFF / GEN_SINE 0)");   /* F2-T: like RXCAL */
	/* review F2-T: both calibrations share the generator, the CH1 relays, the clock and 0x0A01 — RXCAL while LANECAL runs: status only (op 0) */
	if (lanecal_busy() && ((!rxcal_cmd_ok_while_busy(cmd) && cmd != C_LANECAL) || (cmd == C_RXCAL && (n < 1 || p[0] != 0)))) {
		r->text = "bus zero/gain calibration running (LANECAL 0x0013: op 0 state, op 2 stop)";
		return E_BUSY;
	}
	if (cmd == C_LANECAL) {
		if (rxcal_busy()) {
			r->text = "delay calibration running (RXCAL 0x0012): LANECAL after it";
			return E_BUSY;
		}
		return lanecal_cmd(p, n, r);
	}
	if (rxcal_busy() && (cmd == 0x0F5B || (cmd == 0x0F5D && n == 1 && !p[0])))
		rxcal_abort("stopped: generator off by command (GEN_OFF / GEN_SINE 0)");   /* review F1.4-E: turning off — always */
	if (rxcal_busy() && !rxcal_cmd_ok_while_busy(cmd)) {   /* F1.4-E: the sweep is running — do not touch the FPGA design, clock, generator, relays */
		r->text = "delay calibration running (RXCAL 0x0012: op 0 state, op 2 stop)";
		return E_BUSY;
	}
	if (cmd == C_RXCAL)
		return rxcal_cmd(p, n, r);
	if (cmd == C_TRIG_SET || cmd == C_TRIG_GET) /* P-10 Z1: FAST trigger (Ch-037); during a series TRIG_SET — E_BUSY (trig_fast.c) */
		return trig_fast_cmd(cmd, p, n, r);
	if (chan_is_cmd(cmd))                       /* P-8 B1: channels (chan.c); during calibrations — E_BUSY above */
		return chan_cmd(cmd, p, n, r);
	if (cmd == C_GET_INFO) {                    /* layout — fw/core/esp_link.c:146-176 ("codes do not change") */
		const struct fb_info *fb = fb_info();
		static const char build[16] = C1_BUILD;

		memset(o, 0, 64);
		o[0] = PROTO_MAJOR;
		o[1] = PROTO_MINOR;
		o[2] = (u8)MAX_REQ;
		o[3] = (u8)(MAX_REQ >> 8);
		put32(o + 4, MAX_RESP);
		put32(o + 8, (1u << 0) | (1u << 18));   /* MEM_READ, FPGA service commands 0x0F50… (as fw/core) */
		put32(o + 12, C1_VERSION_WORD);
		memcpy(o + 16, build, 16);
		put32(o + 32, 0x20250619);
		if (fb) {
			o[40] = (u8)fb->width; o[41] = (u8)(fb->width >> 8);
			o[42] = (u8)fb->height; o[43] = (u8)(fb->height >> 8);
			o[44] = (u8)fb->stride; o[45] = (u8)(fb->stride >> 8);
			o[46] = (u8)fb->format;
			put32(o + 56, fb->addr);
			put32(o + 60, fb->stride * fb->height);
		}
		o[47] = 2;
		r->out_len = 64;
		return OK;
	}
	if (cmd == C_REBOOT && !c1_stock_now()) {    /* Ch-009 §4, No. 133: with a non-stock FPGA design a restart hangs the stock firmware */
		r->text = "not the stock design in the FPGA: a restart hangs the stock firmware (#133) - power off instead";
		return E_STATE;
	}
	if (cmd == C_TB_SET) {                      /* u32 ksps, u8 0xFF, u8 0, u8 0|8, u8 0, u32 0|1 (layout fw/core cmds_v2.c) */
		if (n != 12)
			return E_BAD_LEN;
		if (p[4] != 0xFF || p[5] || (p[6] && p[6] != 8) || p[7] || (p[8] | p[9] << 8 | p[10] << 16 | (u32)p[11] << 24) > 1) {
			r->text = "test app: rate only (chmode 0xFF, no decimation, 8 bits, flags 0)";
			return E_BAD_ARG;
		}
		return c1_tb_set(p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24, o, r);
	}
	if (cmd == C_TB_GET)
		return n ? E_BAD_LEN : c1_tb_get(o, r);
	if (cmd == C_GET_CAPS) {
		if (n)
			return E_BAD_LEN;
		r->out_len = c1_caps_build((char *)o, MAX_RESP);
		if (!r->out_len) {
			r->text = "caps do not fit";
			return E_OVERFLOW;
		}
		return OK;
	}
	return E_UNKNOWN_CMD;
}

/* The FPGA design calibration file from the loader → cal.c (GET_CAL, DESIGN_GET/LIST and byte 56 of GET_STATUS read it there). As in the core
 * (fw/apps/bare/main.c): only when the loader named the file by the chip SID; the file is checked against that SID and the loader's build number.
 * No writes to the FPGA design (cal_apply.c is in SKIP); only rxcal.c applies the receiver. No file or SID — cal_state stays 0. */
void c1_cal_boot_load(void)
{
	u32 len = 0, sid[4];
	const u8 *f = rxcal_boot_file(&len);

	if (f && len && !rxcal_boot_sid(sid))
		cal_load(f, len, sid, rxcal_boot_build());
}
