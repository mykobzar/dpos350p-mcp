/* Adapter: mcpscope loader logic (stage L1) on the L0-B disk model.
 *
 * mcpscope/tools/l0/l0fs.c (the L0-B model, unchanged) does #include "files.c" — the loader source as is. When building
 * with -I mcpscope/loader/host first, this file gets in here, and it includes the real sources of the new loader:
 * ldr_files.c (files, command admission, image check, replacement) and ldr_upd.c (update state machine, LOADER_UPDATE[_STAT],
 * command admission M-2). The whole environment (ff_* → FatFs, REG32, FW_TICK_MS = l0_tick, out_frame, usb_mode, crc32_table)
 * is set by l0fs.c — the same way as for the r7j files.c. The model's l0_* functions work as before (l0_files_cmd → files_cmd of the new
 * loader); below the l1_* functions are added — the interface for the L1-A tests and for task L1-V.
 * There is nothing here that would change the loader logic: only inputs (time, battery, touch, mode) and outputs. */
#include <stdio.h>
#include "ldr.h"

static u32 l1_batt = 7;                    /* battery level "as measured by the loader" in the model; LDR_BATT_UNKNOWN — not measured */
static u32 ldr_batt_level(void) { return l1_batt; }

/* Free space (review N-4): like f_getfree of the stock firmware — the model's FatFs; l1_free_limit — cut "free" for a check. */
static u32 l1_free_limit = 0xffffffffu;
static int ldr_disk_free(u32 *free_cl, u32 *cl_bytes)
{
	DWORD n = 0;
	FATFS *pfs = 0;

	if (f_getfree("", &n, &pfs) != FR_OK || !pfs)
		return -1;
	*free_cl = n < l1_free_limit ? n : l1_free_limit;
	*cl_bytes = (u32)pfs->csize * 512u;
	return 0;
}
void l1_set_free_limit(u32 clusters) { l1_free_limit = clusters; }
int l1_disk_free(u32 *out) { return ldr_disk_free(out, out + 1); }

#define FATFS_DIR_SCLUST offsetof(DIR, obj.sclust)   /* model: FatFs R0.13c (on the device — 8, ldr_files.c) */
#include "ldr_files.c"
#include "ldr_ask.c"                       /* L2-B: shared question mechanism */
#include "ldr_upd.c"
#include "ldr_esp.h"                       /* L2: channel and question interface (L2-S merge) */
#include "ldr_text.h"                      /* screen texts and the question panel */
#include "ldr_espq.c"                      /* L2-B: ESP module firmware question — screen part */
#include "ldr_appdel.c"                    /* L2-B: APP_DELETE (guarded delete) */
#include "ldr_key.c"                       /* L4-B: key pressed after a boot failure (loader spec, key after failed boot) */
#include "ldr_q.c"
#include "ldr_esp.c"                       /* L2-A: channel to the ESP module and ESP_* commands — the real one */
#include "esp_port.c"                      /* L2-S: port and environment of the channel to the ESP module model (esp_stubmod.c or esp_mod.c) */
#include "ldr_text.c"

/* ---- finger -> key, as loader.c does it: the real hit test on the state shown after the previous tick ----
 * Tests may give the logical points K_OK ("hold" key, right) and K_NO (safe key, left): their centre is looked up on the real layout,
 * because the panel of every question has its own height. Not found (no question on the screen) - the finger is outside. */
#define HK_OK 0xFF01u
#define HK_NO 0xFF02u
static ldr_ui_state hq_s;

static void hq_state(u32 now)              /* what the menu shows now, without tiles */
{
	memset(&hq_s, 0, sizeof hq_s);
	hq_s.version = "3.1.0";              /* = src/loader.c LDR_VERSION (the header of the pictures made here) */
	hq_s.bat = (u8)(l1_batt <= 10 ? l1_batt * 10u : 0);
	if (!ldr_q_ui(&hq_s, now))
		ldr_note_ui(&hq_s);
}

/* The rectangle of the key kind on the shown state: out x0, y0, x1, y1 (exclusive). -> 0 - there is no such key. */
int hq_key_box(u32 now, u32 kind, u32 *out)
{
	int x, y, n = 0;

	hq_state(now);
	for (y = 0; y < 600; y += 2)
		for (x = 0; x < 1022; x += 2)
			if (ldr_ui_hit(&hq_s, x, y).kind == kind) {
				if (!n++) {
					out[0] = (u32)x;
					out[1] = (u32)y;
				}
				out[2] = (u32)x + 2;
				out[3] = (u32)y + 2;
			}
	return n;
}

u32 hq_hit(u32 now, u32 x, u32 y)          /* LDR_UI_* under the point */
{
	hq_state(now);
	if (x == HK_OK || x == HK_NO) {
		u32 want = x == HK_OK ? LDR_UI_RIGHT : LDR_UI_LEFT;

		x = want == LDR_UI_RIGHT ? 700 : 340;  /* a column inside the key; the panel is centred, its keys are at the bottom */
		for (y = 0; y < 600; y += 8)
			if (ldr_ui_hit(&hq_s, (int)x, (int)y).kind == want)
				return want;
		return LDR_UI_NONE;
	}
	return ldr_ui_hit(&hq_s, (int)x, (int)y).kind;
}

static u32 hq_rescans;
static int host_q_tick(u32 now, u32 down, u32 x, u32 y)
{
	int c;

	ldr_q_key(down ? hq_hit(now, x, y) : LDR_UI_NONE);
	c = ldr_q_tick(now, down, x, y);
	hq_rescans += (u32)ldr_note_poll();
	return c;
}
#define ldr_q_tick(now, down, x, y) host_q_tick(now, down, x, y)    /* every model tick below and in the files that include this one */

static void crc_init(void);                /* l0fs.c, after this file */

static void l1_crc(void)
{
	if (!crc32_table[1])
		crc_init();
}

/* ---- inputs ---- */
void l1_reset(void)                        /* the loader has just started: menu, no request */
{
	u32 i;
	u8 *b = (u8 *)&upd;

	for (i = 0; i < sizeof upd; i++)
		b[i] = 0;
	ep_reset_loader();                         /* L2: loader reboot — the channel memory and the memory of refusals are lost */
	memset(&dq, 0, sizeof dq);
	memset(&lt, 0, sizeof lt);
	memset(&kh, 0, sizeof kh);                 /* L4-B: the "key pressed" record — in loader memory (the ESP module keeps holding the key) */
	ask_last_down = 0;                         /* the ESP module is not reset by a loader reboot: l2b_esp_reset / mod_reset */
	ldr_mode = LDR_MENU;
	ldr_other_busy = 0;
	upd_self = 0;
	reboot_pending = 0;
	l1_free_limit = 0xffffffffu;
}
void l1_set_batt(u32 level) { l1_batt = level; }
void l1_set_mode(u32 mode) { ldr_mode = mode; }
u32 l1_get_mode(void) { return ldr_mode; }
void l1_set_now(u32 ms) { l0_tick = ms; }
void l1_set_other_busy(u32 v) { ldr_other_busy = v; }

static struct ldr_desc l1_self;
void l1_set_self(u32 version, const char *build)    /* descriptor of the "running loader" for STAT */
{
	u32 i;
	u8 *b = (u8 *)l1_self.build;

	l1_self.magic = LDR_DESC_MAGIC;
	l1_self.size = LDR_DESC_WORDS * 4;
	l1_self.version = version;
	for (i = 0; i < 16; i++)
		b[i] = (u8)(build && *build ? *build++ : 0);
	upd_self = &l1_self;
}

/* One command the way the loader executes it on the device (loader.c proto_cmd): first ldr_gate (M-2, "busy"), then
 * LOADER_UPDATE[_STAT] and APP_START, then files_cmd. Commands that only read device memory (GET_INFO, GET_STATUS,
 * APP_LIST, BATTERY, MEM_READ) answer OK without data in the model. APP_START 0 switches to factory mode immediately
 * (on the device — after the reply is sent). → protocol status. */
int l1_cmd(uint16_t cmd, const uint8_t *p, uint32_t n, uint8_t **out, uint32_t *out_len, const char **text,
           uint32_t *detail)
{
	static u8 o[MAX_RESP];
	struct cmd_result r = { o, 0, 0, 0 };
	int st;

	l1_crc();
	*out = o;
	if (cmd >= C_ESP_FIRST && cmd <= C_ESP_LAST_USED) {   /* L2: like loader.c proto_cmd — before ldr_gate, own admission per the loader spec */
		ep_sync();
		st = proto_esp_cmd(cmd, p, n, &r, l0_tick);
		ep_c7(6);
		*out_len = r.out_len;
		*text = r.text;
		*detail = r.detail;
		return st;
	}
	st = ldr_gate(cmd, &r);
	if (st == OK) {
		switch (cmd) {
		case C_LOADER_UPDATE:
		case C_LOADER_UPDATE_STAT:
			st = upd_cmd(cmd, ldr_cur_ch, &r, l0_tick);     /* L4-A: the command's channel, like loader.c proto_cmd */
			break;
		case C_APP_DELETE:                 /* L2-B: like loader.c proto_cmd */
		case C_APP_DELETE_STAT:
			st = delq_cmd(cmd, p, n, ldr_cur_ch, &r, l0_tick);
			break;
		case C_APP_START_:
			if (n < 1)
				st = E_BAD_LEN;
			else if (p[0] != 0) {
				r.text = "no such item";
				st = E_BAD_ARG;
			} else
				ldr_mode = LDR_FACTORY;
			break;
		case C_GET_INFO_: case C_GET_STATUS_: case C_APP_LIST_: case C_BATTERY_: case C_MEM_READ_:
			break;
		default:
			st = files_cmd(cmd, p, n, &r);
		}
	}
	*out_len = r.out_len;
	*text = r.text;
	*detail = r.detail;
	return st;
}

/* Menu tick: finger on the screen (down), where (x, y), time now. → 1 — just confirmed (the replacement — on the next tick). */
int l1_tick(u32 now, u32 down, u32 x, u32 y)
{
	int c;

	l1_crc();
	l0_tick = now;
	ep_sync();
	c = ldr_q_tick(now, down, x, y);           /* L2-B: tick of all questions (on the device — loader.c run_menu) */
	ep_c7(7);
	return c;
}

int l1_busy(void) { return upd_busy(); }
u32 l1_hold_ms(u32 now) { return upd.state == UPD_WAIT && upd.q.holding ? now - upd.q.hold_t : 0; }
u32 l1_phase(void) { return upd.q.phase; }

/* ---- loader replacement functions — for the disk model with journal (L1-V) ---- */
int l1_img_check(const char *path, u32 *out)          /* → IMG_*; out[0..7] = len, crc, size, sum, entry, has_desc, version */
{
	struct img_info ii;
	int r;

	l1_crc();
	r = img_check_file(path, &ii);
	out[0] = ii.len; out[1] = ii.crc; out[2] = ii.size; out[3] = ii.sum; out[4] = ii.entry; out[5] = ii.has_desc;
	out[6] = ii.version;
	return r;
}

/* Steps 6–7 on their own: shown — what was checked at step 4 (img_check_file of the temporary file). → 0 / −1, *flags = UF_*. */
int l1_replace(u32 *flags)
{
	struct img_info shown;
	u32 old_len = 0, old_crc = 0;
	int old_known;

	l1_crc();
	if (img_check_file(LDR_NEW, &shown) != IMG_OK)
		return -2;
	old_known = !file_len_crc(LDR_FILE, &old_len, &old_crc);
	return upd_fs_replace(&shown, old_known, old_len, old_crc, flags);
}

/* ---- stage L3: path admission and deletion (per the app folder spec) ---- */
/* The admission function on its own: op — PO_WRITE 1 / PO_MKDIR 2 / PO_DELETE 3 / PO_RMTREE 4, ch — CH_USB 0 / CH_WIFI 1.
 * Tests call it on every path and channel; the path — as the loader receives it (length n without NUL). */
int l3_path_ok(int op, const char *s, uint32_t n, int ch) { return path_ok(op, s, (int)n, ch); }
int l3_rename_ok(const char *a, uint32_t al, const char *b, uint32_t bl, int ch) { return rename_ok(a, (int)al, b, (int)bl, ch); }
int l3_child_name_ok(const char *nm, uint32_t len) { return child_name_ok(nm, len); }

/* ---- stage L2, task L2-B: questions (ESP module firmware, app delete), CAL/ guard ---- */
int l2b_guard(const char *s, uint32_t n, int tree) { return guard_target(s, (int)n, tree); }
int l2b_cal_rename_ok(const char *a, uint32_t al, const char *b, uint32_t bl) { return cal_rename_ok(a, (int)al, b, (int)bl); }
int l2b_q_busy(void) { return ldr_q_busy(); }
u32 l2b_eq_state(void) { return ldr_esp_q()->state; }
u32 l2b_dq_state(void) { return dq.state; }
/* Polling in the menu (per the loader spec) — the real ldr_esp_poll. The test calls polling right away (the 1 s period and speed-up/slow-down are checked by the
 * L2-A tests, test_esp.py): the mark of the previous poll is reset, the window of the previous exchange is considered closed. → 1 — DSU1 was there. */
int l2b_poll(u32 now)
{
	l1_crc();
	l0_tick = now;
	ep_sync();
	es.poll_on = 0;
	es.open = 0;
	ldr_esp_poll(l0_tick);
	ep_c7(8);
	return es.poll_fails == 0;
}
/* FW block — the ESP_FW_STAT reply of the real channel (ESP module state — via frame 10 op 0). If the admission per the loader spec does not allow it
 * (factory mode, busy — so in the "condition after confirmation" tests), — the same block from the question record without DSU1. */
u32 l2b_fw_block(u32 now, u8 *o)
{
	static u8 b[MAX_RESP];
	struct cmd_result r = { b, 0, 0, 0 };
	int st;

	l1_crc();
	l0_tick = now;
	ep_sync();
	st = proto_esp_cmd(C_ESP_FW_STAT, 0, 0, &r, l0_tick);
	ep_c7(9);
	if (st != OK) {
		es.have_dsu = 0;
		r.out_len = 0;
		es_fw_block(&r, l0_tick);
	}
	if (r.out_len != ESP_FW_LEN)
		return 0;
	memcpy(o, b, ESP_FW_LEN);
	return ESP_FW_LEN;
}
/* The screen as text, one "field=value" a line, only what is set: q (ldr_q_ui), msg, kind, held, heldkey, title, body, line, row0, row1,
 * warn, warnkind, left, right, secs, dead, hold, work (a panel without keys). */
static char *hq_put(char *d, char *e, const char *k, const char *v)
{
	return v ? d + snprintf(d, (size_t)(e - d), "%s=%s\n", k, v) : d;
}
static char *hq_num(char *d, char *e, const char *k, u32 v) { return d + snprintf(d, (size_t)(e - d), "%s=%u\n", k, v); }
int hq_screen(u32 now, char *out, u32 cap)
{
	char *d = out, *e = out + cap, b[160];
	const ldr_ui_ask *q = &hq_s.ask;
	int i;

	hq_state(now);
	*d = 0;
	d = hq_num(d, e, "q", (u32)ldr_q_busy());
	d = hq_put(d, e, "msg", hq_s.msg);
	if (hq_s.msg)
		d = hq_num(d, e, "kind", hq_s.msg_kind);
	d = hq_put(d, e, "held", hq_s.held_msg);
	d = hq_put(d, e, "heldkey", hq_s.held_key);
	if (hq_s.panel != LDR_UI_PANEL_ASK)
		return (int)(d - out);
	d = hq_put(d, e, "title", q->title);
	d = hq_put(d, e, "body", q->body);
	d = hq_put(d, e, "line", q->line);
	for (i = 0; i < 2; i++)
		if (q->label[i]) {
			snprintf(b, sizeof b, "%s: %s", q->label[i], q->value[i]);
			d = hq_put(d, e, i ? "row1" : "row0", b);
		}
	d = hq_put(d, e, "warn", q->warn);
	if (q->warn)
		d = hq_num(d, e, "warnkind", q->warn_kind);
	d = hq_put(d, e, "left", q->left);
	d = hq_put(d, e, "right", q->right);
	if (q->has_secs)
		d = hq_num(d, e, "secs", q->secs);
	d = hq_num(d, e, "dead", q->dead);
	d = hq_num(d, e, "hold", q->held);
	return (int)(d - out);
}
const void *ui_unit_frame(void);
const void *hq_draw(u32 now)               /* the picture of that state (host/ui_unit.c) */
{
	hq_state(now);
	ldr_ui_invalidate();
	ldr_ui_draw(&hq_s);
	return ui_unit_frame();
}
/* A question tick as if loader.c had forgotten ldr_q_key (key = 0), or with the hold key given in this tick only (key = 1). */
int hq_raw_tick(u32 now, u32 down, u32 key)
{
	l0_tick = now;
	if (key)
		ldr_q_key(LDR_UI_RIGHT);
	return (ldr_q_tick)(now, down, 700, 400);
}
u32 hq_rescan_count(void) { return hq_rescans; }
/* The message of a place of a start refusal (ldr_text.h LN_*), as loader.c / ldr_apps.c set it. */
void hq_note(u32 place, const char *name, const char *design, u32 a, u32 b)
{
	ldr_note_start(name, (u32)strlen(name));
	ldr_note_design(design);
	if (place == LN_BATT_LOW)
		ldr_note_batt(a, b);
	else if (place == LN_FPGA_FAILED)
		ldr_note_fpga(a);
	else
		ldr_note(place);
}
u32 hq_places(void) { return LQ_COUNT; }
void hq_note_close(void) { ldr_note_close(); }
void hq_lowbatt_key(u32 on) { ldr_lowbatt_key(on); }
/* The tile of an item: text "reason\nsentence\nkind", "" - it can start. */
void hq_blocked(u32 state, u32 flags, u32 n_designs, u32 st, const char *name, const char *dir, u32 esp_absent, u32 batt, char *out, u32 cap)
{
	static struct app_info a;
	struct ldr_blocked b;

	memset(&a, 0, sizeof a);
	a.state = (u8)state;
	a.flags = (u8)flags;
	a.n_designs = (u8)n_designs;
	a.dflt = n_designs ? 0 : 0xFF;
	a.d[0].st = (u8)st;
	snprintf(a.name, sizeof a.name, "%s", name);
	snprintf(a.dir, sizeof a.dir, "%s", dir);
	out[0] = 0;
	if (ldr_blocked_ui(&a, esp_absent, batt, &b))
		snprintf(out, cap, "%s\n%s\n%u", b.reason, b.text, b.kind);
}
/* L2-S: channel and port state for end-to-end tests (test_l2int.py). */
enum { EP_C7 = 0, EP_C7_WHERE, EP_WIPES, EP_TX, EP_APPLY, EP_OPEN, EP_EQ_STATE, EP_EQ_FLAGS, EP_EQ_REASON, EP_DECL, EP_NOW,
       EP_LAST_FREE, EP_RST };
int64_t ep_get(int what)
{
	switch (what) {
	case EP_C7: return ep.c7;
	case EP_C7_WHERE: return ep.c7_where;
	case EP_WIPES: return ep.wipes;
	case EP_TX: return ep.tx_frames;
	case EP_APPLY: return ep.apply_frames;
	case EP_OPEN: return es.open;
	case EP_EQ_STATE: return eq.state;
	case EP_EQ_FLAGS: return eq.flags;
	case EP_EQ_REASON: return eq.reason;
	case EP_DECL: return es.decl_n;
	case EP_NOW: return l0_tick;
	case EP_LAST_FREE: return ep.last_free;
	case EP_RST: return ep.rst_frames;
	}
	return -1;
}
/* Menu ticks, like loader.c run_menu: ESP module polling (ldr_esp_poll) and the question tick every 16 ms, finger lifted. */
void ep_menu(u32 ms)
{
	u32 t0 = l0_tick;

	l1_crc();
	while (l0_tick - t0 < ms) {
		u32 now;

		l0_tick += 16;
		ep_sync();
		now = l0_tick;                         /* like loader.c run_menu: now — once at the start of the tick */
		if (ldr_esp_nor_free(now))             /* actions that need NOR — before polling (rework 1, N-1) */
			ep_c7(10);
		if (!ep.want_nor)
			ldr_esp_poll(now);
		ldr_q_tick(now, 0, 0, 0);
	}
}
int ep_nor_free(void) { int f = ldr_esp_nor_free(l0_tick); if (f) ep_c7(11); return f; }
/* One menu tick with a finger, like loader.c run_menu: ESP module polling, then the question tick. now — not earlier than the current l0_tick. */
int ep_tick(u32 now, u32 down, u32 x, u32 y)
{
	int c;

	l1_crc();
	if ((int32_t)(now - l0_tick) > 0)
		l0_tick = now;
	ep_sync();
	now = l0_tick;                             /* like loader.c run_menu: now is taken once at the start of the tick */
	ep.last_free = (u32)ldr_esp_nor_free(now); /* here loader.c calls files_tick (REBOOT), "Standard", launch (rework 1, N-1) */
	if (ep.last_free)
		ep_c7(12);
	if (!ep.want_nor)                          /* loader.c: while REBOOT, "Standard", launch or a selected item wait — no polling */
		ldr_esp_poll(now);
	c = ldr_q_tick(now, down, x, y);
	if (ldr_esp_nor_free(now))
		ep_c7(13);
	return c;
}
void ep_want_nor(u32 on) { ep.want_nor = on; }

/* ---- L4-B: key pressed after a boot failure (loader spec, key after failed boot; ldr_key.c) ---- */
/* out: on, origin, q, off_res, stock. */
void l4b_key(u32 *out)
{
	out[0] = kh.on; out[1] = kh.origin; out[2] = kh.q; out[3] = kh.off_res; out[4] = kh.stock;
}
/* Menu line (ldr_key_line) or "". */
const char *l4b_key_line(void) { const char *s = ldr_key_line(); return s ? s : ""; }
int l4b_off_tap(void) { return ldr_key_off_tap(); }
const char *l4b_status_text(void) { const char *s = ldr_key_status_text(); return s ? s : ""; }
/* The "key pressed" record without a launch (as after a launch refusal; for channel tests without ldr_apps.c). */
void l4b_key_set(u32 origin, const char *dir, const char *kind, const char *why, u32 stock)
{
	ldr_note_start(dir, (u32)strlen(dir));     /* {name}, as a launch would leave it */
	ldr_key_held_set(origin, dir, (u32)strlen(dir), kind, (u32)strlen(kind), kind, why, stock, l0_tick);
}

/* Where the channel keeps bytes (ESP_NET_SET password, per the loader spec): bit 0 frame buffer, 1 es_reply, 2 es_dsu, 3 question record. */
static int ep_has(const u8 *b, u32 n, const u8 *pat, u32 m)
{
	u32 i;

	for (i = 0; m && i + m <= n; i++)
		if (!memcmp(b + i, pat, m))
			return 1;
	return 0;
}
u32 ep_scan(const u8 *pat, u32 m)
{
	return (u32)ep_has((const u8 *)ep_fbuf, sizeof ep_fbuf, pat, m) | (u32)ep_has((const u8 *)es_reply, sizeof es_reply, pat, m) << 1 |
	       (u32)ep_has(es_dsu, sizeof es_dsu, pat, m) << 2 | (u32)ep_has((const u8 *)&eq, sizeof eq, pat, m) << 3;
}

#ifdef LDR_WIFI_HOST                       /* L4-A: Wi-Fi channel (src/ldr_wifi.c) — only in the model host/wifimodel.py */
#include "wifi_host.c"
#endif
