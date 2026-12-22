/* mcpscope test app, stage S1. An app folder for the loader
 * mcpscope 2.3.2, built from the fw/core core (copy — mcpscope/tools/c1/app/core) for the new S1 exchange.
 * The screen and loop are based on fw/apps/bare/main.c (worked on the device, r8). Differences:
 *   - does not load or require an FPGA design (APP.INF without design.*): works with the one in the chip (at stage S1 — the stock one);
 *     writes FPGA registers only to an admitted family FPGA design (fpga_cmds.c, fpga_bus.c);
 *   - no oscilloscope modes of the former core (channels, rate, frames, record, stream, generator): command set — c1_cmds.c;
 *   - USB is turned on only by the USB_MODE command or by the on-screen button; there is no USB self-probe by the charge flag (bare
 *     usb_auto) — a finding of S1-B;
 *   - charge flag — read 0x0002 with a two-byte address (the stock FPGA design takes the last byte — check of finding No. 18);
 *   - "Loader" — CPU restart by the watchdog: stock firmware → initial stage → loader menu;
 *     F1 (Ch-009 §4, No. 133): only if the stock FPGA design is recognised in the chip (c1_stock_now, reading 0x0001 at the moment of the tap).
 *     With a family FPGA design (and any non-stock one) a restart hangs the stock firmware, the only way out is the button;
 *     so "Loader" then refuses with the message "power off", and the app itself does not restore the stock FPGA design (F3, R-41);
 *   - F1 step (5): "0x01 test" (two taps) — 0x01 → 0x0003 to the family FPGA design, after 1 s a check that the device and the FPGA design are
 *     in place ("other values have no effect"); "Power off" (two taps) — to the family FPGA design first 0xA5, after 0.3 s
 *     (if it did not go dark) — a message and the stock form (power.c). Only from the screen: 0x0003 is not written from the PC (safety rule item 12).
 * Writes nothing to disk (the MCP oscilloscope app has no file system code). */
#ifndef C1_AUTO_OFF
#define C1_AUTO_OFF 1           /* power-off on an empty battery — bare's rules (hw_state.md §6a) */
#endif
#define LOW_HOLD_MS   60000u
#define LOW_MIN_N     30u
#define LOW_GRACE_MS  120000u
#include "hw.h"
#include "usb_link.h"
#include "events.h"
#include "fpga_cmds.h"
#include "fpga_bus.h"
#include "usb_musb.h"
#include "batt_calc.h"
#include "bootinfo.h"
#include "c1_cmds.h"
#include "series.h"
#include "stream.h"
#include "rxcal.h"
#include "cal.h"
#include "lanecal.h"

#define BTN_Y 470
#define BTN_H 120
struct btn { u16 x, w; const char *label; };
#define N_BTN 4
static struct btn btns[N_BTN] = {
	{ 10, 238, "Loader" },
	{ 263, 238, "USB on" },
	{ 516, 238, "0x01 test" },
	{ 769, 243, "Power off" },
};
enum { B_LOADER, B_USB, B_P01, B_POWER, B_NONE = -1 };

static const u16 C_BG = RGB565(10, 10, 12), C_TXT = RGB565(235, 235, 235);
static const u16 C_BTN = RGB565(40, 44, 52), C_BTN_ON = RGB565(30, 90, 40), C_BTN_WARN = RGB565(150, 40, 30);
static const u16 C_TITLE = RGB565(20, 60, 110);

static int usb_on, usb_btn_shown = -1, power_armed, p01_armed;
static u32 power_arm_t, p01_arm_t;
static int chg = -1;                    /* charge flag 0x0002 bit 0: −1 — not read / bus busy */
static u8 chg_raw;
static u32 chg_reads, chg_t;

static void draw_btn(int i, int pressed)
{
	struct btn *b = &btns[i];
	u16 c = C_BTN;
	const char *l = b->label;

	if (i == B_USB && usb_on)
		c = C_BTN_ON;
	if ((i == B_POWER && power_armed) || (i == B_P01 && p01_armed))
		c = C_BTN_WARN;
	if (pressed)
		c = RGB565(90, 90, 100);
	fb_fill(b->x, BTN_Y, b->w, BTN_H, c);
	if (i == B_USB) {
		l = usb_on ? "USB off" : "USB on";
		usb_btn_shown = usb_on;
	}
	if (i == B_POWER && power_armed)
		l = "Tap again: OFF";
	if (i == B_P01 && p01_armed)
		l = "Tap again: 0x01";
	fb_text(b->x + (b->w - strlen(l) * CON_CW) / 2, BTN_Y + (BTN_H - CON_CH) / 2, l, RGB565(255, 255, 255), c);
}

static int hit(u32 x, u32 y)
{
	if (y < BTN_Y || y >= BTN_Y + BTN_H)
		return B_NONE;
	for (int i = 0; i < N_BTN; i++)
		if (x >= btns[i].x && x < btns[i].x + btns[i].w)
			return i;
	return B_NONE;
}

static void status(const char *s) { con_line(13, s); }

static void usb_btn_sync(void)
{
	if (usb_btn_shown != usb_on)
		draw_btn(B_USB, 0);
}

static void usb_app_off(const char *why)
{
	stream_usb_gone();                          /* P-9 B1b: the series stream ends, USB jobs are removed before the controller is turned off */
	usb_deinit();
	usb_link_reset();
	usb_on = 0;
	if (why)
		status(why);
	usb_btn_sync();
}

/* USB_MODE 0x0513 (esp_link.c) and the screen button. → 1 on, 0 off, < 0 error. */
extern u32 app_usb_flags;
int app_usb_set(int on)
{
	if (on && !usb_on) {
		int r = usb_init(app_usb_flags);
		usb_on = r == 0;
		con_printf(13, usb_on ? "USB started" : "USB start failed (%d)", r);
		usb_btn_sync();
		return usb_on ? 1 : r;
	}
	if (!on && usb_on)
		usb_app_off("USB off");
	return usb_on;
}

static void action(int b)
{
	switch (b) {
	case B_LOADER:
		if (!c1_stock_now()) {                  /* Ch-009 §4, No. 133 */
			con_color(13, RGB565(255, 255, 255), C_BTN_WARN);
			status("Loader refused: not the stock FPGA design - a restart would hang (#133). Use Power off");
			break;
		}
		fb_fill(0, 0, fb_info()->width, fb_info()->height, C_BG);
		fb_text(330, 280, "Restarting to the loader...", C_TXT, C_BG);
		sys_reset();
	case B_P01:
		if (!p01_armed) {
			p01_armed = 1;
			p01_arm_t = time_ms();
			status("0x01 test armed: tap again within 3 s (writes 0x01 to 0x0003 of a family design)");
		} else {
			const char *why;
			int k;
			p01_armed = 0;
			status("0x01 -> 0x0003 ... waiting 1 s");
			k = c1_power_probe01(&why);
			con_color(13, RGB565(255, 255, 255), k == 1 ? C_BTN_ON : C_BTN_WARN);
			if (k == 1)
				status("0x01 test: 0x01 written to 0x0003, device and design still on - OK (S1 Pit-5)");
			else if (k == 2)
				status("0x01 test: design does NOT answer after 0x01 -> 0x0003");
			else
				status(why);
		}
		break;
	case B_USB:
		app_usb_set(!usb_on);
		break;
	case B_POWER:
		if (!power_armed) {
			power_armed = 1;
			power_arm_t = time_ms();
			status("Power off armed: tap again within 3 s");
		} else {
			fb_fill(0, 0, fb_info()->width, fb_info()->height, C_BG);
			fb_text(400, 280, "Power off...", C_TXT, C_BG);
			power_off();
		}
		break;
	}
	draw_btn(B_USB, 0);
	draw_btn(B_P01, 0);
	draw_btn(B_POWER, 0);
}

/* Charge flag every 2 s when the bus is free: read 0x0002 (1 byte) — admission lets it through for any FPGA design (fpga_bus.c). */
static void charge_poll(u32 now)
{
	u8 v;

	if (now - chg_t < 2000u)
		return;
	chg_t = now;
	if (fpga_bus_is_csi() || bstream_running()) {
		chg = -1;
		return;
	}
	if (fpga_r16(0x0002, &v, 1)) {
		chg = -1;
		return;
	}
	chg_raw = v;
	chg = v & 1;
	chg_reads++;
}

void app_main(void)
{
	const struct fb_info *fb = fb_info();
	struct touch_pt t = { 0, 0, 0, 0 };
	u32 t0 = time_ms(), t_draw = 0, t_rate = t0, loops = 0, rate = 0, reads = 0;
	u32 low_seq = 0, low_n = 0, low_t0 = 0, low_shown = 0, t_low = t0;
	int prev_down = 0, press = B_NONE;
	u8 id[FPGA_ID_LEN];
	int idr;

	con_color(0, RGB565(255, 255, 255), C_TITLE);
	con_printf(0, "%s %s  (%s)  FPGA design from APP.INF or as found", C1_APP_NAME, C1_APP_VERSION, CORE_VERSION);
	con_printf(5, "timer %s  CNTFRQ %u  watchdog %u s", time_source(), timer_cntfrq, WDOG_DEFAULT_S);
	con_printf(6, "fb %08x %ux%u stride %u", fb->addr, fb->width, fb->height, fb->stride);
	c1_cal_boot_load();                              /* calibration file from the loader → cal.c (GET_CAL, DESIGN_*, GET_STATUS 56) */
	con_printf(12, "%s | cal %d", bootinfo_text(), cal_state());
	idr = fpga_bus_ok() ? fpga_id_read(id) : -1;     /* read only 0x0001 (and 0x006C for "our" ID) */
	con_printf(9, "port E: %s  FPGA id %02x %02x %02x %02x %02x %02x %02x %02x  %s", fpga_bus_ok() ? "P-E5 ok" : "P-E5 STOPPED",
		   id[0], id[1], id[2], id[3], id[4], id[5], id[6], id[7],
		   idr == FID_STOCK ? "stock design" : idr == FID_FAMILY ? "family design (not admitted)" :
		   idr == FID_OTHER ? "other design" : idr < 0 ? "-" : "no ID");
	con_line(11, idr == FID_STOCK ? "Loader: restart to the mcpscope loader | 0x01 test, Power off: two taps"
	                              : "NOT the stock design: leave ONLY by Power off or the button (Loader refused, #133)");
	for (int i = 0; i < N_BTN; i++)
		draw_btn(i, 0);

	bc(0x200);
	for (;;) {
		u32 now;

		wdog_feed();
		batt_poll();
		batt_guard();
		esp_poll();
		rxcal_poll();                           /* F1.4-E: one step of the receive delay calibration, if running */
		lanecal_poll();                         /* F2-T: one step of the lane zero and gain calibration, if running */
		series_poll();                          /* P-9 B1a: series frame accounting, its end, events */
		if (usb_on) {
			usb_poll();
			usb_link_poll();
		}
		charge_poll(time_ms());
		ev_poll(time_ms());
		if (touch_poll(&t)) {
			reads++;
			if (t.down && !prev_down) {
				press = hit(t.x, t.y);
				if (press != B_NONE)
					draw_btn(press, 1);
			} else if (!t.down && prev_down && press != B_NONE) {
				int b = hit(t.x, t.y) == press ? press : B_NONE;
				draw_btn(press, 0);
				press = B_NONE;
				if (b != B_NONE)
					action(b);
			} else if (t.down && press != B_NONE && hit(t.x, t.y) != press) {
				draw_btn(press, 0);
				press = B_NONE;
			}
			prev_down = t.down;
		}
		now = time_ms();
		if (power_armed && now - power_arm_t > 3000) {
			power_armed = 0;
			draw_btn(B_POWER, 0);
			status("");
		}
		if (p01_armed && now - p01_arm_t > 3000) {
			p01_armed = 0;
			draw_btn(B_P01, 0);
			status("");
		}
		usb_btn_sync();
		loops++;
		if (now - t_rate >= 1000) {
			rate = loops;
			loops = 0;
			t_rate = now;
		}
		/* empty battery — bare's rules (fw/apps/bare/main.c:397-435): level 0 in every 60 s average, not in the first 2 min */
		if (batt_seq() != low_seq) {
			low_seq = batt_seq();
			if (batt_mv() && batt_level_guard() == 0) {
				if (!low_n)
					low_t0 = now;
				low_n++;
			} else if (low_n) {
				low_n = 0;
				con_color(13, C_TXT, C_BG);
				status("Battery recovered");
			}
		}
		if (low_n && now - low_shown >= 1000) {
			u32 held = now - low_t0, left_hold = held < LOW_HOLD_MS ? LOW_HOLD_MS - held : 0;
			u32 up = now - t0, left_grace = up < LOW_GRACE_MS ? LOW_GRACE_MS - up : 0;
			u32 left = left_hold > left_grace ? left_hold : left_grace;
			low_shown = now;
			con_color(13, RGB565(255, 255, 255), C_BTN_WARN);
			con_printf(13, C1_AUTO_OFF ? "BATTERY EMPTY %u mV: power off in %u s - charge!" : "BATTERY EMPTY %u mV",
				   batt_mv(), (left + 999) / 1000);
			if (C1_AUTO_OFF && !left && low_n >= LOW_MIN_N) {
				fb_fill(0, 0, fb_info()->width, fb_info()->height, C_BG);
				fb_text(330, 280, "Battery empty: power off", C_TXT, C_BG);
				delay_us(2000000);
				wdog_feed();
				power_off();
			}
		}
		if (now - t_low >= 1000) {
			t_low = now;
			bc(0x10000u | ((now / 1000) & 0xffffu));
		}
		if (now - t_draw >= 200) {
			u32 up = now - t0;
			char fl[CON_COLS + 1];

			t_draw = now;
			con_printf(2, "uptime %u:%02u:%02u.%u   loops %u/s", up / 3600000, up / 60000 % 60, up / 1000 % 60, up / 100 % 10, rate);
			batt_set_flags((chg == 1 ? BE_F_CHARGING : 0) | (usb_on && usb_ready() ? BE_F_PC : 0));
			if (batt_mv())
				con_printf(3, "battery %u/10 %u%%  %u mV  charge flag %s (0x0002 = %02x, %u reads)          ", batt_level(),
					   batt_pct(), batt_mv(), chg == 1 ? "1" : chg == 0 ? "0" : "?", chg_raw, chg_reads);
			else
				con_printf(3, "battery: measuring...  raw %u", batt_raw());
			con_printf(4, "touch x %4u y %3u %s  reads %u  i2c err %u", t.x, t.y, t.down ? "DOWN" : "up  ", reads,
				   touch_errors());
			con_printf(7, "usb %s (left on by the loader: %s)", usb_on ? (usb_ready() ? "ON, host" : "ON") : "off",
				   core_usb_was_on ? "yes, stopped" : "no");
			con_printf(8, "idle %u%%  wakes %u  unk irq %u", idle_percent(), idle_wakes(), irq_unknown);
			fpga_status_line(fl, sizeof fl);
			con_line(1, fl);
		}
		if (!usb_on && !esp_busy())
			core_idle();
	}
}
