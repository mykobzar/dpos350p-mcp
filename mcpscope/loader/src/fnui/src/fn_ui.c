/* FNIRSI style library: components.  A port of ui/kit.py; every size comes from the size class and the tokens. */
#include "fn_ui.h"
#include "fn_priv.h"

static int fdiv(int a, int b) { int q = a / b; return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q; }
static int f4(int v) { return fdiv(v, 4) * 4; }
static int c4(int v) { return -fdiv(-v, 4) * 4; }
/* a / b rounded to the nearest whole number, ties to even (as the reference does) */
static int32_t rdiv(int64_t a, int64_t b)
{
    int64_t q, r;
    if (b <= 0) return 0;
    q = a / b; r = a % b;
    if (r < 0) { r += b; q--; }
    if (2 * r > b || (2 * r == b && (q & 1))) q++;
    return (int32_t)q;
}
static fn_role other(fn_role surf) { return surf != FN_ZONE2 ? FN_ZONE2 : FN_ZONE1; }

/* ------------------------------------------------------------------------------------------------ placing text */
int fn_ty(const fn_font_t *f, int y, int h) { return f ? y + fdiv(h - f->cap, 2) : y; }
int fn_base(const fn_font_t *f, const fn_font_t *ref, int y, int h) { return (f && ref) ? fn_ty(ref, y, h) + ref->cap - f->cap : fn_ty(f, y, h); }

int fn_label(fn_ctx *c, const fn_font_t *f, int x, int y, int h, const char *s, fn_role fg, fn_role bg, int align, const fn_font_t *ref)
{
    return fn_text(c, f, x, ref ? fn_base(f, ref, y, h) : fn_ty(f, y, h), s, fg, bg, align);
}

int fn_fit(fn_ctx *c, const fn_font_t *f1, const fn_font_t *f2, int x, int y, int h, const char *s, fn_role fg, fn_role bg, int maxw, int align)
{
    const fn_font_t *f = (f2 && fn_text_width(f1, s) > maxw) ? f2 : f1;
    return fn_label(c, f, x, y, h, s, fg, bg, align, 0);
}

void fn_title(fn_ctx *c, const char *s, const char *right)
{
    fn_label(c, fn_tx(c), 12, 0, FN_ROW_TITLE, s, FN_TEXT2, FN_BG, FN_LEFT, 0);
    if (right) fn_label(c, fn_lb(c), c->cfg.w - 12, 0, FN_ROW_TITLE, right, FN_TEXT2, FN_BG, FN_RIGHT, fn_tx(c));
}

int fn_para(fn_ctx *c, const fn_font_t *f, int x, int y, int w, const char *s, fn_role fg, fn_role bg, int max_lines, int pitch)
{
    int n = 0;
    if (!f || !s) return 0;
    if (pitch <= 0) pitch = f->cap + 7;
    while (*s) {
        const char *next; int len = fn_wrap(f, s, w, &next);
        if (n < max_lines) fn_text_n(c, f, x, y + pitch * n, s, len, fg, bg, FN_LEFT);
        n++;
        if (next == s) break;
        s = next;
    }
    return n;
}

/* ------------------------------------------------------------------------------------------------ tile, chip */
void fn_tile(fn_ctx *c, int x, int y, int w, int h, fn_role col) { fn_fill(c, x, y, w, h, col); }

void fn_chip(fn_ctx *c, int x, int y, int w, int h, const char *word, fn_chip_kind kind, const fn_font_t *font)
{
    static const uint8_t ST[7][2] = {{FN_OK, FN_ON_STATE}, {FN_WARN, FN_ON_WARN}, {FN_ERROR, FN_ON_STATE}, {FN_ZONE2, FN_TEXT}, {FN_ZONE1, FN_TEXT2}, {FN_ZONE1, FN_TEXT_OFF}, {FN_SEL, FN_ON_SEL}};
    const uint8_t *s = ST[kind <= FN_CHIP_SEL ? kind : FN_CHIP_INFO];
    if (!font) font = h >= 28 ? fn_un(c) : fn_tx(c);
    fn_fill(c, x, y, w, h, (fn_role)s[0]); fn_label(c, font, x + w / 2, y, h, word, (fn_role)s[1], (fn_role)s[0], FN_CENTER, 0);
}

/* ------------------------------------------------------------------------------------------------ list row */
void fn_row_init(fn_row_t *r, const char *label)
{
    r->label = label; r->value = 0; r->num = 0; r->num_sign = 0; r->num_unit_w = -1; r->st = FN_ST_NORMAL; r->h = 0; r->nav = 0; r->toggle = 0; r->toggle_word = 0;
    r->mark = 0; r->shrink = 0; r->font = 0; r->lfont = 0; r->vcol = FN_ROLE_AUTO; r->surf = FN_ZONE1;
}

int fn_switch(fn_ctx *c, int xr, int y, int h, int on, fn_state st, fn_role surf)
{
    int sel = st == FN_ST_SEL, ty = y + fdiv(h - 16, 2);
    fn_fill(c, xr - 28, ty, 28, 16, sel ? FN_ON_SEL : other(surf));
    if (st != FN_ST_OFF) fn_fill(c, on ? xr - 14 : xr - 26, ty + 2, 12, 12, sel ? FN_SEL : on ? FN_TEXT : FN_TEXT2);
    return xr - 28;
}

int fn_row(fn_ctx *c, int x, int y, int w, const fn_row_t *r)
{
    static const uint8_t FG[5][2] = {{FN_TEXT2, FN_TEXT}, {FN_ON_SEL, FN_ON_SEL}, {FN_TEXT_OFF, FN_TEXT_OFF}, {FN_ON_STATE, FN_ON_STATE}, {FN_ON_EDIT, FN_ON_EDIT}};
    int st = r->st <= FN_ST_PRESS ? r->st : FN_ST_NORMAL, h = r->h ? r->h : c->z->row, pad = c->z->pad, xr, vx, plain, mw;
    const fn_font_t *f = r->font ? r->font : fn_li(c), *lf = r->lfont;
    fn_role lc = (fn_role)FG[st][0], vc = r->vcol < FN_NROLE ? r->vcol : (fn_role)FG[st][1], surf = r->surf == FN_ZONE2 ? FN_ZONE2 : (r->surf == FN_BG ? FN_ZONE1 : r->surf), bg = surf;
    if (!f) return h;
    if (st == FN_ST_SEL) bg = FN_SEL; else if (st == FN_ST_ERR) bg = FN_ERROR; else if (st == FN_ST_PRESS) bg = FN_EDIT;
    if (bg != surf) fn_fill(c, x, y, w, h, bg);
    if (r->mark) fn_fill(c, x, y, FN_MARK_W, h, st == FN_ST_SEL ? FN_ON_SEL : FN_ACCENT);
    xr = x + w - pad; vx = xr;
    if (r->nav) { fn_text(c, f, xr, fn_ty(f, y, h), "\xE2\x80\xBA", vc, bg, FN_RIGHT); vx = xr - fn_text_width(f, "\xE2\x80\xBA"); }
    else if (r->toggle) {
        vx = fn_switch(c, xr, y, h, r->toggle == 2, (fn_state)st, surf);
        if (r->toggle_word) { fn_text(c, f, vx - 8, fn_ty(f, y, h), r->toggle_word, vc, bg, FN_RIGHT); vx -= 8 + fn_text_width(f, r->toggle_word); }
    } else if (r->num) {
        fn_numfmt nf; fn_numfmt_init(&nf, f, vc, bg); nf.ucol = st != FN_ST_NORMAL ? vc : FN_TEXT2; nf.sign = r->num_sign; nf.unit_w = r->num_unit_w;
        vx = fn_num(c, &nf, xr, fn_ty(f, y, h), r->num);
    } else if (r->value) { fn_text(c, f, xr, fn_ty(f, y, h), r->value, vc, bg, FN_RIGHT); vx = xr - fn_text_width(f, r->value); }
    plain = !r->value && !r->num && !r->nav && !r->toggle;
    mw = vx - (plain ? 0 : 8) - (x + pad);
    if (r->label && *r->label) {
        if (r->shrink && fn_text_width(lf ? lf : f, r->label) > mw) lf = fn_lb(c);
        fn_label(c, lf ? lf : f, x + pad, y, h, r->label, plain ? vc : lc, bg, FN_LEFT, (lf && lf != f) ? f : 0);
    }
    return h;
}

void fn_scroll(fn_ctx *c, int x, int y, int h, int first, int shown, int total, fn_role surf)
{
    int th, ty;
    if (total < 1) total = 1;
    th = f4(h * shown / total); if (th < 8) th = 8;
    ty = y + f4((h - th) * first / (total - shown > 1 ? total - shown : 1));
    fn_fill(c, x, y, 4, h, other(surf)); fn_fill(c, x, ty, 4, th, FN_ACCENT);
}

/* ------------------------------------------------------------------------------------------------ button, keys */
void fn_button(fn_ctx *c, int x, int y, int w, int h, const char *label, fn_state st, fn_role surf, const fn_font_t *font)
{
    fn_role fc = surf == FN_BG ? FN_ZONE1 : other(surf), tc = FN_TEXT;
    if (st == FN_ST_SEL) { fc = FN_SEL; tc = FN_ON_SEL; } else if (st == FN_ST_PRESS) { fc = FN_EDIT; tc = FN_ON_EDIT; } else if (st == FN_ST_OFF) tc = FN_TEXT_OFF;
    fn_fill(c, x, y, w, h, fc);
    if (st == FN_ST_ON) fn_fill(c, x, y, FN_MARK_W, h, FN_ACCENT);
    fn_fit(c, font ? font : fn_tx(c), font ? 0 : fn_lb(c), x + w / 2, y, h, label, tc, fc, w - 8, FN_CENTER);
}

void fn_key(fn_ctx *c, int x, int y, int w, int h, const char *label, const char *sub, const fn_numval *num, int num_unit_w, fn_state st, fn_role ch, const fn_font_t *font)
{
    fn_role fc = st == FN_ST_SEL ? FN_SEL : st == FN_ST_PRESS ? FN_EDIT : FN_ZONE1, lc = FN_TEXT2, vc = FN_TEXT;
    int cx = x + w / 2, mw = w - 8;
    if (st == FN_ST_SEL) lc = vc = FN_ON_SEL; else if (st == FN_ST_OFF) lc = vc = FN_TEXT_OFF; else if (st == FN_ST_PRESS) lc = vc = FN_ON_EDIT;
    fn_fill(c, x, y, w, h, fc);
    if (st == FN_ST_ON) fn_fill(c, x, y, FN_MARK_W, h, FN_ACCENT);
    if (ch < FN_NROLE) { fn_fill(c, x + 8, y + 8, 8, h - 16, ch); cx = x + 16 + (w - 16) / 2; mw = w - 28; }
    if (!sub && !num) fn_fit(c, font ? font : fn_tx(c), font ? 0 : fn_lb(c), cx, y, h, label, vc, fc, mw, FN_CENTER);
    else {
        const fn_font_t *lf = fn_lb(c), *vf = fn_tx(c); int g;
        if (!lf || !vf) return;
        g = fdiv(h - lf->cap - vf->cap, 3);
        fn_text(c, lf, cx, y + g, label, lc, fc, FN_CENTER);
        if (num) { fn_numfmt nf; fn_numfmt_init(&nf, vf, vc, fc); nf.ucol = vc; nf.align = FN_CENTER; nf.unit_w = (int16_t)num_unit_w; fn_num(c, &nf, cx, y + h - g - vf->cap, num); }
        else fn_text(c, vf, cx, y + h - g - vf->cap, sub, vc, fc, FN_CENTER);
    }
}

void fn_mtile(fn_ctx *c, int x, int y, int w, int h, fn_role ch, const char *label, const fn_numval *v, int unit_w, int sign)
{
    fn_numfmt nf; const fn_font_t *tx = fn_tx(c);
    fn_fill(c, x, y, w, h, FN_ZONE1);
    if (ch < FN_NROLE) fn_fill(c, x + 12, y + 12, 8, 16, ch);
    fn_text(c, fn_lb(c), x + (ch < FN_NROLE ? 28 : 12), y + 11, label, FN_TEXT2, FN_ZONE1, FN_LEFT);
    if (!tx || !v) return;
    fn_numfmt_init(&nf, tx, FN_TEXT, FN_ZONE1); nf.unit_w = (int16_t)unit_w; nf.sign = (uint8_t)sign; fn_num(c, &nf, x + w - 12, y + h - 26, v);
}

void fn_hint_row(fn_ctx *c, const fn_hint *hn, int press, int hold, int hold_frac256)
{
    int i, h = FN_ROW_KEY_H, y = c->cfg.h - h - FN_MARGIN, cw = FN_KEYS5_W; const fn_font_t *f = fn_lb(c);
    if (!hn || !f) return;
    for (i = 0; i < FN_KEYS5_N; i++) {
        const fn_hint *e = &hn[i]; int x = i * cw + FN_KEYS5_INSET, w = cw - 2 * FN_KEYS5_INSET, cx = x + w / 2, held, lit, yy; const char *show;
        fn_role fc = FN_ZONE1, tc = FN_TEXT;
        if (!e->label && !e->hold && !e->icon) continue;
        held = hold != FN_HINT_NONE && ((hold == FN_HINT_ALL && e->hold) || hold == i);
        lit = press == i || press == FN_HINT_ALL || hold == FN_HINT_ALL || held;
        if (lit) { fc = FN_EDIT; tc = FN_ON_EDIT; }
        fn_fill(c, x, y, w, h, fc);
        show = (held || (!e->label && !e->icon)) ? e->hold : e->label;
        yy = y + fdiv(h - f->cap, 2) - ((e->hold && !held) ? 2 : 0);
        if (e->icon && !(held && e->hold)) fn_icon(c, e->icon, cx - 4, yy, tc);
        else if (show) fn_text(c, f, cx, yy, show, tc, fc, FN_CENTER);
        if (held && hold != FN_HINT_ALL) { int bw = rdiv((int64_t)w * hold_frac256, 4 * 256) * 4; fn_fill(c, x, y + h - 4, bw < 4 ? 4 : bw, 4, FN_ACCENT); }
        else if (!held && e->hold) fn_fill(c, cx - 6, y + h - 6, 12, 3, lit ? FN_ON_EDIT : FN_TEXT2);      /* "there is a long press" */
    }
}

void fn_wide_hint(fn_ctx *c, const char *left, const char *right, const fn_icon_t *sl, const fn_icon_t *sr)
{
    int y = c->cfg.h - 40, x = 12, xr = c->cfg.w - 12; const fn_font_t *f = fn_lb(c);
    fn_fill(c, 2, y, c->cfg.w - 4, 36, FN_ZONE1);
    if (sl) x = fn_icon(c, sl, x, y + 10, FN_TEXT) + 8;
    fn_text(c, f, x, y + 10, left, FN_TEXT, FN_ZONE1, FN_LEFT);
    if (sr) { xr -= sr->w; fn_icon(c, sr, xr, y + 10, FN_TEXT2); xr -= 6; }
    fn_text(c, f, xr, y + 10, right, FN_TEXT2, FN_ZONE1, FN_RIGHT);
}

void fn_soft_keys(fn_ctx *c, const char *const *labels, int n, int press)
{
    int i, cw, y = c->cfg.h - 40;
    if (n < 1 || !labels) return;
    cw = c->cfg.w / n;
    for (i = 0; i < n; i++) {
        int x = i * cw + 2, lit = press == i || press == FN_HINT_ALL;
        if (!labels[i]) continue;
        fn_fill(c, x, y, cw - 4, 36, lit ? FN_EDIT : FN_ZONE1);
        fn_label(c, fn_lb(c), x + (cw - 4) / 2, y, 36, labels[i], lit ? FN_ON_EDIT : FN_TEXT, lit ? FN_EDIT : FN_ZONE1, FN_CENTER, 0);
    }
}

/* ------------------------------------------------------------------------------------------------ bars, scales */
int fn_bar(fn_ctx *c, int x, int y, int w, int32_t num, int32_t den, fn_role surf, fn_role col)
{
    int fw;
    if (den <= 0) den = 1;
    if (num < 0) num = 0;
    if (num > den) num = den;
    fw = rdiv((int64_t)w * num, (int64_t)4 * den) * 4; if (fw > w) fw = w;
    fn_fill(c, x, y, w, FN_BAR_H, other(surf));
    if (fw > 0) fn_fill(c, x, y, fw, FN_BAR_H, col);
    return fw;
}

void fn_limit_bar(fn_ctx *c, int x, int y, int w, int32_t num, int32_t den, int on, fn_role surf)
{
    fn_bar(c, x, y, w, on ? num : 0, den, surf, (int64_t)num * 10 >= (int64_t)den * 9 ? FN_WARN : FN_ACCENT);
}

void fn_progress(fn_ctx *c, int x, int y, int w, int percent, const char *label, fn_role surf)
{
    fn_numval v; fn_numfmt nf; const fn_font_t *f = fn_tx(c);
    fn_text(c, f, x, y, label, FN_TEXT, surf, FN_LEFT);
    fn_fmt_fixed(&v, percent, 3, 0, 1); v.unit = "%"; fn_numfmt_init(&nf, f, FN_TEXT, surf); fn_num(c, &nf, x + w, y, &v);
    fn_bar(c, x, y + 28, w, percent, 100, surf, FN_ACCENT);
}

void fn_scale_bar(fn_ctx *c, int x, int y, int w, int fw, const char *const *labels, int nlab, fn_role surf)
{
    int i;
    fn_fill(c, x, y, w, FN_BAR_H, other(surf));
    if (fw > 0) fn_fill(c, x, y, fw > w ? w : fw, FN_BAR_H, FN_TEXT);
    for (i = 0; i <= 30; i++) fn_line(c, x + rdiv((int64_t)i * (w - 1), 30), y + 10, i % 5 == 0 ? 5 : 2, 1, FN_TEXT2, 1, 0, 0);
    for (i = 0; labels && i <= nlab; i++) {
        int xx = x + rdiv((int64_t)i * (w - 1), nlab), a = i == 0 ? FN_LEFT : i == nlab ? FN_RIGHT : FN_CENTER;
        fn_text(c, fn_lb(c), xx + (a == FN_RIGHT ? 1 : 0), y + 18, labels[i], FN_TEXT2, surf, a);
    }
}

void fn_band_bar(fn_ctx *c, int x, int y, int w, int lo, int hi, int now, int avg)
{
    fn_fill(c, x, y, w, FN_BAR_H, FN_ZONE2); fn_fill(c, x + lo, y, hi - lo + 1, FN_BAR_H, FN_ACCENT);
    fn_fill(c, x + now - 2, y - 5, 4, 5, FN_TEXT); fn_fill(c, x + now - 2, y + 8, 4, 5, FN_TEXT); fn_fill(c, x + avg - 1, y + 14, 3, 4, FN_TEXT2);
}

/* ------------------------------------------------------------------------------------------------ numbers */
int fn_big(fn_ctx *c, const fn_font_t *f, int xr, int y, const fn_numval *v, const char *widest, fn_role col, fn_role ucol, fn_role bg, int sign)
{
    fn_numfmt nf;
    if (!f) f = fn_nm(c);
    if (!f) return xr;
    fn_numfmt_init(&nf, f, col, bg); nf.ufont = fn_un(c); nf.ucol = ucol; nf.sign = (uint8_t)sign; nf.gap = f->cap >= 55 ? 8 : 6;
    nf.unit_w = (int16_t)fn_text_width(nf.ufont, widest ? widest : v->unit);
    return fn_num(c, &nf, xr, y, v);
}

void fn_settile(fn_ctx *c, int x, int y, int w, int h, const char *label, const fn_numval *v, fn_state st)
{
    static const uint8_t COL[7][3] = {   /* tile, label, value */
        {FN_ZONE1, FN_TEXT2, FN_TEXT}, {FN_SEL, FN_ON_SEL, FN_ON_SEL}, {FN_ZONE1, FN_TEXT_OFF, FN_TEXT_OFF}, {FN_ERROR, FN_ON_STATE, FN_ON_STATE},
        {FN_ZONE1, FN_TEXT2, FN_TEXT}, {FN_ZONE1, FN_TEXT2, FN_TEXT}, {FN_ZONE2, FN_TEXT, FN_ON_SEL}};
    const fn_font_t *f = fn_tx(c), *lb = fn_lb(c); int pad = c->z->pad, bw; fn_numfmt nf; fn_numval t; const uint8_t *k = COL[st <= FN_ST_EDIT ? st : 0];
    fn_role vbg = (fn_role)k[0];
    if (!f || !lb || !v) return;
    if (!h) h = FN_ROW_SET;
    fn_numfmt_init(&nf, f, (fn_role)k[2], vbg); nf.ucol = st != FN_ST_NORMAL ? (fn_role)k[2] : FN_TEXT2;
    bw = c4(fn_num_width(&nf, v->n, v->unit) + 2 * pad);
    fn_fill(c, x, y, w, h, (fn_role)k[0]);
    if (st == FN_ST_EDIT) { fn_fill(c, x + w - bw, y, bw, h, FN_SEL); vbg = FN_SEL; }
    fn_text(c, lb, x + pad, fn_base(lb, f, y, h), label, (fn_role)k[1], (fn_role)k[0], FN_LEFT);
    t = *v; if (st != FN_ST_EDIT) t.edit = -1;
    nf.bg = vbg; fn_num(c, &nf, x + w - pad, fn_ty(f, y, h), &t);
}

void fn_counter(fn_ctx *c, int x, int y, int w, int h, const char *label, const fn_numval *v, const char *widest)
{
    const fn_font_t *f = fn_tx(c), *lb = fn_lb(c); int pad = c->z->pad; fn_numfmt nf;
    if (!f || !lb) return;
    fn_fill(c, x, y, w, h, FN_ZONE1);
    if (label) fn_text(c, lb, x + pad, fn_base(lb, f, y, h), label, FN_TEXT2, FN_ZONE1, FN_LEFT);
    fn_numfmt_init(&nf, f, FN_TEXT, FN_ZONE1); nf.unit_w = (int16_t)(widest ? fn_text_width(f, widest) : -1);
    fn_num(c, &nf, x + w - pad, fn_ty(f, y, h), v);
}

/* ------------------------------------------------------------------------------------------------ dialog, notice, error */
static int lines(fn_ctx *c, const fn_font_t *f, int x, int y, int w, const char *s, fn_role fg, fn_role bg, int pitch)
{
    while (s && *s) {
        const char *next; int len = fn_wrap(f, s, w, &next);
        fn_text_n(c, f, x, y, s, len, fg, bg, FN_LEFT); y += pitch;
        if (next == s) break;
        s = next;
    }
    return y;
}

void fn_dialog(fn_ctx *c, int x, int y, int w, int h, const char *ask, const char *more, const char *const *buttons, int n, int focus, int touch)
{
    const fn_font_t *tx = fn_tx(c), *lb = fn_lb(c); int pad = 12, yy = y + 12, bh = touch ? 60 : 36, bw, i;
    if (!tx || !lb) return;
    fn_fill(c, x, y, w, h, FN_ZONE2);
    yy = lines(c, tx, x + pad, yy, w - 2 * pad, ask, FN_TEXT, FN_ZONE2, tx->cap + 9);
    if (more) lines(c, lb, x + pad, yy + 2, w - 2 * pad, more, FN_TEXT2, FN_ZONE2, lb->cap + 9);
    if (n < 1 || !buttons) return;
    bw = f4(fdiv(w - 2 * pad - 8 * (n - 1), n));
    for (i = 0; i < n; i++) fn_button(c, x + pad + i * (bw + 8), y + h - bh - 12, bw, bh, buttons[i], (i == focus && !touch) ? FN_ST_SEL : FN_ST_NORMAL, FN_ZONE2, 0);
}

void fn_toast(fn_ctx *c, int x, int y, int w, int h, const char *txt)
{
    fn_fill(c, x, y, w, h, FN_ZONE2); fn_label(c, fn_tx(c), x + 12, y, h, txt, FN_TEXT, FN_ZONE2, FN_LEFT, 0);
}

void fn_errorbox(fn_ctx *c, int x, int y, int w, int h, const char *title, const char *reason, const char *action)
{
    const fn_font_t *tx = fn_tx(c), *lb = fn_lb(c); int yy;
    if (!tx || !lb) return;
    fn_fill(c, x, y, w, h, FN_ERROR);
    yy = lines(c, tx, x + 12, y + 12, w - 24, title, FN_ON_STATE, FN_ERROR, tx->cap + 9);
    lines(c, lb, x + 12, yy + 2, w - 24, reason, FN_ON_STATE, FN_ERROR, lb->cap + 7);
    if (action) fn_label(c, lb, x + w - 12, y + h - 32, 28, action, FN_ON_STATE, FN_ERROR, FN_RIGHT, 0);
}

/* ------------------------------------------------------------------------------------------------ touch keypad */
static const char KP[4][3] = {{'7', '8', '9'}, {'4', '5', '6'}, {'1', '2', '3'}, {'0', 0, '.'}};

void fn_keypad(fn_ctx *c, int x, int y, const fn_keypad_t *k)
{
    const fn_font_t *lb = fn_lb(c), *nm = c->cfg.font[FN_F_NUM37], *tx = fn_tx(c); int r, q;
    if (!k || !lb || !nm || !tx) return;
    fn_fill(c, x, y, 396, 88, FN_ZONE2); fn_text(c, lb, x + 12, y + 10, k->title, FN_TEXT2, FN_ZONE2, FN_LEFT);
    if (k->bad) fn_fill(c, x + 196, y, 200, 36, FN_ERROR);
    fn_text(c, lb, x + 384, y + 10, k->limits, k->bad ? FN_ON_STATE : FN_TEXT2, k->bad ? FN_ERROR : FN_ZONE2, FN_RIGHT);
    fn_fill(c, x + 376, y + 40, 4, 40, FN_EDIT); fn_text(c, nm, x + 368, y + 41, k->typed, FN_TEXT, FN_ZONE2, FN_RIGHT);
    for (r = 0; r < 4; r++) {
        int yy = y + 92 + 72 * r, ok = k->unit_ok[r];
        for (q = 0; q < 3; q++) {
            char s[2]; int kx, kw;
            if (!KP[r][q]) continue;
            s[0] = KP[r][q]; s[1] = 0; kw = s[0] == '0' ? 196 : 96; kx = s[0] == '0' ? x : x + 100 * q;
            fn_fill(c, kx, yy, kw, 68, FN_ZONE1); fn_label(c, nm, kx + kw / 2, yy, 68, s, FN_TEXT, FN_ZONE1, FN_CENTER, 0);
        }
        fn_fill(c, x + 300, yy, 96, 68, ok ? FN_ZONE2 : FN_ZONE1);
        if (k->units && k->units[r]) fn_label(c, tx, x + 348, yy, 68, k->units[r], ok ? FN_TEXT : FN_TEXT_OFF, ok ? FN_ZONE2 : FN_ZONE1, FN_CENTER, 0);
    }
    fn_button(c, x, y + 380, 196, 84, k->cancel, FN_ST_NORMAL, FN_BG, 0); fn_button(c, x + 200, y + 380, 196, 84, "\xE2\x86\x90", FN_ST_NORMAL, FN_BG, 0);
}

int fn_keypad_hit(int x, int y, int px, int py)
{
    int r, q;
    px -= x; py -= y;
    if (px < 0 || px >= 396) return 0;
    if (py >= 380 && py < 464) return px < 196 ? 'c' : px >= 200 ? 'e' : 0;
    if (py < 92) return 0;
    r = (py - 92) / 72; if (r > 3 || (py - 92) % 72 >= 68) return 0;
    if (px >= 300) return 'A' + r;
    if (r == 3 && px < 196) return '0';
    q = px / 100; if (q > 2 || px % 100 >= 96) return 0;
    return KP[r][q];
}
