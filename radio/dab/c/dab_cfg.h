/* R4-a. DAB/DAB+ receiver size settings (all buffers static, no malloc). */
#ifndef DAB_CFG_H
#define DAB_CFG_H
#include <stdint.h>
#include <stddef.h>

#ifndef DAB_RING_LOG2
#define DAB_RING_LOG2 18            /* IQ ring: 2^18 int16 I,Q samples = 1 MB (> frame 196 608 + search window) */
#endif
#define DAB_RING (1u << DAB_RING_LOG2)
#ifndef DAB_MAX_CU
#define DAB_MAX_CU 192              /* largest subchannel, CU (192 CU = up to 384 kbit/s EEP 4-B; hr2 — 102 CU) */
#endif
#ifndef DAB_MAX_LF_BITS
#define DAB_MAX_LF_BITS 9216        /* logical frame bits = 24·R, R ≤ 384 kbit/s */
#endif
#ifndef DAB_MAX_SERVICES
#define DAB_MAX_SERVICES 32
#endif
#ifndef DAB_MOT_BODY_MAX
#define DAB_MOT_BODY_MAX 65536      /* MOT object body (SlideShow picture) */
#endif
#ifndef DAB_MOT_DG_MAX
#define DAB_MOT_DG_MAX 8256         /* MOT data group in X-PAD (segment ≤ 8189 + headers) */
#endif
#define DAB_MOT_SLOTS 2

/* Mode I (EN 300 401 §14.2, table 38) */
#define DAB_FS 2048000
#define DAB_TU 2048
#define DAB_TG 504
#define DAB_TS 2552
#define DAB_TNULL 2656
#define DAB_TF 196608
#define DAB_L 76
#define DAB_K 1536
#define DAB_ADV 24                  /* FFT window shifted 24 samples into the CP (as in the model) */
#define DAB_FIC_BITS 9216           /* 3 symbols × 3072 */
#define DAB_FIB_PER_FRAME 12
/* integer frequency offset search, in carriers (kHz), both directions. V6: the device reference (MS5351 crystal) drifts by ≈ +197 ppm —
   at 240 MHz that is 47 kHz; 64 gives margin (block band ±768 + 64 kHz stays inside the ±1024 kHz of the 2.048 MS/s stream) */
#ifndef DAB_CFO_INT_MAX              /* only PC checks override it (mutant "as before V6": 20) */
#define DAB_CFO_INT_MAX 64
#endif
#endif
