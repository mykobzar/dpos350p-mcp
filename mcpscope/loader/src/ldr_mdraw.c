/* Loader menu screen, 2.6.0 (the menu design). New file: the menu state, the list of items, the drawing of the menu frame and the tap decision moved here from
 * loader.c, so that the same code runs on the PC (host/mdraw_host.c: the stock drawing routines replaced by a model that draws the
 * firmware glyphs into a frame buffer; tests/test_menu_draw.py checks the frames).
 *
 * What is drawn (§1-§9 of the design record): header (LOADER x.y.z, hint, ESP field, PC, battery), 5 rows of 88 dots (icon 48 x 48,
 * name in font L, description or a red problem line in font S, type badge 24 x 24 and caption, design kind and version), amber selection
 * frame and start plate (dark red "CANNOT START" for a blocked row), scroll marks (two chevrons, a thumb, "ITEMS a-b OF n"), bars A and
 * B, build line. Only rectangles, text and raw pictures into the back buffer — no other writes.
 *
 * The including file provides: gfx_target_back, gfx_set_color, gfx_fill_rect, gfx_draw_text, gfx_text_width, gfx_set_font; MD_FB_BACK
 * (address of the back buffer), MD_USB_CONNECTED(), MD_FONT_OK(font, strip, width, height) (the stock font structure is as expected);
 * msg, msg_bad, ldr_batt_level_cached(), LDR_VERSION, PLUGIN_BUILD; ldr_apps.c, ldr_key.c, ldr_esp.c, ldr_ask.c (t_*), ldr_menu.c. */
#include "ldr_std_icon.h"                       /* 2.4.1: icon of the built-in "Standard" entry (const, .rodata) */
#include "ldr_badges.h"                         /* 2.6.0: type badges (tools/icons/mkbadges.py) */

/* Font of the item names. 1 — font L (FW_FONT_L, 17 dots), used only when draw_menu finds its structure as GUI_Init builds it
 * (type 1, strip FW_FONT_L_STRIP, width 1131, cell 18) and font S as well; otherwise font S. 0 — font S always (fallback, the
 * geometry of the rows does not change). Default 1: L is built at power-on by the same builder from the same kind of strip and drawn
 * by the same routine as S (dpos_named.c:8156-8186, 8268-8380, 9575-9605); the stock pixel routine does not clip, so the safety
 * of any text is in its position: every text of this file ends inside the 1022 x 600 buffer (positions and widths are fixed below). */
#ifndef LDR_NAME_FONT_L
#define LDR_NAME_FONT_L 1
#endif

/* ---- grid (dots; x right, y down; menu design §2) ---- */
#define G_X(c)     (7 + 16 * (c))
#define M_ROWS     5u
#define M_Y0       44
#define M_H        88
#define M_X        G_X(0)
#define M_W        (G_X(63) - G_X(0))
#define HDR_Y      12
#define HINT_X     167
#define ESP_X      695
#define PC_X       823
#define RIGHT_X    1015
#define ICON_X     23
#define TEXT_X     87
#define TEXT_MAX_X 663
#define BADGE_X    679
#define CAP_X      711
#define CAP_MAX_X  855
#define PLATE_X    871
#define PLATE_W    142
#define MARK_CX    511
#define MARK_UP_Y  32
#define MARK_DN_Y  487
#define THUMB_X    1017
#define THUMB_W    3
#define BAR_A_Y    498
#define BAR_B_Y    530
#define BAR_H      32
#define BAR_TXT    9                     /* text in a bar at bar_y + 9 (ink centred in 32) */
#define FOOT_Y     570
#define SEL_MS     3000u                 /* second tap within 3 s */
#define KB_W       (12 * 16)             /* L4-S return 1 (S-2): the POWER OFF button at the "key held, source unknown" line */
#define KB_X       (M_X + M_W - KB_W)

/* ---- colours (0xRRGGBB; §3) ---- */
#define MC_BG     0x080808               /* = icon and badge background (8,8,8): RGB565 0x0841 */
#define MC_WHITE  0xffffff
#define MC_GREY   0x8c8c8c
#define MC_DIM    0x606060
#define MC_AMBER  0xffb200
#define MC_RED    0xff4040
#define MC_BAD    0x802020
#define MC_OK     0x205020
#define MC_THUMB  0x505050
#define MC_NOICON 0x303030
#define MC_KEYBTN 0x5f2f2f

typedef char md_boot_wait_same[ES_BOOT_WAIT_MS == AE_BOOT_WAIT_MS ? 1 : -1];

/* ---- menu state ---- */
static u8 m_item[APPS_MAX + 1];          /* 0 — factory mode; k + 1 — apps[k] */
static u32 m_n, m_top;
static int m_sel = -1;
static u32 m_sel_t;
static int m_go = -1;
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

/* ---- primitives ---- */
/* A rectangle only inside the buffer and only when not empty: gfx_fill_rect does not clip and runs memset16 with the width as is. */
static void md_fill(int x, int y, int w, int h, u32 c)
{
	if (x < 0) { w += x; x = 0; }
	if (y < 0) { h += y; y = 0; }
	if (x + w > FB_W)
		w = FB_W - x;
	if (y + h > FB_H)
		h = FB_H - y;
	if (w <= 0 || h <= 0)
		return;
	gfx_set_color(c);
	gfx_fill_rect((u32)x, (u32)y, w, h);
}

static void md_frame(int x, int y, int w, int h, int t, u32 c)
{
	md_fill(x, y, w, t, c);
	md_fill(x, y + h - t, w, t, c);
	md_fill(x, y, t, h, c);
	md_fill(x + w - t, y, t, h, c);
}

/* Raw RGB565 picture (48 x 48 icon, 24 x 24 badge) directly into the back buffer ("copies the pixels without conversion"). */
static void blit_pic(u32 x, u32 y, u32 w, u32 h, const u8 *p)
{
	u32 r, i;

	if (x + w > FB_W || y + h > FB_H)
		return;
	for (r = 0; r < h; r++) {
		volatile u8 *d = (volatile u8 *)(MD_FB_BACK + (y + r) * FB_STRIDE + x * 2);
		for (i = 0; i < w * 2; i++)
			d[i] = p[r * w * 2 + i];
	}
}

/* ---- text (§4) ----
 * Fonts S and L; letter spacing 1 (0x42e68be2, set by FUN_4002dc4c). Every text font has the same 77 glyphs: letters, digits, space,
 * ! % ( ) * + , - . / : = ? _ — any other character is drawn as a 14-dot blank, so it is replaced: ; -> ,  [ -> (  ] -> )  others -> ?.
 * The glyph of "1" is the same bar as "I": the string is drawn in pieces and every "1" is our own (rectangles below). The width is
 * computed by the same walk (gfx_text_width of each piece + the own advance), never by gfx_text_width of the whole string. */
#define MD_GAP   1
#define MD_PIECE 40u
enum { MF_S = 0, MF_L = 1 };
static u32 md_font, md_font_s_ok, md_font_l_ok;

/* the font the stock firmware had selected when the menu started (its pointer 0x42e68c74, FW_GFX_FONT_CUR); put
 * back after every frame and every progress line, so whatever runs after the menu (Standard, an app, a stock-patch variant, the
 * question screens) finds the font it left. 0 — not saved yet. */
static u32 md_font_saved;

static void md_font_save(void)
{
	md_font_saved = MD_FONT_CUR();
}

static void md_font_restore(void)
{
	if (md_font_saved)
		gfx_set_font((const void *)md_font_saved);
}

static void md_fonts_check(void)
{
	md_font_s_ok = MD_FONT_OK(FW_FONT_S, FW_FONT_S_STRIP, 1077, 15);
	md_font_l_ok = LDR_NAME_FONT_L && md_font_s_ok && MD_FONT_OK(FW_FONT_L, FW_FONT_L_STRIP, 1131, 18);
}

/* L only when both structures are as expected (we must be able to go back to S); S not as expected — the inherited font stays. */
static void md_set_font(u32 f)
{
	if (f == MF_L && md_font_l_ok) {
		gfx_set_font((const void *)FW_FONT_L);
		md_font = MF_L;
		return;
	}
	if (md_font_s_ok)
		gfx_set_font((const void *)FW_FONT_S);
	md_font = MF_S;
}

static char md_glyph(char c)
{
	if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))
		return c;
	switch (c) {
	case ' ': case '!': case '%': case '(': case ')': case '*': case '+': case ',': case '-': case '.': case '/': case ':':
	case '=': case '?': case '_':
		return c;
	case ';':
		return ',';
	case '[':
		return '(';
	case ']':
		return ')';
	}
	return '?';
}

/* Own "1" relative to the text origin (dx, dy, w, h): S (2,2,2,10) (1,3,1,2) (0,4,1,2), advance 4;
 * L (3,1,2,13) (2,2,1,2) (1,3,1,2) (0,4,1,2), advance 5. Current colour. */
static void md_one(int x, int y)
{
	if (md_font == MF_L) {
		gfx_fill_rect((u32)x + 3, (u32)y + 1, 2, 13);
		gfx_fill_rect((u32)x + 2, (u32)y + 2, 1, 2);
		gfx_fill_rect((u32)x + 1, (u32)y + 3, 1, 2);
		gfx_fill_rect((u32)x, (u32)y + 4, 1, 2);
		return;
	}
	gfx_fill_rect((u32)x + 2, (u32)y + 2, 2, 10);
	gfx_fill_rect((u32)x + 1, (u32)y + 3, 1, 2);
	gfx_fill_rect((u32)x, (u32)y + 4, 1, 2);
}

/* The first n characters of s: draw (draw = 1, current colour and font) and/or measure. -> width in dots. */
static int md_run(int x, int y, const char *s, u32 n, int draw)
{
	char pc[MD_PIECE + 1];
	u32 i, k = 0;
	int pos = 0;

	for (i = 0;; i++) {
		char c = i < n && s[i] ? md_glyph(s[i]) : 0;
		if (k && (!c || c == '1' || k == MD_PIECE)) {
			pc[k] = 0;
			if (draw)
				gfx_draw_text((s16)(x + pos), (u16)y, pc);
			pos += gfx_text_width(pc) + MD_GAP;
			k = 0;
		}
		if (!c)
			break;
		if (c == '1') {
			if (draw)
				md_one(x + pos, y);
			pos += (md_font == MF_L ? 5 : 4) + MD_GAP;
		} else
			pc[k++] = c;
	}
	return pos ? pos - MD_GAP : 0;
}

static int md_width(u32 font, const char *s)
{
	md_set_font(font);
	return md_run(0, 0, s, 0xffffu, 0);
}

/* Text in a font and a colour, cut at the end to at most maxw dots (0 — not cut). -> width drawn. */
static int md_text(int x, int y, u32 color, u32 font, const char *s, int maxw)
{
	u32 n = a_len(s);

	md_set_font(font);
	if (maxw)
		while (n && md_run(0, 0, s, n, 0) > maxw)
			n--;
	if (!n)
		return 0;
	gfx_set_color(color);
	return md_run(x, y, s, n, 1);
}

static void md_text_right(int xr, int y, u32 color, const char *s)
{
	md_text(xr - md_width(MF_S, s), y, color, MF_S, s, 0);
}

static void md_text_centre(int x, int w, int y, u32 color, const char *s)
{
	int tw = md_width(MF_S, s);
	md_text(x + (w - tw) / 2, y, color, MF_S, s, 0);
}

/* Long bar text: wrapped at spaces into at most `rows` lines of font S, `step` dots apart; the rest is not drawn (stays inside the bar). */
static void md_wrap(int x, int y, int xmax, int step, u32 rows, u32 color, const char *s)
{
	char ln[132];
	u32 r = 0, n = 0, i, w;

	while (*s == ' ')
		s++;
	while (*s && r < rows) {
		for (w = 0; s[w] && s[w] != ' '; w++)
			;
		if (n && n + 1 + w < sizeof ln) {          /* the word after a space on this line? */
			ln[n] = ' ';
			for (i = 0; i < w; i++)
				ln[n + 1 + i] = s[i];
			ln[n + 1 + w] = 0;
			if (x + md_width(MF_S, ln) <= xmax) {
				n += 1 + w;
				s += w;
				while (*s == ' ')
					s++;
				continue;
			}
			ln[n] = 0;
		}
		if (n) {                                    /* the line is full: draw it, the word starts the next one */
			md_text(x, y + step * (int)r++, color, MF_S, ln, xmax - x);
			n = 0;
			continue;
		}
		for (i = 0; i < w && i + 1 < sizeof ln; i++)
			ln[i] = s[i];
		ln[i] = 0;
		n = i;
		s += w;
		while (*s == ' ')
			s++;
	}
	if (n && r < rows)
		md_text(x, y + step * (int)r, color, MF_S, ln, xmax - x);
}

/* ---- an item as the row shows it (§5, §6) ---- */
enum { MT_FACTORY = BADGE_FACTORY, MT_MOD = BADGE_MOD, MT_APP = BADGE_APP, MT_FPGA = BADGE_FPGA, MT_UNKNOWN = BADGE_NONE };
static const char *const md_caption[4] = { "FACTORY", "FACTORY MOD", "APP", "FPGA APP" };

struct md_row {
	const struct app_info *a;            /* 0 — the built-in "Standard" */
	u32 type;                            /* MT_* */
	u32 blocked;                         /* the second tap does not start (§6 rows 1-3; row 4 — ) */
	const char *problem;                 /* red line 2, or 0 */
	char pbuf[APP_REASON_MAX + APP_PATH_MAX + 48];
};

static u32 md_type(const struct app_info *a)
{
	if (!a)
		return MT_FACTORY;
	if (a->state == AS_NO_INF || (a->state == AS_DAMAGED && a_pre(a->reason, "APP.INF")))
		return MT_UNKNOWN;                   /* APP.INF missing or unreadable: the kind is not known */
	if (a->flags & AF_STOCK_PATCH)
		return MT_MOD;
	return a->n_designs ? MT_FPGA : MT_APP;
}

/* Row of item k: type, problem line, blocked (first matching line of §6 wins). */
static void md_row_info(u32 k, u32 now, struct md_row *r)
{
	u32 it = m_item[k], lv = ldr_batt_level_cached();
	const struct app_info *a = it ? &apps[it - 1] : 0;
	char *d = r->pbuf, *e = r->pbuf + sizeof r->pbuf;

	r->a = a;
	r->type = md_type(a);
	r->blocked = 0;
	r->problem = 0;
	if (!a)
		return;
	if (a->state == AS_DAMAGED) {
		t_cat(t_cat(d, "Damaged: ", e), a->reason, e);
		r->problem = r->pbuf;
		r->blocked = 1;
		return;
	}
	if (a->state == AS_NO_INF) {
		r->problem = "Not fully installed. Install it again from the PC.";
		r->blocked = 1;
		return;
	}
	if (r->type == MT_FPGA && a->dflt < a->n_designs && a->d[a->dflt].st != DS_OK) {
		u8 st = a->d[a->dflt].st;
		d = t_cat(d, st == DS_MISSING ? "FPGA design file missing: " : st == DS_IO ? "FPGA design file cannot be read: "
		                                                            : "FPGA design file does not match: ", e);
		t_cat(d, a->d[a->dflt].path, e);
		r->problem = r->pbuf;
		r->blocked = 1;
		return;
	}
	if (r->type == MT_FPGA && ldr_esp_seen(now) == ES_SEEN_ABSENT) {
		r->problem = "Needs the ESP module, and it does not answer.";
		r->blocked = 1;                      /* CANNOT START from the screen while NO ESP; from the PC
		                                        APP_START is refused by al_load_design as before; unblocked when the module answers */
	} else if (r->type == MT_FPGA && lv <= 10 && lv < AE_BATT_MIN)
		r->problem = "Battery below 50 %: the FPGA design is not loaded.";
	else if (r->type == MT_MOD && lv <= 10 && lv < SP_BATT_MIN)
		r->problem = "Battery below 20 %: not started.";
}

static void md_draw_row(u32 i, u32 now)
{
	u32 k = m_top + i, it = m_item[k];
	int y = M_Y0 + (int)(i * M_H);
	struct md_row r;
	const struct app_info *a;

	md_row_info(k, now, &r);
	a = r.a;
	if ((int)k == m_sel) {
		md_frame(M_X, y + 2, M_W, M_H - 4, 2, MC_AMBER);
		if (r.blocked) {
			md_fill(PLATE_X, y + 4, PLATE_W, M_H - 8, MC_BAD);
			md_text_centre(PLATE_X, PLATE_W, y + 37, MC_WHITE, "CANNOT START");
		} else {
			md_fill(PLATE_X, y + 4, PLATE_W, M_H - 8, MC_AMBER);
			md_text_centre(PLATE_X, PLATE_W, y + 28, MC_BG, "TAP AGAIN");
			md_text_centre(PLATE_X, PLATE_W, y + 46, MC_BG, "TO START");
		}
	}
	if (!a)
		blit_pic(ICON_X, (u32)y + 20, APP_ICON_W, APP_ICON_H, ldr_std_icon);
	else if (a->flags & AF_ICON)
		blit_pic(ICON_X, (u32)y + 20, APP_ICON_W, APP_ICON_H, app_icon[it - 1]);
	else
		md_frame(ICON_X, y + 20, APP_ICON_W, APP_ICON_H, 2, MC_NOICON);
	md_text(TEXT_X, y + 19, r.problem ? MC_GREY : MC_WHITE, MF_L, a ? (a->name[0] ? a->name : a->dir) : "Standard",
	        TEXT_MAX_X - TEXT_X);
	if (r.problem)
		md_text(TEXT_X, y + 50, MC_RED, MF_S, r.problem, TEXT_MAX_X - TEXT_X);
	else
		md_text(TEXT_X, y + 50, MC_GREY, MF_S, a ? a->text : "Factory oscilloscope firmware, unchanged", TEXT_MAX_X - TEXT_X);
	if (r.type == MT_UNKNOWN)
		return;
	blit_pic(BADGE_X, (u32)y + 32, BADGE_W, BADGE_H, ldr_badge[r.type]);
	md_text(CAP_X, y + 25, MC_GREY, MF_S, md_caption[r.type], 0);
	if (!a)
		return;
	{
		int x = CAP_X;
		if (r.type == MT_FPGA && a->dflt < a->n_designs) {
			char l2[APP_KIND_MAX + 8], *d = l2, *e = l2 + sizeof l2;
			d = t_cat(d, a->d[a->dflt].kind, e);
			if (a->n_designs > 1)
				t_dec(t_cat(d, " +", e), a->n_designs - 1u, e);
			if (l2[0])
				x += md_text(CAP_X, y + 45, MC_GREY, MF_S, l2, CAP_MAX_X - CAP_X) + 12;
		}
		if (a->version[0] && x + md_width(MF_S, a->version) <= CAP_MAX_X)
			md_text(x, y + 45, MC_DIM, MF_S, a->version, 0);
	}
}

/* Chevron: 8 rectangles (dx, dy, w, h) relative to (MARK_CX, y0), 32 x 8 dots; i = 0…3 — upper (−4(i+1), 2i, 5, 2), (4i−1, 2i, 5, 2),
 * lower — the same with dy = 2(3−i). */
static void md_chevron(int y0, int up)
{
	int i;

	for (i = 0; i < 4; i++) {
		int dy = up ? 2 * i : 2 * (3 - i);
		md_fill(MARK_CX - 4 * (i + 1), y0 + dy, 5, 2, MC_GREY);
		md_fill(MARK_CX + 4 * i - 1, y0 + dy, 5, 2, MC_GREY);
	}
}

static void md_bar(int y, int h, u32 c, const char *s)
{
	md_fill(M_X, y, M_W, h, c);
	if (s)
		md_text(M_X + 16, y + BAR_TXT, MC_WHITE, MF_S, s, M_W - 24);
}

static void draw_menu(u32 now)
{
	char line[64], *d, *e = line + sizeof line;
	u32 i, lv = ldr_batt_level_cached(), es_st = ldr_esp_seen(now);

	md_fonts_check();
	gfx_target_back();
	md_fill(0, 0, FB_W, FB_H, MC_BG);
	/* header: fixed places, nothing shifts when a value changes */
	d = t_cat(line, "LOADER ", e);
	t_ver(d, LDR_VERSION, e);
	md_text(G_X(1), HDR_Y, MC_WHITE, MF_S, line, 0);
	md_text(HINT_X, HDR_Y, MC_GREY, MF_S, "TAP AN ITEM, TAP IT AGAIN TO START", 0);
	md_text(ESP_X, HDR_Y, MC_GREY, MF_S, es_st == ES_SEEN_OK ? "ESP OK" : es_st == ES_SEEN_ABSENT ? "NO ESP" : "ESP ...", 0);
	if (MD_USB_CONNECTED())
		md_text(PC_X, HDR_Y, MC_GREY, MF_S, "PC", 0);
	d = t_cat(line, "BAT ", e);
	t_cat(t_dec(d, lv * 10u, e), "%", e);
	md_text_right(RIGHT_X, HDR_Y, lv < SP_BATT_MIN ? MC_RED : MC_GREY, line);
	for (i = 0; i < M_ROWS && m_top + i < m_n; i++)
		md_draw_row(i, now);
	if (m_n > M_ROWS) {
		if (m_top)
			md_chevron(MARK_UP_Y, 1);
		if (m_top + M_ROWS < m_n)
			md_chevron(MARK_DN_Y, 0);
		md_fill(THUMB_X, M_Y0 + (int)(M_ROWS * M_H * m_top / m_n), THUMB_W, (int)(M_ROWS * M_H * M_ROWS / m_n), MC_THUMB);
	}
	al_key_sync();                               /* L4-B: the record was removed — the refusal text is not "KEY HELD" */
	if (ldr_key_line()) {                        /* L4-B: "key held" — a line in the menu while there is no decision */
		md_bar(BAR_A_Y, BAR_H, MC_BAD, ldr_key_line());
		if (ldr_key_off_button()) {              /* L4-S return 1 (S-2): source unknown — the POWER OFF button (tap) */
			md_fill(KB_X, BAR_A_Y, KB_W, BAR_H, MC_KEYBTN);
			md_text(KB_X + 24, BAR_A_Y + BAR_TXT, MC_WHITE, MF_S, "POWER OFF", 0);
		}
	} else if (al_msg[0])
		md_bar(BAR_A_Y, BAR_H, al_code ? MC_BAD : MC_OK, al_msg);
	if (msg[0] && 16 + md_width(MF_S, msg) > M_W - 8) {
		/* L2: the outcome is longer than the bar (question texts) — two lines, wrapped at spaces; the build line is not drawn */
		md_bar(BAR_B_Y, 2 * BAR_H, msg_bad ? MC_BAD : MC_OK, 0);
		md_wrap(M_X + 16, BAR_B_Y + BAR_TXT, M_X + M_W - 8, BAR_H, 2, MC_WHITE, msg);
	} else {
		if (msg[0])
			md_bar(BAR_B_Y, BAR_H, msg_bad ? MC_BAD : MC_OK, msg);
		md_text(G_X(1), FOOT_Y, MC_DIM, MF_S, PLUGIN_BUILD, 0);
		if (m_n > M_ROWS) {
			d = t_cat(line, "ITEMS ", e);
			d = t_cat(t_dec(d, m_top + 1, e), "-", e);
			d = t_cat(t_dec(d, m_top + M_ROWS, e), " OF ", e);
			t_dec(d, m_n, e);
			md_text_right(RIGHT_X, FOOT_Y, MC_DIM, line);
		}
	}
	md_font_restore();                           /* F1: the font found at menu entry is selected again */
}

/* -> item number under the point, −1 none; −4 — the POWER OFF button of the "key held" line (L4-S return 1, S-2). */
static int menu_hit(u32 x, u32 y)
{
	u32 i;

	if (ldr_key_off_button() && x >= KB_X && x < KB_X + KB_W && y >= BAR_A_Y && y < BAR_A_Y + BAR_H)
		return -4;
	for (i = 0; i < M_ROWS && m_top + i < m_n; i++)
		if (x >= M_X && x < M_X + M_W && y >= M_Y0 + i * M_H && y < M_Y0 + (i + 1) * M_H)
			return (int)(m_top + i);
	return -1;
}

/* A tap (released, finger moved less than MT_DRAG_MIN) at item h (menu_hit). -> item number to start now, or −1. Tap on an item —
 * selected for SEL_MS; the second tap on the same item within SEL_MS — start (now, or m_go when the ESP module window is open —
 * N-1, R-A8); a blocked item (§6 rows 1-4) does not start, the selection stays; tap outside the list — the selection is dropped. */
static int menu_on_tap(u32 now, int h)
{
	struct md_row r;

	if (h == -4) {
		ldr_key_off_tap();                       /* L4-S return 1 (S-2): "power off" — the decision of the person at the device */
		return -1;
	}
	if (h < 0) {
		m_sel = -1;
		return -1;
	}
	if (h == m_sel && now - m_sel_t <= SEL_MS) {
		md_row_info((u32)h, now, &r);
		if (r.blocked)
			return -1;
		m_sel = -1;
		if (!menu_tap_now(now)) {
			m_go = h;                            /* the ESP module window is still open: start — as soon as it closes (N-1); L4-A: or
			                                        a PC reply over Wi-Fi is still going out — it first */
			return -1;
		}
		return h;
	}
	m_sel = h;
	m_sel_t = now;
	return -1;
}
