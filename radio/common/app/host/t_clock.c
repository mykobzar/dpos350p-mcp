/* RADIO: check of the clock from RDS CT (radio/rf_clock.c) on the PC. The BOB recording has no CT, hence separately: no CT → no clock;
 * CT 14:32 → after 59 s 14:32, after 60 s 14:33; same group count — does not reset; new CT 15:00 — sets; crossing
 * midnight; invalid time — does not set. */
#include <stdio.h>
#include "radio.h"
static int fails;
static void ck(int c, const char *t) { printf("%s  %s\n", c ? "ok  " : "FAIL", t); fails += !c; }
int main(void)
{
	u32 h = 0;
	ck(!rf_clock_get(1000, &h), "no clock before CT (\"--:--\")");
	rf_clock_ct(1432, 1, 10000);
	ck(rf_clock_get(10000 + 59000, &h) && h == 1432, "CT 14:32, +59 s → 14:32");
	ck(rf_clock_get(10000 + 60000, &h) && h == 1433, "+60 s → 14:33 (runs from the 1 ms tick)");
	rf_clock_ct(1200, 1, 20000);
	ck(rf_clock_get(20000, &h) && h == 1432, "same 4A group count — does not reset");
	rf_clock_ct(1500, 2, 3000000);
	ck(rf_clock_get(3000000 + 120000, &h) && h == 1502, "new CT 15:00 → +2 min 15:02");
	rf_clock_ct(2359, 3, 5000000);
	ck(rf_clock_get(5000000 + 60000, &h) && h == 0, "23:59 + 1 min → 00:00");
	rf_clock_ct(2575, 4, 5000000);
	ck(rf_clock_get(5000000, &h) && h == 2359, "invalid 25:75 — does not set (stays 23:59)");
	printf("RESULT clock: %s\n", fails ? "ERRORS FOUND" : "pass");
	return fails != 0;
}
