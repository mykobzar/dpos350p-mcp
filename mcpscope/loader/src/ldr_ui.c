/* Screens of loader 3.0.0 on the FNIRSI style kit: see ldr_ui.h.
 * The kit (src/fnui/, unchanged copy) composes strips into ui_strip[]; ui_send() copies a finished strip into the back frame
 * buffer, clipped to FB_W x FB_H; gfx_present() of the caller then shows it.
 * A translation unit of its own: loader.c has short macros (proto.c: tx) that collide with names of the kit headers.
 * The same file is built for the PC (host/fnui_host.c, FNUI_HOST), which writes the pictures.
 *
 * Calls through pointers in the kit (fn_core.c draw, send): fn_config.send and the draw argument of fn_frame / fn_update are
 * set only here, to ui_send and ui_screen.
 *
 * FN_APPS_* are the measures of the style tokens. */
#include "ldr_ui.h"
#include "fn_ui.h"
#include "fn_priv.h"
#include "fn_fonts.h"
#include "ldr_ui_data.h"
#ifndef FNUI_HOST
#include "fw2.h"                             /* FW_FB_BACK, FB_W, FB_H, FB_STRIDE */
#define FNUI_FB ((uintptr_t)FW_FB_BACK)
#endif

#define UI_STRIP_ROWS  64
#ifndef LDR_UI_OPS
#define LDR_UI_OPS     7200                  /* both display lists: one entry per letter and fill (worst screen: host tests) */
#endif
#define UI_ABOUT_LINES 2800                  /* more than LDR_UI_ABOUT_MAX bytes can make */
#define UI_LINE        256                   /* bytes of one composed line, with the final 0 */

#define TOP     FN_APPS_TOP
#define PAD     FN_APPS_PAD
#define PX      FN_APPS_PANEL_X
#define PW      FN_APPS_PANEL_W
#define PANEL_H (596 - TOP - 24)
#define F15     (c->cfg.font[FN_F_TEXT15])
#define LB      (c->cfg.font[FN_F_TEXT17])
#define TX      (c->cfg.font[FN_F_TEXT20])

static uint16_t ui_strip[FB_W * UI_STRIP_ROWS];
static fn_op ui_ops[LDR_UI_OPS];
static fn_ctx ui_ctx;
static uint8_t ui_ready, ui_shown;
/* lines of the about text, set by about_wrap() for one call of the public functions */
static struct { uint16_t off; uint8_t len; } about_line[UI_ABOUT_LINES];
static int about_n;

/* ------------------------------------------------------------------------------------------------ frame buffer */
/* w*h pixels, rows from the top, at (x, y); only the part inside the frame buffer is written. */
static void ui_send(void *user, int x, int y, int w, int h, const uint16_t *px)
{
	int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y, x1 = x + w > FB_W ? FB_W : x + w, y1 = y + h > FB_H ? FB_H : y + h, xx, yy;

	(void)user;
	for (yy = y0; yy < y1; yy++) {
		const uint16_t *s = px + (yy - y) * w + (x0 - x);
		volatile uint16_t *d = (volatile uint16_t *)(FNUI_FB + (uint32_t)yy * FB_STRIDE + (uint32_t)x0 * 2u);

		for (xx = x0; xx < x1; xx++)
			*d++ = *s++;
	}
}

static const fn_config ui_cfg = {
	.w = FB_W, .h = FB_H, .cls = FN_CLASS_T, .theme = FN_DARK, .buf = ui_strip, .buf_px = FB_W * UI_STRIP_ROWS,
	.ops = ui_ops, .ops_n = LDR_UI_OPS, .send = ui_send,
	.font = { [FN_F_TEXT15] = &fn_font_text15, [FN_F_TEXT17] = &fn_font_text17, [FN_F_TEXT20] = &fn_font_text20 },
};

static int ui_init(void)
{
	if (!ui_ready && !fn_init(&ui_ctx, &ui_cfg))
		ui_ready = 1;
	return ui_ready;
}

/* ------------------------------------------------------------------------------------------------ text */
/* n bytes of s as one line: control characters as spaces; at most UI_LINE-4 bytes (room for "..."). */
static int copy_line(char *d, const char *s, int n)
{
	int i;

	if (n > UI_LINE - 4)
		n = UI_LINE - 4;
	for (i = 0; i < n; i++)
		d[i] = (unsigned char)s[i] < 32 ? ' ' : s[i];
	d[i] = 0;
	return i;
}

static int width_n(const fn_font_t *f, const char *s, int n)
{
	char b[UI_LINE];

	copy_line(b, s, n);
	return fn_text_width(f, b);
}

static int slen(const char *s)
{
	int n = 0;

	while (s && s[n])
		n++;
	return n;
}

/* Cut b (n bytes) and put "..." behind it so that it fits w. */
static void dots(const fn_font_t *f, char *b, int n, int w)
{
	for (;;) {
		while (n > 0 && b[n - 1] == ' ')
			n--;
		b[n] = '.', b[n + 1] = '.', b[n + 2] = '.', b[n + 3] = 0;
		if (!n || fn_text_width(f, b) <= w)
			return;
		do
			n--;
		while (n > 0 && (b[n] & 0xc0) == 0x80);
	}
}

/* One line of a caller's string in font f and w pixels: whole, or cut with "...". */
static const char *cut(const fn_font_t *f, const char *s, int w, char *b)
{
	int n = copy_line(b, s ? s : "", slen(s));

	if (fn_text_width(f, b) > w || (s && s[n]))
		dots(f, b, n, w);
	return b;
}

static void line_text(fn_ctx *c, const fn_font_t *f, int x, int y, const char *s, int w, fn_role fg, fn_role bg, int align)
{
	char b[UI_LINE];

	fn_text(c, f, x, y, cut(f, s, w, b), fg, bg, align);
}

static int is_space(char ch) { return (unsigned char)ch <= ' '; }
static int is_digit(char ch) { return ch >= '0' && ch <= '9'; }
static int is_alpha(char ch) { return (ch | 32) >= 'a' && (ch | 32) <= 'z'; }

/* First line of s..s+n (n > 0, s[0] not a space) that fits w: its length, and *next = start of the rest (n at the end).
 * glue: no break between a word that ends in a digit and a word (100 Hz-1 MHz stays whole), as long as that fits.
 * A word wider than the line is broken between characters. */
static int wrap1(const fn_font_t *f, const char *s, int n, int w, int glue, int *next)
{
	int best = -1, i = 0, k;

	for (;;) {
		while (i < n && !is_space(s[i]))
			i++;
		if (glue && i + 1 < n && i > 0 && is_digit(s[i - 1]) && is_alpha(s[i + 1])) {
			i++;
			continue;
		}
		if (i > UI_LINE - 6 || width_n(f, s, i) > w)
			break;
		best = i;
		if (i >= n)
			break;
		i++;
	}
	if (best < 0 && glue)
		return wrap1(f, s, n, w, 0, next);
	if (best < 0) {
		for (k = 1; k < n && k < UI_LINE - 6 && !is_space(s[k]); k++) {
			int e = k + 1;

			while (e < n && (s[e] & 0xc0) == 0x80)
				e++;
			if (width_n(f, s, e) > w)
				break;
		}
		while (k < n && (s[k] & 0xc0) == 0x80)
			k++;
		best = k;
	}
	for (k = best; k < n && is_space(s[k]); k++)
		;
	*next = k;
	while (best > 0 && is_space(s[best - 1]))
		best--;
	return best;
}

/* Wrapped text: at most `lines` lines, the last one ends in "..." when more follows.  Returns the lines used.
 * c == 0: only counts (f is then the font). */
static int para(fn_ctx *c, const fn_font_t *f, int x, int y, int pitch, int w, int lines, int glue, const char *s,
                fn_role fg, fn_role bg)
{
	int n = slen(s), p = 0, i;
	char b[UI_LINE];

	for (i = 0; i < lines; i++) {
		int len, next;

		while (p < n && is_space(s[p]))
			p++;
		if (p >= n)
			break;
		len = wrap1(f, s + p, n - p, w, glue, &next);
		len = copy_line(b, s + p, len);
		p += next;
		if (i == lines - 1 && p < n)
			dots(f, b, len, w);
		if (c)
			fn_text(c, f, x, y + pitch * i, b, fg, bg, FN_LEFT);
	}
	return i;
}

static void about_push(int off, int len)
{
	if (about_n < UI_ABOUT_LINES) {
		about_line[about_n].off = (uint16_t)off;
		about_line[about_n].len = (uint8_t)len;
		about_n++;
	}
}

/* The about text as lines of the 15 px face in w pixels; an empty line between paragraphs. */
static void about_wrap(const fn_font_t *f, const char *s, int n, int w)
{
	int p = 0;

	about_n = 0;
	if (!s)
		return;
	if (n > LDR_UI_ABOUT_MAX)
		n = LDR_UI_ABOUT_MAX;
	while (p < n) {
		int nl = 0, q, k;

		for (; p < n && is_space(s[p]); p++)
			nl += s[p] == '\n';
		if (p >= n)
			break;
		if (nl >= 2 && about_n)
			about_push(p, 0);
		for (q = p; q < n; q++) {            /* end of the paragraph: a line with nothing but spaces */
			if (s[q] != '\n')
				continue;
			for (k = q + 1; k < n && is_space(s[k]) && s[k] != '\n'; k++)
				;
			if (k < n && s[k] == '\n')
				break;
		}
		while (p < q) {
			int next, len = wrap1(f, s + p, q - p, w, 1, &next);

			about_push(p, len);
			p += next;
		}
	}
}

/* ------------------------------------------------------------------------------------------------ numbers, icons */
/* A whole number in `cells` digit cells, leading cells blank, then the unit.  Returns the field's left edge. */
static void num(fn_ctx *c, const fn_font_t *f, int x, int y, int v, int cells, const char *unit, fn_role col, fn_role ucol,
                fn_role bg, int align)
{
	fn_numval n;
	fn_numfmt nf;

	fn_fmt_fixed(&n, v, cells, 0, 1);
	n.unit = unit;
	fn_numfmt_init(&nf, f, col, bg);
	nf.ucol = ucol;
	nf.align = (uint8_t)align;
	fn_num(c, &nf, x, y, &n);
}

/* A 4-bit picture of side x side pixels in colour fg on the fill bg; coverage 0 leaves the pixel.  Its entry in the
 * display list depends on the bytes, not on the address. */
static void icon(fn_ctx *c, const uint8_t *bits, int side, int x, int y, fn_role bg, fn_role fg)
{
	const uint16_t *mid = 0;
	uint16_t fgc = c->col[fg];
	int i, xx, yy;

	if (c->pass) {
		uint32_t h = FN__H0;

		for (i = 0; i < side * side / 2; i++)
			h = (h ^ bits[i]) * 16777619u;
		fn__op(c, x, y, side, side, fn__h(fn__h(fn__h(FN__H0, 6), h), (uint32_t)bg << 8 | (uint32_t)fg));
		return;
	}
	if (y >= c->cy + c->ch || y + side <= c->cy || x >= c->cx + c->cw || x + side <= c->cx)
		return;
	for (i = 0; i < (int)(sizeof ui_shade / sizeof ui_shade[0]); i++)
		if (ui_shade[i].bg == bg && ui_shade[i].fg == fg)
			mid = ui_shade[i].mid;
	for (yy = 0; yy < side; yy++) {
		if (y + yy < c->cy || y + yy >= c->cy + c->ch)
			continue;
		for (xx = 0; xx < side; xx++) {
			unsigned v = bits[(yy * side + xx) >> 1];

			v = xx & 1 ? v & 15u : v >> 4;
			if (!v)
				continue;
			fn__put(c, x + xx, y + yy, v == 15 || !mid ? fgc : mid[v - 1]);
		}
	}
}

/* ------------------------------------------------------------------------------------------------ header, tiles */
static int ceil4(int v) { return (v + 3) & ~3; }

static int chip(fn_ctx *c, const char *word, fn_role fill, fn_role text, int x)
{
	int w = ceil4(fn_text_width(LB, word) + 20);

	x -= w + 4;
	fn_fill(c, x, FN_APPS_HEADER_Y, w, FN_APPS_HEADER_H, fill);
	fn_label(c, LB, x + w / 2, FN_APPS_HEADER_Y, FN_APPS_HEADER_H, word, text, fill, FN_CENTER, 0);
	return x;
}

static void header(fn_ctx *c, const ldr_ui_state *s)
{
	const int y = FN_APPS_HEADER_Y, h = FN_APPS_HEADER_H, w = 84;
	int low = s->bat < 20, x = 1018 - w;
	fn_role fill = low ? FN_ERROR : FN_ZONE1, col = low ? FN_ON_STATE : FN_TEXT;
	int tx = fn_text(c, F15, 8, y + 7, "Loader ", FN_TEXT_OFF, FN_BG, FN_LEFT);

	line_text(c, F15, tx, y + 7, s->version, 400, FN_TEXT_OFF, FN_BG, FN_LEFT);
	fn_fill(c, x, y, w, h, fill);
	num(c, LB, x + w - 10, fn_ty(LB, y, h), s->bat, 3, "%", col, low ? FN_ON_STATE : FN_TEXT2, fill, FN_RIGHT);
	if (s->module == LDR_UI_MODULE_STARTING)
		x = chip(c, "Module starts", FN_ZONE2, FN_TEXT, x);
	else if (s->module == LDR_UI_MODULE_ABSENT)
		x = chip(c, "No module", FN_WARN, FN_ON_WARN, x);
	if (s->pc)
		chip(c, "PC", FN_ZONE1, FN_TEXT2, x);
}

typedef struct { int x, y, w, h; } box_t;

static int paged(const ldr_ui_state *s) { return s->pages > 1; }

static box_t place(const ldr_ui_state *s, int i)
{
	int x0 = paged(s) ? 4 + FN_APPS_PAGE_KEY + 4 : 4, x1 = paged(s) ? 1018 - FN_APPS_PAGE_KEY - 4 : 1018;
	int w = (x1 - x0 - 3 * FN_APPS_GAP) / FN_APPS_COLS / 2 * 2, h = (596 - TOP - FN_APPS_GAP) / FN_APPS_ROWS, cx = i % FN_APPS_COLS;
	box_t b = { x0 + cx * (w + FN_APPS_GAP), TOP + i / FN_APPS_COLS * (h + FN_APPS_GAP), w, h };

	if (cx == FN_APPS_COLS - 1)
		b.w = x1 - b.x;
	return b;
}

static int n_tiles(const ldr_ui_state *s) { return s->n_tiles > LDR_UI_TILES ? LDR_UI_TILES : s->n_tiles; }

static const uint8_t *tile_icon(const ldr_ui_tile *t) { return t->icon ? t->icon : ui_icon_none; }
static fn_role tile_color(const ldr_ui_tile *t) { return (fn_role)(FN_APP0 + (t->color & 7)); }

/* The name in the 20 px face if it fits w, else in the 17 px face, cut with "..." if wider than that. */
static const fn_font_t *name_fit(fn_ctx *c, const char *name, int w, char *b)
{
	cut(LB, name, w, b);
	return fn_text_width(TX, b) <= w ? TX : LB;
}

static void progress(fn_ctx *c, const ldr_ui_state *s, box_t t, fn_role bg, fn_role col)
{
	int px = t.x + PAD, pw = t.w - 2 * PAD, py = t.y + FN_APPS_PROG_Y, v = s->prog > 1000 ? 1000 : s->prog, bw = pw & ~3;
	const char *word = s->prog_mode == LDR_UI_P_WAIT ? "Module starts" : s->prog_mode == LDR_UI_P_BUSY ? "Module busy"
	                 : s->prog_mode == LDR_UI_P_LOAD || s->prog_mode == LDR_UI_P_LOADING ? "Loading" : "Starting";

	line_text(c, LB, px, py, word, pw - 56, col, bg, FN_LEFT);
	if (s->prog_mode == LDR_UI_P_WAIT)
		num(c, LB, px + pw, py, s->secs, 2, "s", col, col, bg, FN_RIGHT);
	else if (s->prog_mode == LDR_UI_P_LOAD)
		num(c, LB, px + pw, py, (v + 5) / 10, 3, "%", col, col, bg, FN_RIGHT);
	fn_fill(c, px, py + 26, bw, FN_BAR_H, FN_BG);
	v = bw * v / 1000 & ~3;
	if (v)
		fn_fill(c, px, py + 26, v, FN_BAR_H, FN_ON_SEL);
}

static void marks(fn_ctx *c, int x, int y, unsigned m, fn_role col)
{
	static const char word[4][5] = { "MOD", "APP", "FPGA", "DATA" };
	int i;

	for (i = 0; i < 4; i++)
		if (m & 1u << i) {
			int w = ceil4(fn_text_width(F15, word[i]) + 14);

			fn_fill(c, x, y, w, FN_APPS_MARK_H, FN_BG);
			fn_text(c, F15, x + w / 2, y + 5, word[i], col, FN_BG, FN_CENTER);
			x += w + FN_APPS_MARK_GAP;
		}
}

static void tile(fn_ctx *c, const ldr_ui_state *s, int i)
{
	const ldr_ui_tile *it = &s->tile[i];
	box_t t = place(s, i);
	int starting = s->starting == i + 1, pressed = s->press.kind == LDR_UI_TILE && s->press.index == i;
	int off = !pressed && !starting && (it->reason || s->starting);
	fn_role fill = pressed ? FN_EDIT : off ? FN_ZONE1 : tile_color(it);
	fn_role col = pressed ? FN_ON_EDIT : off ? FN_TEXT_OFF : FN_ON_SEL;
	const int k = FN_APPS_INFO, w = t.w - 2 * PAD;
	const fn_font_t *nf;
	char b[UI_LINE];

	fn_tile(c, t.x, t.y, t.w, t.h, fill);
	icon(c, tile_icon(it), FN_APPS_ICON, t.x + PAD, t.y + PAD, fill, col);
	nf = name_fit(c, it->name, w, b);
	fn_text(c, nf, t.x + PAD, t.y + FN_APPS_NAME_Y + TX->cap - nf->cap, b, col, fill, FN_LEFT);
	if (starting) {
		progress(c, s, t, fill, col);
	} else {
		if (it->reason && off)
			line_text(c, F15, t.x + PAD, t.y + FN_APPS_TEXT_Y, it->reason, w, FN_TEXT2, fill, FN_LEFT);
		else
			para(c, F15, t.x + PAD, t.y + FN_APPS_TEXT_Y, FN_APPS_TEXT_PITCH, w, FN_APPS_TEXT_LINES, 1,
			     it->text && it->text[0] ? it->text : "No description", col, fill);
		marks(c, t.x + PAD, t.y + t.h - PAD - FN_APPS_MARK_H, it->marks, off ? FN_TEXT_OFF : FN_TEXT);
	}
	fn_fill(c, t.x + t.w - k, t.y, k, k, FN_BG);           /* the "i" key: its own dark corner */
	fn_text(c, TX, t.x + t.w - k / 2, t.y + 12, "i", FN_TEXT, FN_BG, FN_CENTER);
}

static int has_key(const ldr_ui_state *s, int kind)
{
	return paged(s) && (kind == LDR_UI_PREV ? s->page > 0 : s->page + 1 < s->pages);
}

static box_t page_box(int kind)
{
	box_t b = { kind == LDR_UI_PREV ? 4 : 1018 - FN_APPS_PAGE_KEY, TOP, FN_APPS_PAGE_KEY, 596 - TOP };

	return b;
}

static void page_key(fn_ctx *c, const ldr_ui_state *s, int kind)
{
	box_t k = page_box(kind);
	int pressed = s->press.kind == kind, xx = k.x + k.w / 2 - 2, ty = 596 - 40;
	fn_role fill = pressed ? FN_EDIT : FN_ZONE1, col = pressed ? FN_ON_EDIT : FN_TEXT, col2 = pressed ? FN_ON_EDIT : FN_TEXT2;
	char b[8];
	int n = 0, v = s->pages;

	fn_fill(c, k.x, k.y, k.w, k.h, fill);
	icon(c, kind == LDR_UI_PREV ? ui_icon_prev : ui_icon_next, 48, k.x + 8, k.y + k.h / 2 - 24, fill, col);
	b[n++] = ' ', b[n++] = '/', b[n++] = ' ';
	if (v >= 100)
		b[n++] = (char)('0' + v / 100);
	if (v >= 10)
		b[n++] = (char)('0' + v / 10 % 10);
	b[n++] = (char)('0' + v % 10);
	b[n] = 0;
	fn_text(c, LB, xx, ty, b, col2, fill, FN_LEFT);
	v = s->page + 1;
	num(c, LB, xx, ty, v, v >= 100 ? 3 : v >= 10 ? 2 : 1, 0, col, col2, fill, FN_RIGHT);
}

/* ------------------------------------------------------------------------------------------------ message fields */
static fn_role kind_fill(int kind) { return kind == LDR_UI_ERROR ? FN_ERROR : kind == LDR_UI_WARN ? FN_WARN : FN_ZONE2; }
static fn_role kind_text(int kind) { return kind == LDR_UI_ERROR ? FN_ON_STATE : kind == LDR_UI_WARN ? FN_ON_WARN : FN_TEXT; }

/* At most two lines of f, centred in a field of height 64 at y. */
static void field_text(fn_ctx *c, const fn_font_t *f, int x, int y, int pitch, int w, const char *s, fn_role fg, fn_role bg)
{
	int n = para(0, f, 0, 0, 0, w, 2, 0, s, fg, bg);

	if (n)
		para(c, f, x, y + (FN_APPS_MSG_H - f->cap - pitch * (n - 1)) / 2, pitch, w, 2, 0, s, fg, bg);
}

#define HELD_KEY_X 770
#define HELD_KEY_W 160

static void held_field(fn_ctx *c, const ldr_ui_state *s)
{
	const int w = 926, bw = s->held_key ? 164 : 0;

	fn_fill(c, 4, 4, w, FN_APPS_MSG_H, FN_WARN);
	field_text(c, TX, 20, 4, 30, w - bw - 32, s->held_msg, FN_ON_WARN, FN_WARN);
	if (s->held_key) {
		fn_fill(c, HELD_KEY_X, 4, HELD_KEY_W, FN_APPS_MSG_H, FN_ZONE1);
		line_text(c, TX, HELD_KEY_X + 80, fn_ty(TX, 4, FN_APPS_MSG_H), s->held_key, HELD_KEY_W - 16, FN_TEXT, FN_ZONE1, FN_CENTER);
	}
}

static void message(fn_ctx *c, const ldr_ui_state *s)
{
	fn_role fill = kind_fill(s->msg_kind);

	fn_fill(c, 4, 4, 1014, FN_APPS_MSG_H, fill);
	field_text(c, TX, 4 + 16, 4, 30, 1014 - 32, s->msg, kind_text(s->msg_kind), fill);
}

/* A warning field over the width of a panel. */
static void warn_field(fn_ctx *c, int y, int kind, const char *s)
{
	fn_role fill = kind_fill(kind);

	fn_fill(c, PX + 16, y, PW - 32, FN_APPS_MSG_H, fill);
	field_text(c, LB, PX + 28, y, 26, PW - 56, s, kind_text(kind), fill);
}

/* ------------------------------------------------------------------------------------------------ "i" panel */
static const box_t info_back = { PX + 16, TOP + PANEL_H - 80, 200, 64 };
static const box_t info_start = { PX + 224, TOP + PANEL_H - 80, PW - 240, 64 };

typedef struct { int top, shown, first; } about_t;

/* Place of the about text under the rows; about_wrap() was called. */
static about_t about_place(const ldr_ui_info *p)
{
	about_t a;
	int bot = TOP + PANEL_H - 80 - (p->block ? 80 : 0) - 8;

	a.top = TOP + 156 + 40 * (p->data ? 4 : 3) + 16;
	a.shown = (bot - a.top - 15) / FN_APPS_TEXT_PITCH + 1;
	a.first = about_n > a.shown ? about_n - a.shown : 0;
	if (p->about_first < a.first)
		a.first = p->about_first;
	return a;
}

/* The scroll mark's height and the touch area of the text. */
static box_t about_box(const ldr_ui_info *p, about_t a)
{
	int top = a.top & ~3, hh = (TOP + PANEL_H - 80 - (p->block ? 80 : 0) - 8 - a.top) & ~3, th = hh < 60 ? 60 : hh;
	box_t b = { PX + 16, top + hh - th, PW - 32, th };

	return b;
}

static void panel_key(fn_ctx *c, box_t k, const char *word, int pressed)
{
	fn_role fill = pressed ? FN_EDIT : FN_ZONE1, col = pressed ? FN_ON_EDIT : FN_TEXT;

	fn_fill(c, k.x, k.y, k.w, k.h, fill);
	fn_text(c, TX, k.x + k.w / 2, fn_ty(TX, k.y, k.h), word, col, fill, FN_CENTER);
}

static void info_panel(fn_ctx *c, const ldr_ui_state *s)
{
	const ldr_ui_info *p = &s->info;
	const ldr_ui_tile *it = &p->item;
	const int x = PX, y = TOP, w = PW;
	const char *lab[4] = { "Type", "Version", "FPGA design", "Extra data" };
	const char *val[4];
	const fn_font_t *nf;
	char b[UI_LINE];
	about_t a;
	int i;

	fn_fill(c, x, y, w, PANEL_H, FN_ZONE2);
	fn_fill(c, x + 16, y + 16, 120, 120, tile_color(it));
	icon(c, tile_icon(it), FN_APPS_ICON, x + 28, y + 28, tile_color(it), FN_ON_SEL);
	nf = name_fit(c, it->name, w - 168, b);
	fn_text(c, nf, x + 152, y + 24 + TX->cap - nf->cap, b, FN_TEXT, FN_ZONE2, FN_LEFT);
	para(c, F15, x + 152, y + 58, 24, w - 168, 3, 1, it->text && it->text[0] ? it->text : "No description", FN_TEXT2, FN_ZONE2);
	val[0] = p->type, val[1] = p->version, val[2] = p->design, val[3] = p->data;
	for (i = 0; i < (p->data ? 4 : 3); i++) {
		int ry = y + 156 + 40 * i;

		fn_label(c, LB, x + 16, ry, 40, lab[i], FN_TEXT2, FN_ZONE2, FN_LEFT, TX);
		line_text(c, TX, x + 200, fn_ty(TX, ry, 40), val[i], w - 216, FN_TEXT, FN_ZONE2, FN_LEFT);
	}
	a = about_place(p);
	for (i = 0; i < a.shown && a.first + i < about_n; i++) {
		int n = about_line[a.first + i].len;

		if (!n)
			continue;
		copy_line(b, p->about + about_line[a.first + i].off, n);
		fn_text(c, F15, x + 16, a.top + FN_APPS_TEXT_PITCH * i, b, FN_TEXT, FN_ZONE2, FN_LEFT);
	}
	if (about_n > a.shown) {
		int hh = (TOP + PANEL_H - 80 - (p->block ? 80 : 0) - 8 - a.top) & ~3;

		fn_scroll(c, x + w - 20, a.top & ~3, hh, a.first, a.shown, about_n, FN_ZONE2);
	}
	panel_key(c, info_back, "Back", s->press.kind == LDR_UI_BACK);
	if (p->block)
		warn_field(c, info_back.y - 80, p->block_kind, p->block);
	else
		panel_key(c, info_start, "Start", s->press.kind == LDR_UI_START);
}

/* ------------------------------------------------------------------------------------------------ question, work, notice */
typedef struct { int y, h, n_body, ry, cy, wy, by; } ask_t;

static ask_t ask_layout(const fn_font_t *lb, const ldr_ui_ask *q)
{
	ask_t g;
	int n, rows = (q->label[0] != 0) + (q->label[1] != 0), yy, end;

	g.n_body = para(0, lb, 0, 0, 0, PW - 32, 4, 0, q->body, FN_TEXT, FN_BG);
	n = g.n_body + (q->line != 0);
	yy = 56 + 26 * n;
	g.ry = rows ? (yy + 4) & ~3 : 0;
	if (rows)
		yy = g.ry + 40 * rows;
	end = yy - (n && !rows ? 6 : 0) + (n || rows ? 0 : -10);
	g.cy = yy + (rows ? 8 : 20);
	if (q->has_secs)
		end = g.cy + 20;
	g.wy = q->warn ? (end + 19) & ~3 : 0;
	if (q->warn)
		end = g.wy + 64;
	g.by = q->left ? (q->warn ? end + 16 : (end + 52) & ~3) : 0;
	g.h = q->left ? g.by + 64 + 16 : end + 16;
	g.h = ceil4(g.h);
	g.by = g.h - 80;
	g.y = (300 - g.h / 2) & ~3;
	return g;
}

static box_t ask_key_box(const ask_t *g, int right)
{
	box_t b = { right ? PX + 316 : PX + 16, g->y + g->by, right ? 290 : 292, 64 };

	return b;
}

/* A key label, in the 20 px face if it fits w, else in the 17 px face, centred in a place h high. */
static void fit_label(fn_ctx *c, int x, int y, int h, const char *s, int w, fn_role col, fn_role bg)
{
	const fn_font_t *f = s && fn_text_width(TX, s) <= w ? TX : LB;

	line_text(c, f, x, fn_ty(f, y, h), s, w, col, bg, FN_CENTER);
}

static void ask_panel(fn_ctx *c, const ldr_ui_state *s)
{
	const ldr_ui_ask *q = &s->ask;
	ask_t g = ask_layout(LB, q);
	const int x = PX, y = g.y;
	int i, r = 0;

	fn_fill(c, x, y, PW, g.h, FN_ZONE2);
	line_text(c, TX, x + 16, y + 20, q->title, PW - 32, FN_TEXT, FN_ZONE2, FN_LEFT);
	para(c, LB, x + 16, y + 56, 26, PW - 32, 4, 0, q->body, FN_TEXT2, FN_ZONE2);
	if (q->line)
		line_text(c, LB, x + 16, y + 56 + 26 * g.n_body, q->line, PW - 32, FN_TEXT, FN_ZONE2, FN_LEFT);
	for (i = 0; i < 2; i++)
		if (q->label[i]) {
			int ry = y + g.ry + 40 * r++;

			fn_label(c, LB, x + 16, ry, 40, q->label[i], FN_TEXT2, FN_ZONE2, FN_LEFT, TX);
			line_text(c, TX, x + 200, fn_ty(TX, ry, 40), q->value[i], PW - 216, FN_TEXT, FN_ZONE2, FN_LEFT);
		}
	if (q->has_secs) {
		int xx = fn_text(c, LB, x + 16, y + g.cy + 3, "No answer cancels in", FN_TEXT2, FN_ZONE2, FN_LEFT);

		num(c, TX, xx + 8, y + g.cy, q->secs, 2, "s", FN_TEXT, FN_TEXT2, FN_ZONE2, FN_LEFT);
	}
	if (q->warn)
		warn_field(c, y + g.wy, q->warn_kind, q->warn);
	if (q->left) {
		box_t l = ask_key_box(&g, 0), k = ask_key_box(&g, 1);
		int held = q->held > 1000 ? 1000 : q->held;
		fn_role col = q->dead ? FN_TEXT_OFF : FN_TEXT;

		fn_fill(c, l.x, l.y, l.w, l.h, FN_ZONE1);
		fit_label(c, l.x + 146, l.y, 64, q->left, 276, col, FN_ZONE1);
		fn_fill(c, k.x, k.y, k.w, k.h, held ? FN_EDIT : FN_ZONE1);
		fit_label(c, k.x + k.w / 2, k.y, held ? 56 : 64, q->right, k.w - 16, held ? FN_ON_EDIT : col, held ? FN_EDIT : FN_ZONE1);
		if (held) {
			int fw = k.w * held / 1000 & ~3;

			fn_fill(c, k.x, k.y + 56, fw < 4 ? 4 : fw, 8, FN_ACCENT);
		}
	}
}

/* ------------------------------------------------------------------------------------------------ screen, hit test */
static void ui_screen(fn_ctx *c, void *user)
{
	const ldr_ui_state *s = user;
	int i;

	header(c, s);
	for (i = 0; i < n_tiles(s); i++)
		tile(c, s, i);
	if (has_key(s, LDR_UI_PREV))
		page_key(c, s, LDR_UI_PREV);
	if (has_key(s, LDR_UI_NEXT))
		page_key(c, s, LDR_UI_NEXT);
	if (s->held_msg)
		held_field(c, s);
	if (s->msg)
		message(c, s);
	if (s->panel == LDR_UI_PANEL_INFO)
		info_panel(c, s);
	else if (s->panel == LDR_UI_PANEL_ASK)
		ask_panel(c, s);
}

static void ui_prepare(const ldr_ui_state *s)
{
	const ldr_ui_info *p = &s->info;

	about_n = 0;
	if (s->panel == LDR_UI_PANEL_INFO)
		about_wrap(ui_ctx.cfg.font[FN_F_TEXT15], p->about, p->about_len, PW - 48);
}

uint32_t ldr_ui_draw(const ldr_ui_state *s)
{
	if (!ui_init())
		return 0;
	ui_prepare(s);
	if (ui_shown)
		return fn_update(&ui_ctx, ui_screen, (void *)(uintptr_t)s);
	fn_frame(&ui_ctx, ui_screen, (void *)(uintptr_t)s);
	ui_shown = 1;
	return ui_ctx.st_px;
}

void ldr_ui_invalidate(void) { ui_shown = 0; }

void ldr_ui_about(const ldr_ui_state *s, int *lines, int *shown)
{
	*lines = *shown = 0;
	if (!ui_init() || s->panel != LDR_UI_PANEL_INFO)
		return;
	ui_prepare(s);
	if (about_n) {
		*lines = about_n;
		*shown = about_place(&s->info).shown;
	}
}

static int in(box_t b, int x, int y) { return x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h; }

static ldr_ui_hit_t hit(int kind, int index)
{
	ldr_ui_hit_t h = { (uint8_t)kind, (uint8_t)index };

	return h;
}

ldr_ui_hit_t ldr_ui_hit(const ldr_ui_state *s, int x, int y)
{
	const ldr_ui_hit_t none = { LDR_UI_NONE, 0 };
	const int kt = FN_APPS_INFO_TOUCH;
	int i;

	if (!ui_init())
		return none;
	if (s->panel == LDR_UI_PANEL_ASK) {
		ask_t g = ask_layout(ui_ctx.cfg.font[FN_F_TEXT17], &s->ask);

		if (s->ask.left && in(ask_key_box(&g, 0), x, y))
			return hit(LDR_UI_LEFT, 0);
		if (s->ask.left && in(ask_key_box(&g, 1), x, y))
			return hit(LDR_UI_RIGHT, 0);
		return none;
	}
	if (s->panel == LDR_UI_PANEL_INFO) {
		const ldr_ui_info *p = &s->info;

		if (in(info_back, x, y))
			return hit(LDR_UI_BACK, 0);
		if (!p->block && in(info_start, x, y))
			return hit(LDR_UI_START, 0);
		if (x < PX + 16 || x >= PX + PW - 16 || y < TOP + 156 || y >= info_back.y)
			return none;                       /* outside the place of the about text: no wrapping needed */
		ui_prepare(s);
		if (about_n) {
			about_t a = about_place(p);

			if (about_n > a.shown && in(about_box(p, a), x, y))
				return hit(LDR_UI_ABOUT, 0);
		}
		return none;
	}
	if (s->msg) {
		box_t rest = { 0, 72, FB_W, FB_H - 72 };

		return in(rest, x, y) ? hit(LDR_UI_CLOSE, 0) : none;
	}
	if (s->held_msg && s->held_key) {
		box_t k = { HELD_KEY_X, 4, HELD_KEY_W, 64 };

		if (in(k, x, y))
			return hit(LDR_UI_POWER_OFF, 0);
	}
	for (i = 0; i < n_tiles(s) && !s->starting; i++) {
		box_t t = place(s, i);
		box_t corner = { t.x + t.w - kt, t.y, kt, kt }, left = { t.x, t.y, t.w - kt, t.h }, under = { t.x + t.w - kt, t.y + kt, kt, t.h - kt };
		/* the held line: an "i" corner it covers is not a key at all, and the rows it covers do not touch the tile */
		int hidden = s->held_msg && t.y < 72;

		if (in(corner, x, y) && !(hidden && corner.x < 930))
			return hit(LDR_UI_CORNER, i);
		if (hidden && y < 72 && left.x < 930)
			continue;
		if (in(left, x, y) || in(under, x, y))
			return hit(LDR_UI_TILE, i);
	}
	if (has_key(s, LDR_UI_PREV) && in(page_box(LDR_UI_PREV), x, y))
		return hit(LDR_UI_PREV, 0);
	if (has_key(s, LDR_UI_NEXT) && in(page_box(LDR_UI_NEXT), x, y))
		return hit(LDR_UI_NEXT, 0);
	return none;
}
