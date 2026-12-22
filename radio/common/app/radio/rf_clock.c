/* RADIO: app clock from RDS CT (group 4A). The device has no clock of its own (no RTC): before the first CT — "--:--"; after — local
 * CT time (UTC + offset from CT, EN 62106 annex G; parsed by fm/fm_rds.c), runs from the core 1 ms counter (24 MHz) between CTs.
 * Every new CT (the 4A group count grows) sets the clock anew; a station change does not reset the clock. Integers, no floating point. */
#include "radio.h"

static int have;
static u32 base_min, base_ms, last_ver;

/* hhmm — local time from CT, ver — count of received 4A groups (grows with each), now — core ms */
void rf_clock_ct(u32 hhmm, u32 ver, u32 now)
{
	if (have && ver == last_ver)
		return;
	if (hhmm / 100u > 23u || hhmm % 100u > 59u)
		return;                          /* invalid — do not set */
	last_ver = ver;
	base_min = hhmm / 100u * 60u + hhmm % 100u;
	base_ms = now;                       /* CT is sent at the start of a minute (EN 62106 3.1.5.6): seconds = 0 */
	have = 1;
}

int rf_clock_get(u32 now, u32 *hhmm)
{
	u32 m;
	if (!have)
		return 0;
	m = (base_min + (now - base_ms) / 60000u) % 1440u;
	*hhmm = m / 60u * 100u + m % 60u;
	return 1;
}
