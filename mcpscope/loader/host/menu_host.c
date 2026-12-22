/* Return 1 of L4-S (L4 review S-3, S-2, M-1, M-3, M-4): the loader menu tick on the REAL gates of src/ldr_menu.c — the same functions
 * that loader.c run_menu calls (menu_nor_waiting, menu_files_ready, menu_nor_action, menu_polls, lb_decide). Included at the end of
 * host/l3a/files.c with -DLDR_MENU_HOST (build host/menumodel.py): by this point the real src/ldr_apps.c (launch,
 * apps_lock_poll), ldr_key.c, ldr_esp.c (polling, DSF1, window S-7), ldr_wifi.c (Wi-Fi channel; host/wifi_host.c), both parsers
 * (host/proto2_host.c), the ESP module model host/esp_mod.c with the TCP bridge are already present. Here — only what the rest of
 * run_menu does on the device: REBOOT (a mark), "Standard" (a mark), launch (the real apps_run_pending / apps_launch with frames 7/8 substituted by
 * host/l3a), a menu item (a mark); counters for tests. There is no loader logic here. */
static int menu_usb_busy(void) { return hu_busy(); }    /* USB channel model (proto2_host.c) — like out_frame */
#include "ldr_menu.c"

static struct {
	int go, sel;
	u32 std, pend, retry, gos, reboots;
	u32 t_std, t_retry, t_go;
	u32 tx_open;                           /* frames to the ESP module in a tick started with the window open (S-3: must be 0) */
	u32 lock_s_open;                       /* block frames 8 (substitute's "S" journal) in a tick with the window open */
	u32 polls_waiting;                     /* frames to the ESP module (not Wi-Fi) in a tick while a NOR action waits */
} mh = { -1, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };

static u32 mh_count_s(void) { return l3_status_n; }   /* frames 8 op 0 of the host/l3a substitute (block 0x6C, load) */

/* One menu tick, loader.c run_menu order (in terms of channels, NOR actions, polls and questions). → question confirmation. */
int mh_tick(u32 now, u32 down, u32 x, u32 y)
{
	u32 tx0, s0, open0, wait0, xchg0;
	int c;

	l1_crc();
	if ((int32_t)(now - l0_tick) > 0)
		l0_tick = now;
	ep_sync();
	now = l0_tick;
	open0 = !ldr_esp_nor_free(now);
	wait0 = (u32)menu_nor_waiting(mh.go, mh.sel);
	tx0 = ep.tx_frames;
	s0 = mh_count_s();
	hu_service();
	ldr_wifi_service(now, menu_nor_waiting(mh.go, mh.sel));
	xchg0 = wl.n_xchg + wl.n_data;
	if (menu_files_ready(now) && reboot_pending) {
		ep_c7(30);
		mh.reboots++;
		reboot_pending = 0;                    /* the device would have rebooted: the test restarts the loader (mh_restart) */
	}
	if (mh.go >= 0 && (ldr_q_busy() || ldr_mode != LDR_MENU))
		mh.go = -1;
	switch (menu_nor_action(now, mh.go)) {
	case MA_STD:
		ep_c7(31);
		al_std_request = 0;
		mh.std++;
		mh.t_std = now;
		break;
	case MA_PEND:
		ep_c7(32);
		mh.pend++;
		apps_run_pending();
		break;
	case MA_RETRY: {
		char kd[KH_DIR_MAX], kk[KH_KIND_MAX];
		u32 kdl, kkl;
		ep_c7(33);
		mh.retry++;
		mh.t_retry = now;
		if (ldr_key_take_retry(kd, &kdl, kk, &kkl))
			apps_launch(kd, kdl, kk, kkl, LBI_REASON_SCREEN);
		break;
	}
	case MA_GO:
		ep_c7(34);
		mh.go = -1;
		mh.gos++;
		mh.t_go = now;
		break;
	}
	{
		u32 t1 = ep.tx_frames, s1 = mh_count_s(), w1 = (u32)menu_nor_waiting(mh.go, mh.sel);
		menu_polls(now, mh.go, mh.sel);
		if (w1 && (ep.tx_frames != t1 || mh_count_s() != s1))
			mh.polls_waiting++;
		(void)xchg0;
		(void)wait0;
	}
	c = ldr_q_tick(now, down, x, y);
	if (open0 && ep.tx_frames != tx0 && !keyq_busy())
		mh.tx_open++;
	if (open0 && mh_count_s() != s0)
		mh.lock_s_open++;
	return c;
}

void mh_restart(void)                      /* loader started anew: memory — fresh, entry into the menu (run_menu) */
{
	wh_restart();
	l3a_reset();
	memset(&mh, 0, sizeof mh);
	mh.go = mh.sel = -1;
	ldr_esp_menu_enter();
}
void mh_set_go_sel(int go, int sel) { mh.go = go; mh.sel = sel; }
void mh_std_request(void) { al_std_request = 1; }
void mh_retry_arm(const char *dir)         /* "retry" confirmed on the key-after-failed-boot question (the record — as after a refusal by touch) */
{
	ldr_key_held_set(KO_MENU, dir, (u32)strlen(dir), "", 0, "", "test: load failed", 1, l0_tick);
	kh.q = KQ_RETRY;
}
void mh_lock_pending(u32 v) { al_lock_pending = v; al_lock_t = 0; }
void mh_window_open(void) { es.open = 1; es.last_tx = l0_tick; }   /* like an unanswered exchange right now */
int mh_key_off_button(void) { return ldr_key_off_button(); }
int mh_key_off_tap(void) { return ldr_key_off_tap(); }
const char *mh_key_status_text(void) { const char *s = ldr_key_status_text(); return s ? s : ""; }
u32 mh_key_unv(void) { return kh.unv; }
u32 mh_get_status_detail(void) { return ldr_key_held() ? AL_KEY_HELD : 0; }   /* loader.c GET_STATUS: detail 13 while the record exists */
int mh_lb_decide(u32 now, u32 zero_n, u32 t_zero, u32 t_start, u32 charging, u32 usb, u32 pc_seen, u32 pc_last,
                 u32 q_busy, u32 key_held, u32 off_failed, u32 off_fail_t)
{
	return lb_decide(now, zero_n, t_zero, t_start, charging, usb, pc_seen, pc_last, q_busy, key_held, off_failed, off_fail_t);
}
int mh_nor_waiting(void) { return menu_nor_waiting(mh.go, mh.sel); }

enum { MH_STD = 0, MH_PEND, MH_RETRY, MH_GO, MH_REBOOTS, MH_T_STD, MH_T_RETRY, MH_T_GO, MH_TX_OPEN, MH_LOCK_S_OPEN,
       MH_POLLS_WAITING, MH_OPEN, MH_LAST_TX, MH_LOCK_S, MH_DSF_DUE };
int64_t mh_get(int what)
{
	switch (what) {
	case MH_STD: return mh.std;
	case MH_PEND: return mh.pend;
	case MH_RETRY: return mh.retry;
	case MH_GO: return mh.gos;
	case MH_REBOOTS: return mh.reboots;
	case MH_T_STD: return mh.t_std;
	case MH_T_RETRY: return mh.t_retry;
	case MH_T_GO: return mh.t_go;
	case MH_TX_OPEN: return mh.tx_open;
	case MH_LOCK_S_OPEN: return mh.lock_s_open;
	case MH_POLLS_WAITING: return mh.polls_waiting;
	case MH_OPEN: return es.open;
	case MH_LAST_TX: return es.last_tx;
	case MH_LOCK_S: return mh_count_s();
	case MH_DSF_DUE: return es.dsf_due;
	}
	return -1;
}

/* 2.5.0: finger drag of the menu list — the real ldr_menu.c menu_touch with 5 visible rows (2.6.0, ldr_mdraw.c M_ROWS) */
static struct mtouch mh_t;
int mh_touch(u32 ev, u32 down, int py, int cy, int ry, u32 *top, u32 n) { return menu_touch(&mh_t, ev, down, py, cy, ry, top, n, 5); }
void mh_touch_drop(void) { menu_touch_drop(&mh_t); }

/* 2.6.0: the menu screen (src/ldr_mdraw.c) over a model of the stock drawing routines — host/mdraw_host.c, tests/test_menu_draw.py */
#include "mdraw_host.c"
