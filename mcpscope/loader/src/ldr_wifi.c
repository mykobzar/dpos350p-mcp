/* PC communication channel over Wi-Fi via the ESP module - mcpscope loader, stage L4 (task L4-A, new file).
 * Per the loader spec (channel rules; "busy" from any channel; STAT [2] = 1; S-7 for the ESP module window)
 * and the ESP module spec (link, frames); Ch-008. Interface and layout of frames 2, 3 - ldr_wifi.h.
 * BASIS - the old-style app channel patch/plugin/esplink.c (r7j, worked on the device: el_exchange, el_take, el_send,
 * el_service): request of kind 2 -> reply "DSR1" with bytes from the PC -> bytes to the protocol parser -> reply to the PC in kind-3 frames with credit and
 * acknowledgement by number. Here it is moved into the loader and changed:
 *  - bus and timing - via the L2 channel port (es_port_*: the same SPI0 registers, the same frame count el_seq, the frame is built by es_build),
 *    accounting of the ESP module reply window - the same (es.open, es.last_tx, ldr_esp_nor_free): a valid "DSR1" reply closes the window, an invalid one -
 *    NOR busy for 3000 + 25 ms (S-7). Therefore Wi-Fi channel exchanges, L2 polling (frame 10 op 0), ESP_* commands (frames 5, 8-11) and
 *    FPGA design loading (frames 7, 8) do not interleave: each exchange (frame -> dummy -> read) runs entirely inside one function
 *    of the main loop, the next frame goes out only after reading the reply to the previous one (or without a reply - kind 3, which has no window);
 *  - its own protocol parser (ldr_wproto.c), shared reply buffer: a request is taken only when the USB reply has gone (as in r7j);
 *  - Wi-Fi channel admission (wl_admit, per the loader spec): ESP_NET_SET (every op, with op 4 - the admin password - since 3.1.0),
 *    ESP_NET_FORGET, ESP_FW_*, ESP_RESTART, ESP_FACTORY_RESET and its STAT (3.1.0) and USB_MODE - refusal E_STATE, detail 32; MEM_READ - only the loader image in memory; the rest - the same dispatcher as USB, with channel CH_WIFI
 *    (ldr_cur_ch: path rules, LOADER_UPDATE and APP_DELETE - the channel in STAT and in the on-screen question);
 *  - the data frame number starts from the number the ESP module remembers (word 6 of the reply on a new client) - in r7j after
 *    a CPU reboot the number started at 1 and could coincide with the one remembered by the ESP module: the frame was dropped as a repeat and
 *    "acknowledged" (the reply to the PC was lost silently);
 *  - new client (word 2 changed): parsing starts over, an unsent reply is dropped, taken bytes - from the reply's base (in r7j -
 *    from 0, with base > 0 after a CPU reboot bytes from the PC were not taken at all);
 *  - a reply that the ESP module does not accept for 5 s is dropped (client not reading) - otherwise the shared reply buffer would also hold the USB channel;
 *  - bytes from the PC in the ESP module reply buffer are wiped right after parsing (per the loader spec - do not keep copies of requests);
 *  - in factory mode there is no channel (like the L2 polling): there the NOR is read by the stock firmware without regard to the ESP module window. */
#include "ldr_wifi.h"

static struct {
	u32 inited;
	u32 conn, taken, base, credit, dseq, pend; /* ESP module client, PC bytes taken, acknowledged by the ESP module (reply base), credit,
	                                                 number and length of the unacknowledged chunk */
	const uint8_t *out;                        /* reply to the PC that is being sent (in the shared reply buffer) */
	u32 out_len, out_off, out_t;               /* length, how much is acknowledged, when it last advanced */
	u32 fails, poll_on, poll_t, tick_t, big, hold;
	u32 n_xchg, n_bad, n_data, n_conns, n_drops, n_stalls, n_denied, n_busy_drops, n_frames_out, n_lost;
	u32 wipe_due, n_wipes;                     /* return 1 L4-S, M-5: ESP_NET_SET rejected by the parser - wipe the taken bytes */
} wl;
static u32 wl_reply[WL_REPLY / 4];
static u32 wl_buf[WL_FRAME / 4];

static int wl_tx_busy(void) { return wl.out != 0; }

/* Return 1 L4-S, M-5 (L4 review): the Wi-Fi parser rejected the request before the command (ldr_wproto.c -> WL_PROTO_REJECT_HOOK; previously -
 * the USB hook es_reject_hook, which wiped the USB buffers). For ESP_NET_SET (password) the Wi-Fi channel copies: the parse buffer wl_lin
 * is zeroed by drop() itself (proto.c); PC bytes already taken from the ESP module reply wl_reply are wiped by wl_take right after parsing (the mark
 * is set here - during parsing these bytes are still being read); the whole wl_reply - after the exchange (wl_wipe_reply). USB buffers are not touched. */
static void wl_reject_hook(u16 cmd)
{
	if (cmd == C_ESP_NET_SET)
		wl.wipe_due = 1;
}

/* Reply to the PC from the Wi-Fi parser (proto.c send_frame / ascii_probe): goes out in chunks until the ESP module acknowledges. */
void wl_proto_out(const uint8_t *frame, uint32_t len)
{
	if (wl.out) {                              /* cannot happen: a request is taken only when there is no reply */
		wl.n_busy_drops++;
		return;
	}
	wl.out = frame;
	wl.out_len = len;
	wl.out_off = 0;
	wl.pend = 0;
	wl.out_t = es_port_ms();
}

/* ---- Wi-Fi channel admission (per the loader spec; Ch-008) - before the shared dispatcher ---- */
static int wl_admit(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	u32 lo, hi, a, len;

	switch (cmd) {
	case C_ESP_NET_SET:
		es_wipe((volatile u8 *)p, n);          /* password in the request - do not keep it (the request does not go to the ESP module) */
		/* fall through */
	case C_ESP_NET_FORGET:
	case C_ESP_FW_BEGIN: case C_ESP_FW_DATA: case C_ESP_FW_APPLY: case C_ESP_FW_CONFIRM: case C_ESP_FW_STAT:
	case C_ESP_FW_CANCEL:
	case C_ESP_RESTART:
	case C_ESP_FACTORY_RESET: case C_ESP_FACTORY_RESET_STAT:   /* 3.1.0: the way back after a lost password - never by radio */
		wl.n_denied++;
		r->detail = WL_DETAIL_DENY;
		r->text = "not over Wi-Fi: module settings/firmware - USB or module HTTP";
		return E_STATE;
	case C_USB_MODE:
		wl.n_denied++;
		r->detail = WL_DETAIL_DENY;
		r->text = "not over Wi-Fi: USB_MODE (S8 4.1)";
		return E_STATE;
	case C_MEM_READ:
		if (n < 8)
			return OK;                         /* length is checked by the shared dispatcher (E_BAD_LEN, as over USB) */
		a = es_g32(p);
		len = es_g32(p + 4);
		wl_env_area(&lo, &hi);
		if (a < lo || a > hi || len > hi - a) {
			wl.n_denied++;
			r->detail = WL_DETAIL_DENY;
			r->text = "MEM_READ over Wi-Fi: only the loader image (S8 4.2)";
			return E_RANGE;
		}
		return OK;
	}
	return OK;
}

/* A request that arrived over Wi-Fi (ldr_wproto.c do_request): channel admission, then the shared dispatcher with channel CH_WIFI. */
int wl_proto_cmd(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	int st = wl_admit(cmd, p, n, r);

	if (st != OK)
		return st;
	ldr_cur_ch = CH_WIFI;
	st = wl_env_dispatch(cmd, p, n, r);
	ldr_cur_ch = CH_USB;
	return st;
}

/* ---- exchange ---- */
/* Kind-2 frame, wait, dummy, read want bytes (port and window accounting - of the L2 channel). -> 1 - valid "DSR1" in wl_reply. */
static int wl_xchg(u32 want)
{
	u32 b[2], seq, total, len = 0;
	const u8 *r = (const u8 *)wl_reply;
	int ok;

	/* Acknowledgement - only when there is something to acknowledge (taken more than the ESP module already knows); otherwise 0: the ESP module does not take it
 * (spilink.c:460 - only ahead of its rd). This way the old "taken" does not reach a new client: the ESP module ring for a new
 * client starts from 0 (sl_tcp_serve), and a stale acknowledgement would skip its first bytes (found by the L4-A test). */
	b[0] = wl.taken != wl.base ? wl.taken : 0;
	b[1] = want;
	total = es_build(WL_T_REQ, (const u8 *)b, 8, &seq);
	es_port_on();
	ok = !es_port_tx(es_port_fbuf(), total);
	es_sent();
	if (ok) {
		es_port_delay_us(ES_WAIT0_US);
		ok = !es_port_rx(wl_reply, want);
		es_sent();
	}
	es_port_off();
	wl.n_xchg++;
	if (!ok || wl_reply[0] != WL_REPLY_MAGIC || wl_reply[1] != seq || (len = wl_reply[4]) > want - 32u ||
	    proto_crc32(r + 4, 24 + len) != es_g32(r + 28 + len)) {
		wl.n_bad++;
		return 0;
	}
	es.open = 0;                               /* valid reply: the read closed the window (S-7) */
	return 1;
}

static void wl_wipe_reply(void)
{
	u32 i;

	for (i = 0; i < WL_REPLY / 4; i++)
		((volatile u32 *)wl_reply)[i] = 0;
}

/* New ESP module client or no client any more (word 2 changed). */
static void wl_new_conn(u32 conn, u32 base, u32 dseq)
{
	if (wl.out)
		wl.n_drops++;                          /* the reply to the previous client will not arrive */
	wl.out = 0;
	wl.pend = 0;
	if (conn && base)
		wl.n_lost++;                           /* new client, but the ESP module is no longer at 0: stale acknowledgement (the exchange went out before
		                                             the client changed, and it managed to send more) - the PC will repeat the request */
	wl.conn = conn;
	wl.taken = conn ? base : 0;                /* no client - the next one starts from 0 */
	wl.base = wl.taken;
	wl.dseq = dseq;                            /* next data frame - with a number the ESP module does not remember */
	wl.credit = 0;
	wl_proto_init();
	if (conn)
		wl.n_conns++;
}

/* Reply "DSR1": acknowledgement of a chunk, PC bytes - to the parser while there is no reply (neither own nor USB). -> 1 - the reply still has
 * untaken bytes. */
static int wl_take(u32 now)
{
	u32 conn = wl_reply[2], base = wl_reply[3], len = wl_reply[4], off, n, room;
	const u8 *d = (const u8 *)wl_reply + 28;

	if (conn != wl.conn)
		wl_new_conn(conn, base, wl_reply[6]);
	if (!conn)
		return 0;                              /* bytes of a departed client are not executed */
	wl.credit = wl_reply[5];
	wl.base = base;
	if (wl.pend && wl_reply[6] == wl.dseq) {   /* the ESP module accepted the chunk: continue */
		wl.out_off += wl.pend;
		wl.pend = 0;
		wl.out_t = now;
		if (wl.out_off >= wl.out_len) {
			wl.out = 0;
			wl.n_frames_out++;
		}
	}
	if ((int32_t)(wl.taken - base) < 0)
		wl.taken = base;                       /* cannot happen: the ESP module does not return what was acknowledged */
	for (;;) {
		if (wl.out || wl_env_usb_busy() || wl.hold)
			break;
		off = wl.taken - base;
		n = off < len ? len - off : 0;
		room = wl_proto_room();
		if (n > room)
			n = room;
		wl_proto_feed(d + off, n);             /* also with n = 0: finish parsing what was already accepted */
		wl.taken += n;
		if (!n)
			break;
	}
	if (wl.wipe_due) {                         /* M-5: rejected ESP_NET_SET - wipe the taken ESP module reply bytes immediately */
		es_wipe((volatile u8 *)wl_reply + 28, wl.taken - base < len ? wl.taken - base : len);
		wl.wipe_due = 0;
		wl.n_wipes++;
	}
	return wl.taken - base < len;
}

/* A chunk of the reply to the PC as a kind-3 frame; an unacknowledged one - the same frame with the same number again. */
static void wl_send(void)
{
	u32 n, total, i, c;
	u8 *q = (u8 *)&wl_buf[4];

	if (!wl.out || !wl.conn)
		return;
	n = wl.pend;
	if (!n) {
		n = wl.out_len - wl.out_off;
		if (n > WL_DATA_MAX)
			n = WL_DATA_MAX;
		if (n > wl.credit)
			n = wl.credit;
		if (!n)
			return;
		if (!++wl.dseq)
			wl.dseq = 1;
		wl.pend = n;
		for (i = 0; i < n; i++)
			q[i] = wl.out[wl.out_off + i];
		c = proto_crc32(q, n);
		es_p32(q + n, c);
		for (i = n + 4; i + 16 < ((n + 20 + 31) & ~31u); i++)
			q[i] = 0;
		wl_buf[0] = ES_MAGIC;
		wl_buf[1] = wl.dseq;
		wl_buf[2] = WL_T_DATA;
		wl_buf[3] = n;
	}
	total = (n + 20 + 31) & ~31u;
	es_port_on();
	es_port_tx(wl_buf, total);
	es_port_off();
	es_port_delay_us(WL_DATA_WAIT_US);
	wl.n_data++;
}

/* Menu tick (loader.c run_menu). No client - one exchange every 250 ms (read of 256 bytes); client present - every tick, while
 * bytes flow, - exchanges in a row up to 50 ms (8 ms of quiet - end). Only with the ESP module window closed; after an unanswered exchange the next one
 * not before the window closes (3025 ms) and the period (after 8 in a row - 10 s), like the L2 polling. hold - an action needing the
 * NOR is waiting (REBOOT, "Standard", launch): take nothing new, only finish and acknowledge the reply already in progress. */
static void ldr_wifi_service(u32 now, int hold)
{
	u32 t0, active, t, period, len, want, left;
	int more;

	if (!wl.inited) {
		wl_proto_init();
		wl.inited = 1;
	}
	if (es_env_mode() != LDR_MENU)
		return;
	if (wl.out && (int32_t)(now - wl.out_t) > (int32_t)WL_STALL_MS) {
		wl.out = 0;                            /* client not reading for 5 s: the shared reply buffer is free */
		wl.pend = 0;
		wl.n_stalls++;
	}
	if ((int32_t)(now - wl.tick_t) >= (int32_t)WL_IDLE_MS) {
		wl.tick_t = now;
		wl_proto_tick();                       /* half a request and 8 x 250 ms of silence - parsing starts over (proto.c) */
	}
	if (hold && !wl.out)
		return;
	if (!ldr_esp_nor_free(now))
		return;
	period = wl.fails >= WL_FAILS ? WL_SLOW_MS : wl.conn || wl.out ? 0 : WL_IDLE_MS;
	if (wl.poll_on && (int32_t)(now - wl.poll_t) < (int32_t)period)
		return;
	wl.poll_on = 1;
	wl.poll_t = now;
	wl.hold = (u32)hold;
	t0 = es_port_ms();
	active = t0 - WL_LINGER_MS;                /* quiet "after bytes" - only if there were bytes (r7j always waited 8 ms) */
	for (;;) {
		want = wl.big ? WL_REPLY : WL_PEEK;
		if (!wl_xchg(want)) {
			if (wl.fails < 0xffffu)
				wl.fails++;
			wl.poll_t = es.last_tx + ES_FREE_MS;   /* period - from the window close (like ldr_esp_poll, N-1 L2-S) */
			break;
		}
		wl.fails = 0;
		len = wl_reply[4];
		more = wl_take(es_port_ms());
		left = more;
		wl.big = more || len + 32u >= want;    /* the ESP module hit the read length - read 4096 next time */
		wl_wipe_reply();
		wl_send();
		t = es_port_ms();
		/* quiet - only while there is something to do right here: PC bytes that can be taken (not waiting for the USB reply and not hold), or
 * a reply to the PC for which there is credit; waiting for USB or for a client that does not read with exchanges in a row is pointless */
		if ((left && !wl_env_usb_busy() && !hold) || (wl.out && wl.credit) || (len && !left))
			active = t;
		if (!wl.conn || (hold && !wl.out) || t - t0 >= WL_BUDGET_MS || t - active >= WL_LINGER_MS)
			break;
	}
	wl.hold = 0;
}
