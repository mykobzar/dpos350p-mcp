/* Internal helpers of the FNIRSI style library. */
#ifndef FN_PRIV_H
#define FN_PRIV_H
#include "fn_core.h"

uint32_t fn__h(uint32_t h, uint32_t v);                          /* FNV-1a step over the four bytes of v */
void fn__op(fn_ctx *c, int x, int y, int w, int h, uint32_t key);/* note an entry of the display list (list pass) */
#define FN__H0 2166136261u
/* FN_FAULT = n builds one deliberate mistake; tools/check_c.py proves that its checks catch each of them. */
#ifndef FN_FAULT
#define FN_FAULT 0
#endif

static inline int fn__in(const fn_ctx *c, int x, int y) { return x >= c->cx && x < c->cx + c->cw && y >= c->cy && y < c->cy + c->ch; }
static inline uint16_t *fn__at(fn_ctx *c, int x, int y) { return c->cfg.buf + (size_t)(y - c->cy) * (size_t)c->cw + (size_t)(x - c->cx); }
static inline void fn__put(fn_ctx *c, int x, int y, uint16_t v) { if (fn__in(c, x, y)) *fn__at(c, x, y) = v; }
/* fill in the draw pass only (no display-list entry) */
static inline void fn_pass_fill(fn_ctx *c, int x, int y, int w, int h, uint16_t v)
{
    int x0 = x > c->cx ? x : c->cx, y0 = y > c->cy ? y : c->cy, x1 = x + w < c->cx + c->cw ? x + w : c->cx + c->cw, y1 = y + h < c->cy + c->ch ? y + h : c->cy + c->ch, xx, yy;
    for (yy = y0; yy < y1; yy++) { uint16_t *p = fn__at(c, x0, yy); for (xx = x0; xx < x1; xx++) *p++ = v; }
}
#endif
