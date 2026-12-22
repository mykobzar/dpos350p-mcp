/* L4-A: the loader Wi-Fi channel (src/ldr_wifi.c — the REAL one) in the adapter host/files.c — for the end-to-end Wi-Fi channel tests
 * (tests/test_l4a_wifi.py, model host/wifimodel.py). Included at the end of host/files.c with -DLDR_WIFI_HOST (after esp_port.c:
 * the L2 channel port and environment, the ESP module model esp_mod.c with the TCP bridge esp_tcp.c). The protocol parsers of both channels and the USB model —
 * host/proto2_host.c (its own compilation unit). Here — the wl_env_* environment and the menu tick, like loader.c run_menu (in terms of
 * channels, L2 polling, NOR waiting and questions). There is no channel logic here. */
#include "ldr_wifi.h"
#include "ldr_wifi.c"

int hu_busy(void);
void hu_service(void);
void hu_reset(void);
void hu_proto_init(void);

static struct {
	u32 area_lo, area_hi;                  /* MEM_READ over Wi-Fi: like [__load_start, __load_end) of the image on the device */
	u32 want_nor;                          /* test: "Standard" / launch waits for NOR (loader.c: al_std_request, al_pend, m_go) */
	u32 reboots, actions, c7_actions;
	u32 n_cmd_usb, n_cmd_wifi;
} wh = { 0x43100000u, 0x4310fcf4u };

/* Shared dispatcher — the model's l1_cmd (like loader.c proto_cmd: ESP_* — before ldr_gate, then ldr_gate, LOADER_UPDATE, APP_DELETE with
 * the channel ldr_cur_ch, files); the reply goes into the parser buffer (r->out). */
static int wh_dispatch(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	uint8_t *o = 0;
	uint32_t len = 0, det = 0;
	const char *text = 0;
	int st = l1_cmd(cmd, p, n, &o, &len, &text, &det);

	if (len > MAX_RESP)
		len = MAX_RESP;
	memcpy(r->out, o, len);
	r->out_len = len;
	r->detail = (uint16_t)det;
	r->text = text;
	return st;
}
static int wl_env_dispatch(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	wh.n_cmd_wifi++;
	return wh_dispatch(cmd, p, n, r);
}
int wh_usb_dispatch(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	wh.n_cmd_usb++;
	ldr_cur_ch = CH_USB;
	return wh_dispatch(cmd, p, n, r);
}
static int wl_env_usb_busy(void) { return hu_busy(); }
static void wl_env_area(u32 *lo, u32 *hi) { *lo = wh.area_lo; *hi = wh.area_hi; }
int wh_wl_busy(void) { return wl_tx_busy(); }
void wh_wl_reject(uint16_t cmd) { wl_reject_hook(cmd); }   /* the Wi-Fi parser (proto2_host.c) rejected a request — like loader.c */

/* One menu tick (loader.c run_menu, same order): USB, the Wi-Fi channel (hold — waits for REBOOT or a NOR action), NOR
 * actions with the window closed and replies gone (REBOOT — only a mark here), L2 polling (when nothing waits), the question tick. */
int wh_tick(u32 now, u32 down, u32 x, u32 y)
{
	int c, hold;

	l1_crc();
	if ((int32_t)(now - l0_tick) > 0)
		l0_tick = now;
	ep_sync();
	now = l0_tick;
	hu_service();
	hold = reboot_pending || wh.want_nor;
	ldr_wifi_service(now, hold);
	if (ldr_esp_nor_free(now) && !wl_tx_busy() && !hu_busy()) {
		ep_c7(20);                             /* here loader.c calls files_tick, "Standard", launch */
		if (reboot_pending) {
			wh.reboots++;
			reboot_pending = 0;                /* the device would have rebooted: the test restarts the loader (wh_restart) */
		} else if (wh.want_nor) {
			wh.actions++;
			wh.want_nor = 0;
		}
	}
	if (!reboot_pending && !wh.want_nor)
		ldr_esp_poll(now);
	c = ldr_q_tick(now, down, x, y);
	if (ldr_esp_nor_free(now))
		ep_c7(21);
	return c;
}

/* Loader restarted (REBOOT, power-on): its memory — fresh; the ESP module and the TCP client — not. */
void wh_restart(void)
{
	l1_reset();
	memset(&wl, 0, sizeof wl);
	memset(wl_reply, 0, sizeof wl_reply);
	hu_reset();
	wh.want_nor = 0;
}
void wh_set_area(u32 lo, u32 hi) { wh.area_lo = lo; wh.area_hi = hi; }
void wh_want_nor(u32 on) { wh.want_nor = on; }
void wh_set_cur_ch(u32 ch) { ldr_cur_ch = ch; }

enum { WS_CONN = 0, WS_TAKEN, WS_CREDIT, WS_DSEQ, WS_OUT, WS_FAILS, WS_XCHG, WS_BAD, WS_DATA, WS_CONNS, WS_DROPS, WS_STALLS,
       WS_DENIED, WS_BUSYDROPS, WS_FRAMES_OUT, WS_REBOOTS, WS_ACTIONS, WS_CMD_USB, WS_CMD_WIFI, WS_REPLY_NZ, WS_CUR_CH,
       WS_BIG, WS_UPD_CH, WS_DQ_CH, WS_EQ_CH, WS_LOST, WS_WIPES };
int64_t wh_get(int what)
{
	u32 i, nz = 0;

	switch (what) {
	case WS_CONN: return wl.conn;
	case WS_TAKEN: return wl.taken;
	case WS_CREDIT: return wl.credit;
	case WS_DSEQ: return wl.dseq;
	case WS_OUT: return wl.out != 0;
	case WS_FAILS: return wl.fails;
	case WS_XCHG: return wl.n_xchg;
	case WS_BAD: return wl.n_bad;
	case WS_DATA: return wl.n_data;
	case WS_CONNS: return wl.n_conns;
	case WS_DROPS: return wl.n_drops;
	case WS_STALLS: return wl.n_stalls;
	case WS_DENIED: return wl.n_denied;
	case WS_BUSYDROPS: return wl.n_busy_drops;
	case WS_FRAMES_OUT: return wl.n_frames_out;
	case WS_REBOOTS: return wh.reboots;
	case WS_ACTIONS: return wh.actions;
	case WS_CMD_USB: return wh.n_cmd_usb;
	case WS_CMD_WIFI: return wh.n_cmd_wifi;
	case WS_REPLY_NZ:
		for (i = 0; i < WL_REPLY / 4; i++)
			nz += wl_reply[i] != 0;
		return nz;
	case WS_CUR_CH: return ldr_cur_ch;
	case WS_BIG: return wl.big;
	case WS_UPD_CH: return upd.channel;
	case WS_DQ_CH: return dq.channel;
	case WS_EQ_CH: return eq.channel;
	case WS_LOST: return wl.n_lost;
	case WS_WIPES: return wl.n_wipes;
	}
	return -1;
}
int wh_reboot_pending(void) { return reboot_pending; }
