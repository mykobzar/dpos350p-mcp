/* R4-a. DAB Mode I tables and channel coding (EN 300 401 V2.1.1): PRS, frequency interleaving,
   K=7 convolutional code, puncturing, PRBS, CRC. */
#ifndef DAB_TAB_H
#define DAB_TAB_H
#include "dab_cfg.h"

extern uint8_t dab_prs_ph[DAB_K];       /* PRS phase z_{1,k} = j^ph, k = -768..-1, 1..768 (KIDX order) */
extern uint16_t dab_fmap_pos[DAB_K];     /* q_n → carrier number in KIDX order (EN §14.6.1) */
extern uint8_t dab_conv_out[128];        /* 4 output bits (b0 — most significant) for r = input<<6 | state */
extern uint8_t dab_prbs_bytes[DAB_MAX_LF_BITS / 8]; /* PRBS x^9+x^5+1 (EN §10), packed MSB-first */

void dab_tab_init(void);                 /* once at startup (also calls dab_fft_init) */
static inline int dab_kidx_bin(int i) { return i < 768 ? i - 768 + DAB_TU : i - 767; }  /* KIDX → FFT bin */
static inline int dab_kidx_k(int i) { return i < 768 ? i - 768 : i - 767; }

/* puncturing (EN §11.1.2): profile = up to 2 pairs (number of 128-bit blocks, PI index), then PI_X (tail 24→12) */
typedef struct { uint16_t n; uint8_t pi; } dab_punct_t;
int dab_depuncture(const int8_t *in, int8_t *mother, const dab_punct_t *prof, int nprof); /* → soft values consumed */
int dab_punct_len(const dab_punct_t *prof, int nprof);       /* soft bits at the input */
void dab_conv_encode(const uint8_t *bits_packed, int nbits, uint8_t *out_bits); /* 4·(n+6) bits 0/1 */
int dab_eep_profile(int opt, int level, int size_cu, dab_punct_t prof[2]); /* → rate kbit/s, 0 = error */

uint16_t dab_crc16(const uint8_t *d, int n, uint16_t poly, uint16_t init);
int dab_crc_ok(const uint8_t *d, int n);    /* CRC-16 CCITT, inverted, in the last two bytes */
int dab_firecode_ok(const uint8_t *sf);     /* TS 102 563 §5.2 */

/* text: EBU Latin (partial, as in the model) / Latin-1 / UTF-8 → UTF-8; returns the length; dst ≥ 3·n+1 */
int dab_text_utf8(const uint8_t *src, int n, int charset, char *dst, int dstmax);
#endif
