/* Widgets for the FM / DAB+ receiver screens on top of core/fb.c (task R1-D).
 * A design sketch, not compiled yet: names and sizes are a proposal for the app (R1-Zh / R4 / R5).
 *
 * Rules every widget follows:
 *  - It owns a fixed rectangle on the 16x32 grid (01_ui.md §2) and never draws outside it.
 *  - It keeps what it last drew (shadow) in cached RAM and redraws only the difference. The framebuffer is never
 *    read back (non-cacheable memory: reading is slow).
 *  - Drawing is cut into portions: ui_step() does at most UI_BUDGET_PX pixel writes and returns
 *    (S9 §4.2: one portion <= 100 us; the px/us value is measured first by fb_bench, 01_ui.md §8).
 *  - Colours are RGB565 constants from the palette below; state always has a word next to the colour.
 */
#pragma once
#include "hw.h"                         /* u8/u16/u32, RGB565(), fb_fill */

/* ---- grid ---- */
#define UI_X(c)   (7 + 16 * (c))        /* column 0..62 -> x */
#define UI_Y(r)   (12 + 32 * (r))       /* row 0..17 -> y */

/* ---- palette (01_ui.md §4) ---- */
#define C_BG     RGB565(8, 8, 8)        /* all zones */
#define C_VAL    RGB565(235, 235, 235)  /* values, words */
#define C_LAB    RGB565(140, 140, 140)  /* labels, units, "off", "--" */
#define C_AMB    RGB565(255, 176, 0)    /* attention / selected / work in progress */
#define C_RED    RGB565(255, 64, 64)    /* error, overload, data in doubt */
#define C_BLU    RGB565(80, 160, 255)   /* HOLD (frozen), PC in control */
#define C_PLATE  RGB565(36, 36, 36)     /* button plate */
#define C_GRID   RGB565(28, 28, 28)     /* graticule in plots */
#define C_BAR    RGB565(90, 90, 90)     /* secondary bars (band strip, not found channels) */
#define C_FILL   RGB565(46, 46, 46)     /* empty part of a bar meter */

/* ---- fonts: Terminus Bold, Uni2 set (512 glyphs), SIL OFL 1.1 ---- */
enum ui_font { F_S, F_M, F_L };          /* 12x24, 16x32, 32x64 (= F_M doubled) */
struct ui_fontdef {
	u8 w, h;
	u16 n;                               /* glyphs */
	const u16 *rows;                     /* n * h rows, bit 15 = leftmost pixel */
	const u16 *ucs;                      /* n code points, sorted, for binary search */
	const u16 *idx;                      /* glyph index per ucs[] entry */
};
/* Code point -> glyph; missing: fallback (U+2013 -> '-', ...) then '?' drawn in C_LAB. */
u16 ui_glyph(enum ui_font f, u16 cp);

/* Text inside the app is UCS-2 (u16), decoded once on arrival:
 * RDS: EBU Latin (EN 62106 Annex E) -> UCS-2; DAB: charset of the label/DLS (EBU Latin, UTF-8, UCS-2) -> UCS-2. */
u32 ui_from_ebu(u16 *dst, u32 cap, const u8 *src, u32 n);
u32 ui_from_utf8(u16 *dst, u32 cap, const u8 *src, u32 n);

/* ---- text field: fixed width, one row ---- */
#define UI_RUNS 4
struct ui_text {
	u8 col, row, ncol;                   /* place and width in cells of F_M (for F_S: cap = ncol*16/12) */
	u8 font, align;                      /* align: 0 left, 1 right */
	u16 txt[64];  u16 fg[UI_RUNS]; u8 run_end[UI_RUNS];   /* up to 4 colour runs: "OUT " grey + "ON 12 %" white */
	u16 shown[64]; u16 shown_fg[64];     /* shadow: per cell what is on the screen */
};
/* Set text; numbers too long for the field become ">>>>" (S9 §5.6), text too long ends with U+2026. */
void ui_text_set(struct ui_text *t, const u16 *s, u32 n, u16 fg);
void ui_text_runs(struct ui_text *t, const char *a, u16 fa, const char *b, u16 fb);   /* label + value */
int  ui_text_step(struct ui_text *t, u32 *budget);    /* draws changed cells only; 1 = done */

/* Wrapped text block (RDS RT: 2 lines, DLS: 3 lines; word wrap, pages every 4 s if longer) */
struct ui_textblock { u8 col, row, ncol, nrow; struct ui_text line[3]; u8 page, npages; u32 t_page; };
void ui_textblock_set(struct ui_textblock *b, const u16 *s, u32 n);

/* ---- button: one slot of the bottom bar (112x64, plate 104x60) or any cell rectangle ---- */
struct ui_button {
	u8 col, row, ncol, nrow;             /* touch rectangle = whole slot */
	const char *label;                   /* <= 6 chars of F_M */
	u16 fg;                              /* C_VAL, C_AMB (current page / confirm), C_LAB (disabled) */
	u8 pressed, enabled, dirty;          /* pressed: 2 px C_AMB frame while the finger is down */
	void (*on_tap)(int id);
};
void ui_button_draw(struct ui_button *b);
int  ui_button_hit(const struct ui_button *b, u16 x, u16 y);

/* ---- list: items of 2 rows (64 px), in columns, paged ---- */
struct ui_list {
	u8 col, row, ncols_item, nrows;      /* first cell, item width in cells, visible item rows */
	u8 columns;                          /* 1..3 item columns */
	u16 count, first, sel;               /* sel = current item, drawn in C_AMB */
	void (*draw_item)(int idx, u16 x, u16 y, u16 w, int selected);   /* line 1 F_M, line 2 F_S */
	u32 dirty_mask;                      /* one bit per visible item */
};
void ui_list_page(struct ui_list *l, int dir);
int  ui_list_hit(const struct ui_list *l, u16 x, u16 y);   /* -> item index or -1 */

/* ---- bar meter: horizontal, 16 px high inside a row ---- */
struct ui_bar { u16 x, y, w, h; short lo, hi; short val; u16 shown_px; u16 fg; };
void ui_bar_set(struct ui_bar *b, short val, u16 fg);   /* redraws only the pixels between old and new end */

/* ---- spectrum: w columns, y = dB, trace as vertical segments ---- */
struct ui_spectrum {
	u16 x, y, w, h;                      /* plot box (928 x 192 on DIAG) */
	short top_db, db_per_div, div_px;      /* 0 dBFS, 20 dB, 32 px */
	u16 *ylo, *yhi;                      /* shadow: drawn segment per column (2 * w u16, cached RAM) */
	u16 *ylo_new, *yhi_new;              /* next frame, from ui_spectrum_set() */
	u16 marker_x; u8 hold;               /* marker in C_AMB; hold: frozen, word HOLD in C_BLU */
	u16 next_col;                        /* progress of the portioned redraw */
};
/* Fold n FFT bins (dB x10) to w columns by max per column, store as y ranges. */
void ui_spectrum_set(struct ui_spectrum *s, const short *db10, u32 n);
int  ui_spectrum_step(struct ui_spectrum *s, u32 *budget);   /* per column: erase old segment, grid, new segment */

/* ---- waterfall: newest line on top, grey ramp C_BG..C_VAL ---- */
struct ui_waterfall {
	u16 x, y, w, h;                      /* 928 x 96 on DIAG */
	u16 *ring;                           /* h lines x w px RGB565 in cached RAM (178 KB) */
	u16 head;                            /* ring index of the newest line */
	u16 next_line;                       /* progress of the portioned copy to the screen */
	short lo_db10, hi_db10;                /* colour range */
};
void ui_waterfall_push(struct ui_waterfall *wf, const short *db10, u32 n);   /* converts one line into the ring */
int  ui_waterfall_step(struct ui_waterfall *wf, u32 *budget);   /* copies ring -> screen top to bottom, in portions */

/* ---- image blit (MOT SlideShow, 320x240 into a 336x256 box) ---- */
struct ui_image {
	u16 x, y, w, h;                      /* box */
	const u16 *px; u16 iw, ih;           /* decoded RGB565 (JPEG/PNG decoder writes here), scaled down by
	                                        nearest neighbour if larger than the box, centred if smaller */
	u16 next_line;
};
int ui_image_step(struct ui_image *im, u32 *budget);

/* ---- scatter (constellation 192x192) and trace plot (channel response, impulse response) ---- */
struct ui_scatter { u16 x, y, w, h; u16 n, shown_n; u16 *pts, *shown; };   /* erase old points, plot new */
int ui_scatter_step(struct ui_scatter *s, u32 *budget);

/* ---- touch: one point (touch_poll gives the first of up to 5; reads <= 20 per second) ---- */
enum ui_ev { EV_NONE, EV_DOWN, EV_DRAG, EV_TAP, EV_UP };
struct ui_touch { u16 x0, y0, x, y; u32 t_down; u8 down, moved; };
enum ui_ev ui_touch_update(struct ui_touch *t, const struct touch_pt *p, u32 now_ms);
/* TAP = up within 15 px of the down point and < 600 ms; DRAG = moved > 15 px (band strip, spectrum).
 * Action happens on release inside the same target. No long press, no multi-touch, never the power button. */

/* ---- scheduler: called once per main loop pass ---- */
#define UI_BUDGET_PX 4000                /* placeholder: set from fb_bench so that one call takes <= 100 us */
void ui_step(u32 now_ms);                /* order: pressed feedback, status bar, text, meters, graphics */
