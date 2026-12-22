/* P-9 B1b: series memory — the first chunk (capture buffer, pool 0) and the second (the largest free chunk outside pool 0 by the
 * memmap.c memory map: 0x42100000 … 0x42F00000). Device — series_mem.c (memmap_rec_claim), the PC model has its own (c1model.c). */
#pragma once
#include "hw.h"

struct ser_mem { u32 base1, n1, base2, n2; };    /* frames of fb bytes in each chunk; n2 = 0 — no second chunk */
void series_mem_get(u32 fb, struct ser_mem *m);  /* the previous one is released; the first chunk always exists */
void series_mem_put(void);                       /* release the second chunk (SERIES_STOP 1, a new ARM, ARM refused) */
