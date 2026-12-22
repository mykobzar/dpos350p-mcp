/* R4-v. Receiver input: B0 pre-decimation (0–2 half-band ÷2, int16) from the FPGA DDC rate to fs,
   B1 AFC mixer (NCO uint32 + Q15 table), B2 channel FIR (as the model rx.channel_taps: firwin2, Kaiser 5,
   edge min(110 kHz, 0.4 fs), optional CIC^N droop compensation), B4 detector arg(x·x*[n−1]) (atan by the
   A–S 4.4.47 polynomial, float) → MPX int16 (1.0 = 75 kHz = FM_MPX_ONE). B3 (envelope) is computed by fm_meas from the B2 output. */
#ifndef FM_FRONT_H
#define FM_FRONT_H
#include "fm_dsp.h"

#define FM_IN_BLK 2048              /* B0 input chunk per pass, samples */

typedef struct {
	double fs_in, fs;
	int nhb;
	int16_t hb_h[FM_DEC_STAGES][FM_HB_MAX];
	int hb_n[FM_DEC_STAGES];
	fm_fir_t hb[FM_DEC_STAGES];
	int16_t hb_buf[FM_DEC_STAGES][2 * (FM_HB_MAX + FM_IN_BLK)];
	int16_t hb_tmp[2][2 * FM_IN_BLK];
	/* B1 */
	uint32_t nco;
	/* B2 */
	double h_ch[FM_CH_MAX];
	int nch;
	int16_t ch_h[FM_CH_MAX];
	fm_fir_t ch;
	int16_t ch_buf[2 * (FM_CH_MAX + FM_FRAME)];
	/* B4 */
	float xp_re, xp_im, kd;
} fm_front_t;

/* fs_in — input rate; nhb — how many ÷2 (fs = fs_in / 2^nhb); cic_comp — CIC order to compensate (0 — none).
   → 0, or −1 if fs is outside FM_FS_MIN…FM_FS_MAX */
int fm_front_init(fm_front_t *f, double fs_in, int nhb, int ntaps, int cic_comp);
/* B0: nx IQ samples (≤ FM_IN_BLK) → y (fs), → number of outputs */
int fm_front_decim(fm_front_t *f, const int16_t *iq, int nx, int16_t *y);
/* B1 + B2 over a frame (n = FM_FRAME) in place: x → xc; f_corr, Hz */
void fm_front_mix_ch(fm_front_t *f, int16_t *x, int n, float f_corr, int16_t *xc);
/* B4: xc → mpx (int16), → MPX sum (for B5) */
int64_t fm_front_disc(fm_front_t *f, const int16_t *xc, int n, int16_t *mpx);
float fm_atan2_poly(float y, float x);
#endif
