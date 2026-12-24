/* FNIRSI style library: calm numbers.  The digits of a reading change 2.5 times a second (mean of the period), a real
   jump shows at once, and the last digits that the noise makes unsure are reported so they can be drawn grey. */
#ifndef FN_CALM_H
#define FN_CALM_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    int32_t shown;                  /* counts of the last shown digit, e.g. 12.34 V -> 1234 */
    uint8_t grey;                   /* 0..2 last digits to draw in the grey colour */
    /* state */
    uint32_t t0; int64_t sum; int32_t n, lo, hi, D, R; int8_t far; uint8_t since, started;
} fn_calm;
void fn_calm_init(fn_calm *c);
int  fn_calm_feed(fn_calm *c, uint32_t t_ms, int32_t counts);    /* 1 = redraw the digits now */
#ifdef __cplusplus
}
#endif
#endif
