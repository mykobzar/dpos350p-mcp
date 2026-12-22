/* R4-z. DAB TII (mode I): main and sub transmitter identifier from the null symbol.
   ETSI EN 300 401 V2.2.1 §14.8: carrier pairs (k, k+1),
     k = −768 + 2c + 48b, −384 + 2c + 48b, 1 + 2c + 48b, 385 + 2c + 48b   (c = SubId 0…23, b = 0…7),
   four of the eight b are lit — pattern a_b(p) of table 26 (p = MainId 0…69). The TII signal is present only in frames with
   CIF count 0…3 mod 8 (half the frames) — the mean power over all frames is fine, TII is just 2 times weaker.
   Input — 1536 null-symbol carrier powers (preferably accumulated over many frames), KIDX order:
     i = 0…767 -> k = i − 768;  i = 768…1535 -> k = i − 767   (as null_acc[] in dab/c/dab_ofdm.c).
   No double-precision floating point and no heap; the 6 KB work buffer is static (not reentrant). */
#ifndef TII_H
#define TII_H
#include <stdint.h>

#define TII_NCAR 1536

typedef struct {
	int sub_id;          /* c, 0…23 */
	int main_id;         /* p, 0…69; −1 — no clear quadruple (overlapping transmitters of one c / too little signal) */
	uint8_t pattern;     /* bit b = 1 — pair b is lit (b = 0 — least significant bit); with main_id ≥ 0 — exactly 4 bits */
	int nb;              /* how many of the 8 groups b are above the threshold */
	float snr_db;        /* mean power of the lit pairs (per carrier) / noise, dB */
} tii_hit_t;

/* table 26 pattern: a_b(p) for b = 0…7 -> bit b; −1 for p outside 0…69 */
int tii_pattern(int p);
/* inverse: bit mask (4 bits of 8) -> p, −1 — no such pattern */
int tii_main_id(uint8_t pattern);
/* carrier number k (−768…768, without 0) -> KIDX index and back */
static inline int tii_k_to_i(int k) { return k < 0 ? k + 768 : k + 767; }
static inline int tii_i_to_k(int i) { return i < 768 ? i - 768 : i - 767; }

/* Search: noise — median of the 1536 powers; e(c, b) — mean power of the 8 carriers of a group (4 repeats × pair).
   Comb c is found if at least one group is ≥ thr_db above the noise (usually 10 dB). The main identifier — from the four
   strongest groups, if the 4th is ≥ thr_db − 6 dB and stronger than the 5th by ≥ 3 dB; otherwise main_id = −1.
   Each comb c found is one record (in descending snr_db).
   Returns the number of records (≤ max). */
int tii_decode(const float *pw, float thr_db, tii_hit_t *out, int max);

#endif
