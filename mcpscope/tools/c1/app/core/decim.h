/* CPU decimation of a byte frame in place (decim.c): every 2^sh-th byte (pick) or the rounded mean of 2^sh; → bytes out. */
#pragma once
#include "hw.h"
u32 decim_inplace(u8 *d, u32 len, u32 sh, int pick);
