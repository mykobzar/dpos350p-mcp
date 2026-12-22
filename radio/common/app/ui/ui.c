/* R4-b. Screen layer of the RADIO app: fonts and elements (description — ui.h).
 * No malloc, stdio or float; the same file is built for the device (arm-none-eabi, -ffreestanding) and for the PC. */
#include "ui.h"
#include "font_m.h"
#include "font_s.h"

/* ================= framebuffer ================= */

void ui_fb_init(struct ui_fb *fb, void *base, u32 stride, u16 w, u16 h)
{
	fb->base = (u16 *)base; fb->stride = stride; fb->w = w; fb->h = h;
	fb->px = 0; fb->ymin = UI_NONE; fb->ymax = 0; fb->flush = 0;
}

static inline u16 *row_ptr(struct ui_fb *fb, int y)
{
	return (u16 *)((u8 *)fb->base + (u32)y * fb->stride);
}

static inline void touch_rows(struct ui_fb *fb, int y, int h)
{
	if (fb->ymin == UI_NONE || y < fb->ymin) fb->ymin = (u16)y;
	if (y + h - 1 > fb->ymax) fb->ymax = (u16)(y + h - 1);
}

void ui_fill(struct ui_fb *fb, int x, int y, int w, int h, u16 c)
{
	if (x < 0) { w += x; x = 0; }
	if (y < 0) { h += y; y = 0; }
	if (x + w > fb->w) w = fb->w - x;
	if (y + h > fb->h) h = fb->h - y;
	if (w <= 0 || h <= 0)
		return;
	for (int j = 0; j < h; j++) {
		u16 *p = row_ptr(fb, y + j) + x;
		for (int i = 0; i < w; i++)
			p[i] = c;
	}
	fb->px += (u32)(w * h);
	touch_rows(fb, y, h);
}

void ui_pixel(struct ui_fb *fb, int x, int y, u16 c)
{
	if ((unsigned)x >= fb->w || (unsigned)y >= fb->h)
		return;
	row_ptr(fb, y)[x] = c;
	fb->px++;
	touch_rows(fb, y, 1);
}

void ui_blit_line(struct ui_fb *fb, int x, int y, const u16 *src, int n)
{
	if ((unsigned)y >= fb->h)
		return;
	if (x < 0) { src -= x; n += x; x = 0; }
	if (x + n > fb->w) n = fb->w - x;
	if (n <= 0)
		return;
	u16 *p = row_ptr(fb, y) + x;
	for (int i = 0; i < n; i++)
		p[i] = src[i];
	fb->px += (u32)n;
	touch_rows(fb, y, 1);
}

/* ================= fonts ================= */

struct ui_font {
	u8 w, h, scale;
	u16 nmap;
	const u16 *rows, *ucs, *gl;
};
static const struct ui_font fonts[3] = {
	{ FONT_S_W, FONT_S_H, 1, FONT_S_NMAP, font_s_rows, font_s_ucs, font_s_gl },
	{ FONT_M_W, FONT_M_H, 1, FONT_M_NMAP, font_m_rows, font_m_ucs, font_m_gl },
	{ FONT_M_W, FONT_M_H, 2, FONT_M_NMAP, font_m_rows, font_m_ucs, font_m_gl },
};

u16 ui_font_w(int f) { return (u16)(fonts[f].w * fonts[f].scale); }
u16 ui_font_h(int f) { return (u16)(fonts[f].h * fonts[f].scale); }

static u16 lookup(const struct ui_font *F, u32 cp)
{
	u32 lo = 0, hi = F->nmap;
	if (cp > 0xFFFF)
		return UI_NONE;
	while (lo < hi) {
		u32 m = (lo + hi) >> 1;
		if (F->ucs[m] < cp) lo = m + 1;
		else hi = m;
	}
	return (lo < F->nmap && F->ucs[lo] == cp) ? F->gl[lo] : UI_NONE;
}

/* substitutions when a glyph is missing (mock_ui.py FALLBACK); "…" -> "." (one cell) */
static const u16 fallback[][2] = {
	{ 0x2013, '-' }, { 0x2014, '-' }, { 0x201e, '"' }, { 0x201c, '"' }, { 0x201d, '"' },
	{ 0x2019, '\'' }, { 0x2018, '\'' }, { 0x2026, '.' }, { 0x00a0, ' ' },
};

u16 ui_glyph(int f, u32 cp)
{
	const struct ui_font *F = &fonts[f];
	u16 g = lookup(F, cp);
	if (g != UI_NONE)
		return g;
	for (u32 i = 0; i < sizeof fallback / sizeof fallback[0]; i++)
		if (fallback[i][0] == cp)
			return lookup(F, fallback[i][1]);
	return UI_NONE;
}

void ui_glyph_draw(struct ui_fb *fb, int x, int y, int f, u16 g, u16 fg, u16 bg)
{
	const struct ui_font *F = &fonts[f];
	int s = F->scale, cw = F->w * s, ch = F->h * s;
	if (x < 0 || y < 0 || x + cw > fb->w || y + ch > fb->h)
		return;
	const u16 *rows = F->rows + (u32)g * F->h;
	for (int r = 0; r < ch; r++) {
		u16 *p = row_ptr(fb, y + r) + x;
		u32 bits = rows[r / s];
		if (s == 1) {
			for (int i = 0; i < cw; i++)
				p[i] = (bits & (0x8000u >> i)) ? fg : bg;
		} else {
			for (int i = 0; i < cw; i += 2) {
				u16 c = (bits & (0x8000u >> (i >> 1))) ? fg : bg;
				p[i] = c; p[i + 1] = c;
			}
		}
	}
	fb->px += (u32)(cw * ch);
	touch_rows(fb, y, ch);
}

/* ================= UTF-8 ================= */

u32 ui_utf8_next(const char **pp)
{
	const u8 *p = (const u8 *)*pp;
	u32 c = *p;
	if (!c)
		return 0;
	int n = c < 0x80 ? 0 : (c & 0xe0) == 0xc0 ? 1 : (c & 0xf0) == 0xe0 ? 2 : (c & 0xf8) == 0xf0 ? 3 : -1;
	p++;
	if (n < 0) { *pp = (const char *)p; return 0xFFFD; }
	if (n) c &= 0x3f >> n;
	for (int i = 0; i < n; i++, p++) {
		if ((*p & 0xc0) != 0x80) { *pp = (const char *)p; return 0xFFFD; }
		c = c << 6 | (*p & 0x3f);
	}
	*pp = (const char *)p;
	return c;
}

u32 ui_from_utf8(u16 *dst, u32 cap, const u8 *src, u32 n)
{
	u32 k = 0, i = 0;
	while (i < n && k < cap) {
		u32 c = src[i++];
		int m = c < 0x80 ? 0 : (c & 0xe0) == 0xc0 ? 1 : (c & 0xf0) == 0xe0 ? 2 : (c & 0xf8) == 0xf0 ? 3 : -1;
		if (m < 0) { dst[k++] = 0xFFFD; continue; }
		if (m) c &= 0x3f >> m;
		int bad = 0;
		for (int j = 0; j < m; j++) {
			if (i >= n || (src[i] & 0xc0) != 0x80) { bad = 1; break; }
			c = c << 6 | (src[i++] & 0x3f);
		}
		dst[k++] = (u16)(bad || c > 0xFFFF ? 0xFFFD : c);
	}
	return k;
}

/* ================= budget ================= */

int ui_more(struct ui_ctx *c)
{
	if (c->first) { c->first = 0; return 1; }
	if (c->fb->px - c->px0 >= c->px_max)
		return 0;
	if (c->now_us && c->now_us() - c->t0 >= c->us_max)
		return 0;
	return 1;
}

/* ================= text field ================= */

static int text_step(struct ui_widget *w, struct ui_ctx *c);
static void text_reset(struct ui_widget *w);

void ui_text_init(struct ui_text *t, int x, int y, int w_px, int font, int align, int flags, u16 bg)
{
	t->base.step = text_step; t->base.reset = text_reset; t->base.dirty = 0;
	t->font = (u8)font; t->align = (u8)align; t->flags = (u8)flags; t->bg = bg;
	int n = w_px / ui_font_w(font);
	t->ncell = (u8)(n > UI_TEXT_MAX ? UI_TEXT_MAX : n);
	t->x = (u16)x;
	t->y = (u16)(y + ((flags & UI_T_MID) ? (UI_CH - (int)ui_font_h(font)) / 2 : 0));
	t->gsp = ui_glyph(font, ' ');
	t->n = 0; t->next = 0;
	for (int i = 0; i < UI_TEXT_MAX; i++) {
		t->g[i] = t->sg[i] = t->gsp;
		t->fg[i] = t->sfg[i] = bg;
	}
}

static void text_reset(struct ui_widget *w)
{
	struct ui_text *t = (struct ui_text *)w;
	for (int i = 0; i < t->ncell; i++) { t->sg[i] = t->gsp; t->sfg[i] = t->bg; }
	t->next = 0;
	t->base.dirty = 1;
}

void ui_text_begin(struct ui_text *t) { t->n = 0; }

static void text_put(struct ui_text *t, u32 cp, u16 fg)
{
	/* control characters: 0x0A, 0x0B -> space; other < 0x20 and 0x7F -> drop */
	if (cp == 0x0A || cp == 0x0B) cp = ' ';
	else if (cp < 0x20 || cp == 0x7F) return;
	if (t->n < UI_TEXT_MAX) {
		u16 g = ui_glyph(t->font, cp);
		if (g == UI_NONE) { g = ui_glyph(t->font, '?'); fg = UI_LAB; }
		t->g[t->n] = g; t->fg[t->n] = fg;
	}
	if (t->n < 0xFFFF) t->n++;
}

void ui_text_add(struct ui_text *t, const char *s, u16 fg)
{
	u32 cp;
	while ((cp = ui_utf8_next(&s)) != 0)
		text_put(t, cp, fg);
}

void ui_text_addu(struct ui_text *t, const u16 *s, u32 n, u16 fg)
{
	for (u32 i = 0; i < n; i++)
		text_put(t, s[i], fg);
}

void ui_text_end(struct ui_text *t)
{
	int nc = t->ncell, n = t->n;
	if (n > nc) {
		if (t->flags & UI_T_NUM) {               /* the number does not fit: ">>>>" */
			int k = nc < 4 ? nc : 4;
			u16 gt = ui_glyph(t->font, '>'), f = t->fg[0];
			for (int i = 0; i < nc; i++) { t->g[i] = t->gsp; t->fg[i] = t->bg; }
			int o = t->align == UI_RIGHT ? nc - k : 0;
			for (int i = 0; i < k; i++) { t->g[o + i] = gt; t->fg[o + i] = f; }
			n = nc;
			goto norm;
		}
		t->g[nc - 1] = ui_glyph(t->font, 0x2026);  /* text: "…" in the last cell */
		n = nc;
	}
	if (t->align == UI_RIGHT && n < nc) {
		int sh = nc - n;
		for (int i = n - 1; i >= 0; i--) { t->g[i + sh] = t->g[i]; t->fg[i + sh] = t->fg[i]; }
		for (int i = 0; i < sh; i++) { t->g[i] = t->gsp; t->fg[i] = t->bg; }
	} else {
		for (int i = n; i < nc; i++) { t->g[i] = t->gsp; t->fg[i] = t->bg; }
	}
norm:
	for (int i = 0; i < nc; i++)                 /* a space of any colour = an empty cell */
		if (t->g[i] == t->gsp) t->fg[i] = t->bg;
	t->next = 0;
	t->base.dirty = 1;
}

void ui_text_set(struct ui_text *t, const char *s, u16 fg)
{
	ui_text_begin(t); ui_text_add(t, s, fg); ui_text_end(t);
}

void ui_text_set2(struct ui_text *t, const char *a, u16 fa, const char *b, u16 fb)
{
	ui_text_begin(t); ui_text_add(t, a, fa); ui_text_add(t, b, fb); ui_text_end(t);
}

void ui_text_set_bg(struct ui_text *t, u16 bg)
{
	if (bg == t->bg)
		return;
	t->bg = bg;
	for (int i = 0; i < t->ncell; i++) {
		if (t->g[i] == t->gsp) t->fg[i] = bg;
		t->sg[i] = UI_NONE;                      /* background changed: the whole field again */
	}
	t->next = 0;
	t->base.dirty = 1;
}

static int text_step(struct ui_widget *w, struct ui_ctx *c)
{
	struct ui_text *t = (struct ui_text *)w;
	int cw = ui_font_w(t->font);
	for (; t->next < t->ncell; t->next++) {
		int i = t->next;
		if (t->g[i] == t->sg[i] && t->fg[i] == t->sfg[i])
			continue;
		if (!ui_more(c))
			return 0;
		ui_glyph_draw(c->fb, t->x + i * cw, t->y, t->font, t->g[i], t->fg[i], t->bg);
		t->sg[i] = t->g[i]; t->sfg[i] = t->fg[i];
	}
	t->next = 0;
	return 1;
}

/* ================= text block ================= */

static int tb_step(struct ui_widget *w, struct ui_ctx *c)
{
	struct ui_textblock *b = (struct ui_textblock *)w;
	for (int i = 0; i < b->nline; i++)
		if (b->line[i].base.dirty) {
			if (!text_step(&b->line[i].base, c))
				return 0;
			b->line[i].base.dirty = 0;
		}
	return 1;
}

static void tb_reset(struct ui_widget *w)
{
	struct ui_textblock *b = (struct ui_textblock *)w;
	for (int i = 0; i < b->nline; i++)
		text_reset(&b->line[i].base);
	b->base.dirty = 1;
}

void ui_textblock_init(struct ui_textblock *b, int x, int y, int w_px, int nline, int mode, u16 bg)
{
	b->base.step = tb_step; b->base.reset = tb_reset; b->base.dirty = 0;
	b->nline = (u8)(nline > UI_TB_LINES ? UI_TB_LINES : nline);
	b->mode = (u8)mode; b->page = 0; b->npages = 1; b->n = 0; b->nl = 0; b->fg = UI_VAL;
	b->period_ms = 4000; b->t_page = 0;
	for (int i = 0; i < b->nline; i++)
		ui_text_init(&b->line[i], x, y + i * UI_CH, w_px, UI_F_M, UI_LEFT, 0, bg);
}

/* greedy word wrap (like textwrap: spaces at line joins are dropped, a long word is broken) */
static void tb_wrap(struct ui_textblock *b, int W)
{
	int p = 0, n = b->n;
	b->nl = 0;
	while (p < n && b->nl < 16) {
		if (b->nl)
			while (p < n && b->buf[p] == ' ') p++;
		if (p >= n)
			break;
		int e;
		if (n - p <= W) {
			e = n;
		} else {
			e = -1;
			for (int k = p + W; k > p; k--)          /* space at position k: line [p, k) */
				if (b->buf[k] == ' ') { e = k; break; }
			if (e < 0) e = p + W;                    /* word longer than the line */
		}
		int q = e;
		while (q > p && b->buf[q - 1] == ' ') q--;
		b->lstart[b->nl] = (u16)p; b->llen[b->nl] = (u16)(q - p); b->nl++;
		p = e;
	}
}

static void tb_show(struct ui_textblock *b)
{
	int L = b->nline;
	for (int i = 0; i < L; i++) {
		struct ui_text *t = &b->line[i];
		int k = b->page * L + i;
		ui_text_begin(t);
		if (k < b->nl) {
			int last = (i == L - 1);
			if (last && b->mode == UI_TB_ELLIPSIS && b->nl > L) {
				ui_text_addu(t, b->buf + b->lstart[k], b->n - b->lstart[k], b->fg);   /* truncation with "…" */
			} else {
				ui_text_addu(t, b->buf + b->lstart[k], b->llen[k], b->fg);
				if (last && b->mode == UI_TB_PAGES && b->page + 1 < b->npages) {
					while (t->n < t->ncell - 1) text_put(t, ' ', b->fg);
					t->n = (u16)(t->ncell - 1);
					text_put(t, 0xBB, UI_LAB);              /* "»" — continued on the next page */
				}
			}
		}
		ui_text_end(t);
	}
	b->base.dirty = 1;
}

void ui_textblock_setu(struct ui_textblock *b, const u16 *s, u32 n, u16 fg, u32 now_ms)
{
	u32 k = 0;
	for (u32 i = 0; i < n && k < UI_TB_MAX; i++) {
		u16 cp = s[i];
		if (cp == 0x0A || cp == 0x0B) cp = ' ';
		else if (cp < 0x20 || cp == 0x7F) continue;  /* 0x1F (soft hyphen) and others — drop */
		b->buf[k++] = cp;
	}
	b->n = (u16)k; b->fg = fg;
	tb_wrap(b, b->line[0].ncell);
	if (b->mode == UI_TB_PAGES && b->nl > b->nline)
		tb_wrap(b, b->line[0].ncell - 1);          /* pages: the last cell is reserved for "»" */
	b->npages = (u8)(b->mode == UI_TB_PAGES && b->nl > b->nline ? (b->nl + b->nline - 1) / b->nline : 1);
	b->page = 0; b->t_page = now_ms;
	tb_show(b);
}

void ui_textblock_set(struct ui_textblock *b, const char *s, u16 fg, u32 now_ms)
{
	u16 tmp[UI_TB_MAX];
	u32 n = 0, cp;
	while (n < UI_TB_MAX && (cp = ui_utf8_next(&s)) != 0)
		tmp[n++] = (u16)(cp > 0xFFFF ? 0xFFFD : cp);
	ui_textblock_setu(b, tmp, n, fg, now_ms);
}

void ui_textblock_tick(struct ui_textblock *b, u32 now_ms)
{
	if (b->npages < 2 || now_ms - b->t_page < b->period_ms)
		return;
	b->t_page = now_ms;
	b->page = (u8)((b->page + 1) % b->npages);
	tb_show(b);
}

/* ================= button ================= */

static int btn_step(struct ui_widget *w, struct ui_ctx *c);
static void btn_reset(struct ui_widget *w);

static int ulen(const char *s)
{
	int n = 0;
	while (ui_utf8_next(&s)) n++;
	return n;
}

static void btn_layout(struct ui_button *b)
{
	int n = ulen(b->label);
	if (n > UI_BTN_LABEL) n = UI_BTN_LABEL;
	ui_text_init(&b->t, b->x + (b->w - UI_CW * n) / 2, b->y + (b->h - UI_CH) / 2, UI_CW * n, UI_F_M, UI_LEFT, 0,
	             UI_PLATE);
}

static void btn_text(struct ui_button *b)
{
	u16 fg = b->state == UI_BTN_CURRENT ? UI_AMB : b->state == UI_BTN_DISABLED ? UI_LAB : UI_VAL;
	ui_text_set(&b->t, b->label, fg);
}

static void scopy(char *d, const char *s, int cap)
{
	int i = 0;
	for (; s[i] && i < cap - 1; i++) d[i] = s[i];
	d[i] = 0;
}

static int sequal(const char *a, const char *b)
{
	for (; *a && *a == *b; a++, b++) ;
	return *a == *b;
}

void ui_button_init(struct ui_button *b, int x, int y, int w, int h, const char *label, int state)
{
	b->base.step = btn_step; b->base.reset = btn_reset; b->base.dirty = 1;
	b->x = (u16)x; b->y = (u16)y; b->w = (u16)w; b->h = (u16)h;
	b->state = (u8)state; b->pressed = 0; b->s_plate = 0; b->s_pressed = 0;
	scopy(b->label, label, sizeof b->label);
	btn_layout(b);
	btn_text(b);
}

void ui_button_set(struct ui_button *b, const char *label, int state)
{
	if (!sequal(label, b->label)) {
		int same_len = ulen(label) == ulen(b->label);
		scopy(b->label, label, sizeof b->label);
		if (!same_len) {                             /* label in a different place: redraw the plate */
			btn_layout(b);
			b->s_plate = 0;
		}
	}
	b->state = (u8)state;
	btn_text(b);
	b->base.dirty = 1;
}

void ui_button_press(struct ui_button *b, int pressed)
{
	b->pressed = (u8)!!pressed;
	b->base.dirty = 1;
}

int ui_button_hit(const struct ui_button *b, int x, int y)
{
	return x >= b->x && x < b->x + b->w && y >= b->y && y < b->y + b->h;
}

static void btn_reset(struct ui_widget *w)
{
	struct ui_button *b = (struct ui_button *)w;
	b->s_plate = 0;
	b->base.dirty = 1;
}

static void frame(struct ui_fb *fb, int x, int y, int w, int h, u16 c)
{
	ui_fill(fb, x, y, w, 2, c);
	ui_fill(fb, x, y + h - 2, w, 2, c);
	ui_fill(fb, x, y + 2, 2, h - 4, c);
	ui_fill(fb, x + w - 2, y + 2, 2, h - 4, c);
}

static int btn_step(struct ui_widget *w, struct ui_ctx *c)
{
	struct ui_button *b = (struct ui_button *)w;
	int px = b->x + 4, py = b->y + 2, pw = b->w - 8, ph = b->h - 4;
	if (!b->s_plate) {
		if (!ui_more(c))
			return 0;
		ui_fill(c->fb, px, py, pw, ph, UI_PLATE);
		b->s_plate = 1; b->s_pressed = 0;
		text_reset(&b->t.base);
	}
	if (b->pressed != b->s_pressed) {
		if (!ui_more(c))
			return 0;
		frame(c->fb, px, py, pw, ph, b->pressed ? UI_AMB : UI_PLATE);
		b->s_pressed = b->pressed;
	}
	return text_step(&b->t.base, c);
}

/* ================= bar ================= */

static int bar_step(struct ui_widget *w, struct ui_ctx *c);
static void bar_reset(struct ui_widget *w) { ((struct ui_bar *)w)->s_shown = 0; w->dirty = 1; }

void ui_bar_init(struct ui_bar *b, int x, int y, int w, int h, s16 lo, s16 hi)
{
	b->base.step = bar_step; b->base.reset = bar_reset; b->base.dirty = 0;
	b->x = (u16)x; b->y = (u16)y; b->w = (u16)w; b->h = (u16)h;
	b->lo = lo; b->hi = hi > lo ? hi : (s16)(lo + 1); b->val = lo; b->fg = UI_VAL;
	b->hidden = 1; b->s_shown = 0; b->s_px = 0; b->s_fg = 0;
}

void ui_bar_set(struct ui_bar *b, s16 val, u16 fg)
{
	b->val = val; b->fg = fg; b->hidden = 0; b->base.dirty = 1;
}

void ui_bar_hide(struct ui_bar *b, int hidden)
{
	b->hidden = (u8)!!hidden; b->base.dirty = 1;
}

static int bar_px(const struct ui_bar *b)
{
	s32 v = b->val, lo = b->lo, hi = b->hi;
	if (v <= lo) return 0;
	if (v >= hi) return b->w;
	return (int)(((v - lo) * (s32)b->w * 2 + (hi - lo)) / ((hi - lo) * 2));   /* round to nearest */
}

static int bar_step(struct ui_widget *w, struct ui_ctx *c)
{
	struct ui_bar *b = (struct ui_bar *)w;
	if (b->hidden) {
		if (b->s_shown) {
			if (!ui_more(c)) return 0;
			ui_fill(c->fb, b->x, b->y, b->w, b->h, UI_BG);
			b->s_shown = 0;
		}
		return 1;
	}
	int p = bar_px(b);
	if (b->s_shown && b->s_fg == b->fg && b->s_px == p)
		return 1;
	if (!ui_more(c))
		return 0;
	if (!b->s_shown || b->s_fg != b->fg) {
		ui_fill(c->fb, b->x, b->y, p, b->h, b->fg);
		ui_fill(c->fb, b->x + p, b->y, b->w - p, b->h, UI_FILL);
	} else if (p > b->s_px) {
		ui_fill(c->fb, b->x + b->s_px, b->y, p - b->s_px, b->h, b->fg);
	} else {
		ui_fill(c->fb, b->x + p, b->y, b->s_px - p, b->h, UI_FILL);
	}
	b->s_shown = 1; b->s_fg = b->fg; b->s_px = (u16)p;
	return 1;
}

/* ================= list ================= */

static int list_step(struct ui_widget *w, struct ui_ctx *c);
static void list_reset(struct ui_widget *w);

static int list_vis(const struct ui_list *l) { return l->rows * l->cols; }

void ui_list_init(struct ui_list *l, int x, int y, int item_w, int col_pitch, int rows, int cols, int bar_w,
                  ui_list_fill_fn fill, void *ctx)
{
	l->base.step = list_step; l->base.reset = list_reset; l->base.dirty = 0;
	l->x = (u16)x; l->y = (u16)y; l->item_w = (u16)item_w; l->item_h = 2 * UI_CH; l->col_pitch = (u16)col_pitch;
	if (rows * cols > UI_LIST_MAX) cols = UI_LIST_MAX / rows;
	l->rows = (u8)rows; l->cols = (u8)cols; l->has_bar = bar_w > 0;
	l->count = 0; l->first = 0; l->sel = UI_NONE; l->fill = fill; l->ctx = ctx; l->need_fill = 0; l->next = 0;
	for (int i = 0; i < list_vis(l); i++) {
		int ix = x + (i / rows) * col_pitch, iy = y + (i % rows) * l->item_h;
		struct ui_list_item *it = &l->item[i];
		ui_text_init(&it->t1, ix, iy, item_w, UI_F_M, UI_LEFT, 0, UI_BG);
		ui_text_init(&it->t2, ix, iy + UI_CH, item_w - (bar_w > 0 ? bar_w : 0), UI_F_S, UI_LEFT, UI_T_MID, UI_BG);
		ui_bar_init(&it->bar, ix + item_w - bar_w, iy + UI_CH + 8, bar_w > 0 ? bar_w : 0, 16, 0, 100);
	}
}

void ui_list_refresh(struct ui_list *l, int idx)
{
	if (idx < 0)
		l->need_fill = (1u << list_vis(l)) - 1;
	else if (idx >= l->first && idx < l->first + list_vis(l))
		l->need_fill |= 1u << (idx - l->first);
	l->next = 0;
	l->base.dirty = 1;
}

void ui_list_set_count(struct ui_list *l, int count)
{
	l->count = (u16)count;
	if (l->first >= count) l->first = 0;
	ui_list_refresh(l, -1);
}

void ui_list_page(struct ui_list *l, int dir)
{
	int v = list_vis(l), f = l->first + dir * v;
	if (f < 0 || f >= l->count) f = 0;           /* wrap around */
	l->first = (u16)f;
	ui_list_refresh(l, -1);
}

void ui_list_select(struct ui_list *l, int idx)
{
	int old = l->sel, v = list_vis(l);
	l->sel = (u16)idx;
	if (idx >= 0 && (idx < l->first || idx >= l->first + v)) {
		l->first = (u16)(idx / v * v);
		ui_list_refresh(l, -1);
		return;
	}
	if (old != UI_NONE) ui_list_refresh(l, old);
	ui_list_refresh(l, idx);
}

int ui_list_hit(const struct ui_list *l, int x, int y)
{
	if (x < l->x || y < l->y)
		return -1;
	int cx = (x - l->x) / l->col_pitch, r = (y - l->y) / l->item_h;
	if (cx >= l->cols || r >= l->rows || (x - l->x) - cx * l->col_pitch >= l->item_w)
		return -1;
	int idx = l->first + cx * l->rows + r;
	return idx < l->count ? idx : -1;
}

static void list_reset(struct ui_widget *w)
{
	struct ui_list *l = (struct ui_list *)w;
	for (int i = 0; i < list_vis(l); i++) {
		text_reset(&l->item[i].t1.base); text_reset(&l->item[i].t2.base); bar_reset(&l->item[i].bar.base);
	}
	l->next = 0;
	l->base.dirty = 1;
}

static int list_step(struct ui_widget *w, struct ui_ctx *c)
{
	struct ui_list *l = (struct ui_list *)w;
	for (; l->next < list_vis(l); l->next++) {
		int i = l->next;
		struct ui_list_item *it = &l->item[i];
		if (l->need_fill & (1u << i)) {
			l->need_fill &= ~(1u << i);
			int idx = l->first + i;
			if (idx < l->count && l->fill) {
				l->fill(l->ctx, idx, idx == l->sel, it);
				if (!l->has_bar) it->bar.hidden = 1;
			} else {
				ui_text_set(&it->t1, "", UI_VAL); ui_text_set(&it->t2, "", UI_VAL); ui_bar_hide(&it->bar, 1);
			}
		}
		if (!text_step(&it->t1.base, c) || !text_step(&it->t2.base, c) || !bar_step(&it->bar.base, c))
			return 0;
	}
	l->next = 0;
	return 1;
}

/* ================= spectrum ================= */

static int spec_step(struct ui_widget *w, struct ui_ctx *c);
static void spec_reset(struct ui_widget *w);

#define SH_EMPTY 0xFFFEu                         /* LINE: the column holds only background/grid */

void ui_spectrum_init(struct ui_spectrum *s, int x, int y, int w, int h, int mode, int n, u16 *val, u16 *col, u16 *sh)
{
	s->base.step = spec_step; s->base.reset = spec_reset; s->base.dirty = 0;
	s->x = (u16)x; s->y = (u16)y; s->w = (u16)w; s->h = (u16)h;
	s->mode = (u8)mode; s->bar_w = 3; s->pad = 2; s->grid_dy = 0; s->grid_nv = 0;
	s->n = (u16)(mode == UI_SPEC_LINE ? w : n);
	s->fg = UI_VAL; s->bg = UI_BG; s->grid_c = UI_GRID;
	s->val = val; s->col = col; s->sh = sh;
	s->mark_x = UI_NONE; s->mark_w = 2; s->mark_c = UI_AMB; s->s_mark_x = UI_NONE;
	s->next = 0; s->phase = 0; s->s_bg = 0; s->mark_hit = 0;
	for (int i = 0; i < s->n; i++) {
		val[i] = mode == UI_SPEC_LINE ? (u16)(h - 1) : 0;
		if (col) col[i] = s->fg;
	}
	spec_reset(&s->base);
}

static void spec_reset(struct ui_widget *w)
{
	struct ui_spectrum *s = (struct ui_spectrum *)w;
	for (int i = 0; i < s->n; i++) {
		if (s->mode == UI_SPEC_LINE) { s->sh[2 * i] = SH_EMPTY; s->sh[2 * i + 1] = 0; }
		else { s->sh[2 * i] = 0; s->sh[2 * i + 1] = s->bg; }   /* a bar of height 0 = background */
	}
	s->s_bg = s->mode == UI_SPEC_BARS || (!s->grid_dy && !s->grid_nv);   /* after a clear, the background without grid is already there */
	s->s_mark_x = UI_NONE;
	s->next = 0; s->phase = 0;
	s->base.dirty = 1;
}

void ui_spectrum_changed(struct ui_spectrum *s) { s->next = 0; s->phase = 0; s->base.dirty = 1; }

int ui_spectrum_bar_x(const struct ui_spectrum *s, int i)
{
	int span = s->w - 2 * s->pad - s->bar_w + 1, d = s->n > 1 ? s->n - 1 : 1;
	return s->x + s->pad + (i * span * 2 + d) / (2 * d);
}

void ui_spectrum_set_db10(struct ui_spectrum *s, const s16 *db10, u32 nbins, s16 top_db10, s16 range_db10)
{
	if (!nbins || range_db10 <= 0)
		return;
	int hh = s->mode == UI_SPEC_LINE ? s->h - 1 : s->h;
	for (u32 i = 0; i < s->n; i++) {
		u32 a = i * nbins / s->n, b = (i + 1) * nbins / s->n;
		if (b <= a) b = a + 1;
		s32 m = -32768;
		for (u32 k = a; k < b && k < nbins; k++)
			if (db10[k] > m) m = db10[k];
		s32 d = top_db10 - m;                      /* dB×10 below the top */
		if (d < 0) d = 0;
		if (d > range_db10) d = range_db10;
		s32 off = d * hh / range_db10;
		s->val[i] = (u16)(s->mode == UI_SPEC_LINE ? off : hh - off);
	}
	ui_spectrum_changed(s);
}

void ui_spectrum_marker(struct ui_spectrum *s, int mx, int mw, u16 c)
{
	s->mark_x = mx < 0 ? UI_NONE : (u16)mx; s->mark_w = (u16)mw; s->mark_c = c;
	ui_spectrum_changed(s);
}

/* background colour of a pixel (grid or background) */
static u16 spec_bgc(const struct ui_spectrum *s, int cx, int ry)
{
	if (s->grid_dy && (ry % s->grid_dy == 0 || ry == s->h - 1)) return s->grid_c;
	if (s->grid_nv) {
		for (int k = 0; k <= s->grid_nv; k++)
			if (cx == k * (s->w - 1) / s->grid_nv) return s->grid_c;
	}
	return s->bg;
}

/* erase rows [r0, r1) of column cx (from the left edge of the area) with background/grid */
static void spec_erase(struct ui_spectrum *s, struct ui_fb *fb, int cx, int r0, int r1)
{
	for (int r = r0; r < r1; r++)
		ui_pixel(fb, s->x + cx, s->y + r, spec_bgc(s, cx, r));
}

static int mark_over(const struct ui_spectrum *s, int x0, int x1)  /* [x0, x1) from the left edge intersects the marker */
{
	return s->mark_x != UI_NONE && x0 < s->mark_x + s->mark_w && s->mark_x < x1;
}

static int spec_step(struct ui_widget *w, struct ui_ctx *c)
{
	struct ui_spectrum *s = (struct ui_spectrum *)w;
	struct ui_fb *fb = c->fb;
	if (s->phase == 0) {                          /* background with grid (only after a clear, if there is a grid) */
		if (!s->s_bg) {
			for (; s->next < s->w; s->next++) {
				if (!ui_more(c)) return 0;
				spec_erase(s, fb, s->next, 0, s->h);
			}
			s->s_bg = 1;
		}
		/* the old marker has gone: erase it with background, redraw the affected columns/bars */
		if (s->s_mark_x != UI_NONE && s->s_mark_x != s->mark_x) {
			if (!ui_more(c)) return 0;
			int a = s->s_mark_x, b = a + s->mark_w;
			if (b > s->w) b = s->w;
			for (int cx = a; cx < b; cx++)
				spec_erase(s, fb, cx, 0, s->h);
			for (int i = 0; i < s->n; i++) {
				int x0 = s->mode == UI_SPEC_LINE ? i : ui_spectrum_bar_x(s, i) - s->x;
				int x1 = s->mode == UI_SPEC_LINE ? i + 1 : x0 + s->bar_w;
				if (x0 < b && a < x1) {
					if (s->mode == UI_SPEC_LINE) s->sh[2 * i] = SH_EMPTY;
					else { s->sh[2 * i] = 0; s->sh[2 * i + 1] = s->bg; }
				}
			}
			s->s_mark_x = UI_NONE;
		}
		s->phase = 1; s->next = 0; s->mark_hit = 0;
	}
	if (s->phase == 1) {
		for (; s->next < s->n; s->next++) {
			int i = s->next;
			if (s->mode == UI_SPEC_LINE) {
				int a = s->val[i], b = i ? s->val[i - 1] : a;
				int lo = a < b ? a : b, hi = a < b ? b : a;
				if (hi >= s->h) hi = s->h - 1;
				if (lo >= s->h) lo = s->h - 1;
				int olo = s->sh[2 * i], ohi = s->sh[2 * i + 1];
				if (olo == lo && ohi == hi) continue;
				if (!ui_more(c)) return 0;
				int X = s->x + i;
				if (olo == SH_EMPTY) {
					ui_fill(fb, X, s->y + lo, 1, hi - lo + 1, s->fg);
				} else {
					/* erase the old outside the new, draw the new outside the old */
					if (olo < lo) spec_erase(s, fb, i, olo, ohi + 1 < lo ? ohi + 1 : lo);
					if (ohi > hi) spec_erase(s, fb, i, olo > hi + 1 ? olo : hi + 1, ohi + 1);
					if (lo < olo) ui_fill(fb, X, s->y + lo, 1, (hi + 1 < olo ? hi + 1 : olo) - lo, s->fg);
					if (hi > ohi) { int f = lo > ohi + 1 ? lo : ohi + 1; ui_fill(fb, X, s->y + f, 1, hi - f + 1, s->fg); }
				}
				s->sh[2 * i] = (u16)lo; s->sh[2 * i + 1] = (u16)hi;
				if (mark_over(s, i, i + 1)) s->mark_hit = 1;
			} else {
				int hgt = s->val[i] > s->h ? s->h : s->val[i];
				u16 cc = s->col ? s->col[i] : s->fg;
				int oh = s->sh[2 * i]; u16 oc = s->sh[2 * i + 1];
				if (oh == hgt && oc == cc) continue;
				if (!ui_more(c)) return 0;
				int X = ui_spectrum_bar_x(s, i), bw = s->bar_w, Y = s->y + s->h;
				if (oc != cc) {                       /* different colour: erase the extra old part, the new bar in full */
					if (oh > hgt)
						ui_fill(fb, X, Y - oh, bw, oh - hgt, s->bg);
					ui_fill(fb, X, Y - hgt, bw, hgt, cc);
				} else if (hgt > oh) {
					ui_fill(fb, X, Y - hgt, bw, hgt - oh, cc);
				} else {
					ui_fill(fb, X, Y - oh, bw, oh - hgt, s->bg);
				}
				s->sh[2 * i] = (u16)hgt; s->sh[2 * i + 1] = cc;
				if (mark_over(s, X - s->x, X - s->x + bw)) s->mark_hit = 1;
			}
		}
		s->phase = 2; s->next = 0;
	}
	if (s->mark_x != UI_NONE && (s->mark_hit || s->s_mark_x != s->mark_x)) {
		if (!ui_more(c)) return 0;
		ui_fill(fb, s->x + s->mark_x, s->y, s->mark_w, s->h, s->mark_c);
		s->s_mark_x = s->mark_x; s->mark_hit = 0;
	}
	s->phase = 0; s->next = 0;
	return 1;
}

/* ================= waterfall ================= */

static int wf_step(struct ui_widget *w, struct ui_ctx *c);
static void wf_reset(struct ui_widget *w)
{
	struct ui_waterfall *wf = (struct ui_waterfall *)w;
	wf->busy = 0; wf->next = 0; wf->base.dirty = 1;
}

void ui_waterfall_init(struct ui_waterfall *wf, int x, int y, int w, int h, u16 *ring, s16 lo_db10, s16 hi_db10)
{
	wf->base.step = wf_step; wf->base.reset = wf_reset; wf->base.dirty = 0;
	wf->x = (u16)x; wf->y = (u16)y; wf->w = (u16)w; wf->h = (u16)h; wf->ring = ring;
	wf->head = 0; wf->filled = 0; wf->draw_head = 0; wf->next = 0; wf->busy = 0;
	wf->lo_db10 = lo_db10; wf->hi_db10 = hi_db10 > lo_db10 ? hi_db10 : (s16)(lo_db10 + 1);
}

static u16 *wf_slot(struct ui_waterfall *wf)
{
	wf->head = (u16)(wf->filled ? (wf->head + 1) % wf->h : 0);
	if (wf->filled < wf->h) wf->filled++;
	wf->base.dirty = 1;
	return wf->ring + (u32)wf->head * wf->w;
}

void ui_waterfall_push(struct ui_waterfall *wf, const u16 *line)
{
	u16 *d = wf_slot(wf);
	for (int i = 0; i < wf->w; i++) d[i] = line[i];
}

void ui_waterfall_push_db10(struct ui_waterfall *wf, const s16 *db10, u32 n)
{
	u16 *d = wf_slot(wf);
	s32 r = wf->hi_db10 - wf->lo_db10;
	for (u32 i = 0; i < wf->w; i++) {
		u32 a = n ? i * n / wf->w : 0, b = n ? (i + 1) * n / wf->w : 0;
		if (b <= a) b = a + 1;
		s32 m = -32768;
		for (u32 k = a; k < b && k < n; k++)
			if (db10[k] > m) m = db10[k];
		s32 v = m - wf->lo_db10;
		if (v < 0) v = 0;
		if (v > r) v = r;
		u32 g = 8 + (u32)(v * (235 - 8) / r);      /* grey scale BG..VAL */
		d[i] = UI_RGB565(g, g, g);
	}
}

static int wf_step(struct ui_widget *w, struct ui_ctx *c)
{
	struct ui_waterfall *wf = (struct ui_waterfall *)w;
	if (!wf->busy) { wf->busy = 1; wf->next = 0; wf->draw_head = wf->head; }
	for (; wf->next < wf->h; wf->next++) {
		if (!ui_more(c)) return 0;
		int k = wf->next;
		if (k < wf->filled) {
			int slot = (wf->draw_head + wf->h - k) % wf->h;
			ui_blit_line(c->fb, wf->x, wf->y + k, wf->ring + (u32)slot * wf->w, wf->w);
		} else {
			ui_fill(c->fb, wf->x, wf->y + k, wf->w, 1, UI_BG);
		}
	}
	wf->busy = 0;
	if (wf->draw_head != wf->head)                 /* new rows arrived while drawing: one more pass */
		wf->base.dirty = 1;
	return 1;
}

/* ================= picture ================= */

static int img_step(struct ui_widget *w, struct ui_ctx *c);
static void img_reset(struct ui_widget *w)
{
	struct ui_image *im = (struct ui_image *)w;
	im->s_any = 0; im->phase = 0; im->next = 0;
	im->base.dirty = im->px != 0;
}

void ui_image_init(struct ui_image *im, int x, int y, int w, int h)
{
	im->base.step = img_step; im->base.reset = img_reset; im->base.dirty = 0;
	im->x = (u16)x; im->y = (u16)y; im->w = (u16)w; im->h = (u16)h; im->bg = UI_BG;
	im->px = 0; im->iw = im->ih = 0; im->s_any = 0; im->phase = 0; im->next = 0;
}

void ui_image_set(struct ui_image *im, const u16 *px, int iw, int ih)
{
	im->px = px; im->iw = (u16)iw; im->ih = (u16)ih;
	int dw = iw, dh = ih;
	if (dw > im->w || dh > im->h) {                /* downscale keeping the aspect ratio */
		if ((u32)iw * im->h > (u32)ih * im->w) { dw = im->w; dh = (int)((u32)ih * im->w / iw); }
		else { dh = im->h; dw = (int)((u32)iw * im->h / ih); }
		if (dw < 1) dw = 1;
		if (dh < 1) dh = 1;
	}
	im->dw = (u16)dw; im->dh = (u16)dh;
	im->dx = (u16)((im->w - dw) / 2); im->dy = (u16)((im->h - dh) / 2);
	im->phase = 0; im->next = 0;
	im->base.dirty = 1;
}

static int img_step(struct ui_widget *w, struct ui_ctx *c)
{
	struct ui_image *im = (struct ui_image *)w;
	u16 line[1024];
	if (im->phase == 0) {                          /* whatever was outside the new picture — with background (row by row) */
		if (im->s_any && (im->sx < im->dx || im->sy < im->dy || im->sx + im->sw > im->dx + im->dw ||
		                  im->sy + im->sh > im->dy + im->dh)) {
			for (; im->next < im->sh; im->next++) {
				if (!ui_more(c)) return 0;
				int r = im->sy + im->next;
				int X = im->x + im->sx, Y = im->y + r;
				if (r < im->dy || r >= im->dy + im->dh) {
					ui_fill(c->fb, X, Y, im->sw, 1, im->bg);
				} else {
					if (im->sx < im->dx) ui_fill(c->fb, X, Y, im->dx - im->sx, 1, im->bg);
					int e = im->dx + im->dw, se = im->sx + im->sw;
					if (se > e) ui_fill(c->fb, im->x + e, Y, se - e, 1, im->bg);
				}
			}
		}
		im->phase = 1; im->next = 0;
		im->sx = im->dx; im->sy = im->dy; im->sw = im->dw; im->sh = im->dh; im->s_any = 1;
	}
	if (!im->px) { im->phase = 0; return 1; }
	for (; im->next < im->dh; im->next++) {
		if (!ui_more(c)) return 0;
		int r = im->next, sr = (int)((u32)r * im->ih / im->dh);
		const u16 *src = im->px + (u32)sr * im->iw;
		if (im->dw == im->iw) {
			ui_blit_line(c->fb, im->x + im->dx, im->y + im->dy + r, src, im->dw);
		} else {
			int n = im->dw > 1024 ? 1024 : im->dw;
			for (int i = 0; i < n; i++) line[i] = src[(u32)i * im->iw / im->dw];
			ui_blit_line(c->fb, im->x + im->dx, im->y + im->dy + r, line, n);
		}
	}
	im->phase = 0; im->next = 0;
	return 1;
}

/* ================= points (constellation) ================= */

static int sc_step(struct ui_widget *w, struct ui_ctx *c);
static void sc_reset(struct ui_widget *w)
{
	struct ui_scatter *sc = (struct ui_scatter *)w;
	sc->s_bg = 0; sc->sn = 0; sc->phase = 0; sc->next = 0; sc->base.dirty = 1;
}

void ui_scatter_init(struct ui_scatter *sc, int x, int y, int w, int h, u16 *pts, u16 *spts, int cap)
{
	sc->base.step = sc_step; sc->base.reset = sc_reset; sc->base.dirty = 0;
	sc->x = (u16)x; sc->y = (u16)y; sc->w = (u16)(w > 256 ? 256 : w); sc->h = (u16)(h > 256 ? 256 : h);
	sc->fg = UI_VAL; sc->pts = pts; sc->spts = spts; sc->cap = (u16)cap; sc->n = 0;
	sc_reset(&sc->base);
}

void ui_scatter_set(struct ui_scatter *sc, const u16 *pts, int n)
{
	if (n > sc->cap) n = sc->cap;
	for (int i = 0; i < n; i++) sc->pts[i] = pts[i];
	sc->n = (u16)n;
	if (sc->phase == 2) sc->phase = 1;             /* drawing already started: erase what has been placed */
	sc->next = 0;
	sc->base.dirty = 1;
}

static u16 sc_bgc(const struct ui_scatter *sc, int px, int py)
{
	return (px == sc->w / 2 || py == sc->h / 2) ? UI_GRID : UI_BG;   /* axes — as in mock_ui.py */
}

static int sc_step(struct ui_widget *w, struct ui_ctx *c)
{
	struct ui_scatter *sc = (struct ui_scatter *)w;
	if (sc->phase == 0) {
		if (!sc->s_bg) {
			if (!ui_more(c)) return 0;
			ui_fill(c->fb, sc->x + sc->w / 2, sc->y, 1, sc->h, UI_GRID);
			ui_fill(c->fb, sc->x, sc->y + sc->h / 2, sc->w, 1, UI_GRID);
			sc->s_bg = 1;
		}
		sc->phase = 1; sc->next = 0;
	}
	if (sc->phase == 1) {                          /* erase the old ones */
		while (sc->next < sc->sn) {
			if (!ui_more(c)) return 0;
			for (int k = 0; k < 64 && sc->next < sc->sn; k++, sc->next++) {
				int px = sc->spts[sc->next] & 0xff, py = sc->spts[sc->next] >> 8;
				ui_pixel(c->fb, sc->x + px, sc->y + py, sc_bgc(sc, px, py));
			}
		}
		sc->sn = 0; sc->phase = 2; sc->next = 0;
	}
	while (sc->next < sc->n) {                     /* place the new ones */
		if (!ui_more(c)) return 0;
		for (int k = 0; k < 64 && sc->next < sc->n; k++, sc->next++) {
			u16 p = sc->pts[sc->next];
			int px = p & 0xff, py = p >> 8;
			if (px < sc->w && py < sc->h)
				ui_pixel(c->fb, sc->x + px, sc->y + py, sc->fg);
			sc->spts[sc->next] = p; sc->sn = (u16)(sc->next + 1);
		}
	}
	sc->phase = 0; sc->next = 0;
	return 1;
}

/* ================= scheduler ================= */

void ui_sched_init(struct ui_sched *s, struct ui_fb *fb, u32 px_max, u32 us_max, u32 (*now_us)(void))
{
	s->fb = fb; s->n = 0; s->px_max = px_max; s->us_max = us_max; s->now_us = now_us;
	s->clear_row = 0; s->clear_c = UI_BG; s->clearing = 0;
	s->last_px = s->last_us = s->max_us = s->calls = 0;
}

int ui_sched_add(struct ui_sched *s, struct ui_widget *w)
{
	if (s->n >= UI_SCHED_MAX)
		return 0;
	s->wl[s->n++] = w;
	w->dirty = 1;
	return 1;
}

void ui_sched_remove_all(struct ui_sched *s) { s->n = 0; }

void ui_sched_page(struct ui_sched *s, u16 bg)
{
	s->clearing = 1; s->clear_row = 0; s->clear_c = bg;
	for (int i = 0; i < s->n; i++)
		s->wl[i]->reset(s->wl[i]);
}

int ui_sched_step(struct ui_sched *s)
{
	struct ui_fb *fb = s->fb;
	struct ui_ctx c;
	int done = 1;
	c.fb = fb; c.px0 = fb->px; c.px_max = s->px_max; c.now_us = s->now_us; c.us_max = s->us_max;
	c.t0 = s->now_us ? s->now_us() : 0; c.first = 1;
	s->calls++;
	if (s->clearing) {
		while (s->clear_row < fb->h) {
			if (!ui_more(&c)) { done = 0; goto out; }
			ui_fill(fb, 0, s->clear_row, fb->w, 1, s->clear_c);
			s->clear_row++;
		}
		s->clearing = 0;
	}
	/* in priority order; an element may mark itself dirty again inside step (waterfall) */
	for (int i = 0; i < s->n; i++) {
		struct ui_widget *w = s->wl[i];
		if (!w->dirty)
			continue;
		w->dirty = 0;
		if (!w->step(w, &c)) { w->dirty = 1; done = 0; break; }
	}
	for (int i = 0; done && i < s->n; i++)
		if (s->wl[i]->dirty) done = 0;
out:
	s->last_px = fb->px - c.px0;
	if (s->now_us) {
		s->last_us = s->now_us() - c.t0;
		if (s->last_us > s->max_us) s->max_us = s->last_us;
	}
	if (fb->flush && fb->ymin != UI_NONE)
		fb->flush(fb->ymin, (u32)(fb->ymax - fb->ymin + 1));
	fb->ymin = UI_NONE; fb->ymax = 0;
	return done;
}
