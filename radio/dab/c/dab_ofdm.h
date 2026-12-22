/* R4-a. DAB Mode I synchronisation and OFDM, streaming API (EN 300 401 §14).
   Input — IQ int16 chunks (I,Q interleaved) of any size → dab_ofdm_feed() puts them into the ring;
   dab_ofdm_step() advances the state machine and returns one event at a time: the frame PRS (l = 1) or the soft bits
   of data symbol l = 2..76 (D-QPSK, frequency deinterleaving, int8, >0 — bit 0).
   State machine: FOLD (power folded over the frame period → coarse null symbol position) → NULL (energy minimum
   within ±512 of the prediction) → [CFO0: fractional CFO from the CP of the whole first frame] → PRS (integer CFO in the first frame,
   CIR → exact timing, timing/SCO loop) → SYM (only the selected symbols + their references) → END (CP correlation
   of the frame → fractional CFO, prediction of the next frame). */
#ifndef DAB_OFDM_H
#define DAB_OFDM_H
#include "dab_cfg.h"

typedef struct {
	uint32_t frame;          /* frame number from the first acquired one (by time: round((t - t0)/TF)) */
	int l;                   /* 1 = PRS (soft = NULL), 2..76 — data symbol */
	const int8_t *soft;      /* 3072 soft bits: Re q_n (n = 0..1535), then Im q_n */
} dab_sym_t;

typedef struct {
	uint32_t frames, resync, refold;
	double cfo_hz;           /* total CFO, Hz (fractional + 1000·integer) */
	int cfo_int;             /* integer CFO, carriers */
	double t;                /* smoothed PRS start (sample from stream start) */
	double t_meas;           /* measured from the CIR in this frame */
	double slope;            /* loop: frame duration / TF */
	double sco_fit_ppm;      /* least squares over all frames (as the model) */
	float depth_db;          /* null symbol dip over the whole band (frame) */
	float cir_q;             /* peak |h|² / mean */
	uint32_t fft_frame, fft_last; /* FFTs in the current / previous frame (including PRS, CIR and null symbol) */
	double ls_n, ls_x, ls_y, ls_xx, ls_xy, t_first;
	double mer_err; uint32_t mer_n;
} dab_ofdm_stat_t;

typedef struct {
	int16_t ring[2 * DAB_RING];
	int64_t n_in, tail;          /* total written; oldest sample still needed */
	int state;
	/* FOLD */
	int64_t fold_start, fold_pos;
	uint32_t fold_frames, fold_target;
	float prof[DAB_TF / 256];
	/* tracking */
	int64_t null_pos, s_prs;
	double t, slope, t_pred;
	int have_t, cfo_init, int_pending, bad_cir, cfo_int;
	double cp_re, cp_im, cfo_frac, cfo, nco_cfo;
	float null_e;                /* mean power over the T_null window */
	uint32_t frame;
	int l, have_prev, ycur;
	uint8_t sel[DAB_L + 2];      /* sel[l] = 1: output the soft bits of symbol l */
	int meas;                    /* 1: SNR measurements (+1 null symbol FFT per frame) */
	/* buffers */
	float nco_re[DAB_TU], nco_im[DAB_TU];
	float fre[DAB_TU], fim[DAB_TU], wre[DAB_TU], wim[DAB_TU];
	float yre[2][DAB_K], yim[2][DAB_K];
	int8_t soft[2 * DAB_K];
	float amp[DAB_K];            /* mean |q_n| per carrier — for MER */
	float null_acc[DAB_K], data_acc[DAB_K];
	uint32_t snr_n;
	dab_ofdm_stat_t st;
} dab_ofdm_t;

void dab_ofdm_init(dab_ofdm_t *o);
size_t dab_ofdm_feed(dab_ofdm_t *o, const int16_t *iq, size_t n);   /* → samples accepted (≤ n) */
int dab_ofdm_step(dab_ofdm_t *o, dab_sym_t *ev);                      /* 1 — event, 0 — input needed */
void dab_ofdm_select(dab_ofdm_t *o, const uint8_t *sel77);            /* sel77[l], l = 0..76; NULL = all */
float dab_ofdm_mer_db(const dab_ofdm_t *o);
float dab_ofdm_snr_db(dab_ofdm_t *o);                                 /* from the null symbol, median */
#endif
