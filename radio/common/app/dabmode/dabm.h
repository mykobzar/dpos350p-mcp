/* RADIO, R6: DAB+ mode of the RADIO app (separate module; hook-up to radio/ — see the API section below).
 * Contents: mode state machine (scan 5A–13F, choice of fs per fplan2, DDC R2/S, time-limited sync, FIC -> list of
 * ensembles and services in RAM — RF-5), service selection, audio into THE SAME queue as FM (rf_aud_push; does not turn the output on —
 * RF-9), PAD (DLS, DL+, SlideShow JPEG -> RGB565), time from FIG 0/10, measurements (SNR, MER, BER, RS, AAC, CIR, TII, ppm).
 * IQ -> audio path — dab/pipe (dab_pipe_*), dab/c, dab/aac (faad2) — unmodified.
 *
 * RULES:
 *  - not a single write to FPGA registers/ports: all hardware goes through the radio layer (rfd_* functions below, provided by rf_ctl.c) and
 *    audio through rf_aud_push()/rf_aud_st()/rf_aud_mute() (radio/rf_aud.c, as for FM);
 *  - fs — only the ACHIEVED one (rfd_state -> fs_ach) for all calculations (recalculation, FTW is computed by the layer); "is it the right fs" — by the nominal
 *    0.5 MS/s grid, achieved values are compared with a tolerance (1 ppm), not exactly; clock changes are limited in number (scan budget);
 *  - one dabm_step() call ≤ ≈ 2 ms, except an indivisible faad2 AU (≈ 2.2–3.3 ms on the A7); the CSI ring (rfd_poll) — after EVERY
 *    unit of work;
 *  - VFP/NEON: the module files are built with the dsp/ flags (softfp, -mfpu=neon-vfpv4), dsp_fpu_enable() — before dabm_init(). */
#pragma once
#include "hw.h"
typedef signed char s8;
typedef signed short s16;                /* as in radio.h (a repeated typedef is allowed, C11) */

/* ---------------------------------------------------------------- contract with the radio layer (implemented by radio/rf_ctl.c;
 * on the PC — host_dab/fake_dab.c). All non-blocking (≤ 0.5 ms), from the main loop. */
u32  rfd_fs_max(void);                  /* fs ceiling = min(0x0033, 950) MS/s, Hz (S.fs_max) */
/* Set the DDC to f_hz with R2/S. fs_nom — nominal value of the plan grid (multiple of 0.5 MS/s, 800 … rfd_fs_max). The layer itself: turns
 * audio off if the clock changes (per the radio spec), changes CLK0 only when fs_nom ≠ the current nominal (change budget, change storm — stop),
 * FTW/K — from the ACHIEVED fs, START, output, CSI ring. -> 0 accepted (then rfd_state), < 0 refused. */
int  rfd_tune(u32 f_hz, u32 fs_nom, u32 r2, u32 s);
/* -> 1 stream running (frames of the new epoch; *fs_ach — achieved fs, Hz), 0 — still setting up, < 0 — error/stop */
int  rfd_state(u32 *fs_ach);
/* CSI ring: every whole type-4 frame of the CURRENT epoch (a repeat after a PE1 break is already replaced by a full one) -> dabm_frame(). */
void rfd_poll(void);
void rfd_stop(void);                    /* output and DDC stop, ring stop (the layer does not touch audio — RF-9: it is turned off by MUTE/scan) */
u32  rfd_clk_changes(void);             /* CLK0 changes since start (for counting the scan budget) */

/* ---------------------------------------------------------------- frame input (called by the layer from rfd_poll) */
void dabm_frame(const u8 *frame, u32 len);

/* ---------------------------------------------------------------- state */
enum { DS_OFF, DS_IDLE, DS_SCAN, DS_TUNE, DS_SYNC, DS_PLAY, DS_NOSYNC, DS_ERROR };
#define DABM_NBLK 38                     /* 5A … 13F */
#define DABM_MAX_ENS 12
#define DABM_MAX_SVC 32
#define DABM_LBL 52                      /* 16-character label in UTF-8 (≤ 3 bytes per character) + 0 */
#define DABM_DLS 400                     /* DLS 128 characters in UTF-8 */

struct dabm_svc {
	u32 sid;
	char label[DABM_LBL];
	u8 dabplus, pty, eep, opt, level, subch;   /* dabplus: 1 — DAB+ (ASCTy 63), 0 — DAB (MP2) / data */
	u16 rate, start, size;              /* kbit/s, CU, CU */
};
struct dabm_ens {
	u8 blk;                             /* block number 0 … 37 */
	u16 eid;
	char label[DABM_LBL];
	s16 level_db10, snr_db10;           /* IQ level at the DDC output, dBFS×10 (🟡 not the ADC input); SNR from the null symbol */
	u32 fs_nom;                         /* scan fs */
	u8 nsvc;
	struct dabm_svc svc[DABM_MAX_SVC];
};
struct dabm_meas {                      /* snapshot every 0.5 s (MEAS, MAIN) */
	s16 level_db10, snr_db10, mer_db10;
	u32 ber_pre_e9, ber_post_e9;        /* BER × 1e9 (0xFFFFFFFF — no data) */
	u32 rs_err_min;                     /* uncorrectable RS words in the last minute */
	u16 aac_ok_pct10, fic_ok_pct10;     /* 0 … 1000; 0xFFFF — no data */
	s32 freq_off_ppm100, sco_ppm100;    /* CFO / block f, clock drift (ppm × 100) */
	s16 cfo_hz;
	s16 tii_main, tii_sub;              /* −1 — not found (🟡 null-symbol analysis) */
	s16 echo_us10, echo_db10;           /* second-strongest CIR echo (−1 — none) */
	u32 frames, resync, au_dec, au_err, au_crc_ok, au_total, rs_fail, ring_drop, lost_blocks, sat_frames;
	u16 aac_rate_khz; u8 aac_ch, aac_sbr, aac_ps;
	u32 under;                          /* DAC queue underruns after start (rf_aud) */
	u16 cpu_max_us, au_max_us;          /* longest dabm_step call and longest AU over 1 s */
};
struct dabm_status {
	u8 state;                           /* DS_* */
	const char *why;                    /* reason for DS_ERROR / message (ASCII) */
	/* scan */
	u8 scan_k, scan_n, scan_blk;        /* progress: k-th of n, block */
	u8 scan_groups;                     /* fs groups (clock changes) in the scan plan */
	u32 scan_clk0;                      /* CLK0 changes during the last scan */
	u8 scanned;                         /* a scan has been done */
	u32 scan_t_ms;                      /* scan end time (ms of uptime) */
	u16 scan_min;                       /* local scan end time from FIG 0/10, minutes (0xFFFF — none) */
	/* ensembles */
	u8 nens;
	struct dabm_ens ens[DABM_MAX_ENS];
	s8 cur_ens, cur_svc;                /* selected service (−1 — none) */
	u8 tuned_blk;                       /* block the DDC is tuned to (0xFF — none) */
	u32 f_hz, fs_nom, fs_ach;           /* tuned; nominal fs; achieved fs (Hz) */
	u8 r2, s;
	u8 sync, audio;                     /* DAB frames present; the decoder produces audio */
	/* PAD */
	char dls[DABM_DLS];
	char artist[DABM_LBL * 2], title[DABM_LBL * 2];
	u32 dls_seq, dlp_seq;
	const u16 *slide;                   /* RGB565, slide_w × slide_h (module buffer; changes only together with slide_seq) */
	u16 slide_w, slide_h;
	u32 slide_seq, slides_bad;
	char slide_name[32];
	/* time from FIG 0/10 */
	u8 has_time;
	u16 year; u8 month, day;            /* local date (UTC + LTO) */
	u16 minute_of_day;                  /* local time, minutes (runs on the device clock between FIG 0/10) */
	s8 lto_half;
	struct dabm_meas m;
};

/* ---------------------------------------------------------------- API for radio/ (rf_ctl.c, rf_ui.c, main.c) */
void dabm_init(void);                   /* enter DAB mode: dab_pipe_init (≈ 11 M instructions ≈ 10 ms, once); after dsp_fpu_enable */
void dabm_exit(void);                   /* leave the mode: stream stop (rfd_stop); audio — MUTE is done by the caller */
void dabm_step(u32 now_ms);             /* main loop: ≤ ≈ 2 ms (+ one AU) */
int  dabm_scan(void);                   /* rescan 5A … 13F (audio is turned off — rf_aud_mute, RF-9) */
void dabm_scan_stop(void);
int  dabm_select(int ens, int svc);     /* 0 — accepted; audio stays as it was (RF-9: only UNMUTE turns it on) */
int  dabm_service_step(int dir);        /* "< SERV" / "SERV >" within the ensemble */
const struct dabm_status *dabm_st(void);
const struct dabm_meas *dabm_meas(void);
/* MEAS: graphics (updated together with the measurements; seq grows) */
struct dabm_graph {
	u32 seq;
	u16 npts;
	u16 pts[1536];                      /* D-QPSK constellation: (y << 8) | x in 192 × 192 */
	s16 chan_db10[336];                 /* channel frequency response over 1 536 carriers -> 336 columns, dB×10 relative to the mean */
	s16 cir_db10[544];                  /* |h|² 0 … ≈ 265 µs (2.048 samples/µs -> 544 columns), dB×10 relative to the peak */
};
const struct dabm_graph *dabm_graph(void);
extern const char *const dabm_blk_name[DABM_NBLK];
extern const u32 dabm_blk_khz[DABM_NBLK];
