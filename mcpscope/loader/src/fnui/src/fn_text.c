/* FNIRSI style library: UTF-8 text with grey glyphs through colour tables, and the number field. */
#include "fn_core.h"
#include "fn_priv.h"

/* ------------------------------------------------------------------------------------------------ UTF-8 */
uint32_t fn_utf8(const char **s, const char *end)
{
    const unsigned char *p = (const unsigned char *)*s; uint32_t c = *p, v; int n, i;
    if (c < 0x80) { *s += 1; return c; }
    if (c >= 0xC2 && c <= 0xDF) { n = 1; v = c & 0x1F; }
    else if (c >= 0xE0 && c <= 0xEF) { n = 2; v = c & 0x0F; }
    else if (c >= 0xF0 && c <= 0xF4) { n = 3; v = c & 0x07; }
    else { *s += 1; return 0xFFFD; }
    for (i = 1; i <= n; i++) {
        if ((FN_FAULT != 8 && end && (const char *)p + i >= end) || (p[i] & 0xC0) != 0x80) { *s += i; return 0xFFFD; }    /* truncated: stops before the byte that is not a continuation (also the final 0) */
        v = v << 6 | (p[i] & 0x3F);
    }
    *s += n + 1;
    if ((n == 2 && v < 0x800) || (n == 3 && v < 0x10000) || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) return 0xFFFD;
    return v;
}

/* ------------------------------------------------------------------------------------------------ glyphs */
static const fn_glyph_t *find1(const fn_font_t *f, uint32_t cp)
{
    int lo = 0, hi = (int)f->n - 1;
    while (lo <= hi) { int m = (lo + hi) >> 1; if (f->cp[m] == cp) return &f->g[m]; if (f->cp[m] < cp) lo = m + 1; else hi = m - 1; }
    return 0;
}

/* glyph of a code point and the set it lives in; a sign the sets lack is shown as '?' */
static const fn_glyph_t *find(const fn_font_t *f, uint32_t cp, const fn_font_t **src)
{
    const fn_glyph_t *g = cp < 0x10000 ? find1(f, cp) : 0;
    *src = f;
    if (!g && f->extra && cp < 0x10000) { g = find1(f->extra, cp); if (g) *src = f->extra; }
    if (!g) g = find1(f, '?');
    return g;
}

typedef struct { const uint8_t *p; uint8_t half, val, bits; uint16_t run; } rle_t;
static inline unsigned nib(rle_t *r) { unsigned v = r->half ? (unsigned)(*r->p++ & 15) : (unsigned)(*r->p >> 4); r->half ^= 1; return v; }
static inline unsigned rle_next(rle_t *r)
{
    unsigned k;
    if (r->run) { r->run--; return r->val; }
    k = nib(r);
    if (r->bits == 4) {
        if (k > 0 && k < 15) return k;
        r->val = (uint8_t)k; r->run = (uint16_t)nib(r); return k;
    } else {
        unsigned v = k >> 2, n = k & 3;
        if (v == 1 || v == 2 || n < 3) { r->val = (uint8_t)v; r->run = (uint16_t)n; return v; }
        n = nib(r); r->val = (uint8_t)v; r->run = (uint16_t)(n == 15 ? 18 : 3 + n); return v;
    }
}

/* Paint one glyph.  Level 0 leaves the pixel, the top level writes the text colour, the levels between go through the
   table of the pair (fill under the text, text colour).  Where the glyph meets ink of its neighbour, the stronger
   level stays: the level that is there is found by its colour in the same table. */
static void glyph(fn_ctx *c, const fn_font_t *f, const fn_glyph_t *g, int gx, int gy, const uint16_t *tab, uint16_t bgc, uint16_t fgc)
{
    rle_t r; int top = (1 << f->bits) - 1, x, y, w = g->w, h = g->h;
    if (gy >= c->cy + c->ch || gy + h <= c->cy || gx >= c->cx + c->cw || gx + w <= c->cx) return;
    r.p = f->px + (g->off_lo | g->off_hi << 8); r.half = 0; r.run = 0; r.val = 0; r.bits = f->bits;
    for (y = gy; y < gy + h && y < c->cy + c->ch; y++) {
        for (x = gx; x < gx + w; x++) {
            unsigned l = rle_next(&r); uint16_t *p, v, cur;
            if (!l || y < c->cy || x < c->cx || x >= c->cx + c->cw) continue;
            p = fn__at(c, x, y);
            if (l == (unsigned)top) { *p = fgc; continue; }
            cur = *p;
            if (tab) {
                v = tab[FN_FAULT == 1 ? (l < (unsigned)top - 1 ? l : l - 1) : l - 1];
                if (cur != bgc) {                                   /* ink of a neighbour: keep the stronger level */
                    int k;
                    if (cur == fgc) continue;
                    for (k = top - 2; k >= 0; k--) if (tab[k] == cur) break;
                    if (k >= 0 && (unsigned)k + 1 >= l) continue;
                }
            } else v = fn_blend16(bgc, fgc, (int)((l * 16 + (unsigned)top / 2) / (unsigned)top));
            *p = v;
        }
    }
}

int fn_text_width(const fn_font_t *f, const char *s)
{
    int w = 0; const fn_font_t *src;
    if (!f || !s) return 0;
    while (*s) { const fn_glyph_t *g = find(f, fn_utf8(&s, 0), &src); if (g) w += g->adv; }
    return w;
}

static int text_width_n(const fn_font_t *f, const char *s, const char *end)
{
    int w = 0; const fn_font_t *src;
    while (s < end && *s) { const fn_glyph_t *g = find(f, fn_utf8(&s, end), &src); if (g) w += g->adv; }
    return w;
}

int fn_text_n(fn_ctx *c, const fn_font_t *f, int x, int y, const char *s, int nbytes, fn_role fg, fn_role bg, int align)
{
    const char *end; int w, base; const uint16_t *tab; uint16_t bgc, fgc;
    if (!f || !s || nbytes <= 0) return x;
    if (fg >= FN_NROLE) fg = FN_TEXT;
    if (bg >= FN_NROLE) bg = FN_BG;
    end = s + nbytes; w = text_width_n(f, s, end);
    if (align == FN_RIGHT) x -= w; else if (align == FN_CENTER) x -= w / 2;
    base = y + f->cap; bgc = c->col[bg]; fgc = c->col[fg];
    tab = f->bits == FN_GLYPH_BITS ? fn_pair_table(c, bg, fg) : 0;
    if (!tab && !c->pass) c->st_fallback++;
    while (s < end && *s) {
        const fn_font_t *src; uint32_t cp = fn_utf8(&s, end); const fn_glyph_t *g = find(f, cp, &src);
        if (!g) continue;
        if (g->w && g->h) {
            int gx = x + g->xo, gy = base - g->yo - g->h;
            if (c->pass) {
                uint32_t k = fn__h(fn__h(fn__h(FN__H0, 5), cp << 8 | f->cap), (uint32_t)fgc << 16 | bgc);
                if (f->cap >= 30) fn__op(c, x, base - f->asc, g->adv, f->asc + f->desc, k);      /* a big digit goes out as its whole cell */
                else fn__op(c, gx, gy, g->w, g->h, k);
            } else glyph(c, src, g, gx, gy, src->bits == FN_GLYPH_BITS ? tab : 0, bgc, fgc);
        }
        x += g->adv;
    }
    return x;
}

int fn_text(fn_ctx *c, const fn_font_t *f, int x, int y, const char *s, fn_role fg, fn_role bg, int align)
{
    int n = 0;
    if (!s) return x;
    while (s[n]) n++;
    return fn_text_n(c, f, x, y, s, n, fg, bg, align);
}

/* Greedy word wrap: bytes of the first line that fits maxw (a single longer word is returned as it is). */
int fn_wrap(const fn_font_t *f, const char *s, int maxw, const char **next)
{
    int best = -1, i = 0;
    if (!f || !s) { if (next) *next = s; return 0; }
    for (;;) {
        while (s[i] && s[i] != ' ') i++;
        if (best < 0 || text_width_n(f, s, s + i) <= maxw) best = i; else break;
        if (!s[i]) break;
        i++;
    }
    if (next) *next = s[best] == ' ' ? s + best + 1 : s + best;
    return best;
}

/* ------------------------------------------------------------------------------------------------ number field */
static const int32_t P10[10] = {1, 10, 100, 1000, 10000, 100000, 1000000, 10000000, 100000000, 1000000000};

void fn_numfmt_init(fn_numfmt *f, const fn_font_t *font, fn_role col, fn_role bg)
{
    f->font = font; f->ufont = 0; f->sign = 0; f->align = FN_RIGHT; f->gap = -1; f->unit_w = -1;
    f->col = col; f->ucol = FN_TEXT2; f->gcol = FN_TEXT2; f->bg = bg; f->ebg = FN_EDIT; f->efg = FN_ON_EDIT;
}

void fn_fmt_dashes(fn_numval *v, int n, int point)
{
    int i;
    if (n < 1) n = 1;
    if (n > FN_NUM_MAX) n = FN_NUM_MAX;
    for (i = 0; i < n; i++) v->d[i] = '-';
    v->d[n] = 0; v->n = (uint8_t)n; v->point = (uint8_t)(point < 0 || point > n ? n : point); v->neg = 0; v->edit = -1; v->grey = 0; v->unit = 0;
}

void fn_fmt_ol(fn_numval *v, int n)
{
    int i, a;
    if (n < 2) n = 2;
    if (n > FN_NUM_MAX) n = FN_NUM_MAX;
    a = (n - 2) / 2;
    for (i = 0; i < n; i++) v->d[i] = ' ';
    v->d[a] = 'O'; v->d[a + 1] = 'L'; v->d[n] = 0; v->n = (uint8_t)n; v->point = (uint8_t)n; v->neg = 0; v->edit = -1; v->grey = 0; v->unit = 0;
}

void fn_fmt_fixed(fn_numval *v, int32_t counts, int ints, int frac, int blank)
{
    int n, i; uint32_t m = counts < 0 ? 0u - (uint32_t)counts : (uint32_t)counts;
    if (ints < 0) ints = 0;
    if (frac < 0) frac = 0;
    if (ints + frac < 1) ints = 1;
    if (ints + frac > FN_NUM_MAX) { if (ints > FN_NUM_MAX) ints = FN_NUM_MAX; frac = FN_NUM_MAX - ints; }
    n = ints + frac; v->n = (uint8_t)n; v->edit = -1; v->grey = 0; v->unit = 0; v->d[n] = 0;
    if (n < 10 && m >= (uint32_t)P10[n]) {                           /* does not fit: OL at the right, no point */
        for (i = 0; i < n; i++) v->d[i] = ' ';
        if (n >= 2) { v->d[n - 2] = 'O'; v->d[n - 1] = 'L'; } else v->d[0] = '-';
        v->point = (uint8_t)n; v->neg = 0; return;
    }
    for (i = n - 1; i >= 0; i--) { v->d[i] = (char)((m || i >= n - frac - 1) ? '0' + (int)(m % 10) : (blank ? ' ' : '0')); m /= 10; }
    v->point = (uint8_t)ints; v->neg = (uint8_t)(counts < 0);
}

static int ndig(uint64_t a) { int n = 0; while (a) { n++; a /= 10; } return n; }
static uint64_t pow10u(int k) { uint64_t r = 1; while (k-- > 0) r *= 10; return r; }
/* a * 10^k rounded to a whole number (k may be negative), half away from zero */
static uint64_t scale10(uint64_t a, int k)
{
    if (k >= 0) return k > 18 ? 0 : a * pow10u(k);
    if (-k > 18) return 0;
    { uint64_t d = pow10u(-k); return (a + d / 2) / d; }
}
/* a * 10^k >= 95, exactly */
static int ge95(uint64_t a, int k) { if (k >= 0) return k > 18 || a * pow10u(k) >= 95; return -k <= 18 && a / pow10u(-k) >= 95; }
static void put_digits(fn_numval *v, uint64_t m, int n, int minlen)
{
    int i;
    for (i = n - 1; i >= 0; i--) { v->d[i] = (char)((m || n - i <= minlen) ? '0' + (int)(m % 10) : ' '); m /= 10; }
    v->d[n] = 0; v->n = (uint8_t)n;
}

const char *fn_fmt_eng(fn_numval *v, int64_t mant, int e10, int n, int16_t *range)
{
    static const char *const PRE[8] = {"p", "n", "\xC2\xB5", "m", "", "k", "M", "G"};
    uint64_t a = mant < 0 ? 0u - (uint64_t)mant : (uint64_t)mant, m; int dm, e, e3, p, pi, pp = 0, pe3 = 0, have = range && *range;
    if (n < 1) n = 1;
    if (n > FN_NUM_MAX) n = FN_NUM_MAX;
    v->edit = -1; v->grey = 0; v->unit = 0; v->neg = (uint8_t)(mant < 0);
    if (have) { pp = *range & 15; pe3 = (*range >> 4) * 3 - 15; if (pp < 1 || pp > 3 || pe3 < -12 || pe3 > 9 || *range < 0) { have = 0; pp = 0; pe3 = 0; } }      /* a range word that is not ours counts as none */
    if (a == 0) {
        v->neg = 0;
        if (!have) { put_digits(v, 0, n, n); v->point = 1; return PRE[4]; }
        put_digits(v, 0, n, n - pp + 1); v->point = (uint8_t)pp; return PRE[(pe3 + 12) / 3];
    }
    dm = ndig(a); e = dm - 1 + e10; m = scale10(a, n - dm);
    if (m >= pow10u(n)) { m /= 10; e++; }
    e3 = e >= 0 ? e / 3 * 3 : -((2 - e) / 3) * 3; p = e - e3 + 1;
    if (e3 < -12 || e3 > 9) { fn_fmt_dashes(v, n, n); return PRE[4]; }
    if (FN_FAULT != 7 && have && (p != pp || e3 != pe3)) {
        int L = pe3 + pp - 1;                                          /* lower end of the range shown before: 10^L */
        if (dm - 1 + e10 == L - 1 && ge95(a, e10 - (L - 2))) {                /* 0.95 * 10^L <= a < 10^L: stay, give up one digit */
            put_digits(v, scale10(a, e10 - pe3 + n - pp), n, n - pp + 1); v->point = (uint8_t)pp; return PRE[(pe3 + 12) / 3];
        }
    }
    put_digits(v, m, n, n); v->point = (uint8_t)p; pi = (e3 + 12) / 3;
    if (range) *range = (int16_t)(((e3 + 15) / 3) << 4 | p);
    return PRE[pi];
}

int fn_range_pick(const int32_t *up, const int32_t *low_end, int n, int32_t value, int prev)
{
    int r = 0; int64_t a = value < 0 ? -(int64_t)value : value;
    if (n < 1 || !up) return 0;
    while (r < n - 1 && a >= up[r]) r++;
    if (prev > r && prev < n && low_end && a * 100 >= (int64_t)low_end[prev - 1] * FN_RANGE_HYST_X100) r = prev;
    return r;
}

int fn_num_width(const fn_numfmt *f, int ncells, const char *unit)
{
    const fn_font_t *uf = f->ufont ? f->ufont : f->font; int uw = f->unit_w >= 0 ? f->unit_w : fn_text_width(uf, unit);
    int gap = (uw || (unit && *unit)) ? (f->gap >= 0 ? f->gap : (f->font->unit_gap > 4 ? f->font->unit_gap : 4)) : 0;
    return f->font->pitch * (ncells + (f->sign ? 1 : 0)) + f->font->pw + gap + uw;
}

static void cell(fn_ctx *c, const fn_font_t *f, int x, int y, char ch, fn_role fg, fn_role bg)
{
    const char *s; char one[2];
    if (ch == ' ') return;
    if (ch == '-') s = "\xE2\x80\x92";                                 /* figure dash */
    else if (ch == 'm') s = "\xE2\x88\x92";                            /* minus */
    else { one[0] = ch; one[1] = 0; s = one; }
    fn_text(c, f, x, y, s, fg, bg, FN_LEFT);
}

int fn_num(fn_ctx *c, const fn_numfmt *f, int x, int y, const fn_numval *v)
{
    const fn_font_t *ft, *uf; int D, PW, nd, sw, dw, gap, uw, total, R, has, i, x0;
    if (!f || !v || !f->font) return x;
    ft = f->font; uf = f->ufont ? f->ufont : ft; D = ft->pitch; PW = ft->pw; nd = v->n > FN_NUM_MAX ? FN_NUM_MAX : v->n;
    uw = f->unit_w >= 0 ? f->unit_w : fn_text_width(uf, v->unit);
    gap = (uw || (v->unit && *v->unit)) ? (f->gap >= 0 ? f->gap : (ft->unit_gap > 4 ? ft->unit_gap : 4)) : 0;
    sw = f->sign ? D : 0; dw = sw + nd * D + PW; total = dw + gap + uw;
    if (f->align == FN_RIGHT) x -= total; else if (f->align == FN_CENTER) x -= total / 2;
    x0 = x; R = x + dw; has = v->point > 0 && v->point < nd;
    if (f->sign && (v->neg || f->sign == 2)) cell(c, ft, x, y, v->neg ? 'm' : '+', f->col, f->bg);
    for (i = 0; i < nd; i++) {
        int cx = R - (nd - i) * D - (has && i < v->point && FN_FAULT != 5 ? PW : 0), ed = i == v->edit;
        if (ed) fn_fill(c, cx, y - 3, D, ft->cap + 6, f->ebg);        /* the digit in work: a light cell, exactly its digit cell */
        cell(c, ft, cx, y, v->d[i], ed ? f->efg : (i >= nd - v->grey ? f->gcol : f->col), ed ? f->ebg : f->bg);
    }
    if (has) fn_text(c, ft, R - (nd - v->point) * D - PW, y, ".", f->col, f->bg, FN_LEFT);
    if (v->unit && *v->unit) fn_text(c, uf, R + gap, y + ft->cap - uf->cap, v->unit, f->ucol, f->bg, FN_LEFT);
    return x0;
}
