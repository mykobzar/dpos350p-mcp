/* R4-e. DAB+ audio: faad2 PCM (1–2 channels, 16/24/32/48 kHz) → mono (L+R)/2 → 48 kHz (fractional resampling with ppm
   trimming to the DAC) → int16 ring (full scale 32767) → app. Plus level and mapping to DAC codes with volume.
   RF-9: the module itself writes nothing to the DAC and does not enable the output — it only buffers audio and hands it out on request. */
#ifndef DP_AUD_H
#define DP_AUD_H
#include <stdint.h>

#define DP_AUD_HZ 48000u
#define DP_AR_NT 24              /* audio resampler taps */
#define DP_AR_PH 256
#define DP_AUD_RING 16384u       /* 48 kHz mono ring, 341 ms */
/* DAB+ audio arrives in bursts: the AUs of a superframe (120 ms) are decoded once the superframe is assembled (every 120 ms, jitter
   ≈ 1 CIF 24 ms + processing). So the output starts (after UNMUTE) once DP_AUD_START has accumulated, and the reserve
   (DAC queue + ring) is kept around it; the ppm trimming uses the smoothed sum, not the queue fill. */
#define DP_AUD_START 7680u       /* 160 ms */
#define DP_AUD_TARGET 6720u      /* 140 ms — mean reserve when starting at DP_AUD_START (burst sawtooth ±60 ms) */
#define DP_AR_HIST (DP_AR_NT + 2048 + 8)
#define DP_AUD_LIM 3000          /* kernel window: 0x2000 ± 3000 (R1 §5.2) */
#define DP_DAC_MID 0x2000

typedef struct {
	float h[DP_AR_PH + 1][DP_AR_NT];
	float x[DP_AR_HIST];         /* mono, input rate */
	uint32_t nx;
	uint64_t pos, step0, step;   /* 32.32 */
	uint32_t rate;               /* input rate (0 — not configured) */
	float ppm;
	int16_t ring[DP_AUD_RING];
	uint32_t rh, rt;             /* write / read, counted without wrap */
	uint32_t overflow;           /* samples pushed out of the ring (the app does not take them: output disabled, RF-9) */
	/* level: peak and mean square (IIR ≈ 100 ms) */
	float ms;
	int32_t peak, peak_hold;
	uint32_t produced;
} dp_aud_t;

void dp_aud_init(dp_aud_t *a);
void dp_aud_flush(dp_aud_t *a);                         /* ring and history empty (programme change) */
void dp_aud_rate(dp_aud_t *a, uint32_t rate);           /* input rate (from the first AAC frame) */
void dp_aud_ppm(dp_aud_t *a, float ppm);                /* > 0 — more outputs (DAC faster), ≤ ±1000 */
/* pcm: n samples per channel, ch channels (interleaved); pcm = NULL — n samples of silence. → 48 kHz samples into the ring */
int dp_aud_put(dp_aud_t *a, const int16_t *pcm, int n, int ch);
static inline uint32_t dp_aud_avail(const dp_aud_t *a) { return a->rh - a->rt; }
int dp_aud_read(dp_aud_t *a, int16_t *dst, int n);
int dp_aud_level_db10(const dp_aud_t *a);              /* RMS, dB relative to full scale × 10 (−990 — silence) */

/* Mapping to the DAC: offset from 0x2000, |v| ≤ 3000. 32767 → 3000 at 100 % volume, × gain g (Q15).
   Ramp up/down: dir > 0 — g rises to 1 over ramp_n samples, dir < 0 — falls to 0, 0 — unchanged.
   DAC code = DP_DAC_MID + v (only the offset v is written to the queue port 0x1000…, R1 §5.2). → samples clipped at the window */
typedef struct { int32_t g; } dp_ramp_t;                 /* Q15, 0…32768 */
int dp_dac_map(const int16_t *pcm, int16_t *v, int n, int vol_pct, dp_ramp_t *r, int dir, int ramp_n);
static inline uint16_t dp_dac_code(int16_t v) { return (uint16_t)(DP_DAC_MID + v); }
#endif
