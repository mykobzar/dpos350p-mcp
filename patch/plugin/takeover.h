/* Framework for launcher apps that take over the instrument (dpos350p/docs/23_launcher_plan.md L5, flag 1 in the v2 header).
 * Such an app never returns from init(): the firmware's main loop (touch_poll, ui_dispatch, ui_render_and_present) no longer
 * runs, so once per frame the app calls to_frame() and to_present() instead, which do what that loop did and the app needs:
 *   - touch: the firmware's touch_poll; the event is handed to the app and cleared, as ui_render_and_present does;
 *   - battery and auto power-off: the firmware's power_poll, as in every main-loop frame (low battery → its message and
 *     power off, like the instrument itself). A touch re-arms auto power-off, so a session is not cut off while in use;
 *   - time: g_tick_ms, 1 ms (timer 0: OSC24M / 24000);
 *   - screen: draw into the back buffer, to_present() copies it to the LCD (gfx_present);
 *   - several fingers at once: to_read_points() reads the GT911 itself (instead of to_frame's touch_poll);
 *   - exit: the "Exit" button in the top-right corner (drawn by to_present, released on it) reboots into the menu.
 * Watchdog: nothing to feed — BT0 does not enable it and the firmware arms WDOG0 only to reboot (FUN_40067488). */
#pragma once
#include "fw2.h"

#define to_touch_poll   ((void (*)(void))FW_TOUCH_POLL)
#define to_power_poll   ((void (*)(void))FW_POWER_POLL)
#define to_autooff_rearm ((void (*)(void))FW_AUTOOFF_REARM)
#define to_reboot       ((void (*)(void))FW_REBOOT)
#define to_target_back  ((void (*)(void))FW_GFX_TARGET_BACK)
#define to_set_color    ((void (*)(u32))FW_GFX_SET_COLOR)
#define to_fill_rect    ((void (*)(u32, u32, int, int))FW_GFX_FILL_RECT)
#define to_draw_text    ((void (*)(s16, u16, const char *))FW_GFX_TEXT)
#define to_text_width   ((int (*)(const char *))FW_GFX_TEXT_WIDTH)
#define to_gfx_present  ((void (*)(void))FW_GFX_PRESENT)

#define TO_EXIT_X 902                    /* the area apps leave alone: x 902..1021, y 0..55 */
#define TO_EXIT_Y 0
#define TO_EXIT_W 120
#define TO_EXIT_H 56
#define TO_FRAME_MS 16
#define TO_MAX_POINTS 5
#define TO_FN static __attribute__((unused))

#define to_gt911_read  ((void (*)(u32, void *, u32))FW_GT911_READ)
#define to_gt911_write ((void (*)(u32, const void *, u32))FW_GT911_WRITE)

struct to_input {
	u8 event;                            /* 0 none, 1 press, 2 release (this frame) */
	u8 down;                             /* finger on the screen now */
	u16 x, y;                            /* current point */
	u16 press_x, press_y;                /* where the finger went down */
};

TO_FN u32 to_ms(void) { return REG32(FW_TICK_MS); }

TO_FN int to_in_rect(u32 x, u32 y, u32 rx, u32 ry, u32 rw, u32 rh)
{
	return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

TO_FN void __attribute__((noreturn)) to_exit(void)
{
	to_target_back();
	to_set_color(0x000000);
	to_fill_rect(0, 0, FB_W, FB_H);
	to_set_color(0xffffff);
	to_draw_text(440, 290, "Restarting...");
	to_gfx_present();
	to_reboot();                         /* the watchdog resets the whole system ~0.5 s later */
	for (;;)
		;
}

/* Battery and auto power-off, once per frame; touched = there was touch input this frame. */
TO_FN void to_housekeeping(int touched)
{
	if (touched)
		to_autooff_rearm();
	to_power_poll();                     /* may not return: low battery or auto power-off switch the instrument off */
}

/* All fingers (GT911 reports up to 5; the firmware's touch_poll keeps only the first), for apps that need several at once
 * (DOOM: move and fire). Read at most every 16 ms like the firmware; in between, and while the controller has no new
 * data, the previous points are returned. Use either this or to_frame(), not both. */
struct to_point { u16 x, y; };

TO_FN u32 to_read_points(struct to_point *p)
{
	static struct to_point last[TO_MAX_POINTS];
	static u32 n_last, t_last;
	u8 st = 0, zero = 0, raw[8 * TO_MAX_POINTS];
	u32 i, n;

	if (to_ms() - t_last >= 16) {
		t_last = to_ms();
		to_gt911_read(GT911_STATUS, &st, 1);
		if (st & 0x80) {
			n = st & 0x0f;
			if (n > TO_MAX_POINTS)
				n = TO_MAX_POINTS;
			if (n)
				to_gt911_read(GT911_POINTS, raw, 8 * n);
			for (i = 0; i < n; i++) {
				last[i].x = (u16)(raw[8 * i + 1] | raw[8 * i + 2] << 8);
				last[i].y = (u16)(raw[8 * i + 3] | raw[8 * i + 4] << 8);
				if (last[i].x > FB_W - 1)
					last[i].x = FB_W - 1;
				if (last[i].y > FB_H - 1)
					last[i].y = FB_H - 1;
			}
			n_last = n;
		}
		to_gt911_write(GT911_STATUS, &zero, 1);
	}
	for (i = 0; i < n_last; i++)
		p[i] = last[i];
	return n_last;
}

/* Start of a frame: touch, battery, auto power-off, the Exit button. */
TO_FN void to_frame(struct to_input *in)
{
	to_touch_poll();
	in->event = REG8(FW_TOUCH_EVENT);
	in->down = REG8(FW_TOUCH_DOWN);
	in->x = REG16(FW_TOUCH_CUR_X);
	in->y = REG16(FW_TOUCH_CUR_X + 2);
	in->press_x = REG16(FW_TOUCH_PRESS_X);
	in->press_y = REG16(FW_TOUCH_PRESS_X + 2);
	REG8(FW_TOUCH_EVENT) = 0;
	REG8(FW_TOUCH_PENDING) = 0;          /* else touch_poll stops reading the panel */
	to_housekeeping(in->event != 0);
	if (in->event == 2 && to_in_rect(in->press_x, in->press_y, TO_EXIT_X, TO_EXIT_Y, TO_EXIT_W, TO_EXIT_H) &&
	    to_in_rect(REG16(FW_TOUCH_REL_X), REG16(FW_TOUCH_REL_X + 2), TO_EXIT_X, TO_EXIT_Y, TO_EXIT_W, TO_EXIT_H))
		to_exit();
}

TO_FN void to_draw_exit(void)
{
	to_target_back();
	to_set_color(0x802020);
	to_fill_rect(TO_EXIT_X, TO_EXIT_Y, TO_EXIT_W, TO_EXIT_H);
	to_set_color(0xffffff);
	to_draw_text(TO_EXIT_X + (TO_EXIT_W - to_text_width("Exit")) / 2, TO_EXIT_Y + TO_EXIT_H / 2 - 10, "Exit");
}

/* End of a frame: the Exit button over the app's picture, back buffer to the LCD, then wait out the rest of
 * TO_FRAME_MS counted from frame_start (bounded in case the tick stops). */
TO_FN void to_present(u32 frame_start)
{
	u32 spin;

	to_draw_exit();
	to_gfx_present();
	for (spin = 0; to_ms() - frame_start < TO_FRAME_MS && spin < 2000000u; spin++)
		;
}
