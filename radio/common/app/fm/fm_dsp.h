/* R4-v. Common kernels: sin table (NCO), FIR int16 × Q15 with decimation (real or complex, I,Q interleaved),
   half-band ÷2 (only non-zero taps, pre-addition of symmetric ones). Scalar C in a form convenient for NEON
   (contiguous int16×int16→int32 loops); NEON variant (vmlal) — with -DFM_NEON=1 (not verified on the PC ❓). */
#ifndef FM_DSP_H
#define FM_DSP_H
#include "fm_cfg.h"

#define FM_SIN_BITS 12                                 /* table of 4096 + 1024 (cos) Q15 samples */
extern int16_t fm_sin_tab[(1 << FM_SIN_BITS) + (1 << (FM_SIN_BITS - 2))];
void fm_dsp_init(void);                                /* sin table (once) */
static inline int fm_ph_idx(uint32_t ph) { return (int)(((ph + (1u << (31 - FM_SIN_BITS))) >> (32 - FM_SIN_BITS)) & ((1u << FM_SIN_BITS) - 1)); }
static inline int16_t fm_sin_q15(uint32_t ph) { return fm_sin_tab[fm_ph_idx(ph)]; }
static inline int16_t fm_cos_q15(uint32_t ph) { return fm_sin_tab[fm_ph_idx(ph) + (1 << (FM_SIN_BITS - 2))]; }
static inline int16_t fm_sat16(int32_t v) { return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }
uint32_t fm_rad2ph(double rad);                        /* radians → uint32 phase (mod 2π) */

/* FIR with decimation d: an output when the window has n new samples with step d. The caller provides the buffer:
   cap ≥ (n − 1 + largest input chunk) samples × ch. hb = 1: half-band (n = 4m+3, zero even offsets from the centre). */
typedef struct {
	int n, d, ch, hb, sh;
	int nxt;                     /* index (in buf) of the last window sample of the next output */
	const int16_t *h;
	int16_t *buf;
	int cap;
} fm_fir_t;

void fm_fir_init(fm_fir_t *f, const int16_t *h, int n, int d, int ch, int hb, int sh, int16_t *buf, int cap);
int fm_fir_run(fm_fir_t *f, const int16_t *x, int nx, int16_t *y);   /* → number of outputs (× ch int16) */
int32_t fm_dot16(const int16_t *a, const int16_t *b, int n);
void fm_fir16_blk(const int16_t *x, const int16_t *h, int n, int nout, int32_t *y);   /* y[i] = Σ x[i+k]·h[k] */
void fm_dot16x2(const int16_t *iq, const int16_t *h, int n, int32_t *re, int32_t *im);  /* iq interleaved */
#endif
