/* R4-v. FM broadcast receiver settings (all buffers static, no malloc). Blocks — as in the model (fm/model/rx.py). */
#ifndef FM_CFG_H
#define FM_CFG_H
#include <stdint.h>
#include <stddef.h>

#define FM_FRAME 2048               /* receiver frame at rate fs (as FmRx.FRAME of the model) */
#define FM_FS_MIN 200000.0          /* fs after pre-decimation (as the model assert) */
#define FM_FS_MAX 500000.0
#define FM_FSIN_MAX 2100000.0       /* input from the FPGA DDC: up to ≈ 2 MS/s (÷2, ÷4 by half-band filters) */
#define FM_DEV 75000.0
#define FM_FP 19000.0
#define FM_RDS_RATE 1187.5

/* integer scales: IQ int16 as from the DDC; MPX int16, 1.0 (= 75 kHz) = FM_MPX_ONE (headroom ×4 — deviation up to 300 kHz) */
#define FM_MPX_ONE 8192
#define FM_AUD_ONE 8192             /* audio int16: 1.0 = 75 kHz deviation (as MPX) */

#define FM_DEC_STAGES 2             /* half-band ÷2 stages before the receiver: 0..2 */
#define FM_HB_MAX 51                /* half-band filter taps (4m+3) */
#define FM_CH_MAX 63                /* channel FIR */
#define FM_RS_P 256                 /* polyphase resampler phases */
#define FM_RS_LMAX 112              /* taps per phase (resampler fs_in ≤ 100 kHz → ≤ 105) */
#define FM_RS_HB 3                  /* half-band ÷2 stages before the polyphase one (fs_poly 60…120 kHz) */
#define FM_R1_MAX 127               /* RDS FIR at fs/4 (fs/4/1000 | 1 ≤ 125) */
#define FM_MF_MAX 81                /* RDS matched filter (3 bits, ≤ 21 samples/bit) */
#define FM_RDS_BUF 512              /* matched filter output buffer (frame ≤ 2048/4/3 + tail) */
#define FM_PEAK_WIN 256             /* peak deviation window: frames ≈ 1 s (≤ 500k/2048 = 245) */
#define FM_AUD_RING 8192            /* audio ring, samples per channel (≥ 0.17 s) */
#endif
