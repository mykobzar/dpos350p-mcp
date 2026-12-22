/* R4-v. Audio: B8 de-emphasis 50 µs (1 pole at fs, int32), B9 resampling fs → 48 kHz (half-band ÷2 down to 60–120 kHz,
   then a polyphase FIR P = 256 with the nearest phase; step — 32.32 fixed point, trimmed in ppm to the DAC rate),
   B10 L/R matrix, stereo blend, DC filter (~8 Hz). fm_dac_map — volume step and conversion to DAC codes 0x2000 ± 3000. */
#ifndef FM_AUDIO_H
#define FM_AUDIO_H
#include "fm_dsp.h"

typedef struct {
	int nhb, L, P;
	double fs_in, fs_poly, fs_out;
	int16_t hb_h[FM_RS_HB][FM_HB_MAX];
	int hb_n[FM_RS_HB];
	fm_fir_t hb[2][FM_RS_HB];                       /* [channel][stage] */
	int16_t hb_buf[2][FM_RS_HB][FM_HB_MAX + FM_FRAME];
	int16_t H[(FM_RS_P + 1) * FM_RS_LMAX];          /* phase p: taps h[p + (L−1−i)·P], i = 0..L−1 */
	int16_t tmp[FM_FRAME];
	int16_t x[2][FM_RS_LMAX + FM_FRAME];            /* resampling window: L−1 old + new */
	int nx;                                         /* samples in x (≥ L−1) */
	uint64_t t;                                     /* time of the next output, Q32 samples of x */
	uint64_t step, step0;
} fm_resamp_t;

/* nch = 1 (M) or 2 (M, S) */
int fm_resamp_init(fm_resamp_t *r, double fs_in, double fs_out);
void fm_resamp_ppm(fm_resamp_t *r, float ppm);      /* > 0 — more outputs (DAC faster) */
/* n ≤ FM_FRAME inputs at fs_in; → outputs (into y[c]) */
int fm_resamp_run(fm_resamp_t *r, int nch, int16_t *const in[2], int n, int16_t *const y[2]);
double fm_resamp_delay(const fm_resamp_t *r);       /* group delay, s */

typedef struct {
	int32_t a;                                      /* Q15: 1 − e^{−1/(fs·τ)} */
	int32_t y[2];                                   /* Q8 on top of int16 */
} fm_deemph_t;
void fm_deemph_init(fm_deemph_t *d, double fs, double tau);
void fm_deemph_run(fm_deemph_t *d, int c, const int16_t *x, int n, int16_t *y);

typedef struct {
	int32_t x1[2], y1[2];                           /* y — Q8 */
} fm_dcblk_t;
void fm_dcblk_run(fm_dcblk_t *d, int c, int16_t *x, int n);

/* volume vol: 256 = 1.0 (FM_AUD_ONE = 75 kHz deviation → 3000 codes), up to 4096; codes 0x2000 ± 3000 */
void fm_dac_map(const int16_t *a, int n, int vol, uint16_t *dac);
#endif
