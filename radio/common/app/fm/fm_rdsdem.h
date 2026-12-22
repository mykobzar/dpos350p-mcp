/* R4-v. RDS demodulator: R1 57 kHz shift (3φ of the pilot or own NCO) → CIC³ ÷4 (int32 modulo 2³²) → FIR ÷D2
   (firwin(fs/4/1000 | 1, 3 kHz, Kaiser 7) — the same steepness as the model FIR 301 at fs, but at fs/4) → ~19 kHz;
   R2 (float, as the model RdsDemod): matched filter of the biphase symbol (3 bits), early-late timing on |y|² (±T/4,
   linear interpolation), phase: squaring of the first 24 symbols, then Costas on decisions; differential decoding → fm_rds. */
#ifndef FM_RDSDEM_H
#define FM_RDSDEM_H
#include "fm_rds.h"
#include "fm_dsp.h"

typedef struct {
	double fs, fs_r, sps;
	int D2;
	/* R1 */
	uint32_t th_free, step_free;
	uint32_t ci[2][3], cc[2][3];    /* CIC integrators / comb delays (re, im), modulo 2³² */
	int cic_ph;
	int16_t h1[FM_R1_MAX];
	int n1;
	fm_fir_t fir;
	int16_t fir_buf[2 * (FM_R1_MAX + FM_FRAME / 4)];
	int16_t cic_out[2 * (FM_FRAME / 4 + 1)];
	int16_t r1_out[2 * (FM_FRAME / 4 + 1)];
	float xr[FM_FRAME / 4 + 1], xi[FM_FRAME / 4 + 1];
	/* R2 */
	float mf[FM_MF_MAX];
	int nmf;
	float zr[FM_MF_MAX], zi[FM_MF_MAX];   /* matched filter input history */
	int zpos;
	float br[FM_RDS_BUF], bi[FM_RDS_BUF];
	int nbuf;
	double t;
	float kt, kc0, kc1, ph, fr, p_lp, re_lp, im_lp, acq_re, acq_im;
	int have_p, prev_bit, ref_locked;
	uint32_t nsym;
	uint8_t bits[64];
	int nbits;
	/* PC: bit recording for re-parsing (NULL — none) */
	uint8_t *log;
	uint32_t log_n, log_cap;
	fm_rds_t *dec;
} fm_rdsdem_t;

void fm_rdsdem_init(fm_rdsdem_t *r, double fs, fm_rds_t *dec);
/* MPX frame and PLL phase θ per sample; locked — pilot locked (3φ reference), otherwise own 57 kHz NCO. → bits */
int fm_rdsdem_run(fm_rdsdem_t *r, const int16_t *mpx, const uint32_t *th, int n, int locked);
#endif
