/* Font data of the FNIRSI style library: run-length coded grey glyphs.  Format: fonts/FORMAT.md. */
#ifndef FN_FONT_H
#define FN_FONT_H
#include <stdint.h>

/* 7 bytes per glyph: offset of its pixel stream (little endian), advance, x offset of the first column from the pen,
   y offset of the bottom row above the baseline, width, height. */
typedef struct { uint8_t off_lo, off_hi, adv; int8_t xo, yo; uint8_t w, h; } fn_glyph_t;

typedef struct fn_font {
    const uint16_t *cp;             /* sorted code points */
    const fn_glyph_t *g;
    const uint8_t *px;              /* 4-bit tokens, high nibble first; one stream per glyph, byte aligned */
    const struct fn_font *extra;    /* signs that are not part of the family (arrows), or 0 */
    uint16_t n;
    uint8_t bits;                   /* 4 or 2 */
    uint8_t cap, asc, desc;         /* nominal capital height, rows kept above and below the baseline */
    uint8_t real;                   /* real capital height of the glyphs */
    uint8_t pitch, pw;              /* advance of a digit and of the point */
    uint8_t unit_gap;               /* px between the last digit and the unit */
} fn_font_t;

/* 1-bit pictogram: rows from the top, packed from the high bit, each row padded to a byte */
typedef struct { const uint8_t *bits; uint8_t w, h; } fn_icon_t;

#endif
