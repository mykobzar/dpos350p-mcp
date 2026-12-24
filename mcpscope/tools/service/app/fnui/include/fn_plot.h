/* FNIRSI style library, plots: grid lines are fn_line(); here are the traces (crisp runs, min/max band, smooth 2 px
   curve, soft fill), the cursor, and the phosphor trace of the scope (levels 2 and 3).  Whole numbers only. */
#ifndef FN_PLOT_H
#define FN_PLOT_H
#include "fn_core.h"
#ifdef __cplusplus
extern "C" {
#endif

static inline uint16_t fn_channel(const fn_ctx *c, int ch) { return c->col[FN_CH1 + (ch & 3)]; }   /* ch 0..3 */
uint16_t fn_band_color(const fn_ctx *c, int ch);                 /* colour of the min/max band of a channel */

/* One vertical run per column: column i covers x+i .. x+i+w-1, rows lo[i]..hi[i] inclusive, cut to clip0..clip1.
   The crisp line (noisy scope trace, spectrum) and the min/max band. */
void fn_spans(fn_ctx *c, int x, const int16_t *lo, const int16_t *hi, int n, uint16_t col, int w, int clip0, int clip1);
/* Smooth curve 2 px thick.  Column i holds the centre line between lo16[i] and hi16[i], in 1/16 px (row r = centre of
   pixel row r; lo = hi for one value per column).  Edge pixels are mixed in linear light with what is under them.
   Built with FN_CURVE_AA 0 (level MIN1) it is drawn crisp. */
void fn_curve(fn_ctx *c, int x, const int16_t *lo16, const int16_t *hi16, int n, uint16_t col, int clip0, int clip1);
/* Soft fill from the curve down to `bottom`: only plot background and grid pixels change.  After the grid, before the curves. */
void fn_underfill(fn_ctx *c, int x, const int16_t *top, int n, int bottom, int ch, int clip0);
/* Samples -> columns for fn_curve / fn_spans: y[k] in 1/16 px, one sample every dx16/16 px starting at x0_16.
   Fills lo16/hi16 for columns c0..c0+n-1 (min and max of the polyline inside each column).  Returns columns filled. */
int  fn_columns(const int16_t *y16, int nsamples, int32_t x0_16, int32_t dx16, int c0, int16_t *lo16, int16_t *hi16, int n);
/* dashed cursor over the grid with a filled tag in the upper (top) or lower gutter */
void fn_cursor(fn_ctx *c, int x, int gx, int gy, int gw, int gh, const char *tag, const fn_font_t *font, int sel, int top);

/* mark on the edge of a plot: a filled tab with a letter and a pointed end.  x, y = tip; dir = 'r', 'l' or 'd' */
void fn_flag(fn_ctx *c, int x, int y, int dir, fn_role col, const char *letter, const fn_font_t *font);

#if FN_LEVEL >= 2
/* ---- phosphor: a hit map per channel that fades; brighter = hit more often ---- */
#if FN_LEVEL >= 3
typedef uint16_t fn_phos_px;        /* full form: 16 bits per pixel, sub-pixel deposits */
#else
typedef uint8_t fn_phos_px;         /* level 2: 8 bits per pixel, whole-row deposits */
#endif
typedef struct {
    fn_phos_px *acc, *dep;          /* gw*gh each: the glowing map and the deposits of the frame in work (dep may be shared by the channels) */
    const uint16_t *colgain;        /* per column 256 * fewest / own number of samples, or 0 */
    int16_t gw, gh;
    uint16_t k;                     /* forgotten per frame in 1/256: FN_PHOS_K_NONE, _SHORT, _LONG */
    uint8_t shift;                  /* deposits are divided by 2^shift (fn_phos_shift) */
    uint32_t ref, gen;              /* gain reference and frame counter, set by fn_phos_commit */
} fn_phos;
void fn_phos_init(fn_phos *p, fn_phos_px *acc, fn_phos_px *dep, int gw, int gh, int k, int shift);
int  fn_phos_shift(int samples_per_col_x16, int acquisitions, int k);
/* one acquisition: n ADC codes (-128..127); xi[k] = column of sample k; top[code+128], bot[code+128] = upper and lower
   edge of the strip of a code in 1/16 px from the top of the grid */
void fn_phos_acq(fn_phos *p, const int8_t *codes, const int16_t *xi, int n, const int32_t *top, const int32_t *bot);
void fn_phos_span(fn_phos *p, int col, int32_t a16, int32_t b16);
void fn_phos_commit(fn_phos *p);                                /* end of a display frame: fade, add the deposits, find the gain */
void fn_phos_draw(fn_ctx *c, const fn_phos *p, int x, int y, int ch);       /* a pixel is written only where it gets brighter (darker in the light theme) */
void fn_phos_colgain(uint16_t *cg, const uint16_t *count, int gw);
void fn_phos_strips(int32_t *top, int32_t *bot, int gh, int32_t zero16, int32_t step16);  /* strip edges of the 256 codes: code 0 at zero16, step16 per code (1/16 px) */
#endif

#ifdef __cplusplus
}
#endif
#endif
