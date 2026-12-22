/* mcpscope loader /DPOSMCP.BIN, stage L4.1 (2.4.0; change Ch-011; 2.4.1 — built-in "Standard" menu icon): before loading
 * an FPGA design — wait for the ESP module up to 30 s from power-on (ldr_apps.c al_load_design, apps_wait_gate; ldr_apps_dev.c ah_wait_*);
 * to the FPGA outside factory mode — only our own exchange pe_bus.c: the charge flag and power-off — ldr_fpga.c, bus handover — a write of
 * the stock firmware direction byte (PE_HANDOVER); the loader no longer calls the stock firmware functions for exchange with the FPGA.
 * Below — the text of stage L4 (L4-S merge, 2.3.0); the lines about the charge flag via a stock firmware function were replaced by L4.1.
 * Stage L4 (loader spec, rows "L1", "L3", "L2", "L4"; L4-S merge, 2.3.0).
 * L4 (task L4-A): communication link with the PC over Wi-Fi through the ESP module (frames
 * of kinds 2, 3 of the ESP module, TCP 5350) — ldr_wifi.c (logic, built for the PC as well), ldr_wifi_dev.c (device only), the second protocol
 * parser ldr_wproto.c (the same proto.c, shared reply buffer); command channel — ldr_cur_ch (ldr_files.c); the link tick, waiting
 * for its reply before REBOOT and a start — run_menu; MEM_READ over USB does not give out the Wi-Fi link buffers either.
 * L4 (task L4-B): key held after an FPGA design load failure — the error goes to the one who started
 * (ldr_key.c; GET_STATUS detail 13, APP_LIST status 6, question RETRY / POWER OFF), ESP_KEY_RELEASE 0x053A (bit 21).
 * L2 (tasks L2-A, L2-B, L2-S merge): link to the ESP module and the ESP_* commands
 * (ldr_esp.c — logic, ldr_esp_dev.c — device only), ESP module poll in the menu once per 1 s, questions on the screen before replacing
 * the ESP module firmware and before deleting an app (ldr_ask.c, ldr_espq.c, ldr_appdel.c, ldr_q.c), APP_DELETE /
 * APP_DELETE_STAT, guarding of CAL/ (ldr_files.c), bits 19 and 20 of GET_INFO. Link and question interface — ldr_esp.h.
 * L3 (task L3-A): menu of /apps folders with icons, APP_LIST and
 * APP_START with an optional FPGA design kind, start from a folder per start steps 1–7 with an FPGA design load through the ESP module
 * and the power-key lock 0x006C (fid_lock_set/clear), calibrations from CAL/, the info block —
 * ldr_apps.c (logic, built for the PC as well), ldr_apps_dev.c (device only). Below — the text of stage L1 (what of it
 * was replaced by L3: the menu "Standard only", no app start and no info block).
 * Loaded by the initial stage like the former loader (header v1, address 0x43100000; patch/loader/loader.c) and runs
 * inside the stock firmware. BASIS: patch/plugin/launcher.c of the launcher8 r7j loader (commit 6270317, sha256 of the start
 * e853a1bd8c8ea551): own-loop menu, USB link, battery, power-off on an empty battery, commands GET_INFO, GET_STATUS,
 * APP_LIST, APP_START, BATTERY, MEM_READ. What was changed:
 *  - menu: only the "Standard" item (factory mode). There are no app folders and no APP.INF in L1 (stage L3);
 *    there are no old-style apps on the device (M-3) — starting /apps/<name>.BIN files, the FPGA design load through the ESP module and the info
 *    block (loader_c4.c) are not in this build (L1-A, defect D-1);
 *  - loader update: LOADER_UPDATE / LOADER_UPDATE_STAT, question on the screen (ldr_upd.c, ldr_files.c);
 *  - image descriptor — ldr_self_desc, right after plugin_init (loader.ld);
 *  - M-1, M-2, "busy", battery before a write — ldr_files.c files_gate, ldr_upd.c ldr_gate;
 *  - battery: "link present" — any PC command within the last 30 s (or connected USB, as r7j);
 *  - FPGA bus — only pe_bus.c (P-E1…P-E5); the charge flag and power-off — fpga_id.c, ldr_fpga.c (address as two bytes, 0xA5);
 *  - the link to the ESP module was removed (Wi-Fi — stage L4) [L2: the link to the ESP module for ESP_* and polling is back — ldr_esp.c].
 * A finger on the screen at power-on still leaves the device in the stock firmware (initial stage). */
#include "fw2.h"
#include "sigs.h"
#include "ring.h"
#define MAX_REQ  4096u
#define MAX_RESP (2u << 20)
#define PROTO_TX_ADDR 0x43400000u       /* as r7j: free while the loader runs */
#define TX_DPB 1
#undef EP1_NEW_TX_FIFOSZ
#undef EP1_NEW_RX_FIFOADD
#define EP1_NEW_TX_FIFOSZ  0x16        /* 512 x 2 (double buffer) at 64..1087, as mcp9 */
#define EP1_NEW_RX_FIFOADD (1088 >> 3)

/* ---- image descriptor (layout — ldr.h) ---- */
#define LDR_VERSION 0x02040001u        /* 2.4.1 (major.minor in bytes 3, 2; patch in the low 16 bits, as t_ver and link.py print it) — icon of the built-in "Standard" menu entry (ldr_std_icon.h; same string); 2.4.0 — L4.1 (Ch-011: wait for the ESP module up to 30 s from power-on; to the FPGA — only own P-E exchange, stock firmware exchange functions are not called); 2.3.2 — L4-S return 2 (workaround no. 131 removed: es_dispatch as in 2.3.0; pincheck fix); 2.3.1 — L4-S return 1 (L4 review: S-1…S-3, M-1…M-5; same string); 2.3.0 — L4 (L4-S merge: Wi-Fi link, key-held handling); 2.2.0 — L2 (L2-S merge; 2.1.2 — L3-E: battery at the right edge; 2.1.1 — menu labels; 2.1.0 — L3; 2.0.0 — L1; r7j — 1.0.7) */
#define W4(a, b, c, d) ((u32)(a) | (u32)(b) << 8 | (u32)(c) << 16 | (u32)(d) << 24)
#define LDR_B0 W4('m', 'c', 'p', 's')
#define LDR_B1 W4('c', 'o', 'p', 'e')
#define LDR_B2 W4('-', 'l', 'd', 'r')
#define LDR_B3 W4('4', '1', 0, 0)
#define PLUGIN_BUILD "mcpscope-ldr41"  /* = descriptor string (GET_INFO +16); following L1/L3/L2 — the stage number (L4.1; L4-S — "ldr4"); return 1 —
                                          the same string, the third part of the number grows (as 2.1.1, 2.1.2 L3-E) */

static void ldr_pc_seen(void);                   /* review N-8: every accepted request, including PING, LINK_STATS */
#define PROTO_SEEN_HOOK() ldr_pc_seen()
static void es_reject_hook(u16 cmd);             /* L2-A (ldr_esp_dev.c): ESP_NET_SET rejected by the protocol — wipe the copies */
#define PROTO_REJECT_HOOK(cmd) es_reject_hook(cmd)
#include "proto.c"
static void wl_reject_hook(u16 cmd);             /* L4-S return 1, M-5 (ldr_wifi.c): a Wi-Fi request was rejected — wipe the Wi-Fi copies */
#define WL_PROTO_REJECT_HOOK(cmd) wl_reject_hook(cmd)
#include "ldr_wproto.c"                          /* L4-A: the second parser — Wi-Fi link (shared reply buffer PROTO_TX_ADDR) */
#include "ldr.h"

__attribute__((section(".rodata.ldr_desc"), used, aligned(4)))
const struct ldr_desc ldr_self_desc = {
	LDR_DESC_MAGIC, LDR_DESC_WORDS * 4, LDR_VERSION, { LDR_B0, LDR_B1, LDR_B2, LDR_B3 }, 0, 0,
	LDR_DESC_CHECK_BASE - (LDR_DESC_MAGIC + LDR_DESC_WORDS * 4 + LDR_VERSION + LDR_B0 + LDR_B1 + LDR_B2 + LDR_B3),
};

/* Bus handover to the stock firmware after each own session (review N-1; L1-A). The stock firmware remembers
 * the D direction in byte 0x42e68d18 and enables the D outputs before a write only if it is 0 (fpga_write_cmd/fpga_write_data,
 * dpos_named.c:32025-32060); our session ends in idle (D — inputs: pe_idle or step (a) of P-E5 on a refusal), so byte = 0 —
 * the memory and the lines agree. L4.1 (Ch-011): previously — by calling its fpga_bus_dir_in 0x400490dc (dpos_named.c:31950-31955:
 * byte = 0 and PE_CFG1 = 0 — the second is already set); now — by our own write of the same byte, stock firmware FPGA functions are not called.
 * The byte address comes from its code; the function itself is checked by fw_sigs_check (sigs.h, the same firmware). */
#define FW_FPGA_DIR_VAR 0x42e68d18u
#define PE_HANDOVER() (REG8(FW_FPGA_DIR_VAR) = 0)
static int ldr_charge_flag(void);                /* ldr_fpga.c (L4.1): charge flag by own exchange (Ch-011) */
static int wl_tx_busy(void);                     /* L4-A (ldr_wifi.c): a PC reply over Wi-Fi is still going out — USB does not take a request */
static int ldr_memread_usb_ok(u32 addr, u32 len);    /* L4-S return 1, S-1 (ldr_wifi_dev.c) */
#include "pe_bus.c"
#include "fpga_id.c"
#include "usblink.c"
#include "ldr_files.c"
#define LF_NOW() REG32(FW_TICK_MS)
#define LF_FLAG REG8(FW_CHARGE_FLAG)
#define LF_SLEEP_MS(ms) ldr_sleep_ms(ms)
static void ldr_sleep_ms(u32 ms)
{
	while (ms--)
		pe_delay_us(1000);
}
#include "ldr_fpga.c"                            /* L4.1: charge flag and power-off by own exchange (Ch-011) */
#include "ldr_ask.c"                             /* L2: shared question mechanism and screen strings */
#include "ldr_upd.c"
#include "ldr_esp.h"                             /* L2: interface of the ESP module link and the question (L2-S merge) */
#include "ldr_espq.c"                            /* L2: ESP module firmware question — screen part */
#include "ldr_appdel.c"                          /* L2: APP_DELETE and the deletion question */
#include "ldr_key.c"                             /* L4-B: key held after a load failure — the error goes to the one who started */
#include "ldr_q.c"                               /* L2: questions together (one on the screen, shared tick) */
#include "ldr_apps.c"
#include "ldr_apps_dev.c"
#include "ldr_std_icon.h"                       /* 2.4.1: icon of the built-in "Standard" entry (const, .rodata) */
#include "ldr_esp.c"                             /* L2: ESP module link and the ESP_* commands */
#include "ldr_esp_dev.c"
#include "ldr_wifi.c"                            /* L4-A: communication link with the PC over Wi-Fi (ldr_wifi.h) */
#include "ldr_wifi_dev.c"
static int menu_usb_busy(void) { return out_frame != 0; }   /* ldr_menu.c: a USB reply is still going out (usblink.c) */
#include "ldr_menu.c"                            /* L4-S return 1 (S-3, M-1): gates of NOR actions and polls, empty battery */

typedef void (*poll_fn)(void);

#define touch_poll    ((void (*)(void))FW_TOUCH_POLL)
#define gfx_target_back ((void (*)(void))FW_GFX_TARGET_BACK)
#define gfx_set_color ((void (*)(u32))FW_GFX_SET_COLOR)
#define gfx_fill_rect ((void (*)(u32, u32, int, int))FW_GFX_FILL_RECT)
#define gfx_draw_text ((void (*)(s16, u16, const char *))FW_GFX_TEXT)
#define gfx_text_width ((int (*)(const char *))FW_GFX_TEXT_WIDTH)
#define gfx_present   ((void (*)(void))FW_GFX_PRESENT)
#define win_invalidate ((void (*)(u32, u32))FW_WIN_INVALIDATE)

#define C_APP_LIST    0x0510
#define C_APP_START   0x0511
#define C_BATTERY     0x0514             /* → u8 level 0..10, u8 fresh (1 = measured by the loader < 3 s ago), u16 mV, u32 seq */
#define CAPS_MEM_READ 1u
#define CAPS_LAUNCHER (1u << 17)
#define CAPS_LOADER_UPDATE (1u << 18)    /* new: LOADER_UPDATE / LOADER_UPDATE_STAT */
#define FW_BATT_LEVEL 0x405455e0u        /* stock g_batt_level (per the firmware analysis notes) */
#define LRADC_DATA0   0x01C2280Cu        /* enabled by the stock PowerInit before stage 0 runs */
#define FW_F_GETFREE  0x4005abc0u        /* f_getfree(path, &nclst, &fatfs) — dpos_named.c:46794; call with "0:" — :32648 */
#define FATFS_CSIZE   10                 /* u16 sectors per cluster (dpos_named.c:32650: *(ushort *)(fs + 10)) */

extern u32 __bss_start[], __bss_end[], __load_start[];
u32 fw_check;
static u32 pc_seen, pc_last_ms;          /* last PC command (any, any channel) */

static void ldr_pc_seen(void)
{
	pc_seen = 1;
	pc_last_ms = REG32(FW_TICK_MS);
}

/* Free disk space (review N-4): stock firmware f_getfree on "0:", as its FUN_40049be4 (dpos_named.c:32640-32652).
 * Writes nothing on the device FAT16 (FSInfo exists only on FAT32). -> 0, −1 — unknown. */
static int ldr_disk_free(u32 *free_cl, u32 *cl_bytes)
{
	u32 n = 0;
	u8 *fs = 0;

	if (((int (*)(const char *, u32 *, u8 **))FW_F_GETFREE)("0:", &n, &fs) != 0 || !fs)
		return -1;
	*free_cl = n;
	*cl_bytes = (u32)*(volatile u16 *)(fs + FATFS_CSIZE) * 512u;
	return 0;
}

/* ---- battery (launcher.c r7j:59-111, unchanged except the charge flag) ----
 * The menu runs its own loop, so the stock power_poll does not run and g_batt_level freezes. Same measurement as the stock
 * power_poll / fw/core/lradc.c: ≥ 3 samples, 1 s average, mV = 2565.737 + 32.947·avg + 170, level table of batt_level_calc
 * 0x4004a2d0. The fresh level also goes to g_batt_level. */
static u32 lb_sum, lb_cnt, lb_t_avg, lb_t_smp, lb_mv, lb_seq, lb_t_done, lb_zero, lb_t_zero, lb_t_start, lb_charging;
#define LB_HOLD_MS        60000u
#define LB_MIN_N          30u
#define LB_GRACE_MS       120000u
#define LB_LINK_MS        30000u         /* the PC addressed the loader within the last 30 s — do not power off */
#define LB_FRESH_MS       3000u
#define LB_WAIT_MS        1500u          /* as C4_BATT_WAIT_MS r7j (loader_c4.c:60) */

static void lb_poll(void)
{
	static const u16 thr[10] = { 4150, 4080, 3970, 3900, 3840, 3790, 3760, 3730, 3690, 3560 };
	u32 now = REG32(FW_TICK_MS), avg, lv, i;

	if (now - lb_t_smp < 20)
		return;
	lb_t_smp = now;
	lb_sum += REG32(LRADC_DATA0) & 0x3f;
	lb_cnt++;
	if (now - lb_t_avg <= 1000 || lb_cnt < 3)
		return;
	avg = lb_sum / lb_cnt;
	lb_mv = (2735737u + avg * 32947u) / 1000u;
	for (lv = 0, i = 0; i < 10; i++)
		if (lb_mv >= thr[i]) {
			lv = 10 - i;
			break;
		}
	REG8(FW_BATT_LEVEL) = (u8)lv;
	lb_charging = ldr_charge_flag() == 1;
	if (lv || lb_charging)
		lb_zero = 0;
	else if (!lb_zero++)
		lb_t_zero = now;
	lb_seq++;
	lb_sum = lb_cnt = 0;
	lb_t_avg = lb_t_done = now;
}

/* Level by own measurement (as c4_batt_level r7j, loader_c4.c:404-415): fresh (< 3 s) — that one; otherwise measure up to 1.5 s.
 * -> 0…10, LDR_BATT_UNKNOWN — not measured. */
static u32 ldr_batt_level(void)
{
	u32 i, s0 = lb_seq;

	if (lb_seq && REG32(FW_TICK_MS) - lb_t_done < LB_FRESH_MS)
		return REG8(FW_BATT_LEVEL);
	for (i = 0; i < LB_WAIT_MS / 20 && lb_seq == s0; i++) {
		u32 k;
		for (k = 0; k < 20; k++)
			pe_delay_us(1000);
		lb_poll();
	}
	return lb_seq != s0 ? REG8(FW_BATT_LEVEL) : LDR_BATT_UNKNOWN;
}

/* ---- screen ---- */
#define PANEL_X 211
#define PANEL_Y 52
#define PANEL_W 600
#define PANEL_H 540
#define C_PANEL 0x181818
#define C_BTN   0x303848
#define C_PRESS 0x506888
#define C_TEXT  0xffffff
#define C_DIM   0xa0a0a0
#define C_WARN  0x802020
#define C_OKBAR 0x205020

static u32 ldr_batt_level_cached(void)    /* for the screen: the last measurement, without a new one */
{
	return REG8(FW_BATT_LEVEL);
}

static char msg[128];                    /* outcome of the last question above the menu; "" — none (L2: longer — question texts) */
static u32 msg_bad;

/* t_cat, t_hex, t_dec, t_ver — in ldr_ask.c (L2: question texts are built and checked on the PC). */

static void text(u32 x, u32 y, u32 color, const char *s)
{
	gfx_set_color(color);
	gfx_draw_text((s16)x, (u16)y, s);
}

/* Question on the screen ("What is on the screen" table): full screen, buttons at different edges. */
static void draw_question(u32 now)
{
	char line[96], *d, *e = line + sizeof line;
	u32 y = 30, hold = upd_hold_ms(now), left, active;     /* L2: question fields — upd.q (ldr_ask.c) */

	gfx_target_back();
	gfx_set_color(0x101828);
	gfx_fill_rect(0, 0, 1022, 600);
	if (upd.state == UPD_REPLACING) {
		text(40, 250, C_TEXT, "LOADER UPDATE: replacing the loader file...");
		text(40, 290, 0xffd040, "Do not power off the instrument.");
		return;
	}
	if (upd.q.phase == UPH_FREE) {
		text(40, 250, C_TEXT, "LOADER UPDATE requested: lift your finger from the screen");
		return;
	}
	text(40, y, C_TEXT, "LOADER UPDATE");
	y += 50;
	d = t_cat(line, "Now:  v", e);
	d = t_ver(d, upd_self->version, e);
	d = t_cat(d, "  ", e);
	t_cat(d, PLUGIN_BUILD, e);
	text(40, y, C_TEXT, line);
	y += 36;
	d = t_cat(line, "New:  ", e);
	if (upd.neu.has_desc) {
		d = t_cat(d, "v", e);
		d = t_ver(d, upd.neu.version, e);
		d = t_cat(d, "  ", e);
		d = t_cat(d, upd.neu.build, e);
	} else
		d = t_cat(d, "version unknown (old loader)", e);
	text(40, y, C_TEXT, line);
	y += 36;
	d = t_cat(line, "      length ", e);
	d = t_dec(d, upd.neu.len, e);
	d = t_cat(d, " bytes, CRC-32 ", e);
	t_hex(d, upd.neu.crc, 8, e);
	text(40, y, C_TEXT, line);
	y += 36;
	text(40, y, C_TEXT, upd.channel == CH_WIFI ? "Request from: Wi-Fi" : "Request from: USB");
	y += 36;
	d = t_cat(line, "Battery: ", e);
	d = t_dec(d, ldr_batt_level_cached() * 10u, e);       /* L3-E: shown in percent (level × 10), protocol — 0…10 */
	t_cat(d, "%", e);
	text(40, y, C_TEXT, line);
	y += 36;
	text(40, y, 0xffd040, "Do not power off the instrument while the update runs.");
	y += 36;
	left = ask_left_s(&upd.q, now);
	d = t_cat(line, "Answer within ", e);
	d = t_dec(d, left, e);
	t_cat(d, " s. No answer = cancel.", e);
	text(40, y, C_DIM, line);
	active = now - upd.q.t_shown >= UPD_IGNORE_MS;
	gfx_set_color(active ? 0x1f4f8f : 0x303030);
	gfx_fill_rect(UB_OK_X, UB_Y, UB_W, UB_H);
	if (hold) {
		gfx_set_color(0x3f9f3f);
		gfx_fill_rect(UB_OK_X, UB_Y + UB_H - 12, (int)(UB_W * (hold < UPD_HOLD_MS ? hold : UPD_HOLD_MS) / UPD_HOLD_MS),
		              12);
	}
	text(UB_OK_X + 20, UB_Y + 30, C_TEXT, "UPDATE");
	text(UB_OK_X + 20, UB_Y + 62, C_DIM, "hold 2 seconds");
	gfx_set_color(active ? 0x5f2f2f : 0x303030);
	gfx_fill_rect(UB_NO_X, UB_Y, UB_W, UB_H);
	text(UB_NO_X + 20, UB_Y + 30, C_TEXT, "CANCEL");
}

/* L2: a line that does not fit up to the right edge (x + width > xmax by gfx_text_width of the stock font) is wrapped at
 * spaces — the text stays verbatim, it does not go off the screen. -> number of lines (36 dots each). */
static u32 text_wrap(u32 x, u32 y, u32 xmax, u32 color, const char *s)
{
	char ln[AV_LEN], cand[AV_LEN];
	u32 rows = 0, n = 0, i, k;

	ln[0] = 0;
	while (*s) {
		while (*s == ' ')
			s++;
		if (!*s)
			break;
		for (i = 0; i < n && i + 1 < sizeof cand; i++)  /* cand = ln + " " + word */
			cand[i] = ln[i];
		k = i;
		if (n && k + 1 < sizeof cand)
			cand[k++] = ' ';
		for (i = 0; s[i] && s[i] != ' ' && k + 1 < sizeof cand; i++)
			cand[k++] = s[i];
		cand[k] = 0;
		if (n && x + (u32)gfx_text_width(cand) > xmax) {
			text(x, y + 36 * rows++, color, ln);    /* the line is full: the word goes to the next one */
			n = 0;
			ln[0] = 0;
			continue;
		}
		for (k = 0; cand[k]; k++)
			ln[k] = cand[k];
		ln[k] = 0;
		n = k;
		s += i;
		while (*s && *s != ' ')
			s++;                                     /* a word longer than the buffer: the tail is dropped */
	}
	if (n || !rows)
		text(x, y + 36 * rows++, color, ln);
	return rows;
}

/* L2: ESP module / deletion question — looks like draw_question (buttons, colours, hold bar); lines — ldr_q_view. */
static void draw_ask(const struct ask_view *v)
{
	u32 y = 30, i, hold = v->hold;

	gfx_target_back();
	gfx_set_color(0x101828);
	gfx_fill_rect(0, 0, 1022, 600);
	if (v->work) {
		text_wrap(40, 250, 1000, C_TEXT, v->line[0]);
		text_wrap(40, 290 + 36, 1000, 0xffd040, v->line[1]);
		return;
	}
	if (v->phase == UPH_FREE) {
		text_wrap(40, 250, 1000, C_TEXT, v->line[0]);
		return;
	}
	text(40, y, C_TEXT, v->line[0]);
	y += 50;
	for (i = 1; i < v->n && y < UB_Y - 30; i++)
		y += 36 * text_wrap(40, y, 1000, i == v->warn ? 0xffd040 : i + 1 == v->n ? C_DIM : C_TEXT, v->line[i]);
	gfx_set_color(v->active ? 0x1f4f8f : 0x303030);
	gfx_fill_rect(UB_OK_X, UB_Y, UB_W, UB_H);
	if (hold) {
		gfx_set_color(0x3f9f3f);
		gfx_fill_rect(UB_OK_X, UB_Y + UB_H - 12, (int)(UB_W * (hold < UPD_HOLD_MS ? hold : UPD_HOLD_MS) / UPD_HOLD_MS), 12);
	}
	text(UB_OK_X + 20, UB_Y + 30, C_TEXT, v->ok_label);
	text(UB_OK_X + 20, UB_Y + 62, C_DIM, "hold 2 seconds");
	gfx_set_color(v->active ? 0x5f2f2f : 0x303030);
	gfx_fill_rect(UB_NO_X, UB_Y, UB_W, UB_H);
	text(UB_NO_X + 20, UB_Y + 30, C_TEXT, v->no_label);    /* L4-B: CANCEL or POWER OFF */
}

/* Procedure outcome — a line above the menu. */
static void upd_note(void)
{
	char *d = msg, *e = msg + sizeof msg;

	msg_bad = 1;
	switch (upd.state) {
	case UPD_DONE:
		msg_bad = 0;
		t_cat(d, upd.flags & UF_TMP_LEFT ? "Loader replaced and checked (temp file left). REBOOT to start it"
		                                : "Loader replaced and checked. REBOOT to start it", e);
		break;
	case UPD_DECLINED:
		t_cat(d, "Loader update cancelled: nothing changed", e);
		break;
	case UPD_TIMEOUT:
		t_cat(d, "Loader update: no answer in 60 s, nothing changed", e);
		break;
	case UPD_FAIL_COND:
		t_cat(d, "Loader update refused: battery or state changed, nothing changed", e);
		break;
	case UPD_FAIL_COPY:
		d = t_cat(d, "Loader update FAILED: loader file ", e);
		d = t_cat(d, upd.flags & UF_FILE_OLD ? "old (intact)" : upd.flags & UF_FILE_NEW ? "new" : "DAMAGED", e);
		t_cat(d, upd.flags & UF_TMP_OK ? ", temp intact" : ", temp damaged", e);
		break;
	}
}

/* ---- power-off on an empty battery: decision — ldr_menu.c lb_decide, exchange — ldr_fpga.c ldr_power_off (L4.1) ---- */
static u32 lb_off_fail_t, lb_off_failed, lb_key_noted;
typedef char lb_decide_same[LB_HOLD_MS == LBD_HOLD_MS && LB_MIN_N == LBD_MIN_N && LB_GRACE_MS == LBD_GRACE_MS &&
                            LB_LINK_MS == LBD_LINK_MS ? 1 : -1];

static void lb_shutdown_if_empty(void)
{
	u32 t0, i, now = REG32(FW_TICK_MS);
	int d;

	if (!lb_t_start)
		lb_t_start = now | 1;
	/* L4-S return 1: decision — ldr_menu.c lb_decide (runs on the PC as well); M-1, no. 123: the ESP module key is held
	 * (the "key held" record, any source) — do nothing: nothing is written to the FPGA, "power off FAILED" is not shown */
	d = lb_decide(now, lb_zero, lb_t_zero, lb_t_start, lb_charging, REG32(FW_USB_CONNECTED), pc_seen, pc_last_ms,
	              (u32)ldr_q_busy(), (u32)ldr_key_held(), lb_off_failed, lb_off_fail_t);
	if (d != LBD_KEY)
		lb_key_noted = 0;
	if (d == LBD_KEY && !lb_key_noted) {
		lb_key_noted = 1;                        /* the line — once per entry (does not override other outcomes every tick) */
		msg_bad = 1;
		t_cat(msg, "battery empty, ESP key holds power", msg + sizeof msg);   /* fixed wording of the menu line */
	}
	if (d != LBD_OFF)
		return;
	gfx_target_back();
	gfx_set_color(C_PANEL);
	gfx_fill_rect(PANEL_X, PANEL_Y, PANEL_W, PANEL_H);
	text(PANEL_X + 30, PANEL_Y + 22, C_TEXT, "Low battery: power off");
	gfx_present();
	for (t0 = REG32(FW_TICK_MS), i = 0; REG32(FW_TICK_MS) - t0 < 3000 && i < 400000000u; i++)
		;                                        /* bounded if the tick stops: power off anyway */
	ldr_power_off();
	lb_off_failed = 1;                           /* we get here only if the device did not go off */
	lb_off_fail_t = REG32(FW_TICK_MS);
	msg_bad = 1;
	t_cat(msg, "Low battery: power off FAILED - turn off with the button", msg + sizeof msg);
}

/* ---- own-loop menu (launcher.c r7j:206-261; layout: grid 16 × 32, margins 7 and 12 dots) ----
 * Items: factory mode first, then whole and damaged apps by folder name. An item is three grid rows
 * (96 dots): icon 48 × 48 centred vertically, name, description (for a damaged one — the reason). Four items on the screen,
 * the rest — via the ^ and v buttons. A tap on an item selects it, a second tap on the same item within 3 s starts it. */
#define PAUSE_MAX_SPINS 2000000u
#define G_X(c)   (7 + 16 * (c))
#define G_Y(r)   (12 + 32 * (r))
#define M_ROWS   4u
#define M_Y0     G_Y(2)
#define M_H      96
#define M_X      G_X(0)
#define M_W      (G_X(63) - G_X(0))
#define ARR_UP_X G_X(19)
#define ARR_DN_X G_X(28)
#define ARR_W    (7 * 16)
#define ARR_Y    (G_Y(17) - 16)
#define ARR_H    48
#define SEL_MS   3000u                   /* second tap within 3 s */
#define C_SEL    0x506888
#define C_RED    0xff4040                /* red — error */
#define C_GREY   0x8c8c8c                /* grey — labels */
#define KB_W     (12 * 16)               /* L4-S return 1 (S-2): the POWER OFF button at the "key held, source unknown" line */
#define KB_X     (M_X + M_W - KB_W)

static u8 m_item[APPS_MAX + 1];          /* 0 — factory mode; k + 1 — apps[k] */
static u32 m_n, m_top;
static int m_sel = -1;
static u32 m_sel_t;
static int m_go = -1;                    /* L2-S rework 1 (review N-1): an item confirmed by a second tap, waits for the ESP module window to close */

static u32 m_scans;                      /* which scan the menu was built from (apps_menu_need) */

static void menu_build(void)
{
	u32 i;

	m_scans = apps_scans;
	m_n = 0;
	m_item[m_n++] = 0;
	for (i = 0; i < n_apps; i++)
		if (apps_in_menu(app_order[i]))
			m_item[m_n++] = (u8)(app_order[i] + 1);
	if (m_top + M_ROWS > m_n)
		m_top = m_n > M_ROWS ? m_n - M_ROWS : 0;
	if (m_sel >= (int)m_n)
		m_sel = -1;
	m_go = -1;                               /* the menu was rebuilt — the item number may have changed */
}

static void menu_rescan(void)
{
	apps_scan();
	apps_dirty = 0;
	m_sel = -1;
	menu_build();
}

/* RGB565 icon directly into the back buffer ("copies the pixels into the screen buffer without conversion"). */
static void blit_icon(u32 x, u32 y, const u8 *ic)
{
	u32 r, i;

	for (r = 0; r < APP_ICON_H; r++) {
		volatile u8 *d = (volatile u8 *)(FW_FB_BACK + (y + r) * FB_STRIDE + x * 2);
		for (i = 0; i < APP_ICON_W * 2; i++)
			d[i] = ic[r * APP_ICON_W * 2 + i];
	}
}

static void ah_note(const char *s)
{
	gfx_target_back();
	gfx_set_color(0x20406a);
	gfx_fill_rect(M_X, G_Y(14), M_W, 32);
	text(M_X + 16, G_Y(14) + 6, C_TEXT, s);
	gfx_present();
}

static void draw_menu(int pressed)
{
	char line[64], *d, *e = line + sizeof line;
	u32 i;

	(void)pressed;
	gfx_target_back();
	gfx_set_color(0x000000);
	gfx_fill_rect(0, 0, FB_W, FB_H);
	d = t_cat(line, "LOADER ", e);
	t_ver(d, LDR_VERSION, e);
	text(G_X(1), G_Y(0), C_TEXT, line);
	{
		/* L3-E (review): the battery line is pressed to the right edge of the grid G_X(63) = 1015 (margin of 7 dots up to 1022) by its width
		 * in the stock font (gfx_text_width) — with any character width it does not go off the screen; the two-tap hint
		 * — 16 dots left of the battery line, not right of G_X(30) and not left of G_X(16) (after
		 * "LOADER x.y.z"). */
		char bat[24], *q = bat, *qe = bat + sizeof bat;
		const char *hint = "TAP TWICE TO START";   /* a literal (.rodata.str), not an array: the 19-byte array tail outside
		                                              a word boundary is not analysed by pincheck */
		int wb, bx, x;

		q = t_cat(q, REG32(FW_USB_CONNECTED) ? "PC  BAT " : "BAT ", qe);
		q = t_dec(q, ldr_batt_level_cached() * 10u, qe);   /* L3-E: percent (level × 10) */
		t_cat(q, "%", qe);
		wb = gfx_text_width(bat);
		bx = (int)G_X(63) - wb;
		if (bx < (int)G_X(16))
			bx = (int)G_X(16);
		x = bx - 16 - gfx_text_width(hint);
		if (x > (int)G_X(30))
			x = (int)G_X(30);
		if (x < (int)G_X(16))
			x = (int)G_X(16);
		text((u32)x, G_Y(0), C_GREY, hint);
		text((u32)bx, G_Y(0), C_GREY, bat);
	}
	for (i = 0; i < M_ROWS && m_top + i < m_n; i++) {
		u32 k = m_top + i, y = M_Y0 + i * M_H, it = m_item[k];
		const struct app_info *a = it ? &apps[it - 1] : 0;
		if ((int)k == m_sel) {
			gfx_set_color(C_SEL);
			gfx_fill_rect(M_X, y + 2, M_W, M_H - 4);
		}
		if (!a)
			blit_icon(G_X(1), y + 24, ldr_std_icon);                /* 2.4.1: built-in icon of "Standard" */
		else if (a->flags & AF_ICON)
			blit_icon(G_X(1), y + 24, app_icon[it - 1]);
		else {
			gfx_set_color(0x303030);
			gfx_fill_rect(G_X(1), y + 24, APP_ICON_W, APP_ICON_H);
		}
		if (!a) {
			text(G_X(5), y + 20, C_TEXT, "Standard");             /* L3-E: as in the spec and in the L1 loader */
			text(G_X(5), y + 54, (int)k == m_sel ? C_TEXT : C_GREY,
			     (int)k == m_sel ? "Tap again to start" : "Stock oscilloscope firmware");
			continue;
		}
		d = t_cat(line, a->name[0] ? a->name : a->dir, e);
		if (a->state == AS_OK && a->version[0]) {
			d = t_cat(d, " ", e);
			t_cat(d, a->version, e);
		}
		text(G_X(5), y + 20, C_TEXT, line);
		if (a->state == AS_DAMAGED) {
			text(G_X(50), y + 20, C_RED, "(damaged)");
			text(G_X(5), y + 54, C_RED, a->reason);
		} else if ((int)k == m_sel)
			text(G_X(5), y + 54, C_TEXT, "Tap again to start");  /* L3-E: while the selection is active (3 s) */
		else
			text(G_X(5), y + 54, C_GREY, a->text);
	}
	al_key_sync();                               /* L4-B: the record was removed — the refusal text is not "KEY HELD" */
	if (ldr_key_line()) {                        /* L4-B: "key held" — a line in the menu while there is no decision */
		gfx_set_color(C_WARN);
		gfx_fill_rect(M_X, G_Y(14), M_W, 32);
		text(M_X + 16, G_Y(14) + 6, C_TEXT, ldr_key_line());
		if (ldr_key_off_button()) {              /* L4-S return 1 (S-2): source unknown — the POWER OFF button (tap) */
			gfx_set_color(0x5f2f2f);
			gfx_fill_rect(KB_X, G_Y(14), KB_W, 32);
			text(KB_X + 24, G_Y(14) + 6, C_TEXT, "POWER OFF");
		}
	} else if (al_msg[0]) {
		gfx_set_color(al_code ? C_WARN : C_OKBAR);
		gfx_fill_rect(M_X, G_Y(14), M_W, 32);
		text(M_X + 16, G_Y(14) + 6, C_TEXT, al_msg);
	}
	if (msg[0] && M_X + 16 + (u32)gfx_text_width(msg) > M_X + M_W) {
		/* L2: the outcome is longer than the bar (question texts) — two bars, wrapping at spaces; the build string is not drawn */
		gfx_set_color(msg_bad ? C_WARN : C_OKBAR);
		gfx_fill_rect(M_X, G_Y(15), M_W, 64);
		text_wrap(M_X + 16, G_Y(15) + 6, M_X + M_W - 8, C_TEXT, msg);
	} else {
		if (msg[0]) {
			gfx_set_color(msg_bad ? C_WARN : C_OKBAR);
			gfx_fill_rect(M_X, G_Y(15), M_W, 32);
			text(M_X + 16, G_Y(15) + 6, C_TEXT, msg);
		}
		text(G_X(1), G_Y(16), C_GREY, PLUGIN_BUILD);
	}
	if (m_n > M_ROWS) {
		gfx_set_color(m_top ? C_BTN : 0x202020);
		gfx_fill_rect(ARR_UP_X, ARR_Y, ARR_W, ARR_H);
		gfx_set_color(m_top + M_ROWS < m_n ? C_BTN : 0x202020);
		gfx_fill_rect(ARR_DN_X, ARR_Y, ARR_W, ARR_H);
		text(ARR_UP_X + 50, ARR_Y + 14, C_TEXT, "^");
		text(ARR_DN_X + 50, ARR_Y + 14, C_TEXT, "v");
	}
}

/* -> item number under the point, −1 none; −2 — "^", −3 — "v"; −4 — the POWER OFF button of the "key held" line (L4-S return 1, S-2). */
static int menu_hit(u32 x, u32 y)
{
	u32 i;

	if (ldr_key_off_button() && x >= KB_X && x < KB_X + KB_W && y >= G_Y(14) && y < G_Y(14) + 32)
		return -4;

	if (m_n > M_ROWS && y >= ARR_Y && y < ARR_Y + ARR_H) {
		if (x >= ARR_UP_X && x < ARR_UP_X + ARR_W)
			return -2;
		if (x >= ARR_DN_X && x < ARR_DN_X + ARR_W)
			return -3;
	}
	for (i = 0; i < M_ROWS && m_top + i < m_n; i++)
		if (x >= M_X && x < M_X + M_W && y >= M_Y0 + i * M_H && y < M_Y0 + (i + 1) * M_H)
			return (int)(m_top + i);
	return -1;
}

/* Start of an item from the screen. -> 1 — factory mode selected (the menu is over); 0 — refusal, the menu stays. */
static int menu_start(u32 k)
{
	u32 it = m_item[k], dl;
	char dir[APP_FNAME_MAX + 1];

	if (!it) {
		if (ldr_key_held()) {                    /* L4-B: "Standard" does not load an FPGA design — the key would stay held */
			al_fail(AL_KEY_HELD, "power key held by the ESP module: Standard refused (start an app with a design)", 0);
			return 0;
		}
		if (!al_lock_pending)
			return 1;
		/* while the 0x006C lock may be set, "Standard" cannot be selected —
		 * the stock firmware will not clear it, and the loader poll will stop */
		al_fail(AL_LOCK_PENDING, "power-button lock 0x6C still on: Standard refused until it clears", 0);
		return 0;
	}
	/* the name — into its own buffer before apps_precheck: that one re-reads /apps and rewrites apps[] (L3-A review, item 2) */
	dl = a_len(apps[it - 1].dir);
	a_copy(dir, apps[it - 1].dir, dl, sizeof dir);
	apps_launch(dir, dl, "", 0, LBI_REASON_SCREEN);        /* apps_launch sets ldr_other_busy itself */
	menu_rescan();
	return 0;
}

static void run_menu(void)
{
	u32 now, spin, armed = 0, last_state = upd.state, last_eq = ldr_esp_q()->state, last_dq = dq.state;
	struct ask_view av;
	int pressed = 0;

	menu_rescan();
	ldr_esp_menu_enter();                        /* L4-S return 1 (S-2): with the first poll — DSF1 (key held?) */
	for (;;) {
		now = REG32(FW_TICK_MS);
		lb_poll();
		lb_shutdown_if_empty();
		usb_service();
		/* L4-A: Wi-Fi link — before the actions that need NOR: while such an action waits (hold), the link takes nothing new, only
		 * finishes a reply already in progress (the reply to REBOOT or APP_START over Wi-Fi goes out before the restart or the start). L4-S return 1
		 * (L4 review S-3): the conditions are ldr_menu.c functions (they run on the PC as well, host/menu_host.c). */
		ldr_wifi_service(now, menu_nor_waiting(m_go, m_sel));
		/* L2-S rework 1 (review N-1): first the actions that need NOR (REBOOT, "Standard", start, "retry") — with
		 * the ESP module reply window closed (S-7), USB and Wi-Fi replies gone out; then the ESP module polls; while such an
		 * action waits, there are no polls (otherwise with a silent ESP module every unanswered poll would hold NOR for 3.025 s again). */
		if (menu_files_ready(now))
			files_tick();                        /* REBOOT from the PC (L4-A: and the Wi-Fi reply was accepted by the ESP module) */
		if (m_go >= 0 && (ldr_q_busy() || ldr_mode != LDR_MENU))
			m_go = -1;                           /* question on the screen: the menu does not work */
		switch (menu_nor_action(now, m_go)) {
		case MA_STD:
			al_std_request = 0;
			ldr_mode = LDR_FACTORY;
			ldr_other_busy = 0;                  /* factory mode: Cond-1 and M-2 refuse by themselves */
			win_invalidate(1, 0x14);             /* review N-6: as the path from the screen (r7j choose(), launcher.c:429) */
			return;
		case MA_PEND:
			apps_run_pending();                  /* returns only on a refusal */
			menu_rescan();
			continue;
		case MA_RETRY: {                         /* L4-B: the operator chose "retry" — the same load again */
			char kd[KH_DIR_MAX], kk[KH_KIND_MAX];
			u32 kdl, kkl;
			if (ldr_key_take_retry(kd, &kdl, kk, &kkl))
				apps_launch(kd, kdl, kk, kkl, LBI_REASON_SCREEN);   /* on a refusal with the key — the question again (ldr_key.c) */
			menu_rescan();
			continue;
		}
		case MA_GO: {
			u32 h = (u32)m_go;

			m_go = -1;
			if (menu_start(h)) {
				ldr_mode = LDR_FACTORY;
				win_invalidate(1, 0x14);
				return;
			}
			break;
		}
		}
		if (menu_polls(now, m_go, m_sel))        /* L2-A poll once per 1 s (DSF1 — S-2), lock 0x6C — when nothing waits */
			menu_build();
		switch (apps_menu_need(m_scans, now, ldr_q_busy())) {
		case 2:
			menu_rescan();
			break;
		case 1:
			m_sel = -1;
			menu_build();
			break;
		}
		if (m_sel >= 0 && now - m_sel_t > SEL_MS)
			m_sel = -1;
		touch_poll();
		{
			u8 ev = REG8(FW_TOUCH_EVENT), down = REG8(FW_TOUCH_DOWN);
			u32 px = REG16(FW_TOUCH_PRESS_X), py = REG16(FW_TOUCH_PRESS_X + 2);
			u32 cx = REG16(FW_TOUCH_CUR_X), cy = REG16(FW_TOUCH_CUR_X + 2);
			int confirmed = ldr_q_tick(now, down, cx, cy);     /* L2: all questions, shared tick */

			if (ldr_q_busy() || confirmed) {
				armed = 0;                       /* while a question is on the screen, the menu does not work */
				pressed = 0;
			} else {
				if (ev == 1)                     /* a tap started outside the question */
					armed = 1;
				if (ev == 2) {
					int h = armed ? menu_hit(px, py) : -1;
					armed = 0;
					REG8(FW_TOUCH_EVENT) = 0;
					REG8(FW_TOUCH_PENDING) = 0;
					if (h == -4)
						ldr_key_off_tap();       /* L4-S return 1 (S-2): "power off" — the decision of the person at the device */
					else if (h == -2 && m_top)
						m_top--;
					else if (h == -3 && m_top + M_ROWS < m_n)
						m_top++;
					else if (h >= 0 && h == m_sel && now - m_sel_t <= SEL_MS &&
					         !menu_tap_now(now)) {
						m_sel = -1;
						m_go = h;                /* the ESP module window is still open: start — as soon as it closes (N-1); L4-A: or
						                            a PC reply over Wi-Fi is still going out — it first (there is no link in factory mode) */
					} else if (h >= 0 && h == m_sel && now - m_sel_t <= SEL_MS) {
						m_sel = -1;
						if (menu_start((u32)h)) {
							ldr_mode = LDR_FACTORY;
							win_invalidate(1, 0x14);     /* the firmware redraws all its windows over the menu */
							return;
						}
					} else if (h >= 0) {
						m_sel = h;
						m_sel_t = now;
					}
				}
			}
			REG8(FW_TOUCH_EVENT) = 0;            /* the touch is ours: the firmware UI must not see it */
			REG8(FW_TOUCH_PENDING) = 0;          /* what ui_render_and_present does at the end of a frame */
		}
		if (upd.state != last_state) {
			last_state = upd.state;
			if (!upd_busy())
				upd_note();
		}
		if (ldr_esp_q()->state != last_eq) {         /* L2: outcome of the ESP module question */
			last_eq = ldr_esp_q()->state;
			if (!espq_busy() && last_eq != EQ_NONE)
				msg_bad = (u32)espq_note(msg, sizeof msg);
		}
		if (dq.state != last_dq) {                   /* L2: outcome of the deletion question */
			last_dq = dq.state;
			if (!delq_busy() && dq.state != DQ_NONE) {
				msg_bad = (u32)delq_note(msg, sizeof msg);
				menu_rescan();                   /* there may be fewer folders now */
			}
		}
		if (upd_busy())
			draw_question(now);
		else if (ldr_q_view(&av, ldr_batt_level_cached(), now))
			draw_ask(&av);
		else
			draw_menu(pressed);
		gfx_present();
		for (spin = 0; REG32(FW_TICK_MS) - now < 16 && spin < PAUSE_MAX_SPINS; spin++)
			;                                        /* ~16 ms per menu frame; bounded if the tick stops */
	}
}

/* ---- protocol ---- */
static void put_bytes(uint8_t *p, const char *s, uint32_t n)
{
	uint32_t i;
	for (i = 0; i < n; i++)
		p[i] = *s ? (uint8_t)*s++ : 0;
}

int proto_cmd(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	uint8_t *o = r->out;
	uint32_t i, addr, len, now = REG32(FW_TICK_MS);
	int st;

	ldr_pc_seen();
	if ((st = apps_wait_gate(cmd, r)) != OK)    /* L4.1: waiting for the ESP module after power-on — "busy, ESP module is starting" */
		return st;
	if (cmd >= C_ESP_FIRST && cmd <= C_ESP_LAST_USED)   /* L2-A: own admission (factory mode — detail 1); L4-B: */
		return proto_esp_cmd(cmd, p, n, r, now);    /* also 0x053A ESP_KEY_RELEASE; 0x053B…0x053F — ldr_gate (M-2), then E_UNKNOWN_CMD */
	st = ldr_gate(cmd, r);                       /* M-2 and "busy" — for every command, first */
	if (st == OK)
		st = apps_busy_gate(cmd, r);             /* L3: start accepted — writes and APP_START are "busy" */
	if (st != OK)
		return st;
	switch (cmd) {
	case C_GET_INFO:
		for (i = 0; i < 64; i++)
			o[i] = 0;
		o[0] = PROTO_MAJOR; o[1] = PROTO_MINOR; put16(o + 2, MAX_REQ); p32(o + 4, MAX_RESP);
		p32(o + 8, CAPS_MEM_READ | CAPS_FILES | CAPS_LAUNCHER | CAPS_LOADER_UPDATE | CAPS_ESP | CAPS_APP_DELETE |
		           CAPS_KEY_RELEASE);               /* L4-B: bit 21 */
		p32(o + 12, LDR_VERSION); put_bytes(o + 16, PLUGIN_BUILD, 16);
		p32(o + 32, 0x20250619u); p32(o + 36, fw_check);
		put16(o + 40, FB_W); put16(o + 42, FB_H); put16(o + 44, FB_STRIDE); o[46] = 1; o[47] = 2;
		p32(o + 48, (u32)__load_start); p32(o + 52, (u32)__bss_end - (u32)__load_start);
		r->out_len = 64;
		return OK;
	case C_GET_STATUS:
		al_key_sync();                           /* L4-B */
		r->text = ldr_mode == LDR_FACTORY ? "loader: Standard (factory) mode; reading and REBOOT only"
		        : al_esp_starting ? "loader: ESP module is starting; FPGA design load waits (up to 30 s after power-on)"
		        : upd_busy() ? "loader: update question on the screen (LOADER_UPDATE_STAT)"
		        : espq_busy() ? "loader: module update question on the screen (ESP_FW_STAT)"
		        : delq_busy() ? "loader: delete question on the screen (APP_DELETE_STAT)"
		        : keyq_busy() ? "loader: KEY HELD question on the screen (RETRY / POWER OFF)"
		        : ldr_key_status_text() ? ldr_key_status_text()       /* L4-S return 1 (S-2): source unknown */
		        : al_pend.on ? "loader: app start in progress"
		        : al_msg[0] ? al_msg
		                     : "loader menu is up: APP_LIST / APP_START / LOADER_UPDATE";
		/* L4-B: start refusal code — in detail (13 — key held while there is no decision; otherwise AL_* of the shown refusal) */
		r->detail = ldr_key_held() ? AL_KEY_HELD : al_esp_starting ? AL_BUSY : r->text == al_msg ? (u16)apps_status_detail() : 0;
		return E_STATE;
	case C_APP_LIST:                                 /* layout — ldr_apps.c apps_list */
	case C_APP_START:                                /* "<folder>\0[<FPGA design kind>\0]"; "" — factory mode */
		return apps_cmd(cmd, p, n, r);
	case C_BATTERY:
		o[0] = REG8(FW_BATT_LEVEL);
		o[1] = lb_seq && now - lb_t_done < LB_FRESH_MS;
		put16(o + 2, (u16)lb_mv);
		p32(o + 4, lb_seq);
		r->out_len = 8;
		return OK;
	case C_MEM_READ:                                 /* as r7j (launcher.c:515-525) */
		if (n < 8)
			return E_BAD_LEN;
		addr = g32(p);
		len = g32(p + 4);
		if (len > MAX_RESP || addr < 0x40000000u || addr >= 0x44000000u || len > 0x44000000u - addr ||
		    !ldr_memread_usb_ok(addr, len))          /* the exchange buffers of both channels are not given out (L2-A, L4-A;
		                                                L4-S return 1, S-1: the full list — ldr_wifi_dev.c mr_deny); over
		                                                Wi-Fi — even narrower (ldr_wifi.c wl_admit) */
			return E_RANGE;
		for (i = 0; i < len; i++)
			o[i] = ((const volatile uint8_t *)addr)[i];
		r->out_len = len;
		return OK;
	case C_LOADER_UPDATE:
	case C_LOADER_UPDATE_STAT:
		return upd_cmd(cmd, ldr_cur_ch, r, now);    /* L4-A: the request channel — in STAT [2] and on the screen */
	case C_APP_DELETE:                               /* L2 */
	case C_APP_DELETE_STAT:
		return delq_cmd(cmd, p, n, ldr_cur_ch, r, now);
	}
	st = files_cmd(cmd, p, n, r);
	apps_note_cmd(cmd, st, now);
	return st;
}

static void poll_loader(void)
{
	if (ldr_mode == LDR_MENU) {
		run_menu();
		return;
	}
	usb_service();                                   /* Standard: the link works — only read and REBOOT (M-2) */
	files_tick();
}

__attribute__((section(".text.plugin_init"), used))
poll_fn plugin_init(void)
{
	volatile u32 *p;

	for (p = __bss_start; p < __bss_end; p++)        /* stage 0 loads only .text+.data */
		*p = 0;
	if (fw_sigs_check(&fw_check))
		return 0;                                /* not the firmware we were built for: stay as usual */
	upd_self = &ldr_self_desc;
	set_usb_strings();
	usb_attach();
	return poll_loader;
}
