/* Battery estimate — see batt_calc.h and docs/64. */
#include "batt_calc.h"

#define R_DEFAULT_MOHM 100u     /* 🟡 no measurement yet (docs/64 "measurements" 2): cell + wiring, typical 50..150 mΩ */
#define R_MIN 20u
#define R_MAX 400u
#define LEVEL_HOLD_MS 60000u    /* a new level must hold 60 s before it is shown */
#define STEP_MA 100u            /* a load change this big is used to learn R */
#define STEP_SETTLE_MS 5000u

/* Li-ion rest voltage → charge (typical curve; 3.56 V = empty for this scope: the firmware powers off there) */
static const uint16_t curve_mv[] = { 3560, 3650, 3700, 3750, 3800, 3850, 3900, 3950, 4000, 4050, 4100, 4150, 4200 };
static const uint8_t  curve_pc[] = {    0,    5,   12,   25,   45,   58,   68,   76,   82,   88,   93,   97,  100 };
#define NCURVE (sizeof curve_mv / sizeof curve_mv[0])

uint32_t batt_code_to_mv_q8(uint32_t code_q8)
{
	/* (2735.737 + 32.947·code) × 256, code = code_q8/256 → 2735.737·256 + 32.947·code_q8 */
	return (uint32_t)((700349ull * 1000u + 32947ull * code_q8) / 1000u);
}

uint32_t batt_mv_to_pct(uint32_t mv)
{
	if (mv <= curve_mv[0])
		return 0;
	if (mv >= curve_mv[NCURVE - 1])
		return 100;
	for (uint32_t i = 1; i < NCURVE; i++)
		if (mv < curve_mv[i])
			return curve_pc[i - 1] + (mv - curve_mv[i - 1]) * (uint32_t)(curve_pc[i] - curve_pc[i - 1]) /
			       (uint32_t)(curve_mv[i] - curve_mv[i - 1]);
	return 100;
}

/* Level 0 only when empty; 1..10 by tenths of charge — every level reachable (the old mV table skipped 4, docs/64 §1). */
uint32_t batt_pct_to_level(uint32_t pct, uint32_t mv_comp, uint32_t mv_meas)
{
	uint32_t lv;
	if (mv_meas && mv_meas < BE_FLOOR_MV)
		return 0;
	if (mv_comp < BE_EMPTY_MV)
		return 0;
	lv = (pct + 9) / 10;
	return lv < 1 ? 1 : lv > 10 ? 10 : lv;
}

uint32_t batt_mv_to_level_old(uint32_t mv)
{
	static const uint16_t thr[10] = { 4150, 4080, 3970, 3900, 3840, 3790, 3760, 3730, 3690, 3560 };
	for (uint32_t i = 0; i < 10; i++)
		if (mv >= thr[i])
			return 10 - i;
	return 0;
}

static int32_t comp_q8(uint32_t load_ma, uint32_t r_mohm)
{
	uint64_t c = (uint64_t)load_ma * r_mohm * 256 / 1000;
	return (int32_t)(c > BE_COMP_MAX_MV * 256u ? BE_COMP_MAX_MV * 256u : c);
}

void batt_est_init(struct batt_est *e)
{
	uint8_t *p = (uint8_t *)e;
	for (uint32_t i = 0; i < sizeof *e; i++)
		p[i] = 0;
	e->r_mohm = R_DEFAULT_MOHM;
	e->minutes = BE_MIN_UNKNOWN;
}

static int32_t ema(int32_t acc, int32_t x, uint32_t dt_ms, uint32_t tau_ms)
{
	int64_t k = dt_ms >= tau_ms ? 256 : (int64_t)dt_ms * 256 / tau_ms;
	return (int32_t)(acc + ((int64_t)(x - acc) * k) / 256);
}

void batt_est_step(struct batt_est *e, uint32_t now, uint32_t code_q8, uint32_t load_ma, uint32_t fin)
{
	int32_t meas = (int32_t)batt_code_to_mv_q8(code_q8), comp;
	uint32_t dt, lv, mv_m;

	if (!e->init) {
		e->init = 1;
		e->fast_q8 = meas;
		e->slow_q8 = meas + comp_q8(load_ma, e->r_mohm);
		e->t_last = now;
		e->load_ma = load_ma;
		e->ring_t = now;
	}
	dt = now - e->t_last;
	e->t_last = now;

	/* learn R from a load step: mV before (fast EMA) vs settled mV after (the cell voltage hardly moves in 5 s) */
	if (!e->step_pending && (load_ma > e->load_ma + STEP_MA || e->load_ma > load_ma + STEP_MA)) {
		e->step_pending = 1;
		e->step_t = now;
		e->step_from_ma = e->load_ma;
		e->step_mv_q8 = e->fast_q8;
	}
	e->fast_q8 = ema(e->fast_q8, meas, dt, 5000);
	if (e->step_pending && now - e->step_t >= STEP_SETTLE_MS) {
		int32_t di = (int32_t)load_ma - (int32_t)e->step_from_ma;
		int32_t dv = e->step_mv_q8 - meas;            /* settled 1 s average after the step; > 0 when the load grew */
		e->step_pending = 0;
		if ((di >= (int32_t)STEP_MA || di <= -(int32_t)STEP_MA) && !(fin & BE_F_CHARGING)) {
			int64_t r = (int64_t)dv * 1000 / 256 / di;  /* mΩ */
			if (r >= R_MIN && r <= R_MAX) {
				e->r_mohm = (uint32_t)((3 * (int64_t)e->r_mohm + r) / 4);
				e->flags |= BE_F_R_LEARNT;
			}
		}
	}
	e->load_ma = load_ma;

	comp = meas + comp_q8(load_ma, e->r_mohm);
	e->slow_q8 = ema(e->slow_q8, comp, dt, 60000);

	e->mv = (uint32_t)(e->fast_q8 + 128) / 256;
	e->mv_comp = (uint32_t)(e->slow_q8 + 128) / 256;
	e->pct = batt_mv_to_pct(e->mv_comp);
	mv_m = (uint32_t)(meas + 128) / 256;          /* floor: this second's average, not smoothed */
	e->level_protect = batt_mv_to_level_old(batt_code_to_mv_q8(code_q8 & ~0xffu) / 256);   /* integer code, as before */
	e->flags = (e->flags & BE_F_R_LEARNT) | (fin & (BE_F_CHARGING | BE_F_PC)) | (load_ma ? BE_F_COMP : 0);

	/* level with hysteresis: shown changes only after the new value held 60 s; the hard floor is immediate */
	e->floor_n = mv_m && mv_m < BE_FLOOR_MV ? e->floor_n + 1 : 0;
	lv = batt_pct_to_level(e->pct, e->mv_comp, e->floor_n >= 5 ? mv_m : 0);
	if (e->floor_n >= 5) {
		e->flags |= BE_F_FLOOR;
		e->shown = 0;
		e->cand = 0;
	} else if (e->init == 1) {
		e->init = 2;
		e->shown = lv;
		e->cand = lv;
		e->cand_t = now;
	} else if (lv < e->shown) {
		/* down: below the shown level for 60 s in a row (any lower values) → show the current one (fast discharge visible) */
		e->cand = lv;
		e->cand_t = now;
		if (!e->low_t)
			e->low_t = now | 1;
		else if (now - e->low_t >= LEVEL_HOLD_MS) {
			e->shown = lv;
			e->low_t = 0;
		}
	} else {
		e->low_t = 0;
		if (lv == e->shown || lv != e->cand) {      /* up: the same higher value must hold 60 s */
			e->cand = lv;
			e->cand_t = now;
		} else if (now - e->cand_t >= LEVEL_HOLD_MS)
			e->shown = lv;
	}
	e->level = e->shown;

	/* minutes left: slope of % over the last 10 min (one sample a minute) */
	if (now - e->ring_t >= 60000 || e->ring_n == 0) {
		e->ring_t = now;
		for (uint32_t i = 10; i > 0; i--)
			e->ring[i] = e->ring[i - 1];
		e->ring[0] = (uint16_t)(((uint32_t)e->slow_q8 > 0 ? batt_mv_to_pct((uint32_t)e->slow_q8 / 256) : 0) * 100);
		if (e->ring_n < 11)
			e->ring_n++;
	}
	e->minutes = BE_MIN_UNKNOWN;
	if (!(fin & BE_F_CHARGING) && e->ring_n >= 4) {
		uint32_t n = e->ring_n - 1;                 /* minutes spanned */
		int32_t drop = (int32_t)e->ring[n] - (int32_t)e->ring[0];   /* % ×100 lost over n minutes */
		if (drop > 0) {
			uint64_t m = (uint64_t)e->pct * 100 * n / (uint32_t)drop;
			e->minutes = m > 0xFFFE ? 0xFFFE : (uint32_t)m;
		}
	}
}
