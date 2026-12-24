/* FNIRSI style library, core: RGB565 composing in a strip or a full frame, partial update, text, number field.
   C99, no malloc, no float, no dependency.  See lib/README.md. */
#ifndef FN_CORE_H
#define FN_CORE_H
#include <stdint.h>
#include <stddef.h>
#include "fn_tokens.h"
#include "fn_font.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef FN_DIRTY_MAX
#define FN_DIRTY_MAX 24             /* changed rectangles kept per update */
#endif
#define FN_NUM_MAX 8                /* digit cells of a number field */

typedef struct fn_ctx fn_ctx;
typedef struct { int16_t x, y, w, h; } fn_rect;
typedef struct { int16_t x, y, w, h; uint32_t key; } fn_op;      /* one entry of the display list */

/* One finished piece of the screen: w*h RGB565 words, rows from the top.  Write it with one window command. */
typedef void (*fn_send_fn)(void *user, int x, int y, int w, int h, const uint16_t *px);
/* The application's screen: it calls the drawing functions for the whole screen, every time, in the same order. */
typedef void (*fn_draw_fn)(fn_ctx *c, void *user);

typedef struct {
    int16_t w, h;                   /* screen */
    uint8_t cls;                    /* FN_CLASS_S, _F, _T, _X */
    uint8_t theme;                  /* FN_DARK, FN_LIGHT */
    uint16_t *buf; uint32_t buf_px; /* composing buffer: a strip (>= w pixels) or the whole frame */
    fn_op *ops; uint16_t ops_n;     /* memory for the two display lists (half each); 0 = every update is a full redraw */
    fn_send_fn send; void *user;
    const fn_font_t *font[FN_NFONT];/* the sets the application links; unused ones may be 0 */
} fn_config;

struct fn_ctx {
    fn_config cfg;
    const fn_size_t *z;
    const uint16_t *col;            /* colours of the theme by role */
    int16_t cx, cy, cw, ch;         /* window being composed, screen coordinates */
    uint8_t pass;                   /* 0 draw, 1 list */
    uint8_t have_old, overflow;
    fn_op *o_old, *o_new; uint16_t n_old, n_new, o_cap;
    fn_rect dirty[FN_DIRTY_MAX]; uint8_t n_dirty;
    /* statistics of the last fn_frame / fn_update */
    uint32_t st_px, st_pieces, st_max_piece_px, st_fallback;
};

enum { FN_LEFT = 0, FN_RIGHT = 1, FN_CENTER = 2 };

/* ---- life cycle ---- */
int  fn_init(fn_ctx *c, const fn_config *cfg);                   /* 0 = ok, -1 = bad configuration */
void fn_set_theme(fn_ctx *c, int theme);                         /* the next update redraws everything */
void fn_frame(fn_ctx *c, fn_draw_fn draw, void *user);           /* whole screen, in pieces that fit the buffer */
uint32_t fn_update(fn_ctx *c, fn_draw_fn draw, void *user);      /* only what changed since the last call; returns pixels sent */
void fn_invalidate(fn_ctx *c, int x, int y, int w, int h);       /* force a rectangle into the next fn_update */
void fn_rect_update(fn_ctx *c, fn_draw_fn draw, void *user, int x, int y, int w, int h);   /* compose and send one rectangle now */

/* ---- colours ---- */
static inline uint16_t fn_color(const fn_ctx *c, fn_role r) { return c->col[r]; }
uint16_t fn_blend16(uint16_t under, uint16_t fg, int cov);       /* cov 0..16, mixed in linear light */
const uint16_t *fn_pair_table(const fn_ctx *c, fn_role bg, fn_role fg);     /* colours between bg and fg, or 0 */
static inline const fn_font_t *fn_font(const fn_ctx *c, int id) { return c->cfg.font[id]; }

/* ---- primitives (coordinates in screen pixels; everything is clipped to the screen) ---- */
void fn_fill(fn_ctx *c, int x, int y, int w, int h, fn_role col);
void fn_fill565(fn_ctx *c, int x, int y, int w, int h, uint16_t col);
void fn_line(fn_ctx *c, int x, int y, int n, int vertical, fn_role col, int th, int dash_on, int dash_off);
void fn_tri(fn_ctx *c, int x, int y, int size, int dir, fn_role col);       /* dir: 'l' 'r' 'u' 'd', tip at x,y */
int  fn_icon(fn_ctx *c, const fn_icon_t *ic, int x, int y, fn_role col);    /* returns x after it */

/* ---- text: UTF-8, y = top of the capitals, bg = role of the fill under the text ---- */
int  fn_text_width(const fn_font_t *f, const char *s);
int  fn_text(fn_ctx *c, const fn_font_t *f, int x, int y, const char *s, fn_role fg, fn_role bg, int align);
int  fn_text_n(fn_ctx *c, const fn_font_t *f, int x, int y, const char *s, int nbytes, fn_role fg, fn_role bg, int align);
uint32_t fn_utf8(const char **s, const char *end);               /* next code point; U+FFFD for a bad sequence */
int  fn_wrap(const fn_font_t *f, const char *s, int maxw, const char **next);   /* bytes of the first line; *next = rest */

/* ---- number field: [sign][n digit cells and one point cell][gap][unit]; nothing moves when the value changes ---- */
typedef struct {
    char d[FN_NUM_MAX + 1];         /* one char per cell: '0'..'9', ' ' blank, '-' figure dash, 'O', 'L' */
    uint8_t n;                      /* cells */
    uint8_t point;                  /* cells before the point; point == n: no point */
    uint8_t neg;
    int8_t edit;                    /* cell in work (light cell), -1 = none */
    uint8_t grey;                   /* last cells drawn in the grey colour (unsure digits) */
    const char *unit;               /* with its prefix, or 0 */
} fn_numval;

typedef struct {
    const fn_font_t *font, *ufont;  /* ufont 0 = font */
    uint8_t sign;                   /* 0 no sign cell, 1 sign cell (minus only), 2 plus is shown too */
    uint8_t align;                  /* x is the left edge, the right edge or the centre of the whole field */
    int8_t gap;                     /* px between the last digit and the unit; -1 = the font's */
    int16_t unit_w;                 /* px kept for the unit: the widest that may appear; -1 = this unit's own width */
    fn_role col, ucol, gcol, bg;    /* digits, unit, grey digits, fill under the field */
    fn_role ebg, efg;               /* the cell in work */
} fn_numfmt;

int  fn_num(fn_ctx *c, const fn_numfmt *f, int x, int y, const fn_numval *v);   /* returns the left edge of the field */
int  fn_num_width(const fn_numfmt *f, int ncells, const char *unit);
void fn_numfmt_init(fn_numfmt *f, const fn_font_t *font, fn_role col, fn_role bg);
/* value -> cells.  counts = |value| * 10^frac, rounded by the caller. */
void fn_fmt_fixed(fn_numval *v, int32_t counts, int ints, int frac, int blank_zeros);   /* too large: OL */
void fn_fmt_dashes(fn_numval *v, int n, int point);
void fn_fmt_ol(fn_numval *v, int n);
/* engineering format: value = mant * 10^e10, n significant digits, prefix p n µ m - k M G.  *range keeps the range
   shown before (0 at start): it is left downwards only below 95 % of its lower end.  Returns the prefix ("" .. "G"). */
const char *fn_fmt_eng(fn_numval *v, int64_t mant, int e10, int n, int16_t *range);
/* range 0..n-1 with hysteresis.  up[i] = first value that no longer fits range i (n-1 entries); low_end[i] = lower end
   of range i+1: it is left downwards only below 95 % of that.  prev = range shown before, -1 at start. */
int  fn_range_pick(const int32_t *up, const int32_t *low_end, int n, int32_t value, int prev);

#ifdef __cplusplus
}
#endif
#endif
