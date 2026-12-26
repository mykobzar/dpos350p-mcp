/* mcpscope loader /DPOSMCP.BIN, 3.0.0: screens in the FNIRSI style (ldr_ui.c, style kit src/fnui/), tiles by pages, one touch
 * starts, "i" panel with the description, progress on the tile (ldr_mdraw.c); texts and questions — ldr_text.c. Earlier:
 * 2.6.0: redesigned menu screen (ldr_mdraw.c): five rows with
 * type badges and captions, the name in the larger stock font, the description always on line 2, red problem lines (damaged, not fully
 * installed, FPGA design file, ESP module absent, battery), ESP module state in the header, no arrow buttons (the list moves with the
 * finger; chevrons, a thumb and "ITEMS a-b OF n" show that there is more); blocked rows do not start. Earlier:
 * 2.5.0: app folders of kind "stock-patch" — a variant of the factory firmware started from the menu
 * without installing it (ldr_stockpatch.c, ldr_stockpatch_dev.c; the stock-patch design). Earlier: stage L4.1 (2.4.0; change Ch-011; 2.4.1 — built-in "Standard" menu icon): before loading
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
#define LDR_VERSION 0x03010000u        /* 3.1.0 — ESP module without compiled-in passwords : ESP_NET_SET op 4, ESP_FACTORY_RESET with the question on the screen, direct read of the frame 11 reply; GET_INFO bit 22; string "mcpscope-ldr71"; 3.0.0 — new screens, one touch starts (LDR-3, Ч-043; string "mcpscope-ldr70"); 2.6.0 — menu redesign (Ch-menu-redesign; ldr_mdraw.c, ldr_badges.h; new string "mcpscope-ldr60"); 2.5.0 — stock-patch app folders (variants of the factory firmware started from RAM, NOR unchanged; Ch-stock-patch; ldr_stockpatch.c, ldr_stockpatch_dev.c; new string "mcpscope-ldr50"); 2.4.1 (major.minor in bytes 3, 2; patch in the low 16 bits, as t_ver and link.py print it) — icon of the built-in "Standard" menu entry (ldr_std_icon.h; same string); 2.4.0 — L4.1 (Ch-011: wait for the ESP module up to 30 s from power-on; to the FPGA — only own P-E exchange, stock firmware exchange functions are not called); 2.3.2 — L4-S return 2 (workaround no. 131 removed: es_dispatch as in 2.3.0; pincheck fix); 2.3.1 — L4-S return 1 (L4 review: S-1…S-3, M-1…M-5; same string); 2.3.0 — L4 (L4-S merge: Wi-Fi link, key-held handling); 2.2.0 — L2 (L2-S merge; 2.1.2 — L3-E: battery at the right edge; 2.1.1 — menu labels; 2.1.0 — L3; 2.0.0 — L1; r7j — 1.0.7) */
#define W4(a, b, c, d) ((u32)(a) | (u32)(b) << 8 | (u32)(c) << 16 | (u32)(d) << 24)
#define LDR_B0 W4('m', 'c', 'p', 's')
#define LDR_B1 W4('c', 'o', 'p', 'e')
#define LDR_B2 W4('-', 'l', 'd', 'r')
#define LDR_B3 W4('7', '1', 0, 0)
#define PLUGIN_BUILD "mcpscope-ldr71"  /* = descriptor string (GET_INFO +16); following L1/L3/L2 — the stage number (L4.1; L4-S — "ldr4"); return 1 —
                                          the same string, the third part of the number grows (as 2.1.1, 2.1.2 L3-E). 2.5.0 is a new stage
                                          (a new kind of app folder and a new start path, not a return), hence a new string "ldr50";
                                          2.6.0 (new menu screen, new menu behaviour) — a new stage too: "ldr60";
                                          3.1.0 (new PC commands and a new question) — "ldr71" */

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
#include "ldr_text.h"                            /* 3.0.0: screen texts and questions — interface */
#include "ldr_espq.c"                            /* L2: ESP module firmware question — screen part */
#include "ldr_appdel.c"                          /* L2: APP_DELETE and the deletion question */
#include "ldr_key.c"                             /* L4-B: key held after a load failure — the error goes to the one who started */
#include "ldr_q.c"                               /* L2: questions together (one on the screen, shared tick) */
#include "ldr_apps.c"
#include "ldr_apps_dev.c"
#include "ldr_stockpatch_dev.c"                 /* 2.5.0: stock-patch start — NOR read, state checks, restart routine */
#include "ldr_esp.c"                             /* L2: ESP module link and the ESP_* commands */
#include "ldr_esp_dev.c"
#include "ldr_text.c"                            /* 3.0.0: screen texts and questions — implementation */
#include "ldr_wifi.c"                            /* L4-A: communication link with the PC over Wi-Fi (ldr_wifi.h) */
#include "ldr_wifi_dev.c"
static int menu_usb_busy(void) { return out_frame != 0; }   /* ldr_menu.c: a USB reply is still going out (usblink.c) */
#include "ldr_menu.c"                            /* L4-S return 1 (S-3, M-1): gates of NOR actions and polls, empty battery */

typedef void (*poll_fn)(void);

#define touch_poll    ((void (*)(void))FW_TOUCH_POLL)
#define gfx_target_back ((void (*)(void))FW_GFX_TARGET_BACK)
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
static u32 ldr_batt_level_cached(void)    /* for the screen: the last measurement, without a new one */
{
	return REG8(FW_BATT_LEVEL);
}

#define MD_USB_CONNECTED() REG32(FW_USB_CONNECTED)
#define MD_NOW() REG32(FW_TICK_MS)
#define MD_PRESENT() gfx_present()
#include "ldr_mdraw.c"                           /* 3.0.0: the menu — list, pages, touch, state of the screen (also built for the PC) */

/* ---- power-off on an empty battery: decision — ldr_menu.c lb_decide, exchange — ldr_fpga.c ldr_power_off (L4.1) ---- */
static u32 lb_off_fail_t, lb_off_failed;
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
	ldr_lowbatt_key(d == LBD_KEY);               /* the line of the held key then says that the battery is empty */
	if (d != LBD_OFF)
		return;
	for (i = 0; i < sizeof ui; i++)
		((u8 *)&ui)[i] = 0;
	ldr_lowbatt_ui(&ui);
	ldr_ui_draw(&ui);
	gfx_present();
	for (t0 = REG32(FW_TICK_MS), i = 0; REG32(FW_TICK_MS) - t0 < 3000 && i < 400000000u; i++)
		;                                        /* bounded if the tick stops: power off anyway */
	ldr_power_off();
	lb_off_failed = 1;                           /* we get here only if the device did not go off */
	lb_off_fail_t = REG32(FW_TICK_MS);
	ldr_note(LN_LOWBATT_FAILED);
	menu_touch_lock();
}

/* ---- own-loop menu (launcher.c r7j:206-261). The screen, the list and the touch are in ldr_mdraw.c;
 * here — the menu loop (channels, battery, REBOOT, the finger). ---- */
#define PAUSE_MAX_SPINS 2000000u

static void run_menu(void)
{
	u32 now, spin;

	gfx_target_back();                           /* as every frame of 2.6.0 left it: the stock drawing target is the back buffer */
	menu_ui_enter();
	ldr_esp_menu_enter();                        /* L4-S return 1 (S-2): with the first poll — DSF1 (key held?) */
	for (;;) {
		now = REG32(FW_TICK_MS);
		lb_poll();
		lb_shutdown_if_empty();
		usb_service();
		/* L4-A: Wi-Fi link — before the actions that need NOR: while such an action waits (hold), the link takes nothing new, only
		 * finishes a reply already in progress (the reply to REBOOT or APP_START over Wi-Fi goes out before the restart or the start). L4-S return 1
		 * (L4 review S-3): the conditions are ldr_menu.c functions (they run on the PC as well, host/menu_host.c). */
		ldr_wifi_service(now, menu_nor_waiting(m_go));
		/* first the actions that need NOR (REBOOT here; "Standard", start, "retry" — menu_step) — with
		 * the ESP module reply window closed (S-7), USB and Wi-Fi replies gone out; then the ESP module polls; while such an
		 * action waits, there are no polls (otherwise with a silent ESP module every unanswered poll would hold NOR for 3.025 s again). */
		if (menu_files_ready(now))
			files_tick();                        /* REBOOT from the PC (L4-A: and the Wi-Fi reply was accepted by the ESP module) */
		switch (menu_step(now)) {                /* the action that waits, module polls, the list (ldr_mdraw.c) */
		case MS_FACTORY:
			win_invalidate(1, 0x14);             /* the firmware redraws all its windows over the menu */
			return;
		case MS_AGAIN:
			continue;
		}
		touch_poll();
		menu_ui_tick(now, REG8(FW_TOUCH_DOWN), REG16(FW_TOUCH_CUR_X), REG16(FW_TOUCH_CUR_X + 2));
		REG8(FW_TOUCH_EVENT) = 0;                /* the touch is ours: the firmware UI must not see it */
		REG8(FW_TOUCH_PENDING) = 0;              /* what ui_render_and_present does at the end of a frame */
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
	if ((st = apps_wait_gate(cmd, r)) != OK) {  /* L4.1: waiting for the ESP module after power-on — "busy, ESP module is starting" */
		ldr_esp_refused_early(cmd, p, n);        /* 3.1.0 (C-2): the password of ESP_NET_SET is wiped on this exit too */
		return st;
	}
	if (cmd >= C_ESP_FIRST && cmd <= C_ESP_LAST_USED)   /* L2-A: own admission (factory mode — detail 1); L4-B: */
		return proto_esp_cmd(cmd, p, n, r, now);    /* also 0x053A ESP_KEY_RELEASE; 0x053D…0x053F — ldr_gate (M-2), then E_UNKNOWN_CMD */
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
		           CAPS_KEY_RELEASE | CAPS_ESP_SETUP);   /* L4-B: bit 21; 3.1.0: bit 22 */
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
		        : rstq_busy() ? "loader: module reset question on the screen (ESP_FACTORY_RESET_STAT)"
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
