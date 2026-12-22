/* R4-v. Receiver measurements (port of ../model/meas.py RxMeas): RF level, C/N two ways (M2M4 on the envelope and from the
   MPX noise at 65–85 kHz), frequency offset, peak deviation (1 s), MPX power (BS.412, 60 s window), pilot, audio SNR estimate,
   multipath. Per-frame sums — integer/float, smoothing and dB — float (once per frame). */
#ifndef FM_MEAS_H
#define FM_MEAS_H
#include "fm_dsp.h"

typedef struct {
	float rf_dbfs, cn_m2m4_db, cn_mpx_db, f_off_hz, f_off_ppm, dev_peak_khz, mpx_power_dbr;
	int mpx_power_s;
	float pilot_khz, pilot_pct, snr_mono_est_db, snr_stereo_est_db, multipath_pct;
} fm_meas_rep_t;

typedef struct {
	double fs, bn, Kbp, Km, Ks, f_tune;
	float af;
	int have;                       /* bit 0 rf, 1 env, 2 bp, 3 p_mpx, 4 resid */
	float rf_p, m2, m4, mp_var, resid, f_off, bp_p, p_mpx;
	int nfr;
	/* MPX noise: band-pass 63 (every 8th output), peak/power: low-pass 15 */
	int16_t h_bp[63], h_lp[15];
	int16_t bp_hist[62 + FM_FRAME], lp_hist[14 + FM_FRAME];
	float peak[FM_PEAK_WIN];
	int npeak, ipeak, nwin;
	double sec_acc;
	int sec_n;
	float sec_pow[60];
	int nsec;
	float pilot_lvl, pilot_phase;
	int pilot_lock;
} fm_meas_t;

/* h_ch — channel FIR taps (double, as in the model) */
void fm_meas_init(fm_meas_t *m, double fs, const double *h_ch, int nch, double deemph_tau);
void fm_meas_rf(fm_meas_t *m, const int16_t *iq, int n);
void fm_meas_env(fm_meas_t *m, const int16_t *iq, int n);
void fm_meas_offset(fm_meas_t *m, float f_corr, float resid_hz);
void fm_meas_mpx(fm_meas_t *m, const int16_t *mpx, int n);   /* n = FM_FRAME */
float fm_meas_snr_ch(const fm_meas_t *m);
float fm_meas_cn_m2m4(const fm_meas_t *m);
float fm_meas_cn_mpx(const fm_meas_t *m);
void fm_meas_report(const fm_meas_t *m, fm_meas_rep_t *r);
#endif
