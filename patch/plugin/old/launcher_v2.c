/* Launcher /DPOSMCP.BIN (dpos350p/docs/23_launcher_plan.md L2–L3). Loaded by stage 0 like any plugin (header v1, 0x43100000).
 * On the first frame it shows a start menu: "Standard" (the instrument as usual) and every .BIN file in /apps with a v2 header
 * (tools/mkplugin.py app). A tap chooses; after 60 s the default runs (the app with flag bit 1, else Standard).
 * While the menu is up the launcher runs its own short loop — touch_poll, draw into the back buffer, gfx_present, ~16 ms
 * pause — like the firmware's own autoset does; the scope window redraws every frame and would paint over a menu drawn
 * from poll(). Then the chosen app is loaded to its address, caches are made consistent, its init() runs and the launcher
 * calls its poll() every frame. Finger on the screen at power-on still skips everything (stage 0). */
#include "fw2.h"
#include "sigs.h"

typedef void (*poll_fn)(void);
typedef poll_fn (*init_fn)(void);

#define f_open        ((int (*)(void *, const char *, u8))FW_F_OPEN)
#define f_read        ((int (*)(void *, void *, u32, u32 *))FW_F_READ)
#define f_close       ((int (*)(void *))FW_F_CLOSE)
#define f_opendir     ((int (*)(void *, const char *))FW_F_OPENDIR)
#define f_readdir     ((int (*)(void *, void *))FW_F_READDIR)
#define f_closedir    ((int (*)(void *))FW_F_CLOSEDIR)
#define dcache_clean_all ((void (*)(void))FW_DCACHE_CLEAN)
#define touch_poll    ((void (*)(void))0x40049a9cu)
#define gfx_target_back ((void (*)(void))FW_GFX_TARGET_BACK)
#define gfx_set_color ((void (*)(u32))FW_GFX_SET_COLOR)
#define gfx_fill_rect ((void (*)(u32, u32, int, int))FW_GFX_FILL_RECT)
#define gfx_draw_text ((void (*)(s16, u16, const char *))FW_GFX_TEXT)
#define gfx_text_width ((int (*)(const char *))FW_GFX_TEXT_WIDTH)
#define gfx_present   ((void (*)(void))FW_GFX_PRESENT)
#define win_invalidate ((void (*)(u32, u32))FW_WIN_INVALIDATE)
#define FW_TICK_MS    0x42e68cd8u

#define APP_MAGIC     0x50434d44u        /* "DMCP" */
#define APP_VERSION   2
#define APP_LO        0x43800000u
#define APP_HI        0x43ff0000u
#define APP_FLAG_DEFAULT 2u              /* run after the countdown */
#define MAX_ITEMS     7                  /* "Standard" + up to 6 apps */
#define NAME_LEN      32
#define PATH_LEN      48
#define MENU_SECONDS  60                 /* chosen 2026-10-25 (was 5) */

extern u32 __bss_start[], __bss_end[];

struct app_hdr {                         /* header v2: plugin_hdr + name */
	u32 magic, hdr_version, load_addr, size, entry, sum, fw_tag, flags;
	char name[NAME_LEN];
};

static struct { char name[NAME_LEN]; char path[PATH_LEN]; u32 flags; } item[MAX_ITEMS];
static u32 n_items, chosen, default_item;
static u8 fil[4096] __attribute__((aligned(8)));     /* FatFs FIL (size not known exactly: generous) */
static u8 dir[256] __attribute__((aligned(8)));      /* DIR, 80 bytes */
static u8 finfo[512] __attribute__((aligned(8)));    /* FILINFO, 282 bytes */
static poll_fn app_poll;
u32 launcher_status;                     /* 0 menu not run yet, 1 standard, 2 app running, 3 app refused, 4 load error */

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
	if (h.flags & APP_FLAG_DEFAULT && !default_item)
		default_item = n_items;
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
#define BTN_X   261
#define BTN_W   500
#define BTN_H   56
#define BTN_Y0  112
#define BTN_STEP 68
#define C_PANEL 0x181818
#define C_BTN   0x303848
#define C_DEF   0x1f4f8f                 /* default item */
#define C_TEXT  0xffffff
#define C_DIM   0xa0a0a0

static void draw_menu(u32 seconds_left)
{
	char line[NAME_LEN + 24], *p = line;
	const char *s;
	u32 i, w;

	gfx_target_back();
	gfx_set_color(C_PANEL);
	gfx_fill_rect(PANEL_X, PANEL_Y, PANEL_W, PANEL_H);
	if (seconds_left > 99)
		seconds_left = 99;
	for (s = "Start: "; *s; s++)
		*p++ = *s;
	if (seconds_left > 9)
		*p++ = (char)('0' + seconds_left / 10);
	*p++ = (char)('0' + seconds_left % 10);
	for (s = " s -> "; *s; s++)
		*p++ = *s;
	str_copy(p, item[default_item].name, (u32)(line + sizeof line - p));
	gfx_set_color(C_DIM);
	gfx_draw_text(PANEL_X + 24, PANEL_Y + 22, line);
	for (i = 0; i < n_items; i++) {
		u32 y = BTN_Y0 + i * BTN_STEP;
		gfx_set_color(i == default_item ? C_DEF : C_BTN);
		gfx_fill_rect(BTN_X, y, BTN_W, BTN_H);
		gfx_set_color(C_TEXT);
		w = (u32)gfx_text_width(item[i].name);
		gfx_draw_text((s16)(BTN_X + (w < BTN_W ? (BTN_W - w) / 2 : 8)), (u16)(y + BTN_H / 2 - 10), item[i].name);
	}
}

static int hit_item(u32 x, u32 y)
{
	u32 i;

	for (i = 0; i < n_items; i++) {
		u32 top = BTN_Y0 + i * BTN_STEP;
		if (x > BTN_X && x < BTN_X + BTN_W && y > top && y < top + BTN_H)
			return (int)i;
	}
	return -1;
}

/* Own short loop until a tap on an item or the countdown ends. Returns the chosen item. */
#define MENU_MAX_FRAMES (MENU_SECONDS * 1000 / 16 + 100)   /* safety net if the tick counter does not run: ≥ MENU_SECONDS of ≥16 ms frames */
#define PAUSE_MAX_SPINS 2000000u

static u32 run_menu(void)
{
	u32 t0 = REG32(FW_TICK_MS), now, spin, frames;
	int hit;

	for (frames = 0; frames < MENU_MAX_FRAMES; frames++) {
		touch_poll();
		if (REG8(FW_TOUCH_EVENT) == 2) {             /* release: act on the press coordinates, like the firmware buttons */
			hit = hit_item(REG16(FW_TOUCH_PRESS_X), REG16(FW_TOUCH_PRESS_X + 2));
			if (hit >= 0)
				return (u32)hit;
		}
		REG8(FW_TOUCH_EVENT) = 0;                    /* the event is ours: the firmware UI must not see it */
		REG8(FW_TOUCH_PENDING) = 0;                  /* what ui_render_and_present does at the end of a frame */
		now = REG32(FW_TICK_MS);
		if (now - t0 >= MENU_SECONDS * 1000)
			return default_item;
		draw_menu(MENU_SECONDS - (now - t0) / 1000);
		gfx_present();
		for (spin = 0; REG32(FW_TICK_MS) - now < 16 && spin < PAUSE_MAX_SPINS; spin++)
			;                                        /* ~16 ms per menu frame (tick: 1 ms, 🟡); bounded either way */
	}
	return default_item;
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

static void poll_launcher(void)
{
	if (app_poll) {
		app_poll();
		return;
	}
	if (launcher_status)
		return;                                      /* Standard, or the app refused / failed to load */
	chosen = run_menu();
	win_invalidate(1, 0x14);                         /* the firmware redraws all its windows over the menu */
	if (chosen == 0) {
		launcher_status = 1;
		return;
	}
	app_poll = start_app(chosen);
	if (!app_poll)
		launcher_status = launcher_status == 2 ? 3 : 4;
}

__attribute__((section(".text.plugin_init"), used))
poll_fn plugin_init(void)
{
	volatile u32 *p;
	u32 i;

	for (p = __bss_start; p < __bss_end; p++)        /* stage 0 loads only .text+.data */
		*p = 0;
	for (i = 0; i < FW_SIG_COUNT; i++)
		if (REG32(fw_sigs[i].addr) != fw_sigs[i].w0 || REG32(fw_sigs[i].addr + 4) != fw_sigs[i].w1)
			return 0;                            /* not the firmware we were built for: stay as usual */
	scan_apps();
	return poll_launcher;
}
