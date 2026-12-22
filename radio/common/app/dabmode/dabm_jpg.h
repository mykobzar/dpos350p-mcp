/* RADIO, R6: JPEG slide -> RGB565 in parts (dabm_jpg.c, TJpgDec R0.03). stdint only: the decoder file pulls in <string.h>. */
#pragma once
#include <stdint.h>

int dabm_jpg_start(const uint8_t *data, uint32_t len);  /* 0 — started; < 0 — not JPEG / not supported (progressive etc.) */
int dabm_jpg_step(void);                                /* one MCU row: 1 — more, 0 — done (dabm_jpg_out), < 0 — error */
const uint16_t *dabm_jpg_out(uint16_t *w, uint16_t *h); /* last finished picture, 320 × 240 max (double buffer) */
