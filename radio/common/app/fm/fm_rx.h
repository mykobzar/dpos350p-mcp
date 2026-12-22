/* R4-v. Whole FM broadcast receiver: int16 IQ from the FPGA DDC → 48 kHz int16 audio (mono L+R or stereo L,R) + RDS + measurements.
   Blocks B0–B10, R1–R2, M — as ../model/rx.py (FmRx): frame of FM_FRAME samples at fs, each block has its own state.
   Everything in one structure fm_rx_t — declare it static, no malloc/stdio needed. */
#ifndef FM_RX_H
#define FM_RX_H
#include "fm_front.h"
#include "fm_meas.h"
#include "fm_pll.h"
#include "fm_rdsdem.h"
#include "fm_audio.h"

enum { FM_ST_AUTO = 0, FM_ST_MONO = 1, FM_ST_FORCE = 2 };
enum { FM_P_B0, FM_P_B12, FM_P_B3, FM_P_B4, FM_P_M, FM_P_B6, FM_P_R, FM_P_B78, FM_P_B9, FM_P_B10, FM_PROF_N };

typedef struct {
	double fs_in;            /* input rate (DDC output), Hz */
	int nhb;                 /* ÷2 before the receiver (fs = fs_in / 2^nhb ∈ 200…500 kHz; model: fs ≥ 300 kHz is better) */
	double fs_audio;         /* 48000 */
	double f_tune;           /* station frequency, Hz (only for ppm in measurements) */
	int stereo_out;          /* 0 — mono M = (L+R)/2 (for the device); 1 — L,R interleaved (stereo path B7) */
	int stereo_mode;         /* FM_ST_AUTO / MONO / FORCE (for stereo_out = 1) */
	int afc;                 /* 1 — AFC (B1/B5) */
	float k_afc;             /* 0,003 */
	int chan_taps, cic_comp;
	int rds_max_burst;       /* 2 */
	float deemph_tau, pll_fn, blend_lo, blend_hi;
	float f_if;              /* initial frequency correction, Hz */
} fm_rx_cfg_t;

typedef struct {
	fm_meas_rep_t m;
	int carrier, stereo, rds_sync;
	float blend, pilot_hz, rds_bler_raw, rds_bler, rds_phase_deg, rds_snr_db, f_corr;
	uint32_t frames, aud_drop;
} fm_status_t;

typedef struct {
	fm_rx_cfg_t cfg;
	double fs;
	fm_front_t fe;
	fm_meas_t m;
	fm_pll_t pll;
	fm_rds_t rds;
	fm_rdsdem_t rd;
	fm_deemph_t de;
	fm_resamp_t rs;
	fm_dcblk_t dcb;
	float f_corr, dc_acc, b;
	int dc_n;
	int32_t gq;              /* 2g·2^14 (B7) */
	int16_t frm[2 * (FM_FRAME + FM_IN_BLK)];
	int nfrm;
	int16_t xc[2 * FM_FRAME], mpx[FM_FRAME], s[FM_FRAME], dm[FM_FRAME], ds[FM_FRAME], ya[2][FM_FRAME];
	uint32_t th[FM_FRAME];
	int16_t aud[2 * FM_AUD_RING];
	uint32_t awr, ard, aud_drop, frames;
	/* per-block timing (-DFM_PROF=1; the clock comes from the environment: uint64_t fm_prof_now(void), any units) */
	uint64_t prof[FM_PROF_N];
	/* debug/PC only: MPX of each frame (NULL — none) */
	void (*on_mpx)(void *ctx, const int16_t *mpx, int n);
	void *ctx;
} fm_rx_t;

void fm_rx_default(fm_rx_cfg_t *c, double fs_in, int nhb);
int fm_rx_init(fm_rx_t *rx, const fm_rx_cfg_t *c);       /* → 0 or −1 (fs out of range) */
int fm_rx_feed(fm_rx_t *rx, const int16_t *iq, int n);    /* the whole input; → frames processed */
int fm_rx_audio(fm_rx_t *rx, int16_t *out, int max);      /* audio from the ring (max — samples per channel); → samples per channel */
void fm_rx_status(const fm_rx_t *rx, fm_status_t *st);
#endif
