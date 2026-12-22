/* R4-a. Reed-Solomon RS(120,110), shortened RS(255,245), GF(2^8) x^8+x^4+x^3+x^2+1, roots a^0..a^9 (TS 102 563 §6). */
#ifndef DAB_RS_H
#define DAB_RS_H
#include "dab_cfg.h"
void dab_rs_init(void);
int dab_rs_decode(uint8_t cw[120]);     /* corrects in place; → number of corrected bytes, -1 — failure */
#endif
