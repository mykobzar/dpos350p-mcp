/* RADIO — FM receiver on the RADIO FPGA design (fnirsi-fm, R4; skeleton R1-Zh) for the mcpscope loader.
 * Basis of the loop, battery and exit — mcpscope/tools/c1/app/apps/c1test/main.c (worked on the device). Main loop:
 *   wdog_feed → batt_poll/batt_guard (safety rule 20) → rf_step (RADIO design: identification, clocks, channels, scan, IQ frames → FM DSP,
 *   audio into the DAC queue; ≤ ≈ 2 ms) → touch → screen fields (every 200 ms) → empty battery → one drawing portion →
 *   core_idle (WFI until the 1 ms tick). No waits in the loop; the exceptions are the exit paths (radio_stop_all ≤ ≈ 0.25 s, feeds
 *   the watchdog) and the 2 s message before auto power-off (as in c1test).
 * Rules: RF-2 antenna CH2, two channels; RF-3/RF-9 audio off at start and after a scan/selection, it is turned on
 * only by the UNMUTE button, volume starts low; RF-5 no disk writes (neither SDC0 nor FatFs in the build); RF-11 fs ≤ 950;
 * Ch-R5 CLK1 = 192 kHz once before the stream; every exit path — audio ramp-down and generator output off. */
#include "hw.h"
#include "radio.h"
#include "dsp.h"
#include "link.h"

#define LOW_HOLD_MS   60000u            /* as c1test main.c:20-22 */
#define LOW_MIN_N     30u
#define LOW_GRACE_MS  120000u

static struct rf_link_status lk_blk;

void app_main(void)
{
	struct touch_pt t = { 0, 0, 0, 0 };
	u32 t0 = time_ms(), t_bc = t0, t_lk = 0, low_seq = 0, low_n = 0, low_t0 = 0, low_shown = 0, dsp_sum = 0;
	int dsp_ok;

	dsp_fpu_enable();                            /* dsp.h rule 1: before any function of dsp/ and fm/ */
	dsp_ok = dsp_selftest(&dsp_sum);
	rf_ui_init();                                /* LIST page (start: list and scan) */
	rf_init();                                   /* audio off (RF-9), design identification — at the first step */
	link_init();                                 /* link to the PC (RF-12, link/): state; SPI0 — at the first link_poll */
	link_set_status(&lk_blk, sizeof lk_blk);     /* the pointer does not change; the block is updated every 200 ms */
	if (!dsp_ok)
		rf_ui_msg("DSP selftest FAILED (NEON): receiver may be wrong", RGB565(255, 64, 64));
	bc(0x200);
	for (;;) {
		u32 now;

		wdog_feed();
		batt_poll();
		batt_guard();                            /* radio_batt.c: ≤ 1/10 for 30 s → radio_stop_all (rule 20) */
		now = time_ms();
		if (dsp_ok)
			rf_step(now);
		link_poll(2000);                         /* RF-12: ≤ max(2 ms, one step ≈ 2.4 ms); without a client — every 250 ms ≈ 0.5 ms */
		if (touch_poll(&t))
			rf_ui_touch(&t, 0);                  /* device panel */
		rf_ui_link_guard();                      /* UNMUTE guard on the CURRENT audio state — right before the output */
		if (!t.down) {                           /* finger on the panel — touches from the PC wait in the queue */
			int x, y, ev;
			while (link_take_touch(&x, &y, &ev)) {
				struct touch_pt v = { (u16)x, (u16)y, (u8)(ev & LINK_EV_DOWN), 1 };
				rf_ui_touch(&v, 1);              /* from the PC: its own touch state machine; audio cannot be turned on from the PC (review R4 N-1) */
			}
		}
		if (link_take_reboot())
			rf_ui_exit_remote();                 /* = do_exit() of the EXIT button: audio ramp-down/off, stream stop */
		if (now - t_lk >= 200) {                 /* state block; read only inside link_poll — the same thread */
			t_lk = now;
			rf_link_status(&lk_blk);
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
				radio_stop_all();                /* audio: ramp-down, output off; stream stop */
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
		rf_ui_draw();                            /* one portion: ≤ 5 000 pixels / 100 us (ui_sched) */
		core_idle();                             /* WFI until the next 1 ms tick (core/idle.c) */
	}
}
