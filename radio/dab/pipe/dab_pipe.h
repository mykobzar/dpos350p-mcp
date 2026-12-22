/* R4-e. DAB/DAB+ chain for the app on bare A7: IQ frames of the RADIO design → 48 kHz mono audio for the DAC queue.
   Composition: dp_iq (frame → resampling Fo → 2.048 MS/s, clock correction from dab/c timing) → dab/c (dab_rx_t, ONE
   OFDM event per call) → AU queue → faad2 (dab/aac, own stack 128 KB, arena 192 KB; one AU per call) → dp_aud
   (mono, 48 kHz with ppm trimmed to the DAC, ring, level).
   App workflow (main loop):
     dab_pipe_frame() — for every frame from the CSI ring (cheap: parsing + resampling ≈ 710 outputs);
     dab_pipe_work()  — one "unit" of work (an OFDM event with FIC/MSC, or decoding one AU, or a reset);
                        call until it returns DP_W_IDLE or the main loop frame time runs out;
     dab_pipe_audio_read() — take audio (mono int16, 48 kHz, full scale 32767) for the DAC queue.
   RF-9: the chain never enables the output and never writes to the DAC. While the app does not take audio, the ring (170 ms) holds
   the latest, older audio is pushed out (counter), the level is always computed — "audio present / level" is visible even with the output off.
   Single instance (faad2 is static). The structure is large (≈ 2 MB) — declare it static. */
#ifndef DAB_PIPE_H
#define DAB_PIPE_H
#include "dab_rx.h"
#include "dp_iq.h"
#include "dp_aud.h"

#define DP_AUQ 16384u            /* AU queue, bytes (≥ 3 superframes at 384 kbit/s) */
#define DP_AU_MAX 4096
#define DP_GAP_MAX 64            /* loss ≤ 64 blocks — the gap is filled with zeros (timing preserved) */

enum { DP_W_IDLE = 0, DP_W_DAB, DP_W_AAC, DP_W_OPEN, DP_W_RESET };

typedef struct {
	uint32_t fs_hz;              /* RADIO ADC clock, Hz */
	int r2;                      /* DDC R2; 0 — dp_r2_for_fs(fs) (12 for fs 800…854); frames with another R2 are discarded */
	int sco_track;               /* 1 — trim resampling to the transmitter clock (dab/c PRS timing) */
	int aud_ff;                  /* 1 — the same clock correction in the audio ppm (DAC and ADC run from the same MS5351 crystal) */
	void *ctx;
	void (*on_ens)(void *ctx, const dab_ens_t *e);
	dab_pad_cb_t pad;            /* DLS / DL+ / slide (ctx — own, internal) */
	/* optional taps (test): AUs with CRC; faad2 PCM before mono/resampling */
	void (*on_au)(void *ctx, const uint8_t *au, int len);
	void (*on_pcm)(void *ctx, const int16_t *pcm, int n, int ch, uint32_t rate);
} dab_pipe_cfg_t;

typedef struct {
	/* input */
	uint32_t frames, bad[6], dup, gaps, lost_blocks, big_gaps, sat_frames, epoch_changes;
	uint32_t ring_drop;          /* 2.048 MS/s samples that did not fit into the dab/c ring (processing fell behind) */
	/* synchronisation */
	uint32_t sync_frames, resync;
	float cfo_hz, sco_ppm, snr_db;
	/* AU and AAC */
	uint32_t au_in, au_drop, au_dec, au_err, aac_open, aac_fail;
	uint8_t aac_last_err, ch, sbr, ps;
	uint32_t rate;
	/* audio */
	uint32_t avail, overflow, produced;
	int level_db10;
	int16_t peak;
	uint8_t audio;               /* 1 — the decoder produces audio (last AU decoded) */
	uint8_t service;             /* 1 — subchannel selected and MSC running */
} dab_pipe_status_t;

typedef struct {
	dab_rx_t rx;
	dp_rs_t rs;
	dp_aud_t aud;
	dab_pipe_cfg_t cfg;
	int16_t out[2 * DP_RS_OUT_MAX];
	uint8_t auq[DP_AUQ];
	uint32_t qh, qt;             /* bytes, counted without wrap */
	uint8_t au[DP_AU_MAX];
	uint8_t asc[8], asc_len, need_open, aac_ok, reset_pending;
	uint16_t last_no;
	uint8_t epoch, have_no;
	int last_n;                  /* samples per channel in the last AAC frame (silence instead of a broken AU) */
	/* clock loop */
	double sco_ppm, t_prev;
	float app_ppm;                /* audio ppm from the app (based on the queue reserve) */
	uint32_t f_prev, rs_prev;
	int have_prev;
	dab_pipe_status_t st;
} dab_pipe_t;

void dab_pipe_init(dab_pipe_t *p, const dab_pipe_cfg_t *c);       /* slow (tables, 2 MB of zeros) — before the stream */
int dab_pipe_frame(dab_pipe_t *p, const uint8_t *frame, uint32_t len);   /* → DPF_* */
int dab_pipe_work(dab_pipe_t *p);                                 /* → DP_W_* */
int dab_pipe_select(dab_pipe_t *p, uint32_t sid);                 /* as dab_rx_select: 1 / 0 waiting for FIC / −1 */
int dab_pipe_select_subch(dab_pipe_t *p, int start, int size, int opt, int level);
void dab_pipe_retune(dab_pipe_t *p);                              /* after retune/START: reset in dab_pipe_work */
static inline const dab_ens_t *dab_pipe_ens(const dab_pipe_t *p) { return &p->rx.ens; }
static inline uint32_t dab_pipe_audio_avail(const dab_pipe_t *p) { return dp_aud_avail(&p->aud); }
static inline int dab_pipe_audio_read(dab_pipe_t *p, int16_t *dst, int n) { return dp_aud_read(&p->aud, dst, n); }
void dab_pipe_audio_ppm(dab_pipe_t *p, float ppm);                /* > 0 — more audio; total = ppm + clock correction (aud_ff) */
void dab_pipe_audio_flush(dab_pipe_t *p);
void dab_pipe_status(dab_pipe_t *p, dab_pipe_status_t *s);
#endif
