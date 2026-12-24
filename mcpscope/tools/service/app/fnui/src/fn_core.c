/* FNIRSI style library: composing, partial update, fills, lines, pictograms.  See fn_core.h. */
#include "fn_core.h"
#include "fn_priv.h"

extern const uint16_t fn_theme_colors[];
extern const uint8_t fn_pair_n, fn_pair_roles[];
extern const uint16_t fn_pair_mid[];
extern const uint16_t fn_lin5[32], fn_lin6[64];
static const fn_size_t fn_sizes[FN_NCLASS] = FN_SIZE_INIT;

/* ------------------------------------------------------------------------------------------------ life cycle */
int fn_init(fn_ctx *c, const fn_config *cfg)
{
    if (!c || !cfg || !cfg->buf || !cfg->send || cfg->w <= 0 || cfg->h <= 0 || cfg->buf_px < (uint32_t)cfg->w || cfg->cls >= FN_NCLASS || cfg->theme >= FN_NTHEME) return -1;
    c->cfg = *cfg; c->z = &fn_sizes[cfg->cls]; c->col = fn_theme_colors + FN_NROLE * cfg->theme;
    c->o_cap = cfg->ops ? cfg->ops_n / 2 : 0; c->o_old = cfg->ops; c->o_new = cfg->ops ? cfg->ops + c->o_cap : 0;
    c->n_old = c->n_new = 0; c->have_old = 0; c->overflow = 0; c->n_dirty = 0; c->pass = 0;
    c->cx = c->cy = 0; c->cw = cfg->w; c->ch = 0; c->st_px = c->st_pieces = c->st_max_piece_px = c->st_fallback = 0;
    return 0;
}

void fn_set_theme(fn_ctx *c, int theme)
{
    if (theme < 0 || theme >= FN_NTHEME) return;
    c->cfg.theme = (uint8_t)theme; c->col = fn_theme_colors + FN_NROLE * theme; c->have_old = 0;
}

static void compose(fn_ctx *c, fn_draw_fn draw, void *user, int x, int y, int w, int h)
{
    int W = c->cfg.w, H = c->cfg.h, rows, yy;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > W) w = W - x;
    if (y + h > H) h = H - y;
    if (w <= 0 || h <= 0) return;
    rows = (int)(c->cfg.buf_px / (uint32_t)w);
    for (yy = y; yy < y + h; yy += rows) {
        int hh = y + h - yy < rows ? y + h - yy : rows; uint32_t n = (uint32_t)w * (uint32_t)hh, i; uint16_t bg = c->col[FN_BG];
        c->cx = (int16_t)x; c->cy = (int16_t)yy; c->cw = (int16_t)w; c->ch = (int16_t)hh;
        for (i = 0; i < n; i++) c->cfg.buf[i] = bg;
        c->pass = 0; draw(c, user);
        c->cfg.send(c->cfg.user, x, yy, w, hh, c->cfg.buf);
        c->st_px += n; c->st_pieces++; if (n > c->st_max_piece_px) c->st_max_piece_px = n;
    }
    c->ch = 0;
}

static void list_pass(fn_ctx *c, fn_draw_fn draw, void *user)
{
    c->n_new = 0; c->overflow = 0;
    if (!c->o_cap) { c->overflow = 1; return; }
    c->pass = 1; draw(c, user); c->pass = 0;
}

static void swap_lists(fn_ctx *c)
{
    fn_op *t = c->o_old; c->o_old = c->o_new; c->o_new = t; c->n_old = c->n_new; c->have_old = (uint8_t)!c->overflow;
}

void fn_frame(fn_ctx *c, fn_draw_fn draw, void *user)
{
    c->st_px = c->st_pieces = c->st_max_piece_px = 0;
    list_pass(c, draw, user); compose(c, draw, user, 0, 0, c->cfg.w, c->cfg.h); swap_lists(c); c->n_dirty = 0;
}

void fn_rect_update(fn_ctx *c, fn_draw_fn draw, void *user, int x, int y, int w, int h) { compose(c, draw, user, x, y, w, h); }

static int32_t area(const fn_rect *r) { return (int32_t)r->w * r->h; }

/* union of a and b if they touch or overlap and the union is not larger than both together plus 25 % */
static int try_merge(fn_rect *a, const fn_rect *b, int force)
{
    int x0 = a->x < b->x ? a->x : b->x, y0 = a->y < b->y ? a->y : b->y;
    int x1 = a->x + a->w > b->x + b->w ? a->x + a->w : b->x + b->w, y1 = a->y + a->h > b->y + b->h ? a->y + a->h : b->y + b->h;
    int ix = (a->x + a->w < b->x + b->w ? a->x + a->w : b->x + b->w) - (a->x > b->x ? a->x : b->x);
    int iy = (a->y + a->h < b->y + b->h ? a->y + a->h : b->y + b->h) - (a->y > b->y ? a->y : b->y);
    if (!force) {
        int32_t both = area(a) + area(b) - (ix > 0 && iy > 0 ? (int32_t)ix * iy : 0);
        if (ix < 0 || iy < 0 || (int32_t)(x1 - x0) * (y1 - y0) * 4 > both * 5) return 0;
    }
    a->x = (int16_t)x0; a->y = (int16_t)y0; a->w = (int16_t)(x1 - x0); a->h = (int16_t)(y1 - y0);
    return 1;
}

static void merge_all(fn_ctx *c)
{
    int again = 1, i, j;
    while (again) {
        again = 0;
        for (i = 0; i < c->n_dirty && !again; i++)
            for (j = i + 1; j < c->n_dirty; j++)
                if (try_merge(&c->dirty[i], &c->dirty[j], 0)) { c->dirty[j] = c->dirty[--c->n_dirty]; again = 1; break; }
    }
}

void fn_invalidate(fn_ctx *c, int x, int y, int w, int h)
{
    fn_rect r; int i, best = 0; int32_t grow = 0x7fffffff;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > c->cfg.w) w = c->cfg.w - x;
    if (y + h > c->cfg.h) h = c->cfg.h - y;
    if (w <= 0 || h <= 0) return;
    r.x = (int16_t)x; r.y = (int16_t)y; r.w = (int16_t)w; r.h = (int16_t)h;
    for (i = 0; i < c->n_dirty; i++) if (try_merge(&c->dirty[i], &r, 0)) return;
    if (c->n_dirty < FN_DIRTY_MAX) { c->dirty[c->n_dirty++] = r; return; }
    merge_all(c);
    if (c->n_dirty < FN_DIRTY_MAX) { c->dirty[c->n_dirty++] = r; return; }
    for (i = 0; i < c->n_dirty; i++) {                              /* list full: join the entry that grows least */
        fn_rect t = c->dirty[i]; int32_t g; try_merge(&t, &r, 1); g = area(&t) - area(&c->dirty[i]);
        if (g < grow) { grow = g; best = i; }
    }
    try_merge(&c->dirty[best], &r, 1);
}

static int same_op(const fn_op *a, const fn_op *b) { return a->key == b->key && a->x == b->x && a->y == b->y && a->w == b->w && a->h == b->h; }

uint32_t fn_update(fn_ctx *c, fn_draw_fn draw, void *user)
{
    int i, j;
    c->st_px = c->st_pieces = c->st_max_piece_px = 0;
    list_pass(c, draw, user);
    if (!c->have_old || c->overflow) { c->n_dirty = 0; fn_invalidate(c, 0, 0, c->cfg.w, c->cfg.h); }
    else {
        /* an entry that is in one list and not in the other makes its rectangle dirty; matched old entries get h < 0 */
        for (i = 0; i < c->n_new; i++) {
            const fn_op *n = &c->o_new[i]; int hit = -1;
            if (i < c->n_old && c->o_old[i].h >= 0 && same_op(n, &c->o_old[i])) hit = i;
            else for (j = 0; j < c->n_old; j++) if (c->o_old[j].h >= 0 && same_op(n, &c->o_old[j])) { hit = j; break; }
            if (hit >= 0) c->o_old[hit].h = (int16_t)(-c->o_old[hit].h - 1);
            else fn_invalidate(c, n->x, n->y, n->w, n->h);
        }
        for (j = 0; j < c->n_old && FN_FAULT != 3; j++) if (c->o_old[j].h >= 0) fn_invalidate(c, c->o_old[j].x, c->o_old[j].y, c->o_old[j].w, c->o_old[j].h);
    }
    merge_all(c);
    for (i = 0; i < c->n_dirty; i++) compose(c, draw, user, c->dirty[i].x, c->dirty[i].y, c->dirty[i].w, c->dirty[i].h);
    c->n_dirty = 0; swap_lists(c);
    return c->st_px;
}

/* ------------------------------------------------------------------------------------------------ display list */
uint32_t fn__h(uint32_t h, uint32_t v)
{
    int i;
    for (i = 0; i < 4; i++) { h ^= v & 255u; h *= 16777619u; v >>= 8; }
    return h;
}

void fn__op(fn_ctx *c, int x, int y, int w, int h, uint32_t key)
{
    fn_op *o;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > c->cfg.w) w = c->cfg.w - x;
    if (y + h > c->cfg.h) h = c->cfg.h - y;
    if (w <= 0 || h <= 0) return;
    if (c->n_new >= c->o_cap) { c->overflow = 1; return; }
    o = &c->o_new[c->n_new++]; o->x = (int16_t)x; o->y = (int16_t)y; o->w = (int16_t)w; o->h = (int16_t)h; o->key = key;
}

/* ------------------------------------------------------------------------------------------------ colours */
static int enc_idx(const uint16_t *tab, int n, int v)
{
    int lo = 0, hi = n - 1;
    while (lo < hi) { int mid = (lo + hi) >> 1; if (tab[mid] < v) lo = mid + 1; else hi = mid; }
    if (lo > 0 && v - tab[lo - 1] <= tab[lo] - v) lo--;
    return lo;
}

uint16_t fn_blend16(uint16_t under, uint16_t fg, int cov)
{
    int u, f, r, g, b;
    if (cov <= 0) return under;
    if (cov >= 16) return fg;
    u = fn_lin5[under >> 11]; f = fn_lin5[fg >> 11]; r = enc_idx(fn_lin5, 32, u + (((f - u) * cov + 8) >> 4));
    u = fn_lin6[(under >> 5) & 63]; f = fn_lin6[(fg >> 5) & 63]; g = enc_idx(fn_lin6, 64, u + (((f - u) * cov + 8) >> 4));
    u = fn_lin5[under & 31]; f = fn_lin5[fg & 31]; b = enc_idx(fn_lin5, 32, u + (((f - u) * cov + 8) >> 4));
    return (uint16_t)(r << 11 | g << 5 | b);
}

const uint16_t *fn_pair_table(const fn_ctx *c, fn_role bg, fn_role fg)
{
    int i, per = (1 << FN_GLYPH_BITS) - 2;
    for (i = 0; i < fn_pair_n; i++)
        if (fn_pair_roles[2 * i] == bg && fn_pair_roles[2 * i + 1] == fg) return fn_pair_mid + ((size_t)c->cfg.theme * fn_pair_n + (size_t)i) * (size_t)per;
    return 0;
}

/* ------------------------------------------------------------------------------------------------ fills and lines */
void fn_fill565(fn_ctx *c, int x, int y, int w, int h, uint16_t col)
{
    int x0, y0, x1, y1, yy, xx;
    if (w <= 0 || h <= 0) return;
    if (c->pass) { fn__op(c, x, y, w, h, fn__h(fn__h(2166136261u, 1), col)); return; }
    x0 = x > c->cx ? x : c->cx; y0 = y > c->cy ? y : c->cy; x1 = x + w < c->cx + c->cw ? x + w : c->cx + c->cw; y1 = y + h < c->cy + c->ch ? y + h : c->cy + c->ch;
    if (FN_FAULT == 2 && c->cy > 0 && y0 == c->cy) y0++;            /* mistake: the first row of a later strip is left out */
    for (yy = y0; yy < y1; yy++) { uint16_t *p = c->cfg.buf + (size_t)(yy - c->cy) * (size_t)c->cw + (size_t)(x0 - c->cx); for (xx = x0; xx < x1; xx++) *p++ = col; }
}

void fn_fill(fn_ctx *c, int x, int y, int w, int h, fn_role col) { fn_fill565(c, x, y, w, h, c->col[col < FN_NROLE ? col : FN_BG]); }

void fn_line(fn_ctx *c, int x, int y, int n, int vertical, fn_role col, int th, int dash_on, int dash_off)
{
    int k, t, per = dash_on + dash_off; uint16_t v = c->col[col < FN_NROLE ? col : FN_BG];
    if (n <= 0 || th <= 0) return;
    if (dash_on <= 0 || dash_off <= 0) per = 0;
    if (c->pass) { fn__op(c, x, y, vertical ? th : n, vertical ? n : th, fn__h(fn__h(fn__h(2166136261u, 2), v), (uint32_t)per << 8 | (uint32_t)(dash_on & 255))); return; }
    if (!per) { fn_pass_fill(c, x, y, vertical ? th : n, vertical ? n : th, v); return; }
    for (k = 0; k < n; k++) {
        if (k % per >= dash_on) continue;
        for (t = 0; t < th; t++) fn__put(c, vertical ? x + t : x + k, vertical ? y + k : y + t, v);
    }
}

void fn_tri(fn_ctx *c, int x, int y, int size, int dir, fn_role col)
{
    int i;
    if (size <= 0) return;
    if (c->pass) {
        uint32_t k = fn__h(fn__h(FN__H0, 4), (uint32_t)c->col[col < FN_NROLE ? col : FN_BG] << 8 | (uint32_t)(dir & 255));
        if (dir == 'r') fn__op(c, x - size, y - size + 1, size, 2 * size - 1, k);
        else if (dir == 'l') fn__op(c, x, y - size + 1, size, 2 * size - 1, k);
        else if (dir == 'd') fn__op(c, x - size + 1, y - size, 2 * size - 1, size, k);
        else fn__op(c, x - size + 1, y, 2 * size - 1, size, k);
        return;
    }
    for (i = 0; i < size; i++) {
        int n = 2 * i + 1;
        if (dir == 'r') fn_fill(c, x - i - 1, y - i, 1, n, col);
        else if (dir == 'l') fn_fill(c, x + i, y - i, 1, n, col);
        else if (dir == 'd') fn_fill(c, x - i, y - i - 1, n, 1, col);
        else fn_fill(c, x - i, y + i, n, 1, col);
    }
}

int fn_icon(fn_ctx *c, const fn_icon_t *ic, int x, int y, fn_role col)
{
    int r, k, bpr; uint16_t v = c->col[col < FN_NROLE ? col : FN_BG];
    if (!ic) return x;
    bpr = (ic->w + 7) >> 3;
    if (c->pass) { fn__op(c, x, y, ic->w, ic->h, fn__h(fn__h(fn__h(2166136261u, 3), v), (uint32_t)(uintptr_t)ic->bits)); return x + ic->w; }
    for (r = 0; r < ic->h; r++) {
        if (y + r < c->cy || y + r >= c->cy + c->ch) continue;
        for (k = 0; k < ic->w; k++) if (ic->bits[r * bpr + (k >> 3)] & (0x80 >> (k & 7))) fn__put(c, x + k, y + r, v);
    }
    return x + ic->w;
}
