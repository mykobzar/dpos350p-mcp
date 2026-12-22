/* RADIO: core battery protection — batt_guard()/batt_guard_state() (declared in core/hw.h). In the base core they come from
 * esp_link.c (mcpscope/tools/c1/app/core/esp_link.c:459-507), but esp_link.c pulls in the whole PC exchange (stream, FPGA commands,
 * calibration with disk writes) — it is not linked into RADIO. Here is the same rule (SECURITY-RULES item 20 "core protection"):
 *   level batt_level_guard() ≤ 1 held for 30 s → stop everything (radio_stop_all), state 2;
 *   again — at level ≥ 3 (≥ 30 %); level ≤ 2 — state 1 ("low").
 * Difference from esp_link.c: no batt_load_hint() (no Wi-Fi stream and no ESP fan, extra load 0 — as
 * esp_link.c without a stream). Auto power-off at level 0 (≥ 60 s, not before 2 min) — in main.c, as apps/c1test/main.c. */
#include "radio.h"

#define BG_STOP_MS 30000u                   /* as esp_link.c:459 */

static u32 bg_state, bg_since;

int batt_guard_state(void) { return (int)bg_state; }

void batt_guard(void)
{
	u32 lv, now = time_ms();

	batt_set_load_ma(0);
	if (!batt_mv())
		return;
	lv = batt_level_guard();                /* the lesser of the old rule and the estimate (batt_calc) */
	if (lv <= 1) {
		if (!bg_since)
			bg_since = now | 1;             /* 0 — "no mark" */
		if (bg_state < 2 && now - bg_since >= BG_STOP_MS) {
			radio_stop_all();
			bg_state = 2;
		}
	} else {
		bg_since = 0;
		if (bg_state == 2 && lv >= 3)
			bg_state = 0;
	}
	if (bg_state != 2)
		bg_state = lv <= 2 ? 1 : 0;
}
