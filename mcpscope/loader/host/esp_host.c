/* L2-A adapter: the real loader code (src/proto.c, src/ldr_esp.c) on the PC against the ESP module model (esp_mod.c — the real
 * upd_logic.c, cfg_logic.c of the ESP module behind the reply window model). Here — only the loader's inputs and outputs: the es_port_* port (time
 * and transfers — into the model), the es_env_* environment (mode, busy, battery — from the test), the L2-B question (model: "posted",
 * "confirmed", "declined" — by test command) and proto_cmd (like loader.c: 0x0530…0x053F — into proto_esp_cmd).
 * Check S-7 (per the loader spec, NOR access vs. the ESP module window): at every point where the loader could access NOR (environment call, command return,
 * ldr_esp_nor_free = 1, return of functions for L2-B), the ESP module model is asked whether the window is open or will open (a frame in
 * the queue) — violation count h_c7. There is no loader logic here. */
#include <stdint.h>
#include <string.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t s32;

#define MAX_REQ  4096u                  /* loader.c */
#define MAX_RESP 65536u
static void es_reject_hook(uint16_t cmd);
#define PROTO_REJECT_HOOK(cmd) es_reject_hook(cmd)   /* like loader.c */
#include "proto.c"
#include "ldr.h"
#include "ldr_esp.h"
#include "ldr_esp.c"

/* ESP module model (esp_mod.c) */
void mod_advance(int64_t us);
int64_t mod_now(void);
void mod_tx(const uint8_t *data, uint32_t n);
void mod_miso(uint8_t *out, uint32_t n);
int mod_window_risk(void);

static struct {
	u32 mode, busy, batt, upd_q;
	u32 c7, c7_where;
	u32 wipes, bus_on, bus_off, seq;
	u32 q_active, q_refuse, q_posts, q_ch, q_t;
	u32 rst_posts;                         /* 3.1.0: the "reset the module" question was posted */
	u32 out_len;
	u8 out[16 + MAX_RESP + 4];
	u32 tx_frames, tx_bytes_max;
	u32 key_held, key_asking, key_seen;    /* L4-B */
} h;
static u32 h_fbuf[ES_FBUF_BYTES / 4];

static void c7(u32 where)
{
	if (mod_window_risk()) {
		h.c7++;
		h.c7_where = where;
	}
}

/* ---- port ---- */
static u32 xfer_us(u32 bytes) { return (bytes * 24u + 99u) / 100u; }   /* 33 MHz */
static void es_port_on(void) { h.bus_on++; }
static void es_port_off(void) { h.bus_off++; }
static int es_port_tx(const u32 *buf, u32 bytes)
{
	mod_advance(82);
	mod_advance(xfer_us(bytes));
	mod_tx((const uint8_t *)buf, bytes);
	mod_advance(82);
	h.tx_frames++;
	if (bytes > h.tx_bytes_max) h.tx_bytes_max = bytes;
	return 0;
}
static int es_port_rx(u32 *buf, u32 bytes)
{
	mod_advance(xfer_us(256));
	mod_tx(0, 0);                                          /* idle */
	mod_advance(82);
	mod_miso((uint8_t *)buf, bytes);
	mod_advance(xfer_us(bytes));
	mod_tx(0, 0);                                          /* read */
	mod_advance(82);
	return 0;
}
static void es_port_delay_us(u32 us) { mod_advance(us); }
static u32 es_port_ms(void) { return (u32)(mod_now() / 1000); }
static u32 es_port_seq(void) { return ++h.seq; }
static u32 *es_port_fbuf(void) { return h_fbuf; }

/* ---- environment ---- */
static u32 es_env_mode(void) { c7(1); return h.mode; }
static int es_env_busy(void) { c7(2); return (int)h.busy; }
static int es_env_question(void) { c7(3); return h.upd_q || ldr_q_busy(); }
static u32 es_env_batt(void) { c7(4); return h.batt; }
static void es_env_wipe_secret(void) { c7(5); h.wipes++; }
static void es_reject_hook(uint16_t cmd) { if (cmd == C_ESP_NET_SET) es_env_wipe_secret(); }   /* = ldr_esp_dev.c */

/* ---- L2-B question (model) ---- */
static int ldr_q_busy(void) { return (int)h.q_active; }
static int ldr_q_esp_post(u32 channel, u32 now)
{
	if (h.q_refuse) return 1;
	h.q_active = 1;
	h.q_posts++;
	h.q_ch = channel;
	h.q_t = now;
	return 0;
}
static void ldr_q_esp_view(u32 now, u8 *secs_left, u8 *phase)
{
	u32 e = now - h.q_t;
	*secs_left = (u8)(e < 60000 ? (60000 - e + 999) / 1000 : 0);
	*phase = 1;
}

/* 3.1.0: the "reset the module" question (model; the real screen part — src/ldr_espq.c, tests test_l2int.py) */
static int ldr_q_rst_post(u32 now)
{
	if (h.q_refuse) return 1;
	h.q_active = 1;
	h.rst_posts++;
	h.q_t = now;
	return 0;
}
static void ldr_q_rst_view(u32 now, u8 *secs_left, u8 *phase) { ldr_q_esp_view(now, secs_left, phase); }

/* ---- L4-B: the loader's "key pressed" record (model; the real one — src/ldr_key.c, tests test_l4b_key.py) ---- */
static int ldr_key_held(void) { return (int)h.key_held; }
static int ldr_key_asking(void) { return (int)h.key_asking; }
static void ldr_key_seen(u32 held) { if (!held) h.key_held = h.key_asking = 0; h.key_seen++; }
/* return 1 of L4-S (S-2, M-3, M-4): like src/ldr_key.c in terms of "is there a record" (source and line — there) */
static void ldr_key_dsf(u32 held, u32 stock, u32 state) { (void)stock; if (!held) { if (h.key_held) ldr_key_seen(0); } else if (state != 4) h.key_held = 1; }
static void ldr_key_released_unverified(void) { ldr_key_seen(0); }

/* ---- protocol ---- */
void proto_out(const uint8_t *frame, uint32_t len)
{
	memcpy(h.out, frame, len);
	h.out_len = len;
}
int proto_cmd(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	int st;
	if (cmd < C_ESP_FIRST || cmd > C_ESP_LAST)
		return E_UNKNOWN_CMD;
	st = proto_esp_cmd(cmd, p, n, r, es_port_ms());
	c7(6);
	return st;
}

/* ---- for tests ---- */
void h_reset_loader(void)                  /* loader restarted (REBOOT): memory of ldr_esp.c and proto.c — fresh */
{
	memset(&es, 0, sizeof es);
	memset(&eq, 0, sizeof eq);
	memset(&rq, 0, sizeof rq);
	memset(es_reply, 0, sizeof es_reply);
	memset(es_dsu, 0, sizeof es_dsu);
	memset(h_fbuf, 0, sizeof h_fbuf);
	memset(lin, 0, sizeof lin);
	proto_init();
	h.q_active = 0;
}
void h_reset(void)
{
	memset(&h, 0, sizeof h);
	h.mode = LDR_MENU;
	h.batt = 7;
	h_reset_loader();
}
void h_env(u32 mode, u32 busy, u32 batt, u32 upd_q) { h.mode = mode; h.busy = busy; h.batt = batt; h.upd_q = upd_q; }
void h_q_refuse_post(u32 on) { h.q_refuse = on; }
void h_key(u32 held, u32 asking) { h.key_held = held; h.key_asking = asking; }   /* L4-B */
u32 h_key_get(void) { return h.key_held | h.key_asking << 1 | h.key_seen << 8; }
u32 h_key_release_send(void) { u32 k = ldr_esp_key_release_send(es_port_ms()); c7(11); return k; }

/* Feed bytes as USB; → reply length (frame in h_out). */
u32 h_feed(const u8 *b, u32 n)
{
	h.out_len = 0;
	while (n) {
		u32 k = n < proto_room() ? n : proto_room();
		proto_feed(b, k);
		b += k;
		n -= k;
	}
	proto_feed(b, 0);
	return h.out_len;
}
u32 h_out(u8 *dst, u32 max) { u32 n = h.out_len < max ? h.out_len : max; memcpy(dst, h.out, n); return n; }
void h_proto_tick(void) { proto_tick(); }

/* Menu ticks: every 16 ms — polling (loader.c run_menu); check S-7 when ldr_esp_nor_free returns 1. */
void h_menu(u32 ms)
{
	u32 t0 = es_port_ms();
	while (es_port_ms() - t0 < ms) {
		mod_advance(16000);
		ldr_esp_poll(es_port_ms());
		if (ldr_esp_nor_free(es_port_ms()))
			c7(7);
	}
}
int h_nor_free(void) { int f = ldr_esp_nor_free(es_port_ms()); if (f) c7(8); return f; }

/* On-screen confirmation (model; the real screen part — host/files.c + src/ldr_espq.c, tests test_l2int.py):
 * like espq_tick — ldr_esp_q_confirmed, then ldr_esp_apply_send. h_apply_only — "apply" without confirmation (a check
 * that the channel sends nothing without ldr_esp_q_confirmed). */
u32 h_q_confirm(void) { u32 r; h.q_active = 0; ldr_esp_q_confirmed(); r = ldr_esp_apply_send(es_port_ms()); c7(9); return r; }
u32 h_apply_only(void) { u32 r = ldr_esp_apply_send(es_port_ms()); c7(9); return r; }
void h_q_refused(u32 st) { h.q_active = 0; ldr_esp_q_refused(st, es_port_ms()); c7(10); }
/* 3.1.0: the same for "reset the module" — like rstq_tick: ldr_esp_rst_confirmed, then ldr_esp_rst_send. h_rst_send_only — the send
 * without the confirmation (nothing may go to the ESP module). */
u32 h_rst_confirm(void) { u32 r; h.q_active = 0; ldr_esp_rst_confirmed(); r = ldr_esp_rst_send(es_port_ms()); c7(12); return r; }
u32 h_rst_send_only(void) { u32 r = ldr_esp_rst_send(es_port_ms()); c7(12); return r; }
void h_rst_refused(u32 st) { h.q_active = 0; ldr_esp_rst_refused(st, es_port_ms()); c7(13); }
u32 h_rst_posts(void) { return h.rst_posts; }
u32 h_rst_state(void) { return rq.state; }

/* Loader state for tests. */
enum { H_C7 = 0, H_C7_WHERE, H_WIPES, H_BUS_ON, H_BUS_OFF, H_Q_POSTS, H_Q_CH, H_Q_ACTIVE, H_OPEN, H_POLL_FAILS, H_EQ_STATE,
       H_EQ_CH, H_EQ_FLAGS, H_EQ_REASON, H_EQ_LEN, H_EQ_CRC, H_EQ_SRC, H_EQ_BATT, H_DECL, H_TXMAX, H_NOW };
int64_t h_get(int what)
{
	switch (what) {
	case H_C7: return h.c7;
	case H_C7_WHERE: return h.c7_where;
	case H_WIPES: return h.wipes;
	case H_BUS_ON: return h.bus_on;
	case H_BUS_OFF: return h.bus_off;
	case H_Q_POSTS: return h.q_posts;
	case H_Q_CH: return h.q_ch;
	case H_Q_ACTIVE: return h.q_active;
	case H_OPEN: return es.open;
	case H_POLL_FAILS: return es.poll_fails;
	case H_EQ_STATE: return eq.state;
	case H_EQ_CH: return eq.channel;
	case H_EQ_FLAGS: return eq.flags;
	case H_EQ_REASON: return eq.reason;
	case H_EQ_LEN: return eq.len;
	case H_EQ_CRC: return eq.crc;
	case H_EQ_SRC: return eq.src;
	case H_EQ_BATT: return eq.batt;
	case H_DECL: return es.decl_n;
	case H_TXMAX: return h.tx_bytes_max;
	case H_NOW: return es_port_ms();
	}
	return -1;
}

/* Where the loader keeps bytes (for "the password does not remain in buffers", per the loader spec, ESP_NET_SET): bit 0 lin, 1 frame buffer, 2 es_reply,
 * 3 es_dsu, 4 question record, 5 PC reply buffer (tx), 6 remembered reply (last.pl). */
static int has(const u8 *b, u32 n, const u8 *pat, u32 m)
{
	for (u32 i = 0; m && i + m <= n; i++)
		if (!memcmp(b + i, pat, m)) return 1;
	return 0;
}
u32 h_scan(const u8 *pat, u32 m)
{
	u32 r = 0;
	r |= (u32)has(lin, sizeof lin, pat, m) << 0;
	r |= (u32)has((const u8 *)h_fbuf, sizeof h_fbuf, pat, m) << 1;
	r |= (u32)has((const u8 *)es_reply, sizeof es_reply, pat, m) << 2;
	r |= (u32)has(es_dsu, sizeof es_dsu, pat, m) << 3;
	r |= (u32)has((const u8 *)&eq, sizeof eq, pat, m) << 4;
	r |= (u32)has(tx, sizeof tx, pat, m) << 5;
	r |= (u32)has(last.pl, sizeof last.pl, pat, m) << 6;
	r |= (u32)has((const u8 *)&rq, sizeof rq, pat, m) << 7;          /* 3.1.0: the reset question record */
	r |= (u32)has(es_cfg_old, sizeof es_cfg_old, pat, m) << 8;
	return r;
}
u32 h_lin_n(void) { return lin_n; }
