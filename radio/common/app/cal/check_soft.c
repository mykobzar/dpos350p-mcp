/* R4-d: build check — how radio/ will call the calibration (radio/ flags: -mfloat-abi=soft, no -mfpu). Only for mk_arm.sh. */
#include "hw.h"
#include "skew_cal.h"

static skew_cal_t cal;

int skc_example_step(const u8 *raw, u32 n, u32 fs_ch, u8 *out, u32 max)
{
	static const u8 bus[4] = { 4, 5, 6, 7 }, pos[4] = { 64, 64, 64, 64 };
	if (skew_cal_poll(&cal) == SKC_IDLE)
		skew_cal_start(&cal, fs_ch, bus, pos);
	if (skew_cal_poll(&cal) == SKC_NEED_SNAP && raw)
		skew_cal_feed(&cal, raw, n);
	if (skew_cal_poll(&cal) == SKC_NEED_WRITE) {
		u32 k = skew_cal_bytes(&cal, out, max);
		skew_cal_applied(&cal, 0);
		return (int)k;
	}
	return cal.img_after_db10 + (skew_cal_word(&cal)[0] == 'O');
}
