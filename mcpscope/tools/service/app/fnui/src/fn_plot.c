/* FNIRSI style library: traces.  The smooth curve is the integer algorithm of ui/gfx.py (aa_join, aa_runs, aa_cover). */
#include "fn_plot.h"
#include "fn_priv.h"

extern const uint8_t fn_cap32[256];
extern const uint16_t fn_fill_colors[], fn_band_colors[];

uint16_t fn_band_color(const fn_ctx *c, int ch) { return fn_band_colors[c->cfg.theme * 4 + (ch & 3)]; }

static int clampi(int v, int a, int b) { return v < a ? a : v > b ? b : v; }

void fn_spans(fn_ctx *c, int x, const int16_t *lo, const int16_t *hi, int n, uint16_t col, int w, int clip0, int clip1)
{
    int i, t;
    if (n <= 0 || !lo || !hi || w < 1) return;
    if (clip0 < 0) clip0 = 0;
    if (clip1 > c->cfg.h - 1) clip1 = c->cfg.h - 1;
    if (clip1 < clip0) return;
    if (c->pass) {                                                  /* one entry per strip of 16 columns */
        int s0;
        for (s0 = x / FN_STRIP_COLS * FN_STRIP_COLS; s0 < x + n + w - 1; s0 += FN_STRIP_COLS) {
            int a = (s0 > x ? s0 : x) - x, b = (s0 + FN_STRIP_COLS < x + n + w - 1 ? s0 + FN_STRIP_COLS : x + n + w - 1) - x, y0 = 32767, y1 = -32768; uint32_t k = fn__h(fn__h(FN__H0, 6), (uint32_t)col << 8 | (uint32_t)w);
            for (i = a - w + 1 < 0 ? 0 : a - w + 1; i < b && i < n; i++) {
                int l = clampi(lo[i], clip0, clip1), h = clampi(hi[i], clip0, clip1);
                if (l < y0) y0 = l;
                if (h > y1) y1 = h;
                k = fn__h(k, (uint32_t)(l & 0xffff) << 16 | (uint32_t)(h & 0xffff));
            }
            if (b > a && y1 >= y0) fn__op(c, x + a, y0, b - a, y1 - y0 + 1, k);
        }
        return;
    }
    for (i = 0; i < n; i++) {
        int l = clampi(lo[i], clip0, clip1), h = clampi(hi[i], clip0, clip1);
        for (t = 0; t < w; t++) if (x + i + t >= c->cx && x + i + t < c->cx + c->cw) fn_pass_fill(c, x + i + t, l, 1, h - l + 1, col);
    }
}

#if FN_CURVE_AA
/* joined column: it reaches back to where its left neighbour ended, so the line has no gaps */
static void joined(const int16_t *lo, const int16_t *hi, int n, int i, int q0, int q1, int *a, int *b)
{
    int l, h;
    if (i >= n) i = n - 1;
    l = clampi(lo[i] < hi[i] ? lo[i] : hi[i], q0, q1); h = clampi(lo[i] < hi[i] ? hi[i] : lo[i], q0, q1);
    if (i > 0) {
        int pl = clampi(lo[i - 1] < hi[i - 1] ? lo[i - 1] : hi[i - 1], q0, q1), ph = clampi(lo[i - 1] < hi[i - 1] ? hi[i - 1] : lo[i - 1], q0, q1);
        if (l > ph) l = ph; else if (h < pl) h = pl;
    }
    *a = l; *b = h;
}

/* vertical run [a, b) of column i in 1/16 px */
static void run32(const int16_t *lo, const int16_t *hi, int n, int i, int q0, int q1, int *a, int *b)
{
    int l0, h0, l1, h1, wl, wh, hc;
    joined(lo, hi, n, i, q0, q1, &l0, &h0); joined(lo, hi, n, i + 1, q0, q1, &l1, &h1);
    wl = l0 < l1 ? l0 : l1; wh = h0 > h1 ? h0 : h1; hc = fn_cap32[(wh - wl) >> 1 > 255 ? 255 : (wh - wl) >> 1];
    *a = wl - hc + 8; *b = wh + hc + 8;
}

#else
static int r16(int v) { int r = v >> 4, f = v & 15; return (f > 8 || (f == 8 && (r & 1))) ? r + 1 : r; }    /* to whole rows, ties to even */
#endif

void fn_curve(fn_ctx *c, int x, const int16_t *lo, const int16_t *hi, int n, uint16_t col, int clip0, int clip1)
{
    int i, a, b, q0, q1;
    if (n <= 0 || !lo || !hi) return;
    if (clip0 < 0) clip0 = 0;
    if (clip1 > c->cfg.h - 1) clip1 = c->cfg.h - 1;
    if (clip1 < clip0) return;
    q0 = clip0 * 16; q1 = clip1 * 16; a = b = 0; (void)a; (void)b;
#if !FN_CURVE_AA
    {   /* crisp fall-back: whole pixels, 2 px thick, neighbours joined */
        for (i = 0; i < n && !c->pass; i++) {
            int l = r16(clampi(lo[i], q0, q1)), h = r16(clampi(hi[i], q0, q1)), pl, ph, t;
            if (l > h) { t = l; l = h; h = t; }
            pl = i ? r16(clampi(lo[i - 1], q0, q1)) : h; ph = i ? r16(clampi(hi[i - 1], q0, q1)) : l;
            if (i && pl > ph) { t = pl; pl = ph; ph = t; }
            if (pl < l) l = pl + 1 < l ? pl + 1 : l;
            if (ph > h) h = ph - 1 > h ? ph - 1 : h;
            h += 1; l = clampi(l, clip0, clip1); h = clampi(h, clip0, clip1);
            for (t = 0; t < 2; t++) fn_pass_fill(c, x + i + t, l, 1, h - l + 1, col);
        }
        if (c->pass) {
            int s0;
            for (s0 = x / FN_STRIP_COLS * FN_STRIP_COLS; s0 < x + n; s0 += FN_STRIP_COLS) {
                int s = (s0 > x ? s0 : x) - x, e = (s0 + FN_STRIP_COLS < x + n ? s0 + FN_STRIP_COLS : x + n) - x; uint32_t k = fn__h(fn__h(FN__H0, 7), col);
                for (i = s > 0 ? s - 1 : 0; i < e; i++) k = fn__h(k, (uint32_t)(lo[i] & 0xffff) << 16 | (uint32_t)(hi[i] & 0xffff));
                if (e > s) fn__op(c, x + s, clip0, e - s, clip1 - clip0 + 1, k);
            }
        }
        return;
    }
#else
    if (c->pass) {
        int s0;
        for (s0 = x / FN_STRIP_COLS * FN_STRIP_COLS; s0 < x + n; s0 += FN_STRIP_COLS) {
            int s = (s0 > x ? s0 : x) - x, e = (s0 + FN_STRIP_COLS < x + n ? s0 + FN_STRIP_COLS : x + n) - x, y0 = 32767, y1 = -32768; uint32_t k = fn__h(fn__h(FN__H0, 7), col);
            for (i = s; i < e; i++) {
                run32(lo, hi, n, i, q0, q1, &a, &b);
                if (a >> 4 < y0) y0 = a >> 4;
                if ((b + 15) >> 4 > y1) y1 = (b + 15) >> 4;
                k = fn__h(k, (uint32_t)(a & 0xffff) << 16 | (uint32_t)(b & 0xffff));
            }
            if (y0 < clip0) y0 = clip0;
            if (y1 > clip1 + 1) y1 = clip1 + 1;
            if (e > s && y1 > y0) fn__op(c, x + s, y0, e - s, y1 - y0, k);
        }
        return;
    }
    for (i = (c->cx - x > 0 ? c->cx - x : 0); i < n && x + i < c->cx + c->cw; i++) {
        int r, r0, r1;
        run32(lo, hi, n, i, q0, q1, &a, &b);
        r0 = a >> 4; r1 = (b + 15) >> 4;
        if (r0 < clip0) r0 = clip0;
        if (r1 > clip1 + 1) r1 = clip1 + 1;
        if (r0 < c->cy) r0 = c->cy;
        if (r1 > c->cy + c->ch) r1 = c->cy + c->ch;
        for (r = r0; r < r1; r++) {
            int t0 = a > 16 * r ? a : 16 * r, t1 = b < 16 * r + 16 ? b : 16 * r + 16, cov = t1 - t0; uint16_t *p = fn__at(c, x + i, r);
            if (cov >= 16) *p = col; else if (cov > 0) *p = fn_blend16(FN_FAULT == 4 ? c->col[FN_BG] : *p, col, cov);
        }
    }
#endif
}

void fn_underfill(fn_ctx *c, int x, const int16_t *top, int n, int bottom, int ch, int clip0)
{
    uint16_t tint = fn_fill_colors[(c->cfg.theme * 4 + (ch & 3)) * 2], gtint = fn_fill_colors[(c->cfg.theme * 4 + (ch & 3)) * 2 + 1], bg = c->col[FN_BG], gr = c->col[FN_GRID]; int i, r;
    if (n <= 0 || !top) return;
    if (clip0 < 0) clip0 = 0;
    if (bottom > c->cfg.h - 1) bottom = c->cfg.h - 1;
    if (c->pass) {
        int s0;
        for (s0 = x / FN_STRIP_COLS * FN_STRIP_COLS; s0 < x + n; s0 += FN_STRIP_COLS) {
            int s = (s0 > x ? s0 : x) - x, e = (s0 + FN_STRIP_COLS < x + n ? s0 + FN_STRIP_COLS : x + n) - x, y0 = bottom + 1; uint32_t k = fn__h(fn__h(FN__H0, 8), (uint32_t)ch);
            for (i = s; i < e; i++) { int t = clampi(top[i], clip0, bottom + 1); if (t < y0) y0 = t; k = fn__h(k, (uint32_t)t); }
            if (e > s && y0 <= bottom) fn__op(c, x + s, y0, e - s, bottom - y0 + 1, k);
        }
        return;
    }
    for (i = (c->cx - x > 0 ? c->cx - x : 0); i < n && x + i < c->cx + c->cw; i++) {
        int t = clampi(top[i], clip0, bottom + 1);
        for (r = t > c->cy ? t : c->cy; r <= bottom && r < c->cy + c->ch; r++) { uint16_t *p = fn__at(c, x + i, r); if (*p == bg) *p = tint; else if (*p == gr) *p = gtint; }
    }
}

int fn_columns(const int16_t *y, int ns, int32_t x0, int32_t dx, int c0, int16_t *lo, int16_t *hi, int n)
{
    int i, k = 0, filled = 0;
    if (!y || ns < 2 || dx <= 0 || n <= 0) return 0;
    for (i = 0; i < n; i++) {
        /* column c holds the polyline between x = c-1 and x = c (pixel centres at whole numbers) */
        int32_t xa = (int32_t)(c0 + i - 1) * 16, xb = xa + 16, v; int l = 32767, h = -32768, have = 0;
        while (k < ns - 1 && x0 + (int32_t)(k + 1) * dx < xa) k++;
        if (x0 + (int32_t)k * dx > xb || x0 + (int32_t)(ns - 1) * dx < xa) { lo[i] = hi[i] = i ? lo[i - 1] : y[0]; continue; }
        {
            int j = k; int32_t xs = x0 + (int32_t)j * dx;
            if (xs < xa && j < ns - 1) { v = y[j] + (int32_t)((int64_t)(y[j + 1] - y[j]) * (xa - xs) / dx); l = h = v; have = 1; j++; }      /* value at the left edge */
            for (; j < ns && x0 + (int32_t)j * dx <= xb; j++) { v = y[j]; if (!have || v < l) l = v; if (!have || v > h) h = v; have = 1; }
            if (j < ns && j > 0 && x0 + (int32_t)(j - 1) * dx < xb) { xs = x0 + (int32_t)(j - 1) * dx; v = y[j - 1] + (int32_t)((int64_t)(y[j] - y[j - 1]) * (xb - xs) / dx); if (!have || v < l) l = v; if (!have || v > h) h = v; have = 1; }
        }
        if (!have) { l = h = i ? lo[i - 1] : y[0]; }
        lo[i] = (int16_t)l; hi[i] = (int16_t)h; filled = i + 1;
    }
    return filled;
}

void fn_cursor(fn_ctx *c, int x, int gx, int gy, int gw, int gh, const char *tag, const fn_font_t *font, int sel, int top)
{
    fn_line(c, x, gy, gh, 1, FN_TEXT2, 1, 4, 4);
    if (tag && font) {
        int w = fn_text_width(font, tag) + 10, hh = font->cap + 5, x0 = x - w / 2, y0 = top ? gy - hh : gy + gh;
        if (x0 > gx + gw - w) x0 = gx + gw - w;
        if (x0 < gx) x0 = gx;
        fn_fill(c, x0, y0, w, hh, sel ? FN_SEL : FN_ZONE2); fn_text(c, font, x0 + w / 2 + 1, y0 + 2 + (top ? 0 : 1), tag, sel ? FN_ON_SEL : FN_TEXT, sel ? FN_SEL : FN_ZONE2, FN_CENTER);
    }
}

void fn_flag(fn_ctx *c, int x, int y, int dir, fn_role col, const char *letter, const fn_font_t *f)
{
    int cap, a, half, i; fn_role tc = (col >= FN_CH1 && col <= FN_CH4) ? FN_ON_CH : FN_BG;
    if (!f) return;
    cap = f->cap; a = cap + 5; half = a / 2;
    if (dir == 'r') fn_fill(c, x - 20, y - half, 14, a, col); else if (dir == 'l') fn_fill(c, x + 6, y - half, 14, a, col); else fn_fill(c, x - half, y - 6 - a, a, a, col);
    for (i = 0; i < 6; i++) {
        int off = i * half / 6 + (i ? 1 : 0);
        if (dir == 'r') fn_fill(c, x - 6 + i, y - half + off, 1, a - 2 * off, col);
        else if (dir == 'l') fn_fill(c, x + 5 - i, y - half + off, 1, a - 2 * off, col);
        else fn_fill(c, x - half + off, y - 6 + i, a - 2 * off, 1, col);
    }
    if (dir == 'r') fn_text(c, f, x - 12, y - cap / 2, letter, tc, col, FN_CENTER);
    else if (dir == 'l') fn_text(c, f, x + 14, y - cap / 2, letter, tc, col, FN_CENTER);
    else fn_text(c, f, x - half + a / 2 + 1, y - 6 - a + (a - cap) / 2, letter, tc, col, FN_CENTER);
}
