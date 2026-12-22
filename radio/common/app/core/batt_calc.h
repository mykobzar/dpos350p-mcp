/* Battery estimate (docs/64): pure arithmetic, no hardware — built into the app (lradc.c) and on the PC for tests
 * (fw/tools/batt_host). Input once a second: average LRADC code ×256 (6 bit, ~33 mV/code, fraction from load noise),
 * estimated extra load (mA) and charge state. Output: measured and load-compensated mV, % by a Li-ion rest curve, level
 * 0..10 (no gaps, smoothed with hysteresis), minutes left. */
#ifndef BATT_CALC_H
#define BATT_CALC_H
#include <stdint.h>

#define BE_MIN_UNKNOWN 0xFFFFu

#define BE_F_CHARGING   0x01u   /* FPGA charge flag (QC charger) */
#define BE_F_PC         0x02u   /* on a PC USB port: the scope does NOT charge from it (QC 12 V only, docs/02, 39) */
#define BE_F_COMP       0x04u   /* load compensation applied (load > 0) */
#define BE_F_FLOOR      0x08u   /* hard floor hit: measured < BE_FLOOR_MV → level 0 at once */
#define BE_F_R_LEARNT   0x10u   /* internal resistance learnt from a load step */

#define BE_FLOOR_MV 3400u       /* measured under load below this: level 0 now (cell protection) */
#define BE_EMPTY_MV 3560u       /* compensated below this: level 0 (the firmware's table, docs/12 §8) */

struct batt_est {
	/* state */
	uint32_t init, t_last;
	int32_t fast_q8;            /* measured mV ×256, EMA τ ≈ 5 s */
	int32_t slow_q8;            /* compensated mV ×256, EMA τ ≈ 60 s */
	uint32_t r_mohm;            /* internal resistance estimate, mΩ */
	uint32_t load_ma;           /* last load hint */
	uint32_t step_t, step_from_ma; int32_t step_mv_q8; uint32_t step_pending;
	uint32_t shown, cand, cand_t;
	uint32_t ring_t; uint16_t ring[11]; uint32_t ring_n;
	/* outputs */
	uint32_t mv;                /* measured, smoothed (fast) */
	uint32_t mv_comp;           /* compensated for the load, smoothed (slow) */
	uint32_t pct;               /* 0..100 */
	uint32_t level;             /* 0..10, hysteresis */
	uint32_t minutes;           /* left at the current rate; BE_MIN_UNKNOWN */
	uint32_t flags;
	uint32_t floor_n;            /* seconds in a row under BE_FLOOR_MV (5 needed: one heavy-load second is not empty) */
	uint32_t low_t;              /* since when the current level is below the shown one (0 = not below) */
	uint32_t level_protect;      /* the firmware's old rule: old mV table on this second's integer code, no compensation */
};

void     batt_est_init(struct batt_est *e);
/* code_q8: average LRADC code ×256 over the last second; load_ma: extra current over the idle app (ESP stream, fan …);
 * flags_in: BE_F_CHARGING / BE_F_PC. Call once a second. */
void     batt_est_step(struct batt_est *e, uint32_t now_ms, uint32_t code_q8, uint32_t load_ma, uint32_t flags_in);
uint32_t batt_code_to_mv_q8(uint32_t code_q8);      /* firmware formula: 2735.737 + 32.947·code (mV ×256) */
uint32_t batt_mv_to_pct(uint32_t mv);               /* Li-ion rest curve, 0..100 */
uint32_t batt_pct_to_level(uint32_t pct, uint32_t mv_comp, uint32_t mv_meas);
uint32_t batt_mv_to_level_old(uint32_t mv);         /* firmware table (batt_level_calc 0x4004a2d0): protection uses it */
#define BE_COMP_MAX_MV 60u      /* the load compensation never adds more than this */
#endif
