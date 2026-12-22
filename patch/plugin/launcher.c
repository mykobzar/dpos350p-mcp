/* Launcher /DPOSMCP.BIN, v3 (dpos350p/docs/23_launcher_plan.md L2–L3, L8). Loaded by stage 0 like any plugin (header v1, 0x43100000).
 * On the first frame it shows a start menu: "Standard" (the instrument as usual) and every .BIN file in /apps with a v2 header
 * (tools/mkplugin.py app). The menu stays until a choice — a tap (the list scrolls with a finger or the ^/v buttons) or the PC.
 * From the start the USB channel (usblink.c) answers the PC: APP_LIST / APP_START choose an app, files.c reads and writes files
 * on the disk and reboots — so new builds go onto the instrument without "USB connect". In "Standard" the channel keeps
 * working (files, REBOOT, APP_START); an app with its own USB code (MCP) takes the channel over when it starts.
 * While the menu is up the launcher runs its own short loop — USB, touch_poll, draw into the back buffer, gfx_present, ~16 ms
 * pause — like the firmware's own autoset does. Finger on the screen at power-on still skips everything (stage 0).
 * launcher8: loader C4 (loader_c4.c, dpos350p/docs/57_loader_c4.md) — an app with a descriptor gets its FPGA design from
 * /fpga (through the ESP), its calibration from /cal and the boot information block; a refusal is shown and the menu stays. */
#include "fw2.h"
#include "sigs.h"
#include "ring.h"
#define MAX_REQ  4096u
#define MAX_RESP (2u << 20)
#define PROTO_TX_ADDR 0x43400000u       /* free while the menu is up; an app started later uses its own buffers */
#define TX_DPB 1
#undef EP1_NEW_TX_FIFOSZ
#undef EP1_NEW_RX_FIFOADD
#define EP1_NEW_TX_FIFOSZ  0x16        /* 512 x 2 (double buffer) at 64..1087, as mcp9 */
#define EP1_NEW_RX_FIFOADD (1088 >> 3)
#define PLUGIN_BUILD "launcher8"
#define LAUNCHER_VERSION 0x01000007u   /* GET_INFO +12: 1.0.7 = r7j (as r7i + SEC-W-8 review 3: "stock design" only by its exact ID
                                          in 3 reads, anything else not known — one rule c4_fpga_kind for load and lock clearing; W-8);
                                          1.0.6 = r7i (as r7h + SEC-W-8 review 2: our ID with an unreadable signature →
                                          no LOAD; no app start while the 0x6C lock is pending; W-8);
                                          1.0.5 = r7h (as r7g + SEC-W-8: battery >= 5/10 before ARM, 0x6C only after
                                          a fresh signature read and cleared on every refusal, own text for ARM silence; W-8);
                                          1.0.4 = r7g (as r7f, C4: STATUS after a batch waits up to 3 s for the ESP, c4_dbg; W-8);
                                          1.0.3 = r7f (as r7e, files.c write_ok also refuses "~" (8.3 aliases) and bytes >= 0x80);
                                          1.0.2 = r7e (as r7d, write_ok refuses "//" and components ending in "." or " ");
                                          1.0.1 = r7d, takes /DPOSMCP.BIN.new + FILE_RENAME (files.c, 2026-11-15);
                                          1.0.0 = launcher8 r7…r7c (refuses /DPOSMCP.BIN, T-013) and earlier launchers */
#include "proto.c"
#include "usblink.c"
#include "files.c"
#include "../../fw/core/bootinfo_abi.h"

typedef void (*poll_fn)(void);
typedef poll_fn (*init_fn)(void);

#define f_open        ((int (*)(void *, const char *, u8))FW_F_OPEN)
#define f_read        ((int (*)(void *, void *, u32, u32 *))FW_F_READ)
#define f_close       ((int (*)(void *))FW_F_CLOSE)
#define f_opendir     ((int (*)(void *, const char *))FW_F_OPENDIR)
#define f_readdir     ((int (*)(void *, void *))FW_F_READDIR)
#define f_closedir    ((int (*)(void *))FW_F_CLOSEDIR)
#define touch_poll    ((void (*)(void))FW_TOUCH_POLL)
#define gfx_target_back ((void (*)(void))FW_GFX_TARGET_BACK)
#define gfx_set_color ((void (*)(u32))FW_GFX_SET_COLOR)
#define gfx_fill_rect ((void (*)(u32, u32, int, int))FW_GFX_FILL_RECT)
#define gfx_draw_text ((void (*)(s16, u16, const char *))FW_GFX_TEXT)
#define gfx_text_width ((int (*)(const char *))FW_GFX_TEXT_WIDTH)
#define gfx_present   ((void (*)(void))FW_GFX_PRESENT)
#define win_invalidate ((void (*)(u32, u32))FW_WIN_INVALIDATE)

#define APP_MAGIC     0x50434d44u        /* "DMCP" */
#define APP_VERSION   2
#define APP_LO        0x43800000u
#define APP_HI        0x43ff0000u
#define APP_FLAG_DEFAULT 2u              /* highlighted (chosen by an empty tap? no — only marks the item) */
#define MAX_ITEMS     33                 /* "Standard" + up to 32 apps */
#define NAME_LEN      32
#define PATH_LEN      48
#define C_APP_LIST    0x0510
#define C_APP_START   0x0511
#define CAPS_LAUNCHER (1u << 17)
#define CAPS_MEM_READ 1u
#define C_BATTERY     0x0514             /* → u8 level 0..10, u8 fresh (1 = measured by the launcher < 3 s ago), u16 mV, u32 seq */
#define FW_BATT_LEVEL 0x405455e0u        /* stock g_batt_level (12 §8): stock power_poll updates it only in its own frame */
#define LRADC_DATA0   0x01C2280Cu        /* enabled by the stock PowerInit before stage 0 runs */

/* The menu runs its own loop, so the stock power_poll (ui_render_and_present) does not run and g_batt_level freezes.
 * Same measurement as the stock power_poll / fw/core/lradc.c: ≥ 3 samples, 1 s average, mV = 2565.737 + 32.947·avg + 170,
 * level table of batt_level_calc 0x4004a2d0. The fresh level also goes to g_batt_level (MEM_READ readers, stock UI). */
static u32 lb_sum, lb_cnt, lb_t_avg, lb_t_smp, lb_mv, lb_seq, lb_t_done, lb_zero, lb_t_zero, lb_t_start, lb_charging;
#define FW_FPGA_POWER_OFF 0x4004a1b4u    /* fpga_power_off: FPGA cmd 3 = 1, then waits forever (what batt_low_shutdown calls) */
/* Power off on an empty battery — the core's rule (fw/apps/bare/main.c), not the stock "at once": level 0 in every 1-s average
 * for LB_HOLD_MS with at least LB_MIN_N of them, not in the first LB_GRACE_MS of the menu, and not while charging (the FPGA
 * charge flag, reg 0x02 bit 0 of the stock design, read by the stock fpga_read_charge_flag once a second). */
#define LB_HOLD_MS        60000u
#define LB_MIN_N          30u
#define LB_GRACE_MS       120000u
#define LB_FILES_MS       30000u         /* a file command less than this ago: the PC is installing — never power off then */
static int lb_charge_flag(void);         /* after loader_c4.c: 1/0 charge flag, -1 = this design has none known */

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
	/* FPGA reg 0x02 bit 0 → FW_CHARGE_FLAG (as the stock power_poll), only for a design known to have it there: stock or scope8
	 * with a signature (≥ 0xC2D7). Another design (scope9: a lone command byte would pair with the next) → "not charging". */
	lb_charging = lb_charge_flag() == 1;
	if (lv || lb_charging)
		lb_zero = 0;
	else if (!lb_zero++)
		lb_t_zero = now;
	lb_seq++;
	lb_sum = lb_cnt = 0;
	lb_t_avg = lb_t_done = now;
}

extern u32 __bss_start[], __bss_end[], __load_start[];

struct app_hdr {                         /* header v2: plugin_hdr + name */
	u32 magic, hdr_version, load_addr, size, entry, sum, fw_tag, flags;
	char name[NAME_LEN];
};

static struct { char name[NAME_LEN]; char path[PATH_LEN]; u32 flags; } item[MAX_ITEMS];
static u32 n_items, top;                 /* top = first visible item */
static u8 fil[4096] __attribute__((aligned(8)));     /* FatFs FIL (size not known exactly: generous) */
static u8 dir[256] __attribute__((aligned(8)));      /* DIR, 80 bytes */
static u8 finfo[512] __attribute__((aligned(8)));    /* FILINFO, 282 bytes */
static poll_fn app_poll;
static u32 start_request;                /* 0 none, else item index + 1 (APP_START from the PC) */
static u32 menu_frames;
u32 fw_check;
u32 launcher_status;                     /* 0 menu, 1 standard, 2 app running, 3 app refused, 4 load error */

static u32 str_len(const char *s) { u32 n = 0; while (s[n]) n++; return n; }

static void str_copy(char *d, const char *s, u32 max)
{
	u32 i;
	for (i = 0; i + 1 < max && s[i]; i++)
		d[i] = s[i];
	d[i] = 0;
}

static int ends_with_bin(const char *s)
{
	u32 n = str_len(s);
	return n > 4 && s[n - 4] == '.' && (s[n - 3] | 0x20) == 'b' && (s[n - 2] | 0x20) == 'i' && (s[n - 1] | 0x20) == 'n';
}

/* Read a v2 header of /apps/<file> and keep it in the menu if it looks right (the sum is checked when loading). */
static void consider(const char *fname)
{
	struct app_hdr h;
	u32 br = 0, k;
	char *path;

	if (n_items >= MAX_ITEMS || !ends_with_bin(fname) || str_len(fname) + 7 > PATH_LEN)
		return;
	path = item[n_items].path;
	str_copy(path, "/apps/", PATH_LEN);
	str_copy(path + 6, fname, PATH_LEN - 6);
	if (f_open(fil, path, FA_READ) != 0)
		return;
	k = f_read(fil, &h, sizeof h, &br);
	f_close(fil);
	if (k != 0 || br != sizeof h || h.magic != APP_MAGIC || h.hdr_version != APP_VERSION ||
	    h.load_addr < APP_LO || h.load_addr >= APP_HI || h.size == 0 || (h.size & 3) ||
	    h.load_addr + h.size > APP_HI || h.entry >= h.size || !h.name[0])
		return;
	h.name[NAME_LEN - 1] = 0;
	str_copy(item[n_items].name, h.name, NAME_LEN);
	item[n_items].flags = h.flags;
	n_items++;
}

static void scan_apps(void)
{
	str_copy(item[0].name, "Standard", NAME_LEN);
	item[0].path[0] = 0;
	n_items = 1;
	if (f_opendir(dir, "/apps") != 0)
		return;
	while (f_readdir(dir, finfo) == 0 && finfo[FILINFO_FNAME]) {
		if (!(finfo[FILINFO_FATTRIB] & 0x10))
			consider((const char *)finfo + FILINFO_FNAME);
	}
	f_closedir(dir);
}

/* ---- the menu ---- */
#define PANEL_X 211
#define PANEL_Y 52
#define PANEL_W 600
#define PANEL_H 540
#define BTN_X   241
#define BTN_W   480
#define BTN_H   56
#define BTN_Y0  112
#define BTN_STEP 68
#define ROWS    7                        /* visible items: 112 + 7 * 68 = 588 */
#define ARR_X   733                      /* scroll buttons */
#define ARR_W   64
#define ARR_UP_Y BTN_Y0
#define ARR_DN_Y (BTN_Y0 + (ROWS - 1) * BTN_STEP)
#define DRAG_MIN 14                      /* px before a touch counts as scrolling */
#define C_PANEL 0x181818
#define C_BTN   0x303848
#define C_MARK  0x1f4f8f                 /* app flagged "default" (now only highlighted) */
#define C_PRESS 0x506888
#define C_TEXT  0xffffff
#define C_DIM   0xa0a0a0
#define C_OFF   0x404040

static void c4_draw_msg(void);
static void c4_btn_poll(void);                   /* loader_c4.c: clears a pending 0x6C = 1 once the ESP answers */
static u32 c4_reason, c4_refused;                /* loader_c4.c */

static u32 max_top(void) { return n_items > ROWS ? n_items - ROWS : 0; }

static void draw_menu(int pressed)
{
	char line[64];
	u32 i, w;

	gfx_target_back();
	gfx_set_color(C_PANEL);
	gfx_fill_rect(PANEL_X, PANEL_Y, PANEL_W, PANEL_H);
	str_copy(line, REG32(FW_USB_CONNECTED) ? "Choose (PC connected)" : "Choose", sizeof line);
	gfx_set_color(C_DIM);
	gfx_draw_text(PANEL_X + 30, PANEL_Y + 22, line);
	for (i = 0; i < ROWS && top + i < n_items; i++) {
		u32 k = top + i, y = BTN_Y0 + i * BTN_STEP;
		gfx_set_color((int)k == pressed ? C_PRESS : item[k].flags & APP_FLAG_DEFAULT ? C_MARK : C_BTN);
		gfx_fill_rect(BTN_X, y, BTN_W, BTN_H);
		gfx_set_color(C_TEXT);
		w = (u32)gfx_text_width(item[k].name);
		gfx_draw_text((s16)(BTN_X + (w < BTN_W ? (BTN_W - w) / 2 : 8)), (u16)(y + BTN_H / 2 - 10), item[k].name);
	}
	if (n_items > ROWS) {                /* ^ and v, dimmed at the ends */
		gfx_set_color(top ? C_BTN : C_OFF);
		gfx_fill_rect(ARR_X, ARR_UP_Y, ARR_W, BTN_H);
		gfx_set_color(top < max_top() ? C_BTN : C_OFF);
		gfx_fill_rect(ARR_X, ARR_DN_Y, ARR_W, BTN_H);
		gfx_set_color(C_TEXT);
		gfx_draw_text(ARR_X + 26, ARR_UP_Y + BTN_H / 2 - 10, "^");
		gfx_draw_text(ARR_X + 27, ARR_DN_Y + BTN_H / 2 - 10, "v");
	}
	c4_draw_msg();
}

static int hit_item(u32 x, u32 y)
{
	u32 i;

	for (i = 0; i < ROWS && top + i < n_items; i++) {
		u32 row = BTN_Y0 + i * BTN_STEP;
		if (x > BTN_X && x < BTN_X + BTN_W && y > row && y < row + BTN_H)
			return (int)(top + i);
	}
	return -1;
}

static int in_box(u32 x, u32 y, u32 bx, u32 by) { return x > bx && x < bx + ARR_W && y > by && y < by + BTN_H; }

/* Own loop until a tap on an item or APP_START from the PC. Returns the chosen item. */
#define PAUSE_MAX_SPINS 2000000u

/* As the stock batt_low_shutdown (0x4004a3c0): level 0 → a message for 3 s → fpga_power_off. Only between commands (the menu
 * loop), so never in the middle of a file operation. */
static void lb_shutdown_if_empty(void)
{
	u32 t0, i, now = REG32(FW_TICK_MS);

	if (!lb_t_start)
		lb_t_start = now | 1;
	if (lb_zero < LB_MIN_N || now - lb_t_zero < LB_HOLD_MS || now - lb_t_start < LB_GRACE_MS || lb_charging)
		return;
	/* charging from a PC does not set the FPGA flag: a host on USB, or a file command within 30 s → keep on */
	if (REG32(FW_USB_CONNECTED) || (files_seen && now - files_last_ms < LB_FILES_MS))
		return;
	gfx_target_back();
	gfx_set_color(C_PANEL);
	gfx_fill_rect(PANEL_X, PANEL_Y, PANEL_W, PANEL_H);
	gfx_set_color(C_TEXT);
	gfx_draw_text(PANEL_X + 30, PANEL_Y + 22, "Low battery: power off");
	gfx_present();
	for (t0 = REG32(FW_TICK_MS), i = 0; REG32(FW_TICK_MS) - t0 < 3000 && i < 400000000u; i++)
		;                                        /* bounded if the tick stops: power off anyway */
	((void (*)(void))FW_FPGA_POWER_OFF)();
}

static u32 run_menu(void)
{
	u32 now, spin, top0 = 0;
	int dragging = 0, pressed = -1;

	for (;;) {
		now = REG32(FW_TICK_MS);
		menu_frames++;
		lb_poll();
		lb_shutdown_if_empty();
		c4_btn_poll();
		usb_service();
		files_tick();                                /* REBOOT from the PC */
		if (start_request && !out_frame) {
			c4_reason = BI_REASON_PC;
			return start_request - 1;
		}
		touch_poll();
		{
			u8 ev = REG8(FW_TOUCH_EVENT), down = REG8(FW_TOUCH_DOWN);
			u32 px = REG16(FW_TOUCH_PRESS_X), py = REG16(FW_TOUCH_PRESS_X + 2), cy = REG16(FW_TOUCH_CUR_X + 2);
			if (ev == 1) {                       /* press: remember where the list was */
				top0 = top;
				dragging = 0;
				pressed = hit_item(px, py);
			}
			if (down && pressed != -2) {         /* finger moving over the list: scroll by whole rows */
				int d = (int)cy - (int)py;
				if (d > DRAG_MIN || d < -DRAG_MIN) {
					int t = (int)top0 - d / BTN_STEP;
					dragging = 1;
					pressed = -1;
					top = t < 0 ? 0 : (u32)t > max_top() ? max_top() : (u32)t;
				}
			}
			if (ev == 2) {                       /* release: act on the press coordinates, like the firmware buttons */
				if (!dragging) {
					int hit = hit_item(px, py);
					if (hit >= 0) {
						c4_reason = BI_REASON_SCREEN;
						return (u32)hit;
					}
					if (n_items > ROWS && in_box(px, py, ARR_X, ARR_UP_Y) && top)
						top = top > ROWS - 1 ? top - (ROWS - 1) : 0;
					if (n_items > ROWS && in_box(px, py, ARR_X, ARR_DN_Y))
						top = top + ROWS - 1 > max_top() ? max_top() : top + ROWS - 1;
				}
				dragging = 0;
				pressed = -1;
			}
			REG8(FW_TOUCH_EVENT) = 0;                /* the touch is ours: the firmware UI must not see it */
			REG8(FW_TOUCH_PENDING) = 0;              /* what ui_render_and_present does at the end of a frame */
		}
		draw_menu(pressed);
		gfx_present();
		for (spin = 0; REG32(FW_TICK_MS) - now < 16 && spin < PAUSE_MAX_SPINS; spin++)
			;                                        /* ~16 ms per menu frame; bounded if the tick stops */
	}
}

#include "loader_c4.c"

/* Charge flag by design (lb_poll), as the core's fpga_id_read + fm_charge_flag: ID 0x01 = A5 A5 5A 5A + other half → stock
 * design, A5 A5 5A 5A A5 A5 5A 5A + signature 0x6C 'S' '8' XOR 0 → scope8 ≥ 0xC2D7: reg 0x02 bit 0 (the stock reader);
 * signature 'S' '9' → scope9: 16-bit address 0x0002 (two command bytes, docs/52 §2). ID and signature are the single-byte
 * legacy reads every design of ours answers. Anything else → -1 (no flag: "not charging"). */
static int lb_charge_flag(void)
{
	u8 id[8], sig[8], v;
	u32 i, x = 0;

	c4_regr(0x01, id, 8);
	if (id[0] != 0xA5 || id[1] != 0xA5 || id[2] != 0x5A || id[3] != 0x5A)
		return -1;
	if (id[4] == 0xA5 && id[5] == 0xA5 && id[6] == 0x5A && id[7] == 0x5A) {
		c4_regr(0x6C, sig, 8);
		for (i = 0; i < 8; i++)
			x ^= sig[i];
		if (sig[0] != 'S' || x)
			return -1;
		if (sig[1] == '9') {
			c4_put(1, 0x00);                         /* scope9: address 0x0002 = two command bytes, then one read */
			c4_put(1, 0x02);
			c4_idle();
			c4_strobe();
			v = (u8)(REG32(C4_PE_DAT) >> 8);
			return v & 1;
		}
		if (sig[1] != '8')
			return -1;
	}
	((void (*)(void))FW_CHARGE_READ)();          /* stock design / scope8: reg 0x02 bit 0 → FW_CHARGE_FLAG */
	return REG8(FW_CHARGE_FLAG) & 1;
}

/* ---- starting an app (L3) ---- */

/* Load /apps/<file> to its address with the same checks stage 0 applies to the launcher, then call its init(). */
static poll_fn start_app(u32 i)
{
	struct app_hdr h;
	u32 br = 0, k, sum = 0, *p;

	if (f_open(fil, item[i].path, FA_READ) != 0)
		return 0;
	if (f_read(fil, &h, sizeof h, &br) != 0 || br != sizeof h || h.magic != APP_MAGIC || h.hdr_version != APP_VERSION ||
	    h.load_addr < APP_LO || h.size == 0 || (h.size & 3) || h.load_addr + h.size > APP_HI || h.entry >= h.size)
		goto bad;
	p = (u32 *)h.load_addr;
	if (f_read(fil, p, h.size, &br) != 0 || br != h.size)
		goto bad;
	f_close(fil);
	for (k = 0; k < h.size / 4; k++)
		sum += p[k];
	if (sum != h.sum)
		return 0;
	if (c4_prepare(&h, item[i].path))                /* design, calibration, boot information (C4) */
		return 0;
	dcache_clean_all();
	__asm__ volatile(
		"mov r0, #0\n\t"
		"mcr p15, 0, r0, c7, c5, 0\n\t"     /* invalidate instruction cache */
		"mcr p15, 0, r0, c7, c5, 6\n\t"     /* invalidate branch predictor */
		"dsb\n\t"
		"isb" : : : "r0", "memory");
	launcher_status = 2;
	return ((init_fn)(h.load_addr + h.entry))();
bad:
	f_close(fil);
	return 0;
}

static void choose(u32 k)
{
	win_invalidate(1, 0x14);                         /* the firmware redraws all its windows over the menu */
	if (c4_btn_pending) {                            /* 1.0.6 (SEC-W-8 G2): 0x6C = 1 may still be on — nothing starts till it clears */
		c4_lock_refuse();
		return;
	}
	if (k == 0) {
		launcher_status = 1;
		return;
	}
	app_poll = start_app(k);
	if (!app_poll)
		launcher_status = c4_refused ? 0 : launcher_status == 2 ? 3 : 4;   /* C4 refusal: the menu again, reason shown */
}

/* ---- protocol: launcher commands ---- */
static void put_bytes(uint8_t *p, const char *s, uint32_t n)
{
	uint32_t i;
	for (i = 0; i < n; i++)
		p[i] = *s ? (uint8_t)*s++ : 0;
}

int proto_cmd(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	uint8_t *o = r->out;
	uint32_t i, k, addr, len;

	switch (cmd) {
	case C_GET_INFO:
		for (i = 0; i < 64; i++)
			o[i] = 0;
		o[0] = PROTO_MAJOR; o[1] = PROTO_MINOR; put16(o + 2, MAX_REQ); p32(o + 4, MAX_RESP);
		p32(o + 8, CAPS_MEM_READ | CAPS_FILES | CAPS_LAUNCHER); p32(o + 12, LAUNCHER_VERSION); put_bytes(o + 16, PLUGIN_BUILD, 16);
		p32(o + 32, 0x20250619u); p32(o + 36, fw_check);
		put16(o + 40, FB_W); put16(o + 42, FB_H); put16(o + 44, FB_STRIDE); o[46] = 1; o[47] = 2;
		p32(o + 48, (u32)__load_start); p32(o + 52, (u32)__bss_end - (u32)__load_start);
		r->out_len = 64;
		return OK;
	case C_GET_STATUS:
		if (c4_refused && launcher_status == 0) {
			r->text = c4_msg;
			return E_STATE;
		}
		r->text = launcher_status == 1 ? "launcher: instrument in Standard mode (no MCP); APP_START to start an app"
		                               : "launcher menu is up: APP_LIST / APP_START";
		return E_STATE;
	case C_APP_LIST:                                 /* u8 n, u8 state, n × { u8 flags, u8 len, name, u8 len, path } */
		o[0] = (u8)n_items;
		o[1] = (u8)(c4_refused && launcher_status == 0 ? 5 : launcher_status);   /* 5 = refused by C4, menu up */
		for (i = 0, k = 2; i < n_items; i++) {
			u32 nl = str_len(item[i].name), pl = str_len(item[i].path);
			o[k++] = (u8)item[i].flags;
			o[k++] = (u8)nl;
			put_bytes(o + k, item[i].name, nl);
			k += nl;
			o[k++] = (u8)pl;
			put_bytes(o + k, item[i].path, pl);
			k += pl;
		}
		r->out_len = k;
		return OK;
	case C_APP_START:                                /* u8 index (0 = Standard) */
		if (n < 1)
			return E_BAD_LEN;
		if (p[0] >= n_items) {
			r->text = "no such item";
			return E_BAD_ARG;
		}
		if (launcher_status == 2 || (launcher_status == 1 && p[0] == 0)) {
			r->text = launcher_status == 2 ? "an app is running" : "already in Standard";
			return E_STATE;
		}
		if (c4_btn_pending) {                        /* 1.0.6 (G2): the lock of the power button is not cleared yet */
			r->text = C4_LOCK_WAIT_TEXT;
			return E_STATE;
		}
		start_request = p[0] + 1u;
		r->out_len = 0;
		return OK;
	case C_BATTERY:
		o[0] = REG8(FW_BATT_LEVEL);
		o[1] = lb_seq && REG32(FW_TICK_MS) - lb_t_done < 3000;
		put16(o + 2, (u16)lb_mv);
		p32(o + 4, lb_seq);
		r->out_len = 8;
		return OK;
	case C_MEM_READ:
		if (n < 8)
			return E_BAD_LEN;
		addr = g32(p);
		len = g32(p + 4);
		if (len > MAX_RESP || addr < 0x40000000u || addr >= 0x44000000u || len > 0x44000000u - addr)
			return E_RANGE;
		for (i = 0; i < len; i++)
			o[i] = ((const volatile uint8_t *)addr)[i];
		r->out_len = len;
		return OK;
	}
	return files_cmd(cmd, p, n, r);
}

static void poll_launcher(void)
{
	if (app_poll) {
		app_poll();
		return;
	}
	if (launcher_status == 0) {
		choose(run_menu());
		start_request = 0;
		return;
	}
	if (launcher_status != 2) {                      /* Standard, or the app refused / failed: keep the channel for files,
	                                                    REBOOT, APP_START — the PC can always fix things */
		usb_service();
		files_tick();
		if (start_request && !out_frame) {
			u32 k = start_request - 1;
			start_request = 0;
			c4_reason = BI_REASON_PC;
			choose(k);
		}
	}
}

__attribute__((section(".text.plugin_init"), used))
poll_fn plugin_init(void)
{
	volatile u32 *p;

	for (p = __bss_start; p < __bss_end; p++)        /* stage 0 loads only .text+.data */
		*p = 0;
	if (fw_sigs_check(&fw_check))
		return 0;                                /* not the firmware we were built for: stay as usual */
	scan_apps();
	set_usb_strings();
	usb_attach();
	return poll_launcher;
}
