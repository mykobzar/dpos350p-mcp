/* R4-b. Screen layer of the RADIO app: fonts S/M/L (Terminus Bold, Uni2) and screen elements (common/ui/ui_widgets.h).
 * The same code draws into the device framebuffer (1022×600 RGB565, row 0x7FC = 2044 bytes) and into a buffer on the PC.
 *
 * Rules (per the UI spec):
 *  - an element owns its rectangle and never draws outside it;
 *  - an element remembers what it has drawn (shadow copy in its struct, cacheable memory) and draws only the difference;
 *    the framebuffer is never read;
 *  - only the scheduler ui_sched_step() draws: a portion is limited by the number of pixels written and by time (the clock is a
 *    pointer to an app function); long redraws go in portions;
 *  - no malloc, no stdio, no float; memory for long arrays (spectrum, waterfall, constellation) is supplied by the app.
 * API description and call order — see the comments below. */
#pragma once

typedef unsigned char u8;               /* the same definitions as in core/hw.h (a repeated typedef is allowed in C11) */
typedef unsigned short u16;
typedef unsigned int u32;
typedef signed short s16;
typedef signed int s32;

/* ---- screen and grid ---- */
#define UI_W       1022
#define UI_H       600
#define UI_STRIDE  2044                 /* bytes per row of the device framebuffer (0x7FC) */
#define UI_X(c)    (7 + 16 * (c))       /* column 0..62 -> x */
#define UI_Y(r)    (12 + 32 * (r))      /* row 0..17 -> y */
#define UI_CW      16
#define UI_CH      32

/* ---- colours; conversion to RGB565 — as RGB565() in core/hw.h ---- */
#define UI_RGB565(r, g, b) ((u16)((((r) & 0xf8) << 8) | (((g) & 0xfc) << 3) | ((b) >> 3)))
#define UI_BG    UI_RGB565(8, 8, 8)
#define UI_VAL   UI_RGB565(235, 235, 235)
#define UI_LAB   UI_RGB565(140, 140, 140)
#define UI_AMB   UI_RGB565(255, 176, 0)
#define UI_RED   UI_RGB565(255, 64, 64)
#define UI_BLU   UI_RGB565(80, 160, 255)
#define UI_PLATE UI_RGB565(36, 36, 36)
#define UI_GRID  UI_RGB565(28, 28, 28)
#define UI_BAR   UI_RGB565(90, 90, 90)
#define UI_FILL  UI_RGB565(46, 46, 46)

#define UI_NONE  0xFFFFu                /* "none" / "unknown" in shadow copies */

/* ---- framebuffer ---- */
struct ui_fb {
	u16 *base;                           /* pixel (0,0) */
	u32 stride;                          /* bytes per row (2044 on the device) */
	u16 w, h;
	u32 px;                              /* counter of pixels written (always grows; for the budget and checks) */
	u16 ymin, ymax;                      /* rows touched since the last reset (for flush) */
	void (*flush)(u32 y, u32 n);         /* NULL for the uncached device buffer and for the PC */
};
void ui_fb_init(struct ui_fb *fb, void *base, u32 stride, u16 w, u16 h);
void ui_fill(struct ui_fb *fb, int x, int y, int w, int h, u16 c);          /* clipped at the buffer edges */
void ui_pixel(struct ui_fb *fb, int x, int y, u16 c);
void ui_blit_line(struct ui_fb *fb, int x, int y, const u16 *src, int n);  /* one RGB565 row */

/* ---- fonts: S 12×24, M 16×32, L 32×64 (= M, every pixel doubled) ---- */
enum { UI_F_S, UI_F_M, UI_F_L };
u16  ui_font_w(int f);
u16  ui_font_h(int f);
u16  ui_glyph(int f, u32 cp);           /* code -> glyph number; no glyph -> substitution (– -> - …) -> UI_NONE */
void ui_glyph_draw(struct ui_fb *fb, int x, int y, int f, u16 g, u16 fg, u16 bg);   /* the whole cell: fg + background */

/* UTF-8 -> code point. *p advances; 0 at end of string; error -> U+FFFD. */
u32 ui_utf8_next(const char **p);
u32 ui_from_utf8(u16 *dst, u32 cap, const u8 *src, u32 n);   /* -> number of code points (UCS-2) */

/* ---- drawing portion: pixel and time budget ---- */
struct ui_ctx {
	struct ui_fb *fb;
	u32 px0, px_max;                     /* fb->px at the start of the portion, write limit */
	u32 t0, us_max;                      /* start time (µs), limit */
	u32 (*now_us)(void);                 /* NULL — pixel budget only */
	u8 first;                            /* the first unit of a portion is always drawn (otherwise no forward progress) */
};
int ui_more(struct ui_ctx *c);          /* 1 = the next unit (cell, column, row) may be drawn */

/* ---- element: common head ---- */
struct ui_widget;
typedef int  (*ui_step_fn)(struct ui_widget *w, struct ui_ctx *c);   /* 1 = everything drawn */
typedef void (*ui_reset_fn)(struct ui_widget *w);                    /* "area filled with UI_BG" */
struct ui_widget { ui_step_fn step; ui_reset_fn reset; u8 dirty; };

/* ---- text field: one fixed-width line ---- */
#define UI_TEXT_MAX 84                  /* 1008 / 12 cells of font S */
enum { UI_LEFT = 0, UI_RIGHT = 1 };
#define UI_T_NUM 1                      /* number: overflow -> ">>>>"; otherwise truncation with "…" */
struct ui_text {
	struct ui_widget base;
	u16 x, y;                            /* top-left of the first cell (pixels) */
	u8 font, ncell, align, flags;
	u16 bg, gsp;                         /* background; glyph number of "space" */
	u16 n;                               /* code points typed (while typing, may be > ncell) */
	u8 next;                             /* progress of portioned drawing */
	u16 g[UI_TEXT_MAX], fg[UI_TEXT_MAX];   /* what should be shown */
	u16 sg[UI_TEXT_MAX], sfg[UI_TEXT_MAX]; /* what is on screen (shadow) */
};
/* w_px — field width in pixels; cells = w_px / glyph width. UI_T_MID in flags: y is the top of a grid row, the glyph is placed
 * in the middle of the 32-pixel row (font S: 4 pixels from the top, as in the mockups). */
#define UI_T_MID 2
void ui_text_init(struct ui_text *t, int x, int y, int w_px, int font, int align, int flags, u16 bg);
void ui_text_begin(struct ui_text *t);
void ui_text_add(struct ui_text *t, const char *utf8, u16 fg);
void ui_text_addu(struct ui_text *t, const u16 *s, u32 n, u16 fg);   /* UCS-2; control characters — see ui.c */
void ui_text_end(struct ui_text *t);    /* alignment, overflow; marks the field for redraw */
void ui_text_set(struct ui_text *t, const char *utf8, u16 fg);
void ui_text_set2(struct ui_text *t, const char *a, u16 fa, const char *b, u16 fb);   /* label + value */
void ui_text_set_bg(struct ui_text *t, u16 bg);   /* background change: redraw of the whole field */

/* ---- text block: 1..3 lines, word wrap; if it does not fit — "…" or pages ---- */
#define UI_TB_LINES 3
#define UI_TB_MAX   256
enum { UI_TB_ELLIPSIS = 0, UI_TB_PAGES = 1 };
struct ui_textblock {
	struct ui_widget base;
	struct ui_text line[UI_TB_LINES];
	u8 nline, mode, page, npages;
	u16 fg;
	u16 n, buf[UI_TB_MAX];               /* text after cleanup (UCS-2) */
	u16 lstart[16], llen[16]; u8 nl;     /* split into lines */
	u32 t_page, period_ms;               /* page change (UI_TB_PAGES) */
};
void ui_textblock_init(struct ui_textblock *b, int x, int y, int w_px, int nline, int mode, u16 bg);
void ui_textblock_set(struct ui_textblock *b, const char *utf8, u16 fg, u32 now_ms);
void ui_textblock_setu(struct ui_textblock *b, const u16 *s, u32 n, u16 fg, u32 now_ms);
void ui_textblock_tick(struct ui_textblock *b, u32 now_ms);   /* pages once every period_ms (4000) */

/* ---- button: slot w×h (112×64), plate (w-8)×(h-4), label in font M centred ---- */
enum { UI_BTN_NORMAL, UI_BTN_CURRENT, UI_BTN_DISABLED };
#define UI_BTN_LABEL 8
struct ui_button {
	struct ui_widget base;
	u16 x, y, w, h;
	u8 state, pressed;                   /* pressed: 2-pixel UI_AMB frame while the finger is on the button */
	u8 s_plate, s_pressed;               /* shadow: plate drawn; which frame */
	struct ui_text t;
	char label[UI_BTN_LABEL * 3 + 1];
};
void ui_button_init(struct ui_button *b, int x, int y, int w, int h, const char *label, int state);
void ui_button_set(struct ui_button *b, const char *label, int state);
void ui_button_press(struct ui_button *b, int pressed);
int  ui_button_hit(const struct ui_button *b, int x, int y);

/* ---- indicator bar: [lo..hi] -> part of the width in colour fg, the rest UI_FILL ---- */
struct ui_bar {
	struct ui_widget base;
	u16 x, y, w, h;
	s16 lo, hi, val;
	u16 fg;
	u8 hidden, s_shown;                  /* s_shown 0: background on screen */
	u16 s_px, s_fg;
};
void ui_bar_init(struct ui_bar *b, int x, int y, int w, int h, s16 lo, s16 hi);
void ui_bar_set(struct ui_bar *b, s16 val, u16 fg);
void ui_bar_hide(struct ui_bar *b, int hidden);

/* ---- list: items of 2 rows (64 pixels), in columns, by pages ---- */
#define UI_LIST_MAX 15
struct ui_list_item { struct ui_text t1, t2; struct ui_bar bar; };   /* row 1 — M, row 2 — S (+ bar) */
struct ui_list;
typedef void (*ui_list_fill_fn)(void *ctx, int idx, int selected, struct ui_list_item *it);
struct ui_list {
	struct ui_widget base;
	u16 x, y, item_w, item_h, col_pitch;
	u8 rows, cols, has_bar;
	u16 count, first, sel;
	ui_list_fill_fn fill; void *ctx;
	u32 need_fill;                       /* one bit per visible item */
	u8 next;
	struct ui_list_item item[UI_LIST_MAX];
};
/* bar_w: width of the bar at the end of the second row (0 — none). */
void ui_list_init(struct ui_list *l, int x, int y, int item_w, int col_pitch, int rows, int cols, int bar_w,
                  ui_list_fill_fn fill, void *ctx);
void ui_list_set_count(struct ui_list *l, int count);
void ui_list_select(struct ui_list *l, int idx);       /* the selected one — on the visible page */
void ui_list_page(struct ui_list *l, int dir);         /* +1 / -1 */
void ui_list_refresh(struct ui_list *l, int idx);      /* idx < 0 — all visible */
int  ui_list_hit(const struct ui_list *l, int x, int y);   /* -> item number or -1 */

/* ---- spectrum: columns (line) or bars (FM band) ---- */
enum { UI_SPEC_LINE, UI_SPEC_BARS };
struct ui_spectrum {
	struct ui_widget base;
	u16 x, y, w, h;
	u8 mode, bar_w, pad, grid_dy;        /* grid_dy: horizontal grid step (0 — none) */
	u8 grid_nv;                          /* vertical divisions (0 — none) */
	u16 n;                               /* LINE: = w; BARS: number of bars */
	u16 fg, bg, grid_c;
	u16 *val;                            /* LINE: y of the trace point from the top (0..h-1); BARS: height in pixels */
	u16 *col;                            /* BARS: bar colour or NULL (fg) */
	u16 *sh;                             /* shadow: LINE — 2*n (lo, hi); BARS — 2*n (height, colour) */
	u16 mark_x, mark_w, mark_c, s_mark_x;  /* marker/cursor (x from the left edge of the area; UI_NONE — none) */
	u16 next; u8 phase, s_bg, mark_hit;
};
/* val, col (may be NULL), sh — app memory: val[n], col[n], sh[2*n]. */
void ui_spectrum_init(struct ui_spectrum *s, int x, int y, int w, int h, int mode, int n, u16 *val, u16 *col, u16 *sh);
void ui_spectrum_changed(struct ui_spectrum *s);       /* the app has rewritten val/col */
/* bins dB×10 -> columns (maximum per column); top_db10 — top of the area, range_db10 — the whole height */
void ui_spectrum_set_db10(struct ui_spectrum *s, const s16 *db10, u32 nbins, s16 top_db10, s16 range_db10);
void ui_spectrum_marker(struct ui_spectrum *s, int mx, int mw, u16 c);   /* mx < 0 — remove */
int  ui_spectrum_bar_x(const struct ui_spectrum *s, int i);   /* BARS: x of bar i (absolute) */

/* ---- waterfall: ring of RGB565 rows (app memory: w*h u16), new row on top ---- */
struct ui_waterfall {
	struct ui_widget base;
	u16 x, y, w, h;
	u16 *ring;
	u16 head, filled;                    /* index of the newest row in the ring; rows filled */
	u16 draw_head, next;                 /* snapshot of head for the pass; progress of the pass */
	u8 busy;
	s16 lo_db10, hi_db10;                /* grey scale UI_BG..UI_VAL */
};
void ui_waterfall_init(struct ui_waterfall *wf, int x, int y, int w, int h, u16 *ring, s16 lo_db10, s16 hi_db10);
void ui_waterfall_push(struct ui_waterfall *wf, const u16 *line565);   /* w pixels */
void ui_waterfall_push_db10(struct ui_waterfall *wf, const s16 *db10, u32 n);

/* ---- RGB565 picture in a frame: nearest-neighbour downscale if larger; centred if smaller ---- */
struct ui_image {
	struct ui_widget base;
	u16 x, y, w, h, bg;
	const u16 *px; u16 iw, ih;
	u16 dx, dy, dw, dh;                  /* where it is drawn (from the top-left of the frame) */
	u16 sx, sy, sw, sh;                  /* what is on screen (shadow of the rectangle) */
	u16 next; u8 phase, s_any;
};
void ui_image_init(struct ui_image *im, int x, int y, int w, int h);
void ui_image_set(struct ui_image *im, const u16 *px, int iw, int ih);   /* px — do not change until drawing is finished */

/* ---- points (constellation): erase the old ones, place the new ones; point = (y << 8) | x within an area ≤ 256×256 ---- */
struct ui_scatter {
	struct ui_widget base;
	u16 x, y, w, h, fg;
	u16 *pts, *spts; u16 cap, n, sn;     /* app memory: pts[cap], spts[cap] */
	u16 next; u8 phase, s_bg;
};
void ui_scatter_init(struct ui_scatter *sc, int x, int y, int w, int h, u16 *pts, u16 *spts, int cap);
void ui_scatter_set(struct ui_scatter *sc, const u16 *pts, int n);

/* ---- scheduler ---- */
#define UI_SCHED_MAX 128
struct ui_sched {
	struct ui_fb *fb;
	struct ui_widget *wl[UI_SCHED_MAX];  /* order = priority */
	u16 n;
	u32 px_max, us_max;
	u32 (*now_us)(void);
	u16 clear_row, clear_c; u8 clearing;
	u32 last_px, last_us, max_us, calls; /* statistics of the last portion and the longest duration */
};
void ui_sched_init(struct ui_sched *s, struct ui_fb *fb, u32 px_max, u32 us_max, u32 (*now_us)(void));
int  ui_sched_add(struct ui_sched *s, struct ui_widget *w);   /* 0 — no room */
void ui_sched_remove_all(struct ui_sched *s);
void ui_sched_page(struct ui_sched *s, u16 bg);   /* clear the whole screen in portions, then all elements from scratch */
int  ui_sched_step(struct ui_sched *s);           /* one portion; 1 — nothing more to draw */
static inline void ui_dirty(struct ui_widget *w) { w->dirty = 1; }
