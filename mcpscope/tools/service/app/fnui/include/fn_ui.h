/* FNIRSI style library, components of the layout "square tiles": tile, label, state chip, list row, switch, button,
   key hints, touch key, bars, scales, dialog, notice, error, number entry, keypad.
   Sizes come from the size class of the screen (fn_ctx.z).  Texts are given by the application in its language. */
#ifndef FN_UI_H
#define FN_UI_H
#include "fn_core.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef enum { FN_ST_NORMAL, FN_ST_SEL, FN_ST_OFF, FN_ST_ERR, FN_ST_PRESS, FN_ST_ON, FN_ST_EDIT } fn_state;
typedef enum { FN_CHIP_OK, FN_CHIP_WARN, FN_CHIP_ERROR, FN_CHIP_INFO, FN_CHIP_QUIET, FN_CHIP_OFF, FN_CHIP_SEL } fn_chip_kind;
#define FN_ROLE_AUTO FN_NROLE       /* "take the colour of the state" */

/* fonts of the size class */
static inline const fn_font_t *fn_tx(const fn_ctx *c) { return c->cfg.font[c->z->tx]; }     /* text */
static inline const fn_font_t *fn_lb(const fn_ctx *c) { return c->cfg.font[c->z->lb]; }     /* label */
static inline const fn_font_t *fn_li(const fn_ctx *c) { return c->cfg.font[c->z->li]; }     /* list row */
static inline const fn_font_t *fn_un(const fn_ctx *c) { return c->cfg.font[c->z->un]; }     /* unit, state word */
static inline const fn_font_t *fn_nm(const fn_ctx *c) { return c->cfg.font[c->z->num]; }    /* main numerals */
static inline const fn_font_t *fn_n2(const fn_ctx *c) { return c->cfg.font[c->z->num2]; }   /* second numerals */

/* ---- placing text ---- */
int fn_ty(const fn_font_t *f, int y, int h);                     /* top of capitals centred in a place h px high */
int fn_base(const fn_font_t *f, const fn_font_t *ref, int y, int h);   /* the same, on the baseline of the face `ref` */
/* text centred vertically in h; ref != 0: on the baseline of that face (a label beside its value) */
int fn_label(fn_ctx *c, const fn_font_t *f, int x, int y, int h, const char *s, fn_role fg, fn_role bg, int align, const fn_font_t *ref);
/* first of f1, f2 in which the text fits maxw */
int fn_fit(fn_ctx *c, const fn_font_t *f1, const fn_font_t *f2, int x, int y, int h, const char *s, fn_role fg, fn_role bg, int maxw, int align);
void fn_title(fn_ctx *c, const char *s, const char *right);      /* screen title line: no fill */
int  fn_para(fn_ctx *c, const fn_font_t *f, int x, int y, int w, const char *s, fn_role fg, fn_role bg, int max_lines, int pitch);   /* returns lines needed */

/* ---- tile, chip ---- */
void fn_tile(fn_ctx *c, int x, int y, int w, int h, fn_role col);
void fn_chip(fn_ctx *c, int x, int y, int w, int h, const char *word, fn_chip_kind kind, const fn_font_t *font);

/* ---- list row ---- */
typedef struct {
    const char *label, *value;      /* value: text at the right, or 0 */
    const fn_numval *num;           /* number at the right, or 0 */
    uint8_t num_sign; int16_t num_unit_w;
    uint8_t st;                     /* fn_state: NORMAL, SEL, OFF, ERR, PRESS */
    uint8_t h;                      /* 0 = row height of the size class */
    uint8_t nav;                    /* arrow to a submenu */
    uint8_t toggle;                 /* 0 none, 1 off, 2 on */
    const char *toggle_word;        /* "On" / "Off" in the language of the screen */
    uint8_t mark;                   /* "in force" bar at the left edge */
    uint8_t shrink;                 /* a label too long for the row takes the label face */
    const fn_font_t *font, *lfont;  /* 0 = list face */
    fn_role vcol;                   /* FN_ROLE_AUTO or the colour of the value */
    fn_role surf;                   /* fill under the row: FN_ZONE1 (default 0 is replaced by it), FN_ZONE2 */
} fn_row_t;
void fn_row_init(fn_row_t *r, const char *label);
int  fn_row(fn_ctx *c, int x, int y, int w, const fn_row_t *r);  /* returns the row height */
int  fn_switch(fn_ctx *c, int xr, int y, int h, int on, fn_state st, fn_role surf);      /* returns its left edge */
void fn_scroll(fn_ctx *c, int x, int y, int h, int first, int shown, int total, fn_role surf);

/* ---- button, keys ---- */
void fn_button(fn_ctx *c, int x, int y, int w, int h, const char *label, fn_state st, fn_role surf, const fn_font_t *font);
/* touch key or value tile: name on top, value under it (sub or num; num_unit_w = px kept for its unit, -1 = own width),
   channel block at the left (ch = FN_ROLE_AUTO: none) */
void fn_key(fn_ctx *c, int x, int y, int w, int h, const char *label, const char *sub, const fn_numval *num, int num_unit_w, fn_state st, fn_role ch, const fn_font_t *font);

/* one tile over each hardware key that acts now (five keys under a 320 px screen) */
typedef struct { const char *label; const char *hold; const fn_icon_t *icon; } fn_hint;      /* label 0 and hold 0: no tile; icon instead of the label */
enum { FN_HINT_NONE = -1, FN_HINT_ALL = 99 };
void fn_hint_row(fn_ctx *c, const fn_hint *h, int press, int hold, int hold_frac256);        /* press / hold: key index, FN_HINT_NONE or FN_HINT_ALL */
void fn_wide_hint(fn_ctx *c, const char *left, const char *right, const fn_icon_t *sign_l, const fn_icon_t *sign_r);
void fn_soft_keys(fn_ctx *c, const char *const *labels, int n, int press);   /* n equal tiles over n keys (meters) */

/* ---- bars and scales ---- */
int  fn_bar(fn_ctx *c, int x, int y, int w, int32_t num, int32_t den, fn_role surf, fn_role col);    /* 8 px high, steps of 4 px; returns the fill width */
void fn_limit_bar(fn_ctx *c, int x, int y, int w, int32_t num, int32_t den, int on, fn_role surf);   /* caution colour from 90 % */
void fn_progress(fn_ctx *c, int x, int y, int w, int percent, const char *label, fn_role surf);
/* solid bar over a range with 31 ticks and nlab+1 numbers under it; fill = fw px */
void fn_scale_bar(fn_ctx *c, int x, int y, int w, int fw, const char *const *labels, int nlab, fn_role surf);
/* band lo..hi with a mark for the value now and a notch for the mean (pixel positions inside the bar) */
void fn_band_bar(fn_ctx *c, int x, int y, int w, int lo, int hi, int now, int avg);

/* measurement tile: channel block and name on top, value below, right aligned at a fixed place */
void fn_mtile(fn_ctx *c, int x, int y, int w, int h, fn_role ch, const char *label, const fn_numval *v, int unit_w, int sign);

/* ---- numbers ---- */
/* main reading: numeral set, unit in the unit face on the same baseline; x = right edge */
int  fn_big(fn_ctx *c, const fn_font_t *f, int xr, int y, const fn_numval *v, const char *widest_unit, fn_role col, fn_role ucol, fn_role bg, int sign);
/* a set value in its own tile: label and value on one baseline; SEL filled, EDIT: number field filled, digit in work light */
void fn_settile(fn_ctx *c, int x, int y, int w, int h, const char *label, const fn_numval *v, fn_state st);
/* counter tile: label in the small face, value right aligned */
void fn_counter(fn_ctx *c, int x, int y, int w, int h, const char *label, const fn_numval *v, const char *widest_unit);

/* ---- dialog, notice, error ---- */
void fn_dialog(fn_ctx *c, int x, int y, int w, int h, const char *ask, const char *more, const char *const *buttons, int nbuttons, int focus, int touch);
void fn_toast(fn_ctx *c, int x, int y, int w, int h, const char *txt);
void fn_errorbox(fn_ctx *c, int x, int y, int w, int h, const char *title, const char *reason, const char *action);

/* ---- touch keypad (class T): typed digits, limits line, digit keys, unit keys ---- */
typedef struct { const char *title, *limits, *typed; const char *const *units; uint8_t unit_ok[4]; uint8_t bad; const char *cancel; } fn_keypad_t;
void fn_keypad(fn_ctx *c, int x, int y, const fn_keypad_t *k);
int  fn_keypad_hit(int x, int y, int px, int py);                /* touch -> '0'..'9', '.', 'c' cancel, 'e' erase, 'A'..'D' unit, 0 none */

#ifdef __cplusplus
}
#endif
#endif
