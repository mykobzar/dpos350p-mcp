/* Battery: LRADC0 (0x01C22800), set up by the firmware's lradc_init (0x40068e94); 6-bit code in LRADC_DATA0 (lradc_read
 * 0x40068e74). Sampled every 20 ms, averaged once a second (as power_poll 0x4004a448, but keeping the fraction: load noise
 * dithers the 33 mV step); mV = 2735.737 + 32.947 * code (batt_coef_init 0x4004a2a0). The estimate (load compensation,
 * Li-ion curve, level with hysteresis, minutes left) is batt_calc.c — docs/64. */
#include "hw.h"
#include "batt_calc.h"

#define LRADC_DATA0 0x01C2280Cu

static u32 sum, cnt, t_avg, t_sample, raw, seq, avg_q8, load_ma, hint_flags;
static struct batt_est est;

void batt_set_load_ma(u32 ma) { load_ma = ma; }
void batt_set_flags(u32 f) { hint_flags = f & (BE_F_CHARGING | BE_F_PC); }

void batt_poll(void)
{
	u32 now = time_ms();
	if (now - t_sample < 20)
		return;
	t_sample = now;
	raw = REG32(LRADC_DATA0) & 0x3f;
	sum += raw;
	cnt++;
	if (now - t_avg > 1000 && cnt >= 3) {
		if (!seq)
			batt_est_init(&est);
		avg_q8 = sum * 256u / cnt;           /* floor: the integer part is exactly the firmware's integer average */
		batt_est_step(&est, now, avg_q8, load_ma, hint_flags);
		seq++;
		sum = cnt = 0;
		t_avg = now;
	}
}

u32 batt_mv(void) { return seq ? est.mv : 0; }             /* measured (under load), smoothed */
u32 batt_mv_comp(void) { return seq ? est.mv_comp : 0; }   /* compensated for the load (≈ rest voltage) */
u32 batt_level(void) { return est.level; }                  /* 0..10, every level reachable, hysteresis 60 s */
u32 batt_pct(void) { return est.pct; }
u32 batt_level_protect(void) { return est.level_protect; }  /* old rule: firmware table, this second, no compensation */
u32 batt_level_guard(void)                                   /* protection (batt_guard, power off): the lower of the two */
{
	return est.level_protect < est.level ? est.level_protect : est.level;
}
u32 batt_minutes(void) { return est.minutes; }              /* BE_MIN_UNKNOWN = not known (charging, too early, not falling) */
u32 batt_flags(void) { return est.flags; }
u32 batt_r_mohm(void) { return est.r_mohm; }
u32 batt_code_q8(void) { return avg_q8; }
u32 batt_raw(void) { return raw; }
u32 batt_seq(void) { return seq; }
