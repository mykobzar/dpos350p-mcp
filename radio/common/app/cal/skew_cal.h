/* fnirsi-fm R4-d. Calibration of the CH2 ADC lane delays from the antenna signal — method V "image cross-spectrum"
 * (model common/model/skew/skewcal.py).
 *
 * Non-blocking state machine: the app (radio/) polls skew_cal_poll() from the main loop and does what it asks:
 *   SKC_NEED_SNAP  — take a raw CH2 snapshot (0x0550 = 1, type-5 frame) and pass its bytes to skew_cal_feed();
 *   SKC_NEED_WRITE — write the 0x0104 steps (skew_cal_bytes(): ready port bytes; in chunks ≤ 16, wait for 0x0106 = 0),
 *                    read the positions 0x0118+n and report them to skew_cal_applied();
 *   SKC_DONE       — result in the skew_cal_t fields (status, estimates) — show on DIAG.
 * Rounds (snapshots → estimate → steps) at most SKC_MAX_ROUNDS (3). Everything in RAM, nothing to disk (RF-5).
 *
 * Interface — integers only (may be called from radio/, built with -mfloat-abi=soft). The computation itself — skew_cal.c, build it like dsp/
 * (-O3 -mfpu=neon-vfpv4 -mfloat-abi=softfp; FPU rule of dsp/dsp.h: dsp_fpu_enable() before the first call).
 * No malloc; working memory is static (79 KB .bss, of which 16 KB — the FFT table) — one instance at a time.
 *
 * Place layout (mcb_word.v: with w8 = 1, bytes 8…11 of the word = places 4…7 of the "old" half-word, 12…15 — the same places of the "new" one):
 * snapshot sample number i (from the start of the type-5 frame data) was taken by lane place_bus[i mod 4].
 * Analysis V4 (design 0xF603): in the two CH2 channels — the ODD places of the word (place order 3 6 2 5 1 4 0 7), the design puts exactly
 * those into the snapshot; place_bus[p] — read of 0x0109 + 2p (place 2p + 1 → lane 4…7: 6, 5, 4, 7). The former "0x010C + p (place 4 + p)" applied to
 * 0xF601/0xF602, where the snapshot was places 4…7 = lanes 1, 4, 0, 7 (half of them — CH1) — an error. The layout is read and checked by rf_ctl.c. */
#pragma once
#include <stdint.h>

#define SKC_MAX_ROUNDS   3
#define SKC_SNAPS_ROUND  8          /* snapshots per round (×3 blocks of 2 048 = 24 blocks), with a weak carrier — ×2 */
#define SKC_MAX_CARR     4
#define SKC_MAX_STEPS    40         /* |steps| per round per line (method, step 5) */
#define SKC_POS_MIN      8          /* allowed final position of line 0x0118+n (method, step 5) */
#define SKC_POS_MAX      119

enum skc_action { SKC_IDLE = 0, SKC_NEED_SNAP, SKC_NEED_WRITE, SKC_DONE };
enum skc_status { SKC_ST_RUN = 0, SKC_ST_OK, SKC_ST_WEAK, SKC_ST_FAILED };
enum skc_why {                      /* reason for DIAG (skew_cal_why()) */
	SKC_WHY_NONE = 0,
	SKC_WHY_NO_CARRIER,             /* WEAK: no FM carrier ≥ 10 dB above noise / the strongest is below the threshold — positions untouched */
	SKC_WHY_RANGE,                  /* FAILED: step > 40 or the position would leave 8…119 — nothing written */
	SKC_WHY_READBACK,               /* FAILED: 0x0118+n after the write ≠ expected (line edge, no step) */
	SKC_WHY_NOCONV,                 /* FAILED: the spread does not decrease (sign of 0x0104? wrong lane?) or the 3rd-round step > 2 */
	SKC_WHY_CLIP,                   /* FAILED: snapshots with ADC saturation (peak ≥ 0/255) — reduce the CH2 sensitivity */
	SKC_WHY_BADARG,                 /* FAILED: fs/layout/snapshot not usable */
	SKC_WHY_ABORT,                  /* FAILED: aborted by the app (skew_cal_abort) */
};

typedef struct {
	/* input (skew_cal_start) */
	uint32_t fs_ch_hz;              /* CH2 sample rate = fs/2 */
	uint8_t bus[4];                 /* place p (sample i mod 4) → line n 0…7 (0x010C + p) */
	uint8_t pos[4];                 /* current positions 0x0118 + bus[p] (updated by skew_cal_applied) */
	uint8_t invert;                 /* 1 — the sign of bit 7 of 0x0104 is inverted (if the device check shows so) */
	/* progress */
	uint8_t action, status, why;
	uint8_t round;                  /* round 1…3 (number of the current/last) */
	uint16_t snaps, snaps_need;     /* snapshots accepted in this round / needed */
	uint16_t snaps_total, snaps_rejected;
	int8_t steps[4];                /* steps of the current round per place (sign: + = later) */
	int16_t steps_total[4];         /* sum of steps over all rounds */
	/* result (integers for DIAG) */
	uint8_t ncarr;
	uint32_t carr_khz[SKC_MAX_CARR];        /* carrier frequencies, kHz */
	int16_t carr_dbfs10;                     /* level of the strongest carrier, dBFS × 10 */
	int16_t est_ps10[4];                     /* delay estimate of the places in the last round (before this round's steps), ps × 10 */
	int16_t first_ps10[4];                   /* the same for the first round (initial spread) */
	int16_t resid_ps10[4];                   /* expected residual after all steps (estimate − steps × 29 ps), ps × 10 */
	int16_t resid_rms_ps10;                  /* σ of the residual over places, ps × 10 */
	int16_t gain_ppm[4];                     /* estimate of place gains − 1, ppm (for the NCO table) */
	int16_t img_before_db10, img_after_db10; /* image estimate at 100 MHz before/after, dBc × 10 (from the δ, g estimates) */
	int16_t img190_after_db10;               /* the same at 190 MHz after */
	uint16_t carr_bin[SKC_MAX_CARR];         /* carrier bin numbers (FFT 2 048) — for DIAG and the PC check */
} skew_cal_t;

/* Start the calibration. bus — places → lines (0x010C…0x010F), pos — positions 0x0118 + bus[p]. 0 — accepted. */
int skew_cal_start(skew_cal_t *c, uint32_t fs_ch_hz, const uint8_t bus[4], const uint8_t pos[4]);
/* What to do next (enum skc_action). */
int skew_cal_poll(const skew_cal_t *c);
/* CH2 snapshot: raw — type-5 frame data after the header (6 128 unsigned bytes, midpoint 128), n ≥ 2 048 — number of bytes.
 * Computes 3 blocks of 2 048 (FFT), ≈ 1 ms on the A7. At the end of a round — estimate and steps. 0 — accepted, 1 — rejected (saturation). */
int skew_cal_feed(skew_cal_t *c, const uint8_t *raw, uint32_t n);
/* Port 0x0104 bytes for the steps of the current round: |steps[p]| bytes {bit 7 = later, bit 3 = 0, bits 2:0 = line}. Returns the number
 * of bytes (≤ 4·40). Write in chunks ≤ 16 bytes (the design queue), wait for 0x0106 = 0 between chunks; write — during a stream pause (PE1 = 0). */
uint32_t skew_cal_bytes(const skew_cal_t *c, uint8_t *out, uint32_t max);
/* After the write: pos_now — the read 0x0118 + bus[p] (NULL — do not compare). Moves the machine to the next round or to the result. */
void skew_cal_applied(skew_cal_t *c, const uint8_t pos_now[4]);
/* Rollback: 0x0104 bytes returning the lines to the positions before calibration (−steps_total) — at the app's choice after FAILED
 * (SKC_WHY_NOCONV/READBACK). Only in SKC_DONE. Write the same way as skew_cal_bytes. */
uint32_t skew_cal_revert_bytes(const skew_cal_t *c, uint8_t *out, uint32_t max);
/* Abort (fs change, exit): machine → SKC_DONE / FAILED, positions as they are. */
void skew_cal_abort(skew_cal_t *c);
/* Word for the screen: "OK", "WEAK SIGNAL", "FAILED", "RUNNING"; reason: "no carrier", "out of range", ... ("" — none). */
const char *skew_cal_word(const skew_cal_t *c);
const char *skew_cal_why(const skew_cal_t *c);
