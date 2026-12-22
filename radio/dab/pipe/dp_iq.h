/* R4-e. DAB input: IQ frames of the RADIO design (R1 §4.1, kind 4) → fractional resampling to 2.048 MS/s.
   Fo = fs/(16·R2) (fs — ADC clock, SCLK = fs/16, R1 §3.2; DAB — R2 12: Fo = 4.33…4.43 MS/s at fs 832…850).
   Resampling: polyphase FIR, DP_RS_NT taps × DP_RS_PH phases (nearest), int16 Q15 coefficients, int32 sum;
   step — 32.32 fixed = Fo/2.048 MHz × (1 + ppm·1e-6), ppm — ADC clock correction from dab/c timing (dab_pipe.c).
   NEON (A7) and scalar (PC) are bit-exact identical (integers only). */
#ifndef DP_IQ_H
#define DP_IQ_H
#include <stdint.h>
#include <stddef.h>

#define DP_FRAME 6144u           /* frame = one CSI line */
#define DP_NSMP 1532             /* IQ samples per frame */
#define DP_RS_NT 24              /* taps per output (multiple of 8 — NEON) */
#define DP_RS_PH 256             /* phases (+1 row for μ = 1) */
#define DP_RS_BUF ((int)(DP_RS_NT + DP_NSMP + 8))
#define DP_RS_OUT_MAX 1040       /* outputs per call ≤ (DP_RS_BUF − NT)/1.5 + 1 (step ≥ 1.5: Fo ≥ 3.07 MS/s) */

/* header parsing (R1 §4.1) */
enum { DPF_OK = 0, DPF_LEN, DPF_MAGIC, DPF_SUM, DPF_KIND, DPF_R2 };
typedef struct {
	uint8_t flags, r2, s, epoch;
	uint16_t no;
	uint64_t ts;
	const uint8_t *data;
} dp_frame_t;
int dp_frame_parse(const uint8_t *p, uint32_t len, dp_frame_t *f);

typedef struct {
	int16_t h[DP_RS_PH + 1][DP_RS_NT] __attribute__((aligned(16)));
	int16_t buf[2 * DP_RS_BUF] __attribute__((aligned(16)));
	uint32_t nbuf;               /* samples in buf */
	uint64_t pos;                /* 32.32: start of the next output's window (buf sample) */
	uint64_t step0, step;        /* inputs per output: nominal and corrected */
	double ppm;                  /* correction: > 0 — ADC clock faster (more input per output) */
	uint64_t n_in, n_out;
} dp_rs_t;

/* R2 for DAB at clock fs: Fo = fs/(16·R2) ≤ DP_FO_MAX — then the 24-tap FIR holds ≥ 40 dB at 1.28 MHz
   (fs 800…854 → 12, 855…925 → 13, 926…950 → 14); S DDC — ⌈log2(4080·R2⁴/32767)⌉ (01_ddc_study.md §5) */
#define DP_FO_MAX 4450000u
int dp_r2_for_fs(uint32_t fs_hz);
int dp_s_for_r2(int r2);
/* fs_hz — ADC clock, r2 — DDC R2; band: passband ±0.768 MHz, stopband from 1.28 MHz (Kaiser) */
void dp_rs_init(dp_rs_t *r, uint32_t fs_hz, int r2);
void dp_rs_reset(dp_rs_t *r);                    /* history = 0, phase 0 (ppm correction is kept) */
void dp_rs_set_ppm(dp_rs_t *r, double ppm);
/* n inputs (int16 I,Q; n ≤ DP_NSMP; iq = NULL — zeros) → outputs into the ring ring[(widx + m) & mask] (I,Q pairs;
   mask = 0xFFFFFFFF, widx = 0 — a plain array ≥ DP_RS_OUT_MAX); → number of outputs m */
int dp_rs_run(dp_rs_t *r, const int16_t *iq, int n, int16_t *ring, uint32_t mask, uint32_t widx);
/* single-output kernel (exported for the NEON = scalar test) */
void dp_rs_dot(const int16_t *x, const int16_t *h, int16_t *o);
void dp_rs_dot_c(const int16_t *x, const int16_t *h, int16_t *o);
#endif
