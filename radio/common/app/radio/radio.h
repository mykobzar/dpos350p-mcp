/* RADIO (fnirsi-fm): common declarations of the receiver app. R1-Zh — skeleton; R4 — FM receiver on the RADIO design.
 * The core is a copy of core/ (ORIGIN.md), not changed; our own — radio/ (integers, -mfloat-abi=soft), dsp/ and fm/ (VFP/NEON, softfp).
 * FPGA design — common/fpga/rad/rad_*.v; where the RTL differs from the design description — the RTL rules. */
#pragma once
#include "hw.h"

typedef signed long long s64;
typedef signed short s16;

/* ---- battery protection (radio_batt.c; safety rule 20, as esp_link.c batt_guard of the base core) ---- */
enum { RB_OK = 0, RB_LOW = 1, RB_STOPPED = 2 };

/* Stop everything that can output something and drains the battery: audio — smooth ramp-down and the generator output off
 * (0x0900 = 0, wait for 0x0901 bit 0 = 0), frame streaming 0x0A00 = 0, DDC STOP, CSI ring stop, bus — to idle. Waits up to
 * ≈ 0.25 s (feeds the watchdog). Called by: batt_guard, EXIT, battery auto power-off, fpga_gen_safe (sys_reset). */
void radio_stop_all(void);

/* ---- RADIO design registers (RTL rad_part.v, rad_audio.v) ---- */
#define R_ID        0x0001u
#define R_TABLE     0x0030u            /* 0x0030…0x003F capability table */
#define R_CLKST     0x0040u            /* bits 0, 1 — ADC clock started; 0x0041 — number of starts */
#define R_WORD      0x0107u            /* bit 0 — word w8 (two channels); CH2 — odd places of the word, design 0xF603 takes them itself */
#define R_CH2_VDIV  0x0304u
#define R_CH2_BW    0x0305u
#define R_CH2_AC    0x0306u
#define R_CHMODE    0x0308u            /* 0 — two channels */
#define R_PWM_CH2   0x0312u            /* CH2 position PWM (12 bits LE, the high byte applies) — centring, RAM only */
#define R_PWM_OFS   0x0314u            /* generator offset PWM (read only here) */
#define R_PWM_AMP   0x0316u            /* amplitude PWM (read only here) */
#define R_DDC_CMD   0x0500u            /* W: bit 0 START, 1 STOP, 2 CLR; R: 0 RUN, 1 MODE_ERR, 2 SAT, 3 OVF, 4 w8 */
#define R_DDC_MODE  0x0501u            /* 0x0501 mode, 0x0502 R2, 0x0503 S, 0x0504…07 FTW — in one series */
#define R_DDC_K     0x0512u            /* K_1…K_7, 16 bits each */
#define R_DDC_EPOCH 0x0546u
#define R_SNAP      0x0550u            /* W bit 0 — raw CH2 snapshot; R: 0 in progress, 1 ready, 2 refused */
#define R_RING      0x0600u
#define R_AUD_CTL   0x0900u            /* W bit 0 — output on (the ONLY path), 1 — clear, 2 — CLR counters */
#define R_AUD_ST    0x0901u            /* 0 not OFF, 2 UNDER, 3 watchdog, 4 clk_dac present, 5 slip, 6 RESUME dropped */
#define R_AUD_FILL  0x0902u            /* pair: queue fill, 12 bits */
#define R_AUD_MEAS  0x090Au            /* pair: SCLK cycles per 16 clk_dac periods */
#define R_AUD_PORT  0x1000u            /* int16 samples (offset from 0x2000), applied on the odd address */
#define R_OUT       0x0A00u            /* 0x05 — streaming, source "frame"; 0 — off */
#define R_OUT_LINES 0x0A02u            /* lines per frame — must be 1 */
#define R_OUT_PAUSE 0x0A30u

#define RAD_KIND    6                  /* 0x0031 */
#define RAD_BUILD_MIN 0x03u            /* build number 0xF6NN: NN ≥ 03 — CH2 input from the odd places of the word (0xF601/0xF602 — refused, analysis V4) */
#define RAD_C35_NEED 0x0Du             /* 0x0035: bit 0 P 8, 2 IQ frames, 3 audio queue */
#define RAD_C35_SNAP 0x40u             /* bit 6 — CH2 snapshot (Ch-R1) */

/* ---- numbers ---- */
#define RF_FS_MIN   800000000u         /* safety rule 10: CLK0 ≥ 80 MHz */
#define RF_FS_CEIL  950000000u         /* RF-11: RADIO fs ≤ 950 MS/s (CLK0 ≤ 95 MHz), on top of 0x0033 */
#define RF_FS_STEP  500000u            /* plan step 0.5 MS/s (freqplan.py) */
/* Analysis V5b: the lane receive settings (edge 0x0100, clock earlier 0x0130) were taken by the base calibration only at 800, 850, 950, 1000 MS/s:
 * at 800 and 850 they are the same (so in between too), between 850 and 950 they change for lanes 1, 3, 5, 7 — where exactly was not measured. So
 * the fs plan takes only 800…850 and 950 (rf_ctl.c rx_for_fs); the rest — after our own receive calibration. */
#define RF_FS_RX_OK(fs) ((fs) <= 850000000u || (fs) == 950000000u)
#define RF_NFS      301u               /* (950 − 800) / 0,5 + 1 */
#define RF_NCH      206u               /* FM grid 87.5…108.0 in 100 kHz steps */
#define RF_CH_HZ(c) (87500000u + 100000u * (u32)(c))
#define RF_FM_HBW   100000u            /* half of the FM band for the plan (study.py) */
#define RF_R2_FM    48u                /* R1 §3.2: FM — R2 48, S 20 → Fo = fs/768 */
#define RF_S_FM     20u
#define RF_NSMP     1532u              /* IQ samples per frame */
#define RF_FRAME    6144u              /* frame = one CSI line */
#define RF_CLK1_HZ  192000u            /* Ch-R5: CLK1 = 192 kHz, once before the stream */
#define RF_VDIV_CH2 11u                /* 🟡 5 mV/div — the most sensitive; coarser — on overload */
#define RF_RELAY_GAP_MS 201u           /* safety rule 11: no more than 5 changes/s (as chan.h CHAN_RELAY_GAP_MS) */
#define RF_RELAY_SETTLE_MS 61u         /* safety rule 11: 60 ms settling (as CHAN_SETTLE_MS) */

/* ---- frequency plan by levels (R1-I: dsp/fplan2.c — computation; radio/rf_plan.c — scan cover and fs choice) ---- */
#define FP2_MAX 64
enum { FP2_CAL = 0, FP2_CAL95 = 1, FP2_UNCAL = 2 };   /* image suppression: after lane calibration / 95 % / without it */
void fp2_default(void);                                 /* the level table before a measurement — empty (no local data in the app, R4-r-2) */
void fp2_mode(int mode);
int  fp2_get_mode(void);
int  fp2_count(int *measured);
s32  fp2_rise_db10(u32 f_khz, u32 hw_khz, u32 fs_hz); /* floor rise above the ADC noise, dB×10 (10 000 — unusable) */
int  fp2_level(u32 f_khz, s16 *lvl_db10);
u32  fp2_best(u32 f_khz, u32 hw_khz, s32 cn_req_db10, u32 fs_cur, u32 fs_max, s16 *margin_db10, s16 *cni_db10, int *known);
void fp2_at(u32 f_khz, u32 hw_khz, s32 cn_req_db10, u32 fs_hz, s16 *margin_db10, s16 *cni_db10, int *known);   /* at the given (achieved) fs */
void fp2_meas_begin(void);
void fp2_meas_add(const float *pw, u32 fs_ch_hz);      /* called only by the dsp code (float); radio/ passes rfs_raw_power() */
int  fp2_meas_end(void);
int  fp2_tone_db10(int k);
const float *rfs_raw_power(void);                       /* bin power of the last snapshot (fraction of 8 192 codes²) */
void rf_plan_cov_ch(u32 c, u32 fs_max);                 /* cover of one channel (a main-loop step, ≈ 301 estimates) */
u32  rf_plan_groups(u32 fs_max, u32 fs_of[RF_NCH]);     /* scan fs groups (greedy cover) */
#define RF_CN_RDS 140                                   /* C/N for RDS, dB×10 (fplan2 CN_REQ fm_rds) — the margin on DIAG */

/* ---- frames (rf_frm.c) ---- */
struct rf_frame {
	u8 kind;                            /* 4 — IQ, 5 — CH2 snapshot */
	u8 flags;                           /* bit 6 — gap (the FPGA ring dropped a block), bit 7 — saturation S7 */
	u16 no;                             /* block number (kind 4) / snapshot number (kind 5) */
	u8 r2, s, epoch;
	u64 ts;                             /* timestamp, SCLK cycles */
	const u8 *data;                     /* 6 128 bytes after the header */
};
enum { RFE_OK = 0, RFE_LEN, RFE_MAGIC, RFE_SUM, RFE_KIND };
int rf_frame_parse(const u8 *p, u32 len, struct rf_frame *f);

/* ---- bus and registers (rf_hw.c) ---- */
int rf_r(u16 a, u8 *d, u32 n);         /* 0 — read */
int rf_r8(u16 a);                      /* byte or −1 */
int rf_r16(u16 a);                     /* pair (low, then high) or −1 */
int rf_w(u16 a, const u8 *d, u32 n);   /* 0 — written */
int rf_w8(u16 a, u8 v);
int rf_wfast(u16 a, const u8 *d, u32 n);   /* short strobes — only with the ADC clock started (rf_hw checks) */
void rf_stream_want(int on);           /* the stream is needed: after each register series the bus returns to CSI and PE1 = 1 */
void rf_bus_resume(void);              /* end of a register series (the PE1 = 0 pause is over) */
u32 rf_pause_max_us(void);             /* the longest PE1 = 0 pause while the stream is needed, us (MEAS page) */
void rf_pause_reset(void);
int rf_clk_ok(void);                   /* 0x0040 bits 0, 1 = 1 (ADC clock started), read no more often than once per 100 ms */

/* ---- reception control (rf_ctl.c) ---- */
enum { RS_BOOT, RS_NODESIGN, RS_SETUP, RS_IDLE, RS_SCAN, RS_TUNE, RS_PLAY, RS_STOPPED, RS_ERROR };
#define RF_MAX_ST 48
struct rf_station {
	u32 f_khz;
	s16 level_db10, snr_db10;           /* from the scan: channel level, dBFS×10; channel/noise ratio ×10 */
	u8 rds, stereo, ps_ok;
	u16 pi;
	u8 pty;
	char ps[9];
};
struct rf_status {
	u8 state;                           /* RS_* */
	u8 design_ok, clk1_ok, chan_ok;
	const char *why;                    /* reason for RS_NODESIGN / RS_ERROR / RS_STOPPED (ASCII) */
	u32 fs, fs_max;                     /* ACHIEVED fs = 10·CLK0 (Hz, from the core mHz; 0 — not known), limit (0x0033 and RF-11) */
	u32 fs_nom;                         /* nominal plan grid value that was ordered (multiple of 0.5 MS/s); "is it the same fs" comparisons — by it */
	u8 plan_mode;                       /* FP2_* when choosing the fs of the tuned station */
	u8 plan_known, plan_meas;           /* the station level is in the table; the table was measured (not the default) */
	s16 plan_margin_db10, plan_cni_db10;   /* fplan2 forecast for the tuned station: margin (RDS 14 dB), C/(N+I) */
	u8 cal_status;                      /* lane calibration: 0 none / in progress, SKC_ST_* + 1 */
	const char *cal_word, *cal_why;
	s16 cal_img_before_db10, cal_img_after_db10;
	u32 cal_fs, cal_runs;
	u32 f_hz;                           /* tuned (0 — none) */
	u32 scan_ch, scan_k, scan_n, scan_found;   /* scan progress: channel, ordinal number, total */
	u32 frames, lost_blocks, bad_frames, gap_flags, sat_frames, dup_frames, epoch_skip, ring_lost, gap_fill;
	u32 ring_max_pct;                   /* the highest CSI ring fill (frames taken per pass / slots), % */
	u32 clk0_changes, clk1_sets, snaps, ddc_refusals;
	u16 ch2_pwm; s16 ch2_mean_x16_ofs;   /* CH2 centring: PWM and the deviation of the mean from 128 (×16) on the chosen range */
	u8 ch2_zero_ok;
	s16 ref_ppm10;                      /* V6: reference correction (clock crystal), ×0.1 ppm; 0 — not determined */
	u8 rx_set;                          /* V5b: lane receive settings for this fs: 0 not set, 1 set and verified, 2 failure */
	u32 rx_glitch;                      /* V5b: auto-range snapshots with 0/255 not on all lanes (receive failures) */
	u8 ch2_hum;                         /* interference at the CH2 input (snapshot series ≥ 24 ms): 0 none, 1 swing of the mean ≥ 32 codes, 2 — to the scale edge */
	u16 ch2_swing_x16;                  /* swing of the mean code over the series on the chosen range, ×16 */
	u32 dab_snaps, range_lost;   /* range_lost — auto-range/centring snapshots that did not arrive within 100 ms (P-4) */                      /* R6: DIAG snapshots in DAB mode (each interrupts reception for ≈ 0.5 s) */
	u32 meas090a;                       /* 0x090A/0B during the CLK1 check */
	u8 vdiv;                            /* CH2 V/div (index 0…11: 20 V…5 mV), chosen automatically (J_RANGE) */
	u8 range_busy, range_clipped;       /* range selection in progress; saturation even on the coarsest */
	u8 adc_peak_pct;                    /* from the last CH2 snapshot */
	u32 nst;
	struct rf_station st[RF_MAX_ST];
	s16 band_db10[RF_NCH];              /* channel level from the scan (−1000 — none) */
	u8 band_found[RF_NCH];
};
void rf_init(void);
void rf_step(u32 now_ms);              /* main loop: ≤ ≈ 2 ms per call, no waits */
int  rf_tune(u32 f_hz);                /* 0 — accepted */
int  rf_scan(void);                    /* scan anew (audio is turned off, RF-9) */
void rf_ref_obs(u32 f_hz, s32 off_hz, int dab);   /* V6: observed station frequency shift → reference correction */
void rf_diag(int on);                  /* DIAG page: raw CH2 snapshots */
void rf_diag_avg(u32 n);               /* DIAG: power averaging of n snapshots (1…256) */
u32  rf_diag_avg_get(void);
void rf_stop(const char *why);         /* = radio_stop_all + state RS_STOPPED with a reason */
const struct rf_status *rf_st(void);
int rf_station_idx(u32 f_hz);          /* index in the list or −1 */
/* raw CH2 snapshot (DIAG): spectrum dB×10 over 2 048 bins 0…fs_ch/2, noise level, ADC peak; seq grows with each */
struct rf_raw { u32 seq, fs_ch, navg, navg_now; s16 noise_db10; u8 peak_pct; s16 db10[2048]; };   /* power average of navg snapshots */
const struct rf_raw *rf_raw_last(void);
/* lane delay calibration hook (method V): each CH2 snapshot — 6 128 unsigned bytes (middle 128) */
void rf_lanecal_hook(const u8 *raw, u32 n, u32 fs_ch);

/* ---- audio (rf_aud.c) ---- */
enum { AS_OFF, AS_START, AS_ON, AS_RAMP, AS_OFFING };
struct rf_aud_status { u8 state, vol_pct, wd_fired, clk_ok, hold, resume; u16 fill; u32 gain; u32 under, written, clamped, bursts; u32 burst_max_us; };
void rf_aud_init(void);
int  rf_aud_unmute(void);              /* ONLY from the UNMUTE button (RF-9). 0 — turning on; otherwise the reason in rf_aud_why() */
void rf_aud_mute(void);                /* smooth ramp-down, then 0x0900 = 0 (over main-loop steps) */
void rf_aud_stop_now(void);            /* the same, waiting up to ≈ 0.2 s (+ ≤ 30 ms OFF) — for exit paths */
void rf_aud_step(u32 now_ms);
void rf_aud_vol(int dir);              /* +1 / −1 */
void rf_aud_push(const s16 *pcm, u32 n);   /* 48 kHz audio from the DSP (mono, 8192 = 75 kHz deviation) */
int  rf_aud_is_off(void);
const struct rf_aud_status *rf_aud_st(void);
const char *rf_aud_why(void);
void rf_aud_hold(int on);              /* RF-15: retuning within the same fs — silence with ramp-down/ramp-up, output ON */
int  rf_aud_silent(void);              /* ramp-down to zero finished (or OFF) */
void rf_aud_suspend(void);             /* RF-15: clock change — ramp-down and OFF (without waiting), the intent "ON" is kept */
void rf_aud_suspend_now(void);         /* the same with waiting (fallback) */
void rf_aud_resume(void);              /* the new station is good: lift the silence / turn on again per the intent */

/* ---- FM DSP (dsp/fm_glue.c — floating point only there) ---- */
struct fmg_status {
	s16 rf_db10, cn_db10, cn_mpx_db10, snr_mono_db10;
	s32 f_off_hz;
	s16 pilot_pct10, dev_khz10, mpx_dbr100, multipath_pct10;
	s16 bler_pct10, bler_raw_pct10;
	u8 carrier, stereo, rds_sync;
	u32 frames, aud_drop, rds_blocks;
};
int  fmg_init(u32 fs_hz, u32 r2, u32 f_tune_hz);   /* DDC input fs/(16·R2); ≈ 0.1–0.2 s on the A7 (filter computation) */
void fmg_feed(const s16 *iq, u32 n);
u32  fmg_audio(s16 *out, u32 max);
void fmg_ppm(s32 ppm);
void fmg_status(struct fmg_status *s);
/* RDS: strings in UTF-8 (0 — none) */
int  fmg_ps(char *out, u32 cap);
int  fmg_rt(char *out, u32 cap, u32 *ver);
int  fmg_rtp(int type, char *out, u32 cap);        /* 4 ARTIST, 1 TITLE */
int  fmg_pi(void);                                 /* −1 — none */
int  fmg_pty(void);
int  fmg_tp_ta(void);                              /* bit 0 TP, bit 1 TA, −1 — none */
int  fmg_retune(u32 fs_hz, u32 r2, u32 f_tune_hz);   /* RF-15: 0 — fast (the same fs/R2), 1 — full init, −1 — error */
int  fmg_ct(u32 *hhmm);                            /* local CT time; 0 — none */
int  fmg_ct_ver(u32 *hhmm, u32 *ver);              /* the same + count of 4A groups (grows with each CT) */
int  fmg_af(u32 *khz, u32 max);                    /* AF (method A): total frequencies; the first max — in kHz, ascending */
/* app clock (rf_clock.c): from RDS CT, runs from the 1 ms tick; before the first CT — none */
void rf_clock_ct(u32 hhmm, u32 ver, u32 now);
int  rf_mode_dab(int on);                          /* R6: 1 — DAB+ mode, 0 — FM; < 0 — not possible now */
int  rf_mode_is_dab(void);
const char *rf_ui_msg_text(void);                  /* message line (PC checks, link) */
void rf_aud_dab(int on);                           /* rf_aud: DAB mode — without fmg_ppm (dabmode README §5 item 5) */
int  rf_clock_get(u32 now, u32 *hhmm);
/* spectrum (dsp/rf_spec.c) */
void rfs_scan_reset(void);
void rfs_scan_add(const s16 *iq, u32 n);           /* windows of 256 */
void rfs_scan_result(u32 fo_hz, s16 *level_db10, s16 *snr_db10);
void rfs_raw(const u8 *raw, u32 n, s16 *db10, s16 *noise_db10, u8 *peak_pct);   /* FFT 4 096 → 2 048 bins */
u32  rfs_raw_clips(void);                          /* 0/255 samples in the last snapshot */
u32  rfs_raw_mean16(void);                         /* mean code of the last snapshot ×16 */
u32  rfs_raw_acpk(void);                           /* peak of the AC part (around the mean of its lane), codes */
u32  rfs_raw_clips_min(void);                      /* V5b: the smallest number of 0/255 over the CH2 lanes (n mod 4) — a measure of real saturation */
u32  rfs_raw_acpk_min(void);                       /* V5b: the smallest AC-part peak over the lanes */
u32  rfs_raw_lane_clips(u32 k);                    /* 0/255 on the lane of place k = n mod 4 */
u32  rfs_raw_lane_pk(u32 k);
int  rfs_avg_add(u32 n, s16 *db10, s16 *noise_db10);   /* + the last snapshot into the average; 1 — n collected: the average in db10 */
void rfs_avg_reset(void);

/* ---- state block for the PC link (RF-12, the link/ module): link_set_status(&blk, sizeof blk).
 * A flat structure, little-endian, version in the first field; filled by rf_link_status() every 200 ms (cheap). ---- */
struct rf_link_status {
	u32 version;                        /* 1 */
	u32 uptime_ms;
	u8 state, aud_state, aud_vol_pct, page;
	u32 fs, f_hz;
	s16 rf_db10, cn_db10, bler_pct10, snr_scan_db10;
	u16 pi;
	u8 stereo, rds_sync, plan_mode, batt_state;
	char ps[9], pad[3];
	u32 frames, lost_blocks, dup_frames, bad_frames, under, pause_max_us, clk0_changes, clk1_sets;
};
void rf_link_status(struct rf_link_status *b);

/* ---- screen (rf_ui.c) ---- */
void rf_ui_init(void);
void rf_ui_touch(const struct touch_pt *t, int remote);   /* remote: 1 — from the PC (link/), 0 — panel; separate state machines */
void rf_ui_tick(u32 now_ms);           /* update the fields (cheap; only ui_sched draws) */
void rf_ui_draw(void);                 /* one drawing portion */
void rf_ui_msg(const char *s, u16 color);
int  rf_ui_page(void);
void rf_ui_link_guard(void);           /* RF-12: UNMUTE guard against touches from the PC */
void rf_ui_exit_remote(void);          /* RF-12: exit at the PC request = the EXIT button */
