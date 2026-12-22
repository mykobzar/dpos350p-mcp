/* R4-a. 2048-point FFT, float32, own implementation: Stockham (no bit reversal), 5 radix-4 stages + 1 radix-2.
   SoA layout (separate re[], im[]) — the inner loop over q is contiguous, convenient for NEON (4 floats per register). */
#ifndef DAB_FFT_H
#define DAB_FFT_H
#include "dab_cfg.h"
void dab_fft_init(void);                                       /* W^k table, 16 KB, once */
void dab_fft2048(float *re, float *im, float *sre, float *sim); /* forward, in place; s* — work buffer 2×8 KB */
#endif
