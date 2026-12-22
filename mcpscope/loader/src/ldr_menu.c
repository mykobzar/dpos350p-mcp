/* Menu tick - gates for actions that need the NOR and for ESP module polls (mcpscope loader, return 1 L4-S, L4 review S-3, M-1;
 * new file). Previously - conditions directly in loader.c run_menu (L2-S rework 1, L4-A R-A8, integration L4-S R-S2), on the PC they were not
 * executed (the models repeated the order in their own words). Now run_menu calls these functions, and the same unit is built into the
 * PC model host/menu_host.c (the real ldr_wifi.c, ldr_esp.c, ldr_key.c, ldr_apps.c against a model of the ESP module and the TCP channel;
 * tests/test_rev_l4r1.py). Rules (per the loader spec - S-7; shared reply buffer; L2-S N-1):
 *  - a NOR action (REBOOT, "Standard", launch from the PC, "retry" 3.1a, menu item) - only when the USB reply has gone, the reply to the PC over
 *    Wi-Fi is accepted by the ESP module (otherwise it would be lost on reboot or on switching to an app) and the ESP module reply window is closed;
 *  - while such an action waits, the Wi-Fi channel takes nothing new (hold), there are no ESP module polls (frame 10 op 0 and 8 - L2, DSF1, lockout 0x6C):
 *    each unanswered poll would hold the NOR for another 3025 ms;
 *  - the wait is bounded: a Wi-Fi reply that the ESP module does not accept for 5 s is dropped (ldr_wifi.c WL_STALL_MS), the window closes
 *    no later than 3025 ms after the last transfer (ldr_esp_nor_free).
 * The including file provides menu_usb_busy() - the USB reply is still being sent (device - loader.c: out_frame; PC - USB channel model). */

enum { MA_NONE = 0, MA_STD = 1, MA_PEND = 2, MA_RETRY = 3, MA_GO = 4 };

/* Is an action needing the NOR waiting (go - item confirmed and waiting, sel - item selected, a second touch is possible). */
static int menu_nor_waiting(int go, int sel)
{
	return reboot_pending || al_std_request || al_pend.on || go >= 0 || sel >= 0 || ldr_key_retry_pending();
}

/* REBOOT from the PC (files_tick): the Wi-Fi reply is accepted by the ESP module and the window is closed (files_tick waits for the USB reply itself, L1). */
static int menu_files_ready(u32 now)
{
	return ldr_esp_nor_free(now) && !wl_tx_busy();
}

/* Second touch on an item: launch immediately (window closed, Wi-Fi reply accepted) or - the item waits (m_go) until menu_nor_action (N-1, R-A8). */
static int menu_tap_now(u32 now)
{
	return ldr_esp_nor_free(now) && !wl_tx_busy();
}

/* Which NOR action to execute now - one per tick, in the order of run_menu (L2-S, L4-A, L4-B). -> MA_*. */
static int menu_nor_action(u32 now, int go)
{
	if (menu_usb_busy() || wl_tx_busy() || !ldr_esp_nor_free(now))
		return MA_NONE;
	if (al_std_request)
		return MA_STD;
	if (al_pend.on)
		return MA_PEND;
	if (ldr_key_retry_pending())
		return MA_RETRY;
	if (go >= 0)
		return MA_GO;
	return MA_NONE;
}

/* ESP module polls in the menu: L2 (and DSF1 - return 1, S-2), then the 0x6C lockout (L3) - only when nothing is waiting; each one
 * waits for a closed window itself. -> 1 - the lockout was just cleared (rebuild the menu). */
static int menu_polls(u32 now, int go, int sel)
{
	if (menu_nor_waiting(go, sel))
		return 0;
	ldr_esp_poll(now);
	return apps_lock_poll(now);
}

/* Empty battery (per the loader spec; r7j launcher.c:263-293; L4 review M-1, No. 123). -> LBD_*:
 *  LBD_WAIT - nothing (not empty long enough, first 2 min, charging, PC link present, question on screen, previous failure
 *             < 60 s ago); LBD_KEY - the ESP module key is held ("key held" record, any source): do nothing - power is held by
 *             the key, the button does not work, power-off in the FPGA is useless; only a line on the screen; LBD_OFF - power off. */
enum { LBD_WAIT = 0, LBD_OFF = 1, LBD_KEY = 2 };
#define LBD_HOLD_MS  60000u
#define LBD_MIN_N    30u
#define LBD_GRACE_MS 120000u
#define LBD_LINK_MS  30000u
#define LBD_RETRY_MS 60000u
static int lb_decide(u32 now, u32 zero_n, u32 t_zero, u32 t_start, u32 charging, u32 usb, u32 pc_seen, u32 pc_last,
                     u32 q_busy, u32 key_held, u32 off_failed, u32 off_fail_t)
{
	if (zero_n < LBD_MIN_N || now - t_zero < LBD_HOLD_MS || (int32_t)(now - t_start) < (int32_t)LBD_GRACE_MS || charging)
		return LBD_WAIT;
	if (usb || (pc_seen && now - pc_last < LBD_LINK_MS) || q_busy)
		return LBD_WAIT;
	if (key_held)
		return LBD_KEY;
	if (off_failed && now - off_fail_t < LBD_RETRY_MS)
		return LBD_WAIT;
	return LBD_OFF;
}

/* 2.5.0: scrolling the menu list with a finger. One call per menu tick with that tick's touch state
 * (loader.c run_menu: event 1 press / 2 release, finger down, press y, current y, release y). A vertical move of the finger from
 * the press point by more than MT_DRAG_MIN dots makes the touch a drag: the list follows the finger by one item per MT_STEP dots
 * (finger up — later items), top kept within 0..n − rows; a drag is never a tap (no selection, no start, no arrow). A smaller move
 * is an ordinary tap, as before. -> MT_TAP on the release of a tap (the caller hit-tests the press point), otherwise MT_NONE;
 * *top — the new first visible item. */
enum { MT_NONE = 0, MT_TAP = 1 };
#define MT_DRAG_MIN 20
#define MT_STEP     88                     /* = M_H, one menu item (loader.c checks the equality; 2.6.0: rows of 88 dots, was 96) */
struct mtouch {
	u32 armed, drag;
	int y0, top0;
};

static void menu_touch_drop(struct mtouch *t)
{
	t->armed = 0;
	t->drag = 0;
}

static int menu_touch(struct mtouch *t, u32 ev, u32 down, int py, int cy, int ry, u32 *top, u32 n, u32 rows)
{
	int r = MT_NONE, dy;

	if (ev == 1) {
		t->armed = 1;
		t->drag = 0;
		t->y0 = py;
		t->top0 = (int)*top;
	}
	if (!t->armed)
		return MT_NONE;
	dy = (ev == 2 ? ry : cy) - t->y0;
	if (down || ev == 2) {
		if (dy > MT_DRAG_MIN || dy < -MT_DRAG_MIN)
			t->drag = 1;
		if (t->drag && down) {
			int max = n > rows ? (int)(n - rows) : 0, nt = t->top0 - dy / MT_STEP;
			*top = (u32)(nt < 0 ? 0 : nt > max ? max : nt);
		}
	}
	if (ev == 2) {
		if (!t->drag)
			r = MT_TAP;
		menu_touch_drop(t);
	}
	return r;
}
