/* Calm numbers, rule B of ui/calm.py: every FN_NUM_PERIOD_MS the mean of the samples; two samples in a row further
   than J counts on the same side put the new value on the screen at once.  Grey digits with hysteresis and dwell. */
#include "fn_calm.h"
#include "fn_tokens.h"
#ifndef FN_FAULT
#define FN_FAULT 0
#endif

#define JUMP_MIN 6
#define GREY_ON 40
#define GREY_OFF 14
#define GREY_DWELL 12
#define GREY_MAX 2

void fn_calm_init(fn_calm *c)
{
    c->shown = 0; c->grey = 0; c->t0 = 0; c->sum = 0; c->n = 0; c->lo = c->hi = 0; c->D = 0; c->R = 0; c->far = 0; c->since = 99; c->started = 0;
}

static void grey(fn_calm *c, int32_t d)
{
    int32_t d16 = 16 * d < 3 * c->D + 32 ? 16 * d : 3 * c->D + 32, on = GREY_ON, off = GREY_OFF, p = 1; int want = c->grey, i;
    if (d16 >= c->D) c->D += (d16 - c->D) >> 4; else c->D -= (c->D - d16) >> 4;
    if (c->since < 255) c->since++;
    for (i = 0; i < want; i++) p *= 10;
    while (want < GREY_MAX && c->D >= on * p) { want++; p *= 10; }
    while (want > 0 && c->D < off * (p / 10)) { want--; p /= 10; }
    if (want != c->grey && c->since >= GREY_DWELL) { c->grey = (uint8_t)want; c->since = 0; }
}

int fn_calm_feed(fn_calm *c, uint32_t t, int32_t x)
{
    int32_t J, r16, nw, d; int sg;
    if (!c->started) { c->started = 1; c->shown = x; c->t0 = t; c->lo = c->hi = x; return 1; }
    if (c->n == 0) c->lo = c->hi = x;
    c->sum += x; c->n++;
    if (x < c->lo) c->lo = x;
    if (x > c->hi) c->hi = x;
    J = (3 * c->R) >> 5; if (J < JUMP_MIN) J = JUMP_MIN;
    sg = (x > c->shown + J) - (x < c->shown - J);
    c->far = (int8_t)((sg && sg * c->far >= 0) ? c->far + sg : sg);
    if (FN_FAULT != 6 && (c->far >= 2 || c->far <= -2)) { c->shown = x; c->t0 = t; c->sum = 0; c->n = 0; c->far = 0; return 1; }
    if (t - c->t0 < FN_NUM_PERIOD_MS) return 0;
    r16 = 16 * (c->hi - c->lo) < 3 * c->R + 32 ? 16 * (c->hi - c->lo) : 3 * c->R + 32;
    if (r16 >= c->R) c->R += (r16 - c->R) >> 3; else c->R -= (c->R - r16) >> 3;
    nw = c->sum >= 0 ? (int32_t)((2 * c->sum + c->n) / (2 * (int64_t)c->n)) : -(int32_t)((-2 * c->sum + c->n) / (2 * (int64_t)c->n));
    c->sum = 0; c->n = 0; c->t0 += FN_NUM_PERIOD_MS;
    d = nw > c->shown ? nw - c->shown : c->shown - nw; grey(c, d); c->shown = nw;
    return 1;
}
