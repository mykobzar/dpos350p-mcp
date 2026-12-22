/* Loader 2.6.0 menu screen on the PC (the menu design): the REAL src/ldr_mdraw.c (menu state, list, drawing, tap
 * decision) over a model of the stock drawing routines. Included at the end of host/menu_host.c (build host/menumodel.py), so the real
 * ldr_apps.c (apps[], apps_in_menu), ldr_key.c, ldr_esp.c (ldr_esp_seen), ldr_ask.c (t_*) and ldr_menu.c (menu_tap_now) are present.
 *
 * Model of the stock routines (dpos_named.c, firmware 2025619):
 *  gfx_set_color 0x4002ea38 — RGB565 by truncation (r >> 3, g >> 2, b >> 3); the top byte selects blending: must be 0 here;
 *  gfx_fill_rect 0x4002ecc4 — rows of memset16, NO clipping: a rectangle outside the buffer or with w, h <= 0 is counted as a fault;
 *  gfx_draw_text 0x4002ce7c — glyphs of the current font (synthetic bitmaps loaded by host/mdrawmodel.py; the factory fonts are not
 *    part of this repository), advance = glyph width + 1; a character without a glyph — 14 + 1, nothing drawn
 *    (font S, measured on the device); a dot outside the buffer — a fault (FUN_4002eb70 does not clip either);
 *  gfx_text_width 0x4002d164 — sum of (width + 1) − 1 (−1 for an empty string, as the stock routine);
 *  gfx_set_font 0x4002cccc — only FW_FONT_S / FW_FONT_L are accepted, anything else is a fault.
 * There is no loader logic here: only inputs (items, battery, USB, ESP poll, touch) and outputs (frame, counters). */
#ifndef FB_W                               /* = src/fw2.h (tests/test_menu_draw.py checks the values) */
#define FB_W 1022
#define FB_H 600
#define FB_STRIDE 0x7fc
#define FW_FONT_S          0x42e658d8u
#define FW_FONT_S_STRIP    0x40072d78u
#define FW_FONT_L          0x42e65d98u
#define FW_FONT_L_STRIP    0x4006ddecu
#define FW_FONT_STRIP_OFF  0x4bcu
#endif
typedef signed short s16;                  /* src/fw2.h (not included on the PC) */
#define LDR_VERSION 0x02060000u            /* = src/loader.c (checked by the test) */
#define PLUGIN_BUILD "mcpscope-ldr60"

static u16 md_fb[FB_H * (FB_STRIDE / 2)];
static u16 md_col;
static u32 md_cur = 0;                     /* font in use: 0 S (inherited at the start, as on the device), 1 L */
static uintptr_t md_cur_ptr = FW_FONT_S;   /* the stock pointer 0x42e68c74 (FW_GFX_FONT_CUR) */
static uintptr_t md_host_inherit;          /* another stock font the firmware may have selected (drawn with S glyphs here) */
static u32 md_faults, md_texts, md_fills, md_fonts_set, md_backs;
static u32 md_host_usb = 1, md_host_font_ok[2] = { 1, 1 };
static struct { u8 w; u8 h; u8 bits[18][16]; } md_gl[2][128];
static char msg[128];
static u32 msg_bad;

static u32 ldr_batt_level_cached(void) { return l1_batt; }

#define MD_FB_BACK ((uintptr_t)md_fb)
#define MD_USB_CONNECTED() md_host_usb
#define MD_FONT_CUR() ((u32)md_cur_ptr)
#define MD_FONT_OK(f, strip, w, h) ((void)(strip), (void)(w), (void)(h), md_host_font_ok[(f) == FW_FONT_L])

static void gfx_target_back(void) { md_backs++; }

static void gfx_set_color(u32 c)
{
	if (c >> 24)
		md_faults++;
	md_col = (u16)(((c >> 19) & 0x1f) << 11 | ((c >> 10) & 0x3f) << 5 | ((c >> 3) & 0x1f));
}

static void gfx_fill_rect(u32 x, u32 y, int w, int h)
{
	int r, i;

	md_fills++;
	if (w <= 0 || h <= 0 || x + (u32)w > FB_W || y + (u32)h > FB_H) {
		md_faults++;
		return;
	}
	for (r = 0; r < h; r++)
		for (i = 0; i < w; i++)
			md_fb[(y + (u32)r) * (FB_STRIDE / 2) + x + (u32)i] = md_col;
}

static void gfx_set_font(const void *f)
{
	md_fonts_set++;
	if ((uintptr_t)f == FW_FONT_S)
		md_cur = 0;
	else if ((uintptr_t)f == FW_FONT_L)
		md_cur = 1;
	else if (md_host_inherit && (uintptr_t)f == md_host_inherit)
		md_cur = 0;
	else {
		md_faults++;
		return;
	}
	md_cur_ptr = (uintptr_t)f;
}

static void gfx_draw_text(s16 x, u16 y, const char *s)
{
	int px = x;

	md_texts++;
	for (; *s; s++) {
		u32 c = (u8)*s, r, i;
		if (c >= 128 || !md_gl[md_cur][c].w) {
			px += 14 + 1;
			continue;
		}
		for (r = 0; r < md_gl[md_cur][c].h; r++)
			for (i = 0; i < md_gl[md_cur][c].w; i++)
				if (md_gl[md_cur][c].bits[r][i]) {
					int xx = px + (int)i, yy = y + (int)r;
					if (xx < 0 || xx >= FB_W || yy < 0 || yy >= FB_H)
						md_faults++;
					else
						md_fb[yy * (FB_STRIDE / 2) + xx] = md_col;
				}
		px += md_gl[md_cur][c].w + 1;
	}
}

static int gfx_text_width(const char *s)
{
	int n = 0;

	for (; *s; s++) {
		u32 c = (u8)*s;
		n += (c < 128 && md_gl[md_cur][c].w ? md_gl[md_cur][c].w : 14) + 1;
	}
	return n - 1;
}

#include "ldr_mdraw.c"

/* ---- interface for tests/test_menu_draw.py ---- */
void md_set_glyph(u32 font, u32 ch, u32 w, u32 h, const char *bits)
{
	u32 r, i;

	if (font > 1 || ch >= 128 || w > 16 || h > 18)
		return;
	md_gl[font][ch].w = (u8)w;
	md_gl[font][ch].h = (u8)h;
	for (r = 0; r < h; r++)
		for (i = 0; i < w; i++)
			md_gl[font][ch].bits[r][i] = bits[r * w + i] == '#';
}

/* No items; menu, messages and counters cleared; S in use (the inherited font). */
void md_reset(void)
{
	memset(apps, 0, sizeof apps);
	n_apps = 0;
	m_top = 0;
	m_sel = -1;
	m_go = -1;
	m_sel_t = 0;
	msg[0] = 0;
	msg_bad = 0;
	al_msg[0] = 0;
	al_code = 0;
	md_cur = 0;
	md_cur_ptr = FW_FONT_S;
	md_host_inherit = 0;
	md_font_saved = 0;
	md_faults = md_texts = md_fills = md_fonts_set = md_backs = 0;
	md_host_usb = 1;
	md_host_font_ok[0] = md_host_font_ok[1] = 1;
	es.poll_seen = 1;
	es.poll_fails = 0;
	es.open = 0;
}

/* One /apps entry, in menu order (app_order = insertion order). kinds: "K1\nK2…", dst: design state of each, paths: "p1\np2…". */
int md_add(const char *dir, const char *name, const char *text, const char *version, u32 state, u32 flags, const char *kinds,
           const u8 *dst, const char *paths, u32 dflt, const char *reason, const u8 *icon)
{
	struct app_info *a;
	u32 j = 0;

	if (n_apps >= APPS_MAX)
		return -1;
	a = &apps[n_apps];
	memset(a, 0, sizeof *a);
	a_copy(a->dir, dir, a_len(dir), sizeof a->dir);
	a_copy(a->name, name, a_len(name), sizeof a->name);
	a_copy(a->text, text, a_len(text), sizeof a->text);
	a_copy(a->version, version, a_len(version), sizeof a->version);
	a_copy(a->reason, reason, a_len(reason), sizeof a->reason);
	a->state = (u8)state;
	a->flags = (u8)flags;
	while (kinds && *kinds && j < APP_DESIGNS_MAX) {
		u32 l = 0, m = 0;
		while (kinds[l] && kinds[l] != '\n')
			l++;
		a_copy(a->d[j].kind, kinds, l, sizeof a->d[j].kind);
		while (paths && paths[m] && paths[m] != '\n')
			m++;
		if (paths)
			a_copy(a->d[j].path, paths, m, sizeof a->d[j].path);
		a->d[j].st = dst ? dst[j] : DS_OK;
		j++;
		kinds += l + (kinds[l] == '\n');
		if (paths)
			paths += m + (paths[m] == '\n');
	}
	a->n_designs = (u8)j;
	a->dflt = j ? (u8)dflt : 0xFF;
	if (icon) {
		memcpy(app_icon[n_apps], icon, APP_ICON_BYTES);
		a->flags |= AF_ICON;
	}
	app_order[n_apps] = (u8)n_apps;
	n_apps++;
	return (int)n_apps - 1;
}

void md_build(void) { menu_build(); }
/* The firmware had font ptr selected when the menu started (run_menu: md_font_save). */
void md_enter_with_font(u32 ptr) { md_host_inherit = ptr; md_cur_ptr = ptr; md_font_save(); }
void md_set_view(u32 top, int sel, u32 sel_t) { m_top = top; m_sel = sel; m_sel_t = sel_t; }
void md_set_env(u32 batt, u32 usb, u32 poll_seen, u32 poll_fails)
{
	l1_batt = batt;
	md_host_usb = usb;
	es.poll_seen = poll_seen;
	es.poll_fails = poll_fails;
}
/* The ESP module reply window (ldr_esp.c): open, as an unanswered transmission just now leaves it — or closed. */
void md_set_window(u32 open) { es.open = open; es.last_tx = es_port_ms(); }
void md_set_font_ok(u32 s_ok, u32 l_ok) { md_host_font_ok[0] = s_ok; md_host_font_ok[1] = l_ok; }
void md_set_msgs(const char *bar_a, u32 a_code, const char *bar_b, u32 b_bad)
{
	a_copy(al_msg, bar_a, a_len(bar_a), sizeof al_msg);
	al_code = a_code;
	a_copy(msg, bar_b, a_len(bar_b), sizeof msg);
	msg_bad = b_bad;
}
void md_draw(u32 now) { draw_menu(now); }
const u16 *md_frame_buf(void) { return md_fb; }
u32 md_esp_seen(u32 now) { return ldr_esp_seen(now); }

/* A tap at (x, y) at time now, as run_menu does it: hit test, then the decision. -> item to start now, or −1. */
int md_tap(u32 now, u32 x, u32 y) { return menu_on_tap(now, menu_hit(x, y)); }

/* A whole touch through the real ldr_menu.c menu_touch (press at y0, finger through ys, release), as run_menu: a drag drops the
 * selection, a tap goes to menu_on_tap. -> item to start now, or −1. */
int md_gesture(u32 now, u32 x, int y0, const int *ys, u32 n)
{
	static struct mtouch t;
	u32 i;
	int last = y0, g, r = -1;

	menu_touch_drop(&t);
	menu_touch(&t, 1, 1, y0, y0, 0, &m_top, m_n, M_ROWS);
	for (i = 0; i < n; i++) {
		menu_touch(&t, 0, 1, y0, ys[i], 0, &m_top, m_n, M_ROWS);
		if (t.drag)
			m_sel = -1;
		last = ys[i];
	}
	g = menu_touch(&t, 2, 0, y0, 0, last, &m_top, m_n, M_ROWS);
	if (g == MT_TAP)
		r = menu_on_tap(now, menu_hit(x, (u32)y0));
	return r;
}

/* Row of item k as drawn: type (MT_*), blocked, problem text (or ""). */
u32 md_row_get(u32 k, u32 now, char *problem, u32 cap)
{
	struct md_row r;

	md_row_info(k, now, &r);
	a_copy(problem, r.problem ? r.problem : "", a_len(r.problem ? r.problem : ""), cap);
	return r.type | r.blocked << 8;
}

/* 0 m_n, 1 m_top, 2 m_sel, 3 m_go, 4 faults, 5 texts, 6 fills, 7 font selections, 8 back-buffer selections, 9 font in use at the end,
 * 10 L usable (md_font_l_ok) */
int64_t md_get(int what)
{
	switch (what) {
	case 0: return m_n;
	case 1: return m_top;
	case 2: return m_sel;
	case 3: return m_go;
	case 4: return md_faults;
	case 5: return md_texts;
	case 6: return md_fills;
	case 7: return md_fonts_set;
	case 8: return md_backs;
	case 9: return md_cur;
	case 10: return md_font_l_ok;
	case 11: return (int64_t)md_cur_ptr;
	}
	return -1;
}

/* Width of a string in font f (0 S, 1 L) by the loader's own walk (own "1", character replacement). */
int md_text_width(u32 f, const char *s) { md_fonts_check(); return md_width(f, s); }
