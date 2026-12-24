/* FNIRSI style library: phosphor trace (ui/phos.py in whole numbers).  Level 3: 16-bit map with sub-pixel deposits
   (variant 2 of the style).  Level 2: 8-bit map, whole-row deposits.  Not built on levels 0 and 1 (band instead). */
#include "fn_plot.h"
#include "fn_priv.h"

#if FN_LEVEL >= 2
extern const uint16_t fn_phos_colors[];
extern const uint8_t fn_phos_curve[FN_PHOS_NIDX];
extern const uint64_t fn_lum_r[32], fn_lum_g[64], fn_lum_b[32];
#define FP FN_PHOS_FP
#if FN_LEVEL >= 3
#define PX_MAX 65535u
#else
#define PX_MAX 255u
#endif

void fn_phos_init(fn_phos *p, fn_phos_px *acc, fn_phos_px *dep, int gw, int gh, int k, int shift)
{
    size_t i, n = (size_t)(gw > 0 ? gw : 0) * (size_t)(gh > 0 ? gh : 0);
    p->acc = acc; p->dep = dep; p->colgain = 0; p->gw = (int16_t)gw; p->gh = (int16_t)gh; p->k = (uint16_t)k; p->shift = (uint8_t)shift; p->ref = 1; p->gen = 0;
    for (i = 0; i < n; i++) { if (acc) acc[i] = 0; if (dep) dep[i] = 0; }
}

/* deposits are divided by 2^shift so that a flat noiseless line still fits the map after the glow has built up */
int fn_phos_shift(int spc16, int acq, int k)
{
#if FN_LEVEL >= 3
    uint64_t peak = (uint64_t)spc16 * (uint64_t)acq * 256u / (uint64_t)(k > 0 ? k : 1), lim = 60000u; int s = 0;      /* spc16 = samples per column * 16 = units of 1/16 pass */
#else
    uint64_t peak = (uint64_t)spc16 * (uint64_t)acq * 256u / (uint64_t)(k > 0 ? k : 1), lim = 230u * 16u; int s = 0;
#endif
    while ((peak >> s) > lim) s++;
    return s;
}

static void add(fn_phos *p, int col, int row, uint32_t v)
{
    fn_phos_px *d;
    if (row < 0 || row >= p->gh || !v) return;
    d = &p->dep[(size_t)row * (size_t)p->gw + (size_t)col]; v += *d; *d = (fn_phos_px)(v > PX_MAX ? PX_MAX : v);
}

void fn_phos_span(fn_phos *p, int col, int32_t a, int32_t b)
{
    int r, ra, rb;
    if (!p || !p->dep || col < 0 || col >= p->gw) return;
    if (a < 0) a = 0;
    if (b > (int32_t)p->gh * FP) b = (int32_t)p->gh * FP;
#if FN_LEVEL < 3
    a = (a + FP / 2) / FP * FP; if (a > (int32_t)(p->gh - 1) * FP) a = (int32_t)(p->gh - 1) * FP;       /* whole rows: every row whose centre is covered, at least one */
    b = (b + FP / 2) / FP * FP; if (b < a + FP) b = a + FP;
    if (b > (int32_t)p->gh * FP) b = (int32_t)p->gh * FP;
    for (r = a / FP; r < b / FP; r++) add(p, col, r, 1);
    (void)ra; (void)rb;
#else
    if (b <= a) return;
    ra = a / FP; rb = b / FP;
    if (ra == rb) { add(p, col, ra, (uint32_t)(b - a)); return; }
    add(p, col, ra, (uint32_t)(FP - a % FP));
    for (r = ra + 1; r < rb; r++) add(p, col, r, FP);
    add(p, col, rb, (uint32_t)(b % FP));
#endif
}

void fn_phos_acq(fn_phos *p, const int8_t *codes, const int16_t *xi, int n, const int32_t *top, const int32_t *bot)
{
    int k;
    if (!p || !codes || !xi || !top || !bot) return;
    for (k = 1; k < n; k++) {                                       /* every pair of consecutive samples: one span in the column of the second */
        int a = codes[k - 1] + 128, b = codes[k] + 128;
        if (xi[k] < 0 || xi[k] >= p->gw) continue;
        fn_phos_span(p, xi[k], top[a > b ? a : b], bot[a < b ? a : b]);
    }
}

static inline uint32_t shown(const fn_phos *p, int col, int row)
{
    const fn_phos_px *a = p->acc + (size_t)row * (size_t)p->gw + (size_t)col; uint32_t v = 2u * a[0];
    if (row > 0) v += a[-p->gw];
    if (row < p->gh - 1) v += a[p->gw];
#if FN_LEVEL < 3
    v <<= 8;
#endif
    v >>= 2;                                                        /* beam spot (1 2 1) / 4 across the rows */
    if (p->colgain) v = (v * p->colgain[col]) >> 8;
    return v;
}

void fn_phos_commit(fn_phos *p)
{
    size_t i, n; int r, col; uint32_t mx = 0;
    if (!p || !p->acc || !p->dep) return;
    n = (size_t)p->gw * (size_t)p->gh;
    for (i = 0; i < n; i++) {
        uint32_t a = p->acc[i], d = p->dep[i];
        a -= (a * p->k + (FN_FAULT == 9 ? 0u : 255u)) >> 8;                                /* afterglow; rounded up, so every pixel reaches zero */
#if FN_LEVEL >= 3
        a += d >> p->shift;
#else
        if (d) { d >>= p->shift; a += d < 2 ? 2 : d; }              /* a row that was hit lives at least two frames */
#endif
        p->acc[i] = (fn_phos_px)(a > PX_MAX ? PX_MAX : a); p->dep[i] = 0;
    }
    for (r = 0; r < p->gh; r++) for (col = 0; col < p->gw; col++) { uint32_t v = shown(p, col, r); if (v > mx) mx = v; }
    p->ref = (mx * 7u) >> 3; if (p->ref < 1) p->ref = 1;              /* full colour from 7/8 of the brightest pixel up */
    p->gen++;
}

static inline int bright_idx(uint32_t v)
{
    uint32_t t = v >> 4; int e = 0;
    if (v < 16) return (int)v;
    while (t) { e++; t >>= 1; }
    return 16 + (e - 1) * 8 + (int)((v >> e) & 7);
}
static inline uint64_t lum(uint16_t c) { return fn_lum_r[c >> 11] + fn_lum_g[(c >> 5) & 63] + fn_lum_b[c & 31]; }

void fn_phos_draw(fn_ctx *c, const fn_phos *p, int x, int y, int ch)
{
    const uint16_t *T; uint32_t G; int r, col, dark;
    if (!p || !p->acc) return;
    if (c->pass) {
        int s0;
        for (s0 = x / FN_STRIP_COLS * FN_STRIP_COLS; s0 < x + p->gw; s0 += FN_STRIP_COLS) {
            int s = s0 > x ? s0 : x, e = s0 + FN_STRIP_COLS < x + p->gw ? s0 + FN_STRIP_COLS : x + p->gw;
            if (e > s) fn__op(c, s, y, e - s, p->gh, fn__h(fn__h(fn__h(FN__H0, 9), (uint32_t)ch), p->gen));
        }
        return;
    }
    T = fn_phos_colors + (size_t)(c->cfg.theme * 4 + (ch & 3)) * FN_PHOS_NLEV; G = (65535u << 8) / p->ref; dark = c->cfg.theme == FN_DARK;
    for (r = (c->cy - y > 0 ? c->cy - y : 0); r < p->gh && y + r < c->cy + c->ch; r++)
        for (col = (c->cx - x > 0 ? c->cx - x : 0); col < p->gw && x + col < c->cx + c->cw; col++) {
            uint32_t v = shown(p, col, r), nrm; int lv; uint16_t nw, *px; uint64_t yn, yo;
            if (!v) continue;
            nrm = v >= p->ref ? 65535u : (v * G) >> 8; lv = fn_phos_curve[bright_idx(nrm > 65535u ? 65535u : nrm)];
            if (!lv) continue;
            nw = T[lv]; px = fn__at(c, x + col, y + r); yn = lum(nw); yo = lum(*px);
            if (dark ? yn > yo : yn < yo) *px = nw;
        }
}

void fn_phos_colgain(uint16_t *cg, const uint16_t *count, int gw)
{
    int i; uint32_t mn = 0;
    for (i = 0; i < gw; i++) if (count[i] && (!mn || count[i] < mn)) mn = count[i];
    if (!mn) mn = 1;
    for (i = 0; i < gw; i++) cg[i] = (uint16_t)(count[i] ? 256u * mn / count[i] : 256u);
}

void fn_phos_strips(int32_t *top, int32_t *bot, int gh, int32_t zero16, int32_t step16)
{
    int cidx; int32_t h = step16 < 16 ? 16 : step16, lim = (int32_t)gh * 16;
    for (cidx = 0; cidx < 256; cidx++) {
        int32_t yc = zero16 - (int32_t)(cidx - 128) * step16, t = yc - h / 2, b = yc + (h + 1) / 2;
        top[cidx] = t < 0 ? 0 : t > lim ? lim : t; bot[cidx] = b < 0 ? 0 : b > lim ? lim : b;
    }
}
#else
typedef int fn_phos_not_built;     /* levels 0 and 1 draw the min/max band (fn_spans) instead */
#endif
