/* R4-zh, ONLY FOR A TRIAL LINK (link/mk_link.sh --trial): copy of radio/main.c as of 2026-12-19 with the link insertions per
 * the link integration rules (link.h). Not part of the RADIO build (mk.sh takes radio/ *.c, not link/trial/). Differences from what
 * the RADIO developer integrates: instead of rf_link_status() (not yet in the old objects) — a text block; guard — numbers
 * of btn[8] instead of rf_ui_link_guard(); exit — radio_stop_all() + rf_stop() instead of rf_ui_exit_remote(). */
/* RADIO — FM receiver on the RADIO FPGA design (fnirsi-fm, R4; skeleton R1-Zh) for the mcpscope loader.
 * Basis of the loop, battery and exit — mcpscope/tools/c1/app/apps/c1test/main.c (worked on the device). Main loop:
 *   wdog_feed → batt_poll/batt_guard (safety rule 20) → rf_step (RADIO design: identification, clocks, channels, scan, IQ frames → FM DSP,
 *   audio into the DAC queue; ≤ ≈ 2 ms) → touch → screen fields (every 200 ms) → empty battery → one drawing portion →
 *   core_idle (WFI until the 1 ms tick). No waiting in the loop; exceptions — the exit paths (radio_stop_all ≤ ≈ 0.25 s, feeds
 *   the watchdog) and 2 s of the message before auto power-off (as c1test).
 * Rules: RF-2 antenna on CH2, two channels; RF-3/RF-9 sound off at start and after a scan/selection, it is turned on
 * only by the UNMUTE button, volume starting low; RF-5 no disk writes (neither SDC0 nor FatFs in the build); RF-11 fs ≤ 950;
 * Ch-R5 CLK1 = 192 kHz once before the stream; all exit paths — audio ramp-down and the generator output off. */
#include "hw.h"
#include "radio.h"
#include "dsp.h"
#include "link.h"

#define LOW_HOLD_MS   60000u            /* as c1test main.c:20-22 */
#define LOW_MIN_N     30u
#define LOW_GRACE_MS  120000u

static char lk_txt[96];

void app_main(void)
{
	u32 t_lk = 0;
	struct touch_pt t = { 0, 0, 0, 0 };
	u32 t0 = time_ms(), t_bc = t0, low_seq = 0, low_n = 0, low_t0 = 0, low_shown = 0, dsp_sum = 0;
	int dsp_ok;

	dsp_fpu_enable();                            /* dsp.h rule 1: before any dsp/ and fm/ function */
	dsp_ok = dsp_selftest(&dsp_sum);
	rf_ui_init();                                /* LIST page (start-up — list and scan) */
	rf_init();                                   /* sound off (RF-9), design identification — at the first step */
	link_init();                                 /* R4-zh: state only; SPI0 — at the first link_poll */
	link_set_status(lk_txt, sizeof lk_txt);
	if (!dsp_ok)
		rf_ui_msg("DSP selftest FAILED (NEON): receiver may be wrong", RGB565(255, 64, 64));
	bc(0x200);
	for (;;) {
		u32 now;

		wdog_feed();
		batt_poll();
		batt_guard();                            /* radio_batt.c: ≤ 1/10 for 30 s → radio_stop_all (safety rule 20) */
		now = time_ms();
		if (dsp_ok)
			rf_step(now);
		link_poll(2000);                         /* R4-zh: ≤ max(2 ms, one step ≈ 2.4 ms) */
		if (touch_poll(&t))
			rf_ui_touch(&t);
		link_guard(0, 903, 524, 112, 64);        /* btn[8] (UNMUTE/MUTE); in RADIO — rf_ui_link_guard() */
		if (!t.down) {                           /* touches from the PC — only when no finger is on the panel */
			int x, y, ev;
			while (link_take_touch(&x, &y, &ev)) {
				struct touch_pt v = { (u16)x, (u16)y, (u8)(ev & LINK_EV_DOWN), 1 };
				rf_ui_touch(&v);
			}
		}
		if (link_take_reboot()) {                /* in RADIO — rf_ui_exit_remote() (= do_exit of the EXIT button) */
			radio_stop_all();
			rf_stop("EXIT asked by the PC");
		}
		if (time_ms() - t_lk >= 200) {
			t_lk = time_ms();
			ksnprintf(lk_txt, sizeof lk_txt, "uptime_ms=%u\nbatt=%u\n", t_lk, batt_level());
		}
		now = time_ms();
		/* empty battery — as c1test main.c:251-282 (bare rules): level 0 in every 60 s average, not in the first 2 min */
		if (batt_seq() != low_seq) {
			low_seq = batt_seq();
			if (batt_mv() && batt_level_guard() == 0) {
				if (!low_n)
					low_t0 = now;
				low_n++;
			} else
				low_n = 0;
		}
		if (low_n && now - low_shown >= 1000) {
			u32 held = now - low_t0, left_hold = held < LOW_HOLD_MS ? LOW_HOLD_MS - held : 0;
			u32 up = now - t0, left_grace = up < LOW_GRACE_MS ? LOW_GRACE_MS - up : 0;
			u32 left = left_hold > left_grace ? left_hold : left_grace;
			char b[64];
			low_shown = now;
			ksnprintf(b, sizeof b, "BATTERY EMPTY %u mV: power off in %u s - charge!", batt_mv(), (left + 999) / 1000);
			rf_ui_msg(b, RGB565(255, 64, 64));
			if (!left && low_n >= LOW_MIN_N) {
				radio_stop_all();                /* sound: ramp-down, output off; stream stop */
				fb_fill(0, 0, fb_info()->width, fb_info()->height, RGB565(8, 8, 8));
				fb_text(330, 280, "Battery empty: power off", RGB565(235, 235, 235), RGB565(8, 8, 8));
				delay_us(2000000);               /* as c1test: the last message is visible for 2 s, then power-off */
				wdog_feed();
				power_off();
			}
		}
		if (now - t_bc >= 1000) {
			t_bc = now;
			bc(0x10000u | ((now / 1000) & 0xffffu));
		}
		rf_ui_tick(now);
		rf_ui_draw();                            /* one portion: ≤ 5 000 points / 100 µs (ui_sched) */
		core_idle();                             /* WFI until the next 1 ms tick (core/idle.c) */
	}
}
