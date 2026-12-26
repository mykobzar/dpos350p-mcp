/* Processor -> ESP module link and the PC commands ESP_* — mcpscope loader, stage L2 (task L2-A, new file).
 * Per the loader spec (reply layouts, frames, refusals, polling, password) and the ESP module spec;
 * ESP module frames 0.14.2 — mcpscope/esp/FRAMES.md 1.2 (main/upd_logic.c, cfg_logic.c, spilink.c).
 * The BASIS of the exchange is what works on the device: patch/plugin/esplink.c (r7j: CS boundary, idle 256 bytes, read,
 * 33 MHz, switching the SPI0 clock for the time of the exchange) and its copy for frames 7/8 in ldr_apps_dev.c (ae_frame, ah_esp_cmd,
 * ah_esp_cmd_wait). Here — only the logic: the bus and time go through es_port_*, everything else of the loader through es_env_*
 * (ldr_esp.h); on the PC the same file runs against the real ESP module code (host/esp_host.c).
 *
 * Reply read rule ("one for all frames"):
 *  class A (kind 10 op 0, 1, 4; kind 11 op 0; kind 5; kind 8 op 0) — frame, wait 0.4 ms (doubling, up to 2 ms), idle,
 *    read; invalid — the same frame, up to 3 times, pause 10 ms; three failures — wait for the state;
 *  class B (kind 10 op 2, 3; kind 11 op 1…3) and kind 9 — frame once, no read; pause 100 ms (none after kind 9); outcome —
 *    from the "state": kind 10 op 0 (after kind 11 — kind 11 op 0) with a 10 ms step, one attempt each, no longer than 3000 ms;
 *  ESP_RESTART (kind 10 op 5, 16 bytes) — frame once, wait, direct read in one attempt; valid with seq and op = 5.
 * Obligation S-7: after a valid reply the window is closed at once; without one — 3000 + 25 ms after the
 * last transmission. Each PC command returns only with the window closed (es_settle); the menu poll is one transmission without
 * waiting, but the next poll, REBOOT, "Standard" and an app start wait for ldr_esp_nor_free (loader.c). Inside the exchange
 * there is not a single call into the stock firmware: only the SPI0 registers and the time counter (es_port_*); the environment (battery, mode,
 * question) is asked before the first transmission or after the window closes.
 * Decisions not in the spec text (all 🟡): "3000 ms after the last transmission" — from
 * the very last transmission of the exchange (including the state-wait frames); ESP_FW_STAT when the ESP module is silent — OK with
 * the flag "DSU1 invalid"; ESP_FW_APPLY earlier than 60 s after the previous refusal — detail 3; the OK reply of ESP_RESTART — DSU1.
 *
 * 3.1.0 (T8, Ch-050; FRAMES.md 1.6 §4, ESP module 0.16.0 without compiled-in passwords):
 *  - ESP_NET_SET op 4 — the admin password (layout of op 2); ESP_FACTORY_RESET — frame 11 op 5, only after the question on the
 *    screen (ldr_espq.c), ESP_FACTORY_RESET_STAT — its state. Over Wi-Fi all three are refused (ldr_wifi.c wl_admit);
 *  - every kind 11 write (op 1…5) is followed by ONE direct read of its reply (es_cfg_send): a refusal that writes nothing is
 *    answered at once — BUSY_OTHER (another settings request is running in the ESP module: repeat), BAD_ARG, STATE, BUSY_*.
 *    BAD_ARG to op 4 / op 5 from an ESP module that shows none of the DSC1 flags 7…9 is "not supported by this module firmware"
 *    (older than 0.16.0). Without a direct reply the outcome is taken from the "state" as in 3.0.0;
 *  - the DSC1 flags 7…9 pass to the PC inside ESP_STATE as they came (3.0.0 did the same: it copies DSC1 whole). */
#include "ldr_esp.h"

#define ES_MAGIC      0x314c5344u              /* "DSL1" */
#define ES_DSU1       0x31555344u
#define ES_DSC1       0x31435344u
#define ES_DSS1       0x31535344u
#define ES_DLN1       0x314E4C44u
#define ES_DSF1       0x31465344u
#define ES_T_STAT5    5u
#define ES_T_CMD8     8u
#define ES_T_PIECE    9u
#define ES_T_UPD     10u
#define ES_T_CFG     11u
#define ES_READ_LEN  256u                      /* read 256 bytes (the length is an es_xchg parameter, >= 144, multiple of 32) */
#define ES_WAIT0_US  400u                      /* EL_REPLY_WAIT_US */
#define ES_WAIT_MAX_US 2000u                   /* AE_REPLY_WAIT_MAX_US */
#define ES_TRIES       3u
#define ES_TRY_GAP_MS 10u
#define ES_STEP_MS    10u                      /* AE_STATUS_STEP_MS */
#define ES_STATUS_WAIT_MS 3000u                /* AE_STATUS_WAIT_MS */
#define ES_B_PAUSE_MS 100u                     /* after class B frames (finding no. 86 — chosen on the device) */
#define ES_FREE_MS   (3000u + 25u)             /* reply window close time after the last transmission */
#define ES_POLL_MS     1000u                   /* menu poll period */
#define ES_POLL_SLOW_MS 10000u
#define ES_POLL_FAILS     8u
#define ES_BOOT_WAIT_MS   30000u            /* 2.6.0: = AE_BOOT_WAIT_MS of ldr_apps.h (ldr_esp_seen; ldr_mdraw.c checks the equality) */
#define ES_COOLDOWN_MS 60000u                  /* no repeat of a refused question earlier than this */
#define ES_PIECE_MAX   4064u                   /* largest ESP_FW_DATA piece */
#define ES_REQ_CFG      108u                   /* ESP_NET_SET request length */
#define ES_DECL_MAX       4u                   /* refused images remembered — the last 4 (L2-B, L2-S merge; "remembers") */

/* ESP module states and codes (FRAMES.md §2) */
enum { MS_IDLE = 0, MS_RX = 1, MS_READY = 2, MS_APPLYING = 3, MS_FAILED = 4, MS_PROBE_RX = 5, MS_PROBE_OK = 6 };
enum { MR_BUSY_FPGA = 1, MR_BUSY_OTHER = 2, MR_STATE = 11, MR_BAD_ARG = 15, MR_NOTHING = 14, MR_BUSY_UPDATE = 19 };
#define MF_TRIAL    1u
#define MF_PROBE   (1u << 5)
#define MF_FPGA    (1u << 4)
#define MF_RUN     (1u << 6)
#define CF_HOME     1u
#define CF_AP_SET   2u
#define CF_CHANGED (1u << 5)
#define CF_ADMIN   (1u << 7)                   /* FRAMES 1.6: a valid admin password is stored */
#define CF_NEVER   (1u << 8)                   /* the ESP module started NEVER SET UP */
#define CF_LOCKED  (1u << 9)                   /* the ESP module started LOCKED */
#define CF_NOLOGIN (1u << 10)                  /* FRAMES 1.7: the choice "no login" is stored (and no valid admin password) */
#define CF_OPENAP  (1u << 11)                  /* the choice "open access point" is stored (and no valid access-point password) */
/* any of them: the ESP module knows frame 11 op 4 and op 5 (a module set up without a login shows none of the flags 7…9) */
#define CF_V16     (CF_ADMIN | CF_NEVER | CF_LOCKED | CF_NOLOGIN | CF_OPENAP)
/* what the reset erases — the stored choices "no password" as well: a module set up without a password and without a home
 * network shows none of the flags 0, 1, 7, and its reset is proved by the flags 10, 11 going away */
#define CF_STORED  (CF_HOME | CF_AP_SET | CF_ADMIN | CF_NOLOGIN | CF_OPENAP)
#define ES_NO_DIRECT 0xffffffffu               /* es_cfg_send: no valid direct reply */

static struct {
	u32 open;                                  /* no valid reply after the last transmission: the window may be open */
	u32 last_tx;                               /* ms of the last transmission */
	u32 poll_t, poll_on, poll_fails;
	u32 poll_seen;                             /* 2.6.0: a menu poll was answered at least once since the loader started (ldr_esp_seen) */
	u32 have_dsu;                              /* a valid DSU1 was read in this command (es_dsu) */
	struct { u32 len, crc; u8 ver[32]; } decl[ES_DECL_MAX];   /* memory of refused images — until the loader restarts */
	u32 decl_n, decl_next;
	u32 refused, t_end;                        /* there was a refusal or silence; when (for "not earlier than 60 s later") */
	u32 dsf_due, dsf_turn;                     /* L4-S return 1 (S-2, M-4): DSF1 — with the first poll in the menu; the DSU1/DSF1 poll turn */
	u32 rst_refused, rst_t_end;                /* 3.1.0: the reset question was refused or unanswered; when */
} es;
static struct esp_q eq;
static struct esp_rq rq;                       /* 3.1.0: the "reset the module" question */
static u32 es_reply[ES_READ_LEN / 4];
static u8 es_dsu[ES_DSU1_LEN];

static const char *const es_names[] = { "OK", "BUSY_FPGA", "BUSY_OTHER", "TRIAL", "SIZE", "SAME", "CHIP", "IMAGE", "CRC",
	"VERIFY", "WRITE", "STATE", "MISMATCH", "NEED_DEVICE", "NOTHING", "BAD_ARG", "TIMEOUT", "NO_MEM", "CANCELLED",
	"BUSY_UPDATE" };

static u32 es_g32(const u8 *p) { return p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24; }
static void es_p32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }
static void es_cpy(u8 *d, const u8 *s, u32 n) { u32 i; for (i = 0; i < n; i++) d[i] = s[i]; }
static int es_eq(const u8 *a, const u8 *b, u32 n) { u32 i; for (i = 0; i < n; i++) if (a[i] != b[i]) return 0; return 1; }
static void es_wipe(volatile u8 *p, u32 n) { while (n--) *p++ = 0; }
static u32 es_dw(u32 i) { return es_g32(es_dsu + 4 * i); }
static void es_sleep_ms(u32 ms) { while (ms--) es_port_delay_us(1000); }

/* ---- frame and exchange ---- */
/* Frame into the buffer (as ae_frame): DSL1, ++el_seq, kind, length, data, CRC-32, zeros up to a multiple of 32. -> length on the bus. */
static u32 es_build(u32 type, const u8 *pl, u32 n, u32 *seq)
{
	u32 *f = es_port_fbuf(), total = (n + 20 + 31) & ~31u, c, i;
	u8 *q = (u8 *)&f[4];

	for (i = 0; i < n; i++)
		q[i] = pl[i];
	c = proto_crc32(q, n);
	es_p32(q + n, c);
	for (i = n + 4; i + 16 < total; i++)
		q[i] = 0;
	*seq = es_port_seq();
	f[0] = ES_MAGIC;
	f[1] = *seq;
	f[2] = type;
	f[3] = n;
	return total;
}

static void es_sent(void)
{
	es.open = 1;
	es.last_tx = es_port_ms();
}

static void es_reply_good(void) { es.open = 0; }   /* load and lock frames 8 (ldr_apps_dev.c ae_frame) — the same window accounting */

/* Is the reply in es_reply valid: magic, number, CRC-32 ("what counts as a valid reply"). */
static int es_check(u32 magic, u32 seq)
{
	const u8 *b = (const u8 *)es_reply;

	if (es_reply[0] != magic || es_reply[1] != seq)
		return 0;
	switch (magic) {
	case ES_DSU1: return proto_crc32(b + 4, 136) == es_reply[35];
	case ES_DSC1: return proto_crc32(b + 4, 64) == es_reply[17];
	case ES_DSS1: return proto_crc32(b + 4, 28) == es_reply[8];
	case ES_DSF1: return proto_crc32(b + 4, 44) == es_reply[12];
	}
	return 0;
}

/* One exchange: frame, wait wait_us, idle, read rlen bytes. -> 1 — a valid reply in es_reply (the window is closed by the read). */
static int es_xchg(u32 type, const u8 *pl, u32 n, u32 magic, u32 wait_us, u32 rlen)
{
	u32 seq, total = es_build(type, pl, n, &seq);
	int ok;

	if (rlen < ES_DSU1_LEN || rlen > ES_READ_LEN || rlen % 32)
		rlen = ES_READ_LEN;
	es_port_on();
	ok = !es_port_tx(es_port_fbuf(), total);
	es_sent();
	if (ok) {
		es_port_delay_us(wait_us);
		ok = !es_port_rx(es_reply, rlen);
		es_sent();
	}
	es_port_off();
	if (!ok || !es_check(magic, seq))
		return 0;
	es.open = 0;
	return 1;
}

/* Frame without a read (kind 9; class B): once. The frame buffer is wiped entirely (the kind 11 password). */
static void es_send_once(u32 type, const u8 *pl, u32 n)
{
	u32 seq, total = es_build(type, pl, n, &seq);

	es_port_on();
	es_port_tx(es_port_fbuf(), total);
	es_sent();
	es_port_off();                             /* FIFO reset (EL_FCR) */
	es_wipe((volatile u8 *)es_port_fbuf(), ES_FBUF_BYTES);
}

static const u8 es_zero16[16];

/* Class A: up to 3 attempts, wait doubling up to 2 ms, pause 10 ms. */
static int es_class_a(u32 type, const u8 *pl, u32 n, u32 magic)
{
	u32 w = ES_WAIT0_US, t;

	for (t = 0; t < ES_TRIES; t++) {
		if (t) {
			es_sleep_ms(ES_TRY_GAP_MS);
			w = w * 2 < ES_WAIT_MAX_US ? w * 2 : ES_WAIT_MAX_US;
		}
		if (es_xchg(type, pl, n, magic, w, ES_READ_LEN))
			return 1;
	}
	return 0;
}

/* Wait for the state: the "state" of kind (10 or 11) with a 10 ms step, one attempt each, <= 3000 ms. */
static int es_wait_state(u32 kind)
{
	u32 t0 = es_port_ms(), i;

	for (i = 0;; i++) {
		if (es_xchg(kind, es_zero16, 16, kind == ES_T_CFG ? ES_DSC1 : ES_DSU1, ES_WAIT0_US, ES_READ_LEN))
			return 1;
		if (es_port_ms() - t0 >= ES_STATUS_WAIT_MS || (i + 1) * ES_STEP_MS >= ES_STATUS_WAIT_MS)
			return 0;
		es_sleep_ms(ES_STEP_MS);
	}
}

/* S-7: return only with the window closed — without a valid reply wait 3000 + 25 ms from the last transmission. */
static void es_settle(void)
{
	u32 k;

	if (!es.open)
		return;
	for (k = 0; es_port_ms() - es.last_tx < ES_FREE_MS && k < ES_FREE_MS + 100u; k++)
		es_port_delay_us(1000);
	es.open = 0;
}

/* L2-S merge (finding no. 104): time is fresh (es_port_ms), the comparison is signed. loader.c run_menu takes now once at
 * the start of the tick, and the poll (ldr_esp_poll) in the same tick sets last_tx = es_port_ms() — later than now; the unsigned now − last_tx
 * gave a "huge" >= 3025 and the window was considered closed right after an unanswered poll (REBOOT, "Standard", start — with
 * the ESP module window possibly open, S-7). */
static int ldr_esp_nor_free(u32 now)
{
	(void)now;
	if (es.open && (int32_t)(es_port_ms() - es.last_tx) >= (int32_t)ES_FREE_MS)
		es.open = 0;
	return !es.open;
}

/* The "state" of frame 8 in es_reply (valid) — the "key held" record (ldr_key.c): words 11, 10, 2 (FRAMES.md §7). */
static void es_dsf_seen(void)
{
	const u8 *b = (const u8 *)es_reply;

	ldr_key_dsf(es_g32(b + 44), es_g32(b + 40), es_g32(b + 8));
}

static void es_take_dsu(void)
{
	es_cpy(es_dsu, (const u8 *)es_reply, ES_DSU1_LEN);
	es.have_dsu = 1;
}

/* The "state" of kind 10: class A, on failure — wait for the state. -> 1 — a valid DSU1 in es_dsu. */
static int es_read_dsu(void)
{
	if (es_class_a(ES_T_UPD, es_zero16, 16, ES_DSU1) || es_wait_state(ES_T_UPD)) {
		es_take_dsu();
		return 1;
	}
	return 0;
}

static int es_read_dsc(u8 out[ES_DSC1_LEN])
{
	if (es_class_a(ES_T_CFG, es_zero16, 16, ES_DSC1) || es_wait_state(ES_T_CFG)) {
		es_cpy(out, (const u8 *)es_reply, ES_DSC1_LEN);
		return 1;
	}
	return 0;
}

/* ---- replies ---- */
static int es_fail(struct cmd_result *r, int st, u32 detail, const char *text)
{
	r->detail = (uint16_t)detail;
	r->text = text;
	return st;
}

/* ESP module refusal: detail 0x0100 | c, status by the refusal table, text — the code name. */
static int es_mod_fail(struct cmd_result *r, u32 c)
{
	int st;

	switch (c) {
	case 1: case 2: case 19:
		st = E_BUSY;
		break;
	case 4: case 6: case 7: case 8: case 9: case 12: case 15:
		st = E_BAD_ARG;
		break;
	default:
		st = E_STATE;
	}
	return es_fail(r, st, ED_MODULE | (c & 0xff), c < sizeof es_names / sizeof es_names[0] ? es_names[c] : "module error");
}

/* FW block (168 bytes). */
static int es_fw_block(struct cmd_result *r, u32 now)
{
	u8 *o = r->out;
	u32 i;

	for (i = 0; i < ESP_FW_LEN; i++)
		o[i] = 0;
	o[0] = (u8)eq.state;
	if (eq.state == EQ_WAIT)
		ldr_q_esp_view(now, &o[1], &o[5]);
	o[2] = (u8)eq.channel;
	o[3] = (u8)(eq.flags | (es.have_dsu ? EQF_DSU1 : 0));
	o[4] = (u8)eq.reason;
	o[6] = (u8)eq.batt;
	es_p32(o + 8, eq.len);
	es_p32(o + 12, eq.crc);
	if (es.have_dsu)
		es_cpy(o + 24, es_dsu, ES_DSU1_LEN);
	r->out_len = ESP_FW_LEN;
	return OK;
}

/* ---- admission ---- */
static int es_admit(uint16_t cmd, struct cmd_result *r)
{
	if (es_env_mode() != LDR_MENU)
		return es_fail(r, E_STATE, ED_NOT_MENU, "factory mode or not in the menu (S8 5.3.2)");
	if (es_env_busy())
		return es_fail(r, E_BUSY, ED_BUSY, "busy: app start or FPGA load in progress");
	if ((es_env_question() || eq.state == EQ_WAIT || eq.state == EQ_APPLYING || rq.state == RQ_WAIT || rq.state == RQ_SENDING) &&
	    cmd != C_ESP_STATE && cmd != C_ESP_FW_STAT && cmd != C_ESP_FACTORY_RESET_STAT &&
	    cmd != C_ESP_KEY_RELEASE)                  /* L4-B: "release the key" — also with a question on the screen */
		return es_fail(r, E_BUSY, ED_BUSY, "busy: a question is on the screen");
	return OK;
}

static int es_batt_gate(struct cmd_result *r, u32 *lv)
{
	*lv = es_env_batt();
	if (*lv == LDR_BATT_UNKNOWN)
		return es_fail(r, E_STATE, ED_BATT_UNKNOWN, "battery not measured");
	if (*lv < LDR_BATT_MIN)
		return es_fail(r, E_STATE, ED_BATT_LOW, "battery below 40%");
	return OK;
}

/* ---- ESP_STATE: 10 op 0, 11 op 0, kind 5, 8 op 0 ---- */
static int es_cmd_state(struct cmd_result *r)
{
	u8 *o = r->out;
	const u8 *b = (const u8 *)es_reply;
	u32 i, mask = 0;

	for (i = 0; i < ESP_STATE_LEN; i++)
		o[i] = 0;
	if (!es_read_dsu())
		goto out;                              /* the ESP module has been silent for more than 3 s: do not ask further */
	es_cpy(o + 8, es_dsu, ES_DSU1_LEN);
	mask |= 1;
	if (!es_read_dsc(o + 152))
		goto out;
	mask |= 2;
	if (es_class_a(ES_T_STAT5, es_zero16, 8, ES_DSS1)) {     /* 8 zero bytes */
		if (es_g32(b + 52) == ES_DLN1 && proto_crc32(b + 56, 20) == es_g32(b + 76)) {
			es_cpy(o + 224, b + 52, ES_DLN1_LEN);
			mask |= 4;
		}
	} else if (!es_wait_state(ES_T_UPD))
		goto out;
	if (es_class_a(ES_T_CMD8, es_zero16, 16, ES_DSF1)) {
		es_cpy(o + 252, b + 8, ES_DSF1_WORDS * 4);
		es_dsf_seen();                         /* L4-S return 1 (M-4): also on ESP_STATE */
		mask |= 8;
	} else
		es_wait_state(ES_T_UPD);
out:
	es_settle();
	if (!mask)
		return es_fail(r, E_STATE, ED_NO_ANSWER, "no valid answer from the ESP module");
	es_p32(o, mask);
	r->out_len = ESP_STATE_LEN;
	return OK;
}

/* ---- settings (kind 11, class B) ---- */
static int es_no_nul_printable(const u8 *s, u32 n, int printable)
{
	u32 i;
	for (i = 0; i < n; i++)
		if (!s[i] || (printable && (s[i] < 32 || s[i] == 127)))
			return 0;
	return 1;
}

/* Checks of cfg_set_home / cfg_set_ap_pass / cfg_frame11 (cfg_logic.c:25-56, 97-100) — before the frame.
 * 3.1.0, op 4 (admin password; auth_logic.c auth_pass_check AUTH_K_ADMIN_FRAME): 8…63 bytes 0x21…0x7E — the rule of frame 11
 * (FRAMES 1.7 §4; over HTTP the module takes 1…63). The module refuses no other value: neither the published first-setup password
 * nor one equal to the access-point password (FRAMES 1.7: the user chooses), so the loader does not either. */
static int es_net_ok(const u8 *p)
{
	u32 op = es_g32(p), sl = es_g32(p + 4), pl = es_g32(p + 8), i;

	if (sl > 32 || pl > 64)
		return 0;
	if (op == 1)
		return sl >= 1 && es_no_nul_printable(p + 12, sl, 0) && (pl == 0 || pl >= 8) && es_no_nul_printable(p + 44, pl, 1);
	if (op == 4) {
		for (i = 0; i < pl; i++)
			if (p[44 + i] < 0x21 || p[44 + i] > 0x7E)
				return 0;
		return pl >= 8 && pl <= 63;
	}
	return pl >= 8 && pl <= 63 && es_no_nul_printable(p + 44, pl, 1);
}

/* Is the network name in DSC1 (+32, zero-terminated string) equal to s[0..n)? */
static int es_name_is(const u8 *dsc, const u8 *s, u32 n)
{
	return n < 36 && es_eq(dsc + 32, s, n) && dsc[32 + n] == 0;
}

/* 3.1.0. A kind 11 write (op 1…5) goes out once (class B), then: wait 2 ms, idle, ONE direct read — as ESP_RESTART. A refusal
 * that writes nothing to NVS is answered at once and is read here; a write takes tens of ms, the read then gets nothing valid (the
 * ESP module takes the two transmissions from its queue when it is done) and the outcome comes from the "state", as in 3.0.0.
 * -> the result of the ESP module (0 … 19) with its DSC1 in es_reply and the window closed, or ES_NO_DIRECT (window as es.open
 * says). The frame buffer is wiped whole (the password of op 1, 2, 4). */
static u32 es_cfg_send(const u8 *pl, u32 n, u32 op)
{
	int ok = es_xchg(ES_T_CFG, pl, n, ES_DSC1, ES_WAIT_MAX_US, ES_READ_LEN);

	es_wipe((volatile u8 *)es_port_fbuf(), ES_FBUF_BYTES);
	return ok && es_reply[2] == op ? es_reply[3] : ES_NO_DIRECT;
}

/* Is the running version of the ESP module (DSU1 +108, "A.B.C…") at least 0.16.0 — the first one that knows frame 11 op 4 and 5?
 * -> 1 yes, 0 no, -1 the text is not three numbers. */
static int es_run_ge_0160(void)
{
	const u8 *s = es_dsu + 108;
	u32 v[3], i, k = 0;

	for (i = 0; i < 3; i++) {
		if (k >= 31 || s[k] < '0' || s[k] > '9')
			return -1;
		for (v[i] = 0; k < 31 && s[k] >= '0' && s[k] <= '9'; k++)
			v[i] = v[i] < 100000u ? v[i] * 10u + (s[k] - '0') : v[i];
		if (i < 2 && s[k++] != '.')
			return -1;
	}
	return v[0] > 0 || v[1] >= 16;
}

/* A refusal read directly from the ESP module after a kind 11 write. of — the DSC1 flags before the frame.
 * BAD_ARG to op 4 (return 1 of A5, N-2): from 0.16.0 it means "the value is refused" — also right after a reset, when none of
 * the flags 7…11 is set; from an older module — "unknown op". 0.16.0 as it is refuses no value that es_net_ok lets through
 * (FRAMES 1.7 §4); the branch stays for a module with a stricter rule.
 * Told apart by the flags, then by the running version; neither says — a text that is true for both. */
static int es_cfg_refused(struct cmd_result *r, u32 op, u32 c, u32 of)
{
	if (c == MR_BAD_ARG && op == 4 && !(of & CF_V16)) {
		int ge = es_run_ge_0160();

		if (ge < 0)
			return es_fail(r, E_UNSUPPORTED, ED_SETUP_UNSUPPORTED, "refused: module older than 0.16.0, or it refused the value");
		if (!ge)
			return es_fail(r, E_UNSUPPORTED, ED_SETUP_UNSUPPORTED, "not supported by this module firmware (needs 0.16.0 or newer)");
	}                                          /* op 5 does not come here: its result goes into the RST block (ldr_esp_rst_send) */
	if (c == MR_BUSY_OTHER)
		return es_fail(r, E_BUSY, ED_MODULE | MR_BUSY_OTHER, "BUSY_OTHER: module busy with another request - try again");
	/* STATE (FRAMES 1.6 §4): op 4 — no stored access-point password (never set up, locked, or reset and not restarted);
	 * op 1 — never set up, or reset and not restarted. */
	if (c == MR_STATE && op == 4)
		return es_fail(r, E_STATE, ED_MODULE | MR_STATE, "STATE: set the access-point password first (op 2)");
	if (c == MR_STATE && op == 1)
		return es_fail(r, E_STATE, ED_MODULE | MR_STATE, (of & CF_V16) ? "STATE: set the module passwords first (op 2, op 4)"
		                                                               : "STATE: restart the module first (it was reset)");
	return es_mod_fail(r, c);
}

/* op: 1, 2, 4 — ESP_NET_SET (pl — request of 108 bytes), 3 — ESP_NET_FORGET. */
static u8 es_cfg_old[ES_DSC1_LEN];             /* DSC1 before ESP_NET_SET/FORGET — at file level (L4-S return 1, S-1: MEM_READ) */

static int es_cfg(struct cmd_result *r, u32 op, const u8 *pl, u32 n)
{
	u8 *old = es_cfg_old;
	u8 *o = r->out;
	u32 st, fl, nf, of, c;

	if (!es_read_dsu()) {
		es_settle();
		return es_fail(r, E_STATE, ED_NO_ANSWER, "no valid answer from the ESP module");
	}
	st = es_dw(4);
	fl = es_dw(8);
	if (st == MS_RX || st == MS_READY || st == MS_APPLYING || (fl & MF_TRIAL))
		return es_mod_fail(r, MR_BUSY_UPDATE);           /* what the ESP module would return (upd_esp.c:158-162) */
	if (fl & MF_FPGA)
		return es_mod_fail(r, MR_BUSY_FPGA);
	if (!es_read_dsc(old)) {
		es_settle();
		return es_fail(r, E_STATE, ED_NO_ANSWER, "no valid answer from the ESP module");
	}
	of = es_g32(old + 16);
	c = es_cfg_send(pl, n, op);
	if (c != ES_NO_DIRECT && c)
		return es_cfg_refused(r, op, c, of);
	if (c == 0 && op == 4) {                       /* the ESP module itself says "stored" (a write that took under 2 ms) */
		es_cpy(o, (const u8 *)es_reply, ES_DSC1_LEN);
		r->out_len = ES_DSC1_LEN;
		return OK;
	}
	es_sleep_ms(ES_B_PAUSE_MS);
	if (!es_wait_state(ES_T_CFG)) {
		es_settle();
		return es_fail(r, E_STATE, ED_UNVERIFIED, "sent, result not verified: read ESP_STATE");
	}
	es_cpy(o, (const u8 *)es_reply, ES_DSC1_LEN);
	nf = es_g32(o + 16);
	r->out_len = ES_DSC1_LEN;
	if (op == 4) {
		/* No direct reply: the ESP module was writing (or the frame was lost). Proof of the write — a flag that changed:
		 * "admin password stored" 0 -> 1, or "changed since the start" 0 -> 1 with the password stored. Both already 1 —
		 * a replaced password is not visible in DSC1 (the PC logs in with it after the restart). */
		if ((nf & CF_ADMIN) && (!(of & CF_ADMIN) || !(of & CF_CHANGED)) && (nf & CF_CHANGED))
			return OK;
		if ((of & CF_ADMIN) && (of & CF_CHANGED) && (nf & CF_ADMIN))
			return es_fail(r, E_STATE, ED_UNVERIFIED, "admin password was already set: result not visible");
	} else if (op == 1) {
		u32 sl = es_g32(pl + 4);
		if ((of & CF_HOME) && es_name_is(old, pl + 12, sl))
			return es_fail(r, E_STATE, ED_UNVERIFIED, "network name was already set: result not visible");
		if ((nf & CF_HOME) && (nf & CF_CHANGED) && es_name_is(o, pl + 12, sl))
			return OK;
	} else if (op == 2) {
		if (of & CF_AP_SET)
			return es_fail(r, E_STATE, ED_UNVERIFIED, "AP password was already set: result not visible");
		if (nf & CF_AP_SET)
			return OK;
	} else if (!(nf & CF_HOME))
		return OK;
	return es_fail(r, E_STATE, ED_NOT_DONE, "module did not do it (state unchanged): read ESP_STATE");
}

static int es_cmd_net_set(const u8 *p, u32 n, struct cmd_result *r)
{
	u32 op;

	if (n != ES_REQ_CFG)
		return es_fail(r, E_BAD_LEN, ED_BAD_REQ, "ESP_NET_SET: 108 bytes");
	op = es_g32(p);
	if ((op != 1 && op != 2 && op != 4) || !es_net_ok(p))
		return es_fail(r, E_BAD_ARG, ED_BAD_REQ, "ESP_NET_SET: field out of range");
	return es_cfg(r, op, p, n);
}

/* ---- update (kinds 9, 10) ---- */
static int es_settled_fail(struct cmd_result *r, u32 detail, const char *text)
{
	es_settle();
	return es_fail(r, E_STATE, detail, text);
}

/* ---- 3.1.0: reset of the ESP module to NEVER SET UP (frame 11 op 5) — only after the question on the screen ----
 * RST block (80 bytes): +0 u8 state (RQ_*), +1 u8 seconds left, +2 u8 channel (always 0, USB), +3 u8 flags (RQF_*), +4 u8 reason
 * (state 7 — detail; state 6 — result of the ESP module, 255 — the settings are still stored and no result was read), +5 u8 phase
 * (0 waiting for a free screen, 1 question shown), +6, +7 0, +8 DSC1 (72; zeros without RQF_DSC1). */
static int es_rst_block(struct cmd_result *r, u32 now)
{
	u8 *o = r->out;
	u32 i;

	for (i = 0; i < ESP_RST_LEN; i++)
		o[i] = 0;
	o[0] = (u8)rq.state;
	if (rq.state == RQ_WAIT)
		ldr_q_rst_view(now, &o[1], &o[5]);
	o[2] = (u8)CH_USB;
	o[3] = (u8)rq.flags;
	o[4] = (u8)rq.reason;
	if (rq.flags & RQF_DSC1)
		es_cpy(o + 8, rq.dsc, ES_DSC1_LEN);
	r->out_len = ESP_RST_LEN;
	return OK;
}

/* ESP_FACTORY_RESET: the request. Sends nothing that changes the ESP module: reads its state and posts the question. */
static int es_cmd_rst(struct cmd_result *r, u32 now)
{
	struct esp_rq keep;
	u32 st, fl;

	if (es.rst_refused && now - es.rst_t_end < ES_COOLDOWN_MS)
		return es_fail(r, E_STATE, ED_COOLDOWN, "declined or unanswered less than 60 s ago");
	if (!es_read_dsu())
		return es_settled_fail(r, ED_NO_ANSWER, "no valid answer from the ESP module");
	st = es_dw(4);
	fl = es_dw(8);
	if (st == MS_RX || st == MS_READY || st == MS_APPLYING || (fl & MF_TRIAL))
		return es_mod_fail(r, MR_BUSY_UPDATE);
	if (fl & MF_FPGA)
		return es_mod_fail(r, MR_BUSY_FPGA);
	if (!es_read_dsc(es_cfg_old))
		return es_settled_fail(r, ED_NO_ANSWER, "no valid answer from the ESP module");
	es_cpy((u8 *)&keep, (const u8 *)&rq, sizeof rq);
	rq.state = RQ_WAIT;
	rq.reason = 0;
	rq.flags = RQF_DSC1;
	es_cpy(rq.dsc, es_cfg_old, ES_DSC1_LEN);
	if (ldr_q_rst_post(now)) {
		es_cpy((u8 *)&rq, (const u8 *)&keep, sizeof rq);
		return es_fail(r, E_BUSY, ED_BUSY, "busy: the question cannot be shown now");
	}
	return es_rst_block(r, now);
}

static const struct esp_rq *ldr_esp_rst_q(void) { return &rq; }

static void ldr_esp_rst_confirmed(void)
{
	if (rq.state == RQ_WAIT)
		rq.state = RQ_SENDING;
}

static u32 es_rst_end(u32 st, u32 reason)
{
	rq.state = st;
	rq.reason = reason;
	es_settle();
	es.poll_t = es_port_ms();
	return st;
}

static u32 ldr_esp_rst_send(u32 now)
{
	static const u8 f[16] = { 5 };              /* frame len 16: op 5, the rest 0 (FRAMES 1.6 §4) */
	u32 st, fl, of, nf, c;

	(void)now;
	if (rq.state != RQ_SENDING)                /* only after ldr_esp_rst_confirmed (confirmation on the screen) */
		return rq.state;
	es_settle();
	if (es_env_mode() != LDR_MENU)
		return es_rst_end(RQ_FAIL_COND, ED_NOT_MENU);
	if (es_env_busy())
		return es_rst_end(RQ_FAIL_COND, ED_BUSY);
	if (!es_read_dsu())
		return es_rst_end(RQ_FAIL_COND, ED_NO_ANSWER);
	st = es_dw(4);
	fl = es_dw(8);
	if (st == MS_RX || st == MS_READY || st == MS_APPLYING || (fl & MF_TRIAL))
		return es_rst_end(RQ_FAIL_MODULE, MR_BUSY_UPDATE);   /* what the ESP module would return */
	if (fl & MF_FPGA)
		return es_rst_end(RQ_FAIL_MODULE, MR_BUSY_FPGA);
	if (!es_read_dsc(rq.dsc)) {
		rq.flags = 0;
		return es_rst_end(RQ_FAIL_COND, ED_NO_ANSWER);
	}
	rq.flags = RQF_DSC1;
	of = es_g32(rq.dsc + 16);
	c = es_cfg_send(f, 16, 5);                 /* the only place where "reset" goes to the ESP module */
	if (c != ES_NO_DIRECT) {
		es_cpy(rq.dsc, (const u8 *)es_reply, ES_DSC1_LEN);
		rq.flags |= RQF_AFTER;
		return es_rst_end(c ? RQ_FAIL_MODULE : RQ_DONE, c);
	}
	es_sleep_ms(ES_B_PAUSE_MS);
	if (!es_wait_state(ES_T_CFG))
		return es_rst_end(RQ_UNVERIFIED, 0);
	es_cpy(rq.dsc, (const u8 *)es_reply, ES_DSC1_LEN);
	rq.flags |= RQF_AFTER;
	nf = es_g32(rq.dsc + 16);
	if (nf & CF_STORED)                        /* something is still stored: not done (or stopped at an erase error) */
		return es_rst_end(RQ_FAIL_MODULE, RQ_NOT_VISIBLE);
	if (of & CF_STORED)                        /* it was stored and is gone */
		return es_rst_end(RQ_DONE, 0);
	return es_rst_end(RQ_UNVERIFIED, 0);       /* nothing was stored before either: the state proves nothing */
}

/* Operator refusal (RQ_DECLINED) or silence for 60 s (RQ_TIMEOUT). Nothing was sent to the ESP module and nothing is sent now. */
static void ldr_esp_rst_refused(u32 state, u32 now)
{
	if (rq.state != RQ_WAIT || (state != RQ_DECLINED && state != RQ_TIMEOUT))
		return;
	rq.state = state;
	es.rst_refused = 1;
	es.rst_t_end = now;
}

static int es_cmd_begin(const u8 *p, u32 n, struct cmd_result *r, u32 now)
{
	u8 f[48];
	u32 len, crc, fl, lv, i;
	int st;

	if (n != 44)
		return es_fail(r, E_BAD_LEN, ED_BAD_REQ, "ESP_FW_BEGIN: 44 bytes");
	len = es_g32(p);
	crc = es_g32(p + 4);
	fl = es_g32(p + 8);
	for (i = 0; i < 32 && p[12 + i]; i++)
		;
	if ((fl & ~1u) || i == 32)
		return es_fail(r, E_BAD_ARG, ED_BAD_REQ, "ESP_FW_BEGIN: flags or version");
	if (!(fl & 1) && (st = es_batt_gate(r, &lv)) != OK)
		return st;
	es_p32(f, 1);
	es_cpy(f + 4, p, 44);
	if (es_class_a(ES_T_UPD, f, 48, ES_DSU1)) {
		es_take_dsu();
		if (es_dw(3))
			return es_mod_fail(r, es_dw(3));
		return es_fw_block(r, now);
	}
	if (!es_wait_state(ES_T_UPD))
		return es_settled_fail(r, ED_UNVERIFIED, "sent, result not verified: read ESP_STATE");
	es_take_dsu();
	i = es_dw(4);
	if ((i == MS_RX || i == MS_READY || i == MS_PROBE_RX || i == MS_PROBE_OK) && es_dw(6) == len && es_dw(7) == crc &&
	    !(es_dw(8) & MF_PROBE) == !(fl & 1))
		return es_fw_block(r, now);
	return es_fail(r, E_STATE, ED_UNVERIFIED, "sent, result not verified: read ESP_STATE");
}

static int es_cmd_data(const u8 *p, u32 n, struct cmd_result *r, u32 now)
{
	u32 st;

	if (n < 13 || n > 12 + ES_PIECE_MAX)
		return es_fail(r, E_BAD_LEN, ED_BAD_REQ, "ESP_FW_DATA: 1...4064 bytes of data");
	es_send_once(ES_T_PIECE, p, n);              /* no pause after kind 9 */
	if (!es_wait_state(ES_T_UPD))
		return es_settled_fail(r, ED_UNVERIFIED, "sent, result not verified: read ESP_STATE");
	es_take_dsu();
	st = es_dw(4);
	if (st == MS_FAILED)
		return es_fail(r, E_STATE, ED_MODULE | (es_dw(17) & 0xff),
		               es_dw(17) < sizeof es_names / sizeof es_names[0] ? es_names[es_dw(17)] : "module error");
	if (st != MS_RX && st != MS_PROBE_RX && st != MS_READY && st != MS_PROBE_OK)
		return es_fail(r, E_STATE, ED_NO_IMAGE, "no image being received");
	return es_fw_block(r, now);
}

/* The image in es_dsu (len +24, crc +28, version +76) was already refused by the operator or by silence — "the question is not repeated". */
static int es_declined(void)
{
	u32 i;

	for (i = 0; i < es.decl_n; i++)
		if (es.decl[i].len == es_dw(6) && es.decl[i].crc == es_dw(7) && es_eq(es.decl[i].ver, es_dsu + 76, 32))
			return 1;
	return 0;
}

/* The question record from es_dsu. */
static void es_q_fill(u32 channel, u32 flags, u32 lv)
{
	eq.state = EQ_WAIT;
	eq.channel = channel;
	eq.flags = flags;
	eq.reason = 0;
	eq.batt = lv;
	eq.len = es_dw(6);
	eq.crc = es_dw(7);
	eq.src = es_dw(18);
	es_cpy(eq.ver, es_dsu + 76, 32);
	eq.run_known = !!(es_dw(8) & MF_RUN);
	eq.run_len = es_dw(9);
	eq.run_crc = es_dw(10);
	es_cpy(eq.run_ver, es_dsu + 108, 32);
}

static int es_cmd_apply(const u8 *p, u32 n, struct cmd_result *r, u32 now)
{
	struct esp_q keep;
	u32 lv;
	int st;

	if (n != 8)
		return es_fail(r, E_BAD_LEN, ED_BAD_REQ, "ESP_FW_APPLY: 8 bytes");
	if ((st = es_batt_gate(r, &lv)) != OK)
		return st;
	if (!es_read_dsu())
		return es_settled_fail(r, ED_NO_ANSWER, "no valid answer from the ESP module");
	if (es_dw(4) != MS_READY)
		return es_fail(r, E_STATE, ED_NO_IMAGE, "no image waiting to be applied");
	if (es_dw(6) != es_g32(p) || es_dw(7) != es_g32(p + 4))
		return es_fail(r, E_STATE, ED_WRONG_IMAGE, "image length/CRC differ from the module's");
	if (es_declined())
		return es_fail(r, E_STATE, ED_DECLINED, "this image was declined: not asked again until reboot");
	if (es.refused && now - es.t_end < ES_COOLDOWN_MS)
		return es_fail(r, E_STATE, ED_COOLDOWN, "declined or unanswered less than 60 s ago");
	es_cpy((u8 *)&keep, (const u8 *)&eq, sizeof eq);
	es_q_fill(CH_USB, 0, lv);
	if (ldr_q_esp_post(CH_USB, now)) {
		es_cpy((u8 *)&eq, (const u8 *)&keep, sizeof eq);
		return es_fail(r, E_BUSY, ED_BUSY, "busy: the question cannot be shown now");
	}
	return es_fw_block(r, now);
}

static int es_cmd_confirm(struct cmd_result *r, u32 now)
{
	static const u8 f[16] = { 3 };
	u8 rv[32];
	u32 rl, rc;

	if (!es_read_dsu())
		return es_settled_fail(r, ED_NO_ANSWER, "no valid answer from the ESP module");
	if (!(es_dw(8) & MF_TRIAL))
		return es_mod_fail(r, MR_NOTHING);
	/* 3.1.0 (FRAMES 1.6, return 2 of A2): a trial firmware that started LOCKED answers STATE to "confirm" — nobody could log in
	 * to it. Seen in DSC1 (flag 9) before the frame: nothing is sent. DSC1 not read — as 3.0.0 (the outcome by the state). */
	if (es_class_a(ES_T_CFG, es_zero16, 16, ES_DSC1) && (es_reply[4] & CF_LOCKED))
		return es_fail(r, E_STATE, ED_LOCKED, "module is LOCKED: not confirmed, old firmware returns in 300 s");
	if (es.open)
		es_wait_state(ES_T_UPD);                   /* DSC1 not read: close the window before the class B frame */
	es_cpy(rv, es_dsu + 108, 32);
	rl = es_dw(9);
	rc = es_dw(10);
	es_send_once(ES_T_UPD, f, 16);
	es_sleep_ms(ES_B_PAUSE_MS);
	if (!es_wait_state(ES_T_UPD))
		return es_settled_fail(r, ED_UNVERIFIED, "sent, result not verified: read ESP_STATE");
	es_take_dsu();
	if (es_dw(8) & MF_TRIAL)
		return es_fail(r, E_STATE, ED_UNVERIFIED, "still on trial: result not verified");
	if (es_dw(9) != rl || es_dw(10) != rc || !es_eq(es_dsu + 108, rv, 32))
		return es_fail(r, E_STATE, ED_ROLLED_BACK, "module went back to the old firmware");
	return es_fw_block(r, now);
}

static int es_cmd_cancel(struct cmd_result *r, u32 now)
{
	static const u8 f[16] = { 4 };

	if (es_class_a(ES_T_UPD, f, 16, ES_DSU1)) {
		es_take_dsu();
		return es_dw(3) ? es_mod_fail(r, es_dw(3)) : es_fw_block(r, now);
	}
	if (!es_wait_state(ES_T_UPD))
		return es_settled_fail(r, ED_UNVERIFIED, "sent, result not verified: read ESP_STATE");
	es_take_dsu();
	if (es_dw(4) == MS_IDLE)
		return es_fw_block(r, now);
	return es_fail(r, E_STATE, ED_UNVERIFIED, "sent, result not verified: read ESP_STATE");
}

static int es_cmd_restart(struct cmd_result *r)
{
	static const u8 f[16] = { 5 };              /* exactly 16 bytes: a shorter one the ESP module reads as "state" (upd_logic.c:305) */
	u32 c;

	if (!es_xchg(ES_T_UPD, f, 16, ES_DSU1, ES_WAIT_MAX_US, ES_READ_LEN) || es_g32((const u8 *)es_reply + 8) != 5) {
		if (es.open)
			es_wait_state(ES_T_UPD);
		es_settle();
		return es_fail(r, E_STATE, ED_UNVERIFIED, "restart sent, answer lost: read ESP_STATE");
	}
	c = es_reply[3];
	if (c == MR_BAD_ARG)
		return es_fail(r, E_UNSUPPORTED, ED_UNSUPPORTED, "module firmware has no restart frame (0.14.2)");
	if (c)
		return es_mod_fail(r, c);
	es_cpy(r->out, (const u8 *)es_reply, ES_DSU1_LEN);
	r->out_len = ES_DSU1_LEN;
	return OK;
}

/* ---- L4-B: "release the key" (Ch-008; FRAMES.md 1.5 §2, §7) ----
 * Frame 10 op 6, 16 bytes (op 6, the rest 0 — not checked by the ESP module). ESP module 0.15.0 parses it before the update logic
 * lock and answers DSU1: word 2 = 6, result 0 — always (upd_esp.c:274-283); an ESP module older than 0.15.0 — upd_frame10 `default`:
 * BAD_ARG (15), the key is not touched. It does not write flash, a repeat is harmless ("repeat — OK"), hence class A (up to 3 attempts). If the key
 * was held by the device alone (pin 6 = 0), the device goes off at once — that is the requester's decision; there may then be no reply to the PC. */
static u32 es_key_release(void)
{
	static const u8 f[16] = { 6 };

	if (es_class_a(ES_T_UPD, f, 16, ES_DSU1) && es_reply[2] == 6) {
		es_take_dsu();
		return !es_dw(3) ? KR_OK : es_dw(3) == MR_BAD_ARG ? KR_UNSUPPORTED : KR_REFUSED;
	}
	if (es.open)
		es_wait_state(ES_T_UPD);               /* window (S-7); the "release" outcome is not checked */
	return KR_NO_ANSWER;
}

/* The "state" of frame 8 (class A): words 2…11 of DSF1 into out (40 bytes; word 11 — key held — out + 36). -> 1 — valid. */
static int es_read_dsf(u8 *out)
{
	if (es_class_a(ES_T_CMD8, es_zero16, 16, ES_DSF1)) {
		es_cpy(out, (const u8 *)es_reply + 8, ES_DSF1_WORDS * 4);
		es_dsf_seen();                         /* L4-S return 1: the "key held" record — from what was read (S-2, M-4) */
		return 1;
	}
	es_wait_state(ES_T_UPD);
	return 0;
}

/* ESP_KEY_RELEASE 0x053A — OK reply of 192 bytes (author's choice, L4-B): +0 u32 flags (bit 0 — the loader had "key
 * held, no decision"; 1 — DSF1 after the command was read; 2 — by it the key is still held; 3 — the question on the screen was removed; 4 — L4-S
 * return 1, M-3: DSF1 not read, the record was removed without a check);
 * +4 u32 0; +8 DSU1 of the reply to op 6 (144); +152 words 2…11 of DSF1 after the command (40; zeros if bit 1 = 0). */
static int es_cmd_key_release(struct cmd_result *r)
{
	u8 *o = r->out;
	u32 i, fl, k, asked = (u32)ldr_key_asking();

	for (i = 0; i < ESP_KEY_LEN; i++)
		o[i] = 0;
	fl = ldr_key_held() ? 1u : 0u;
	k = es_key_release();
	if (k == KR_UNSUPPORTED)
		return es_fail(r, E_UNSUPPORTED, ED_KEY_UNSUPPORTED, "module firmware cannot release the key (< 0.15.0)");
	if (k == KR_REFUSED)
		return es_mod_fail(r, es_dw(3));
	if (k == KR_NO_ANSWER)
		return es_settled_fail(r, ED_UNVERIFIED, "key release sent, answer lost: read ESP_STATE");
	es_cpy(o + 8, es_dsu, ES_DSU1_LEN);
	if (es_read_dsf(o + 152)) {                /* the record — from what was read (es_dsf_seen) */
		fl |= 2;
		if (es_g32(o + 152 + 36))
			fl |= 4;
	} else {
		ldr_key_released_unverified();         /* M-3: removed, but noted */
		fl |= 16;
	}
	if (asked && !ldr_key_asking())
		fl |= 8;
	es_p32(o, fl);
	r->out_len = ESP_KEY_LEN;
	return OK;
}

/* The operator's "POWER OFF" decision on the key question (ldr_key.c). */
static u32 ldr_esp_key_release_send(u32 now)
{
	u8 dsf[ES_DSF1_WORDS * 4];
	u32 k;

	(void)now;
	es_settle();
	k = es_key_release();
	if (k == KR_OK && !es_read_dsf(dsf))       /* read — the record from it (es_dsf_seen); not read — M-3 */
		ldr_key_released_unverified();
	es_settle();
	es.poll_t = es_port_ms();
	es.poll_on = 1;
	return k;
}

/* ---- question: called by the screen part (ldr_espq.c) ---- */
static const struct esp_q *ldr_esp_q(void) { return &eq; }

static void ldr_esp_q_confirmed(void)
{
	if (eq.state == EQ_WAIT)
		eq.state = EQ_APPLYING;
}

static u32 es_apply_end(u32 st, u32 reason)
{
	eq.state = st;
	eq.reason = reason;
	es_settle();
	return st;
}

static u32 ldr_esp_apply_send(u32 now)
{
	u8 f[16];
	u32 lv, st;

	(void)now;
	if (eq.state != EQ_APPLYING)               /* only after ldr_esp_q_confirmed (confirmation on the screen) */
		return eq.state;
	es_settle();
	lv = es_env_batt();
	if (es_env_mode() != LDR_MENU)
		return es_apply_end(EQ_FAIL_COND, ED_NOT_MENU);
	if (es_env_busy())
		return es_apply_end(EQ_FAIL_COND, ED_BUSY);
	if (lv == LDR_BATT_UNKNOWN)
		return es_apply_end(EQ_FAIL_COND, ED_BATT_UNKNOWN);
	if (lv < LDR_BATT_MIN)
		return es_apply_end(EQ_FAIL_COND, ED_BATT_LOW);
	if (!es_read_dsu())
		return es_apply_end(EQ_FAIL_COND, ED_NO_ANSWER);
	if (es_dw(4) != MS_READY)
		return es_apply_end(EQ_FAIL_COND, ED_NO_IMAGE);
	if (es_dw(6) != eq.len || es_dw(7) != eq.crc || es_dw(18) != eq.src || !es_eq(es_dsu + 76, eq.ver, 32))
		return es_apply_end(EQ_FAIL_COND, ED_WRONG_IMAGE);
	es_p32(f, 2);
	es_p32(f + 4, eq.len);
	es_p32(f + 8, eq.crc);
	es_p32(f + 12, 0);
	es_send_once(ES_T_UPD, f, 16);             /* the only place where "apply" goes to the ESP module */
	es_sleep_ms(ES_B_PAUSE_MS);
	if (!es_wait_state(ES_T_UPD))
		return es_apply_end(EQ_UNVERIFIED, 0);
	es_take_dsu();
	st = es_dw(4);
	if (st == MS_APPLYING || (st == MS_IDLE && (es_dw(8) & MF_TRIAL) && es_eq(es_dsu + 108, eq.ver, 32)))
		return es_apply_end(EQ_DONE, 0);
	return es_apply_end(EQ_FAIL_MODULE, st == MS_FAILED ? es_dw(17) : (es_dw(8) & MF_FPGA) ? 1u : 255u);
}

static void ldr_esp_q_refused(u32 state, u32 now)
{
	static const u8 f[16] = { 4 };

	if (eq.state != EQ_WAIT || (state != EQ_DECLINED && state != EQ_TIMEOUT))
		return;
	es_settle();
	eq.state = state;
	es.refused = 1;
	es.t_end = now;
	es.decl[es.decl_next].len = eq.len;
	es.decl[es.decl_next].crc = eq.crc;
	es_cpy(es.decl[es.decl_next].ver, eq.ver, 32);
	es.decl_next = (es.decl_next + 1) % ES_DECL_MAX;
	if (es.decl_n < ES_DECL_MAX)
		es.decl_n++;
	if (es_class_a(ES_T_UPD, f, 16, ES_DSU1)) {
		if (!es_g32((const u8 *)es_reply + 12) && es_g32((const u8 *)es_reply + 16) == MS_IDLE)
			eq.flags |= EQF_DROPPED;
	} else if (es_wait_state(ES_T_UPD) && es_g32((const u8 *)es_reply + 16) == MS_IDLE)
		eq.flags |= EQF_DROPPED;
	es_settle();
	es.poll_t = es_port_ms();
}

/* ---- menu poll ---- */
static void ldr_esp_menu_enter(void)
{
	es.dsf_due = 1;
	es.poll_on = 0;                            /* the first poll — at once (the window as is: ldr_esp_poll waits for it to close) */
}

static void ldr_esp_poll(u32 now)
{
	u32 lv;

	if (!ldr_esp_nor_free(now) || eq.state == EQ_WAIT || eq.state == EQ_APPLYING || rq.state == RQ_WAIT ||
	    rq.state == RQ_SENDING || es_env_mode() != LDR_MENU || es_env_busy() || es_env_question())
		return;
	if (es.poll_on && (int32_t)(now - es.poll_t) < (int32_t)(es.poll_fails >= ES_POLL_FAILS ? ES_POLL_SLOW_MS : ES_POLL_MS))
		return;                                /* signed: poll_t (es_port_ms after a command) may be later than the tick's now */
	es.poll_on = 1;
	es.poll_t = now;
	/* L4-S return 1 (S-2, M-4): the first poll in the menu and, while the "key held" record stands, every second one — the "state" of frame 8
	 * (word 11 — key held), by the same single exchange without repeats and with the same window and failure accounting */
	if (es.dsf_due || (ldr_key_held() && es.dsf_turn)) {
		es.dsf_turn = 0;
		if (!es_xchg(ES_T_CMD8, es_zero16, 16, ES_DSF1, ES_WAIT0_US, ES_READ_LEN)) {
			if (es.poll_fails < 0xffffu)
				es.poll_fails++;
			es.poll_t = es.last_tx + ES_FREE_MS;
			return;
		}
		es.poll_fails = 0;
		es.poll_seen = 1;
		es.dsf_due = 0;
		es_dsf_seen();
		return;
	}
	es.dsf_turn = 1;
	if (!es_xchg(ES_T_UPD, es_zero16, 16, ES_DSU1, ES_WAIT0_US, ES_READ_LEN)) {   /* one exchange, no repeats */
		if (es.poll_fails < 0xffffu)
			es.poll_fails++;
		es.poll_t = es.last_tx + ES_FREE_MS;   /* L2-S rework 1 (N-1): the period is from the window close, not from the transmission: */
		return;                                /* between unanswered polls NOR is free >= 1 s (10 s after 8 failures) */
	}
	es.poll_fails = 0;
	es.poll_seen = 1;
	es_cpy(es_dsu, (const u8 *)es_reply, ES_DSU1_LEN);
	if (es_dw(4) != MS_READY || es_dw(18) != 2 || es_declined())
		return;
	if (es.refused && now - es.t_end < ES_COOLDOWN_MS)
		return;
	lv = es_env_batt();                        /* the window is closed by a valid reply */
	if (lv == LDR_BATT_UNKNOWN || lv < LDR_BATT_MIN)
		return;                                /* the question is not posted, the image waits; the check — on every poll */
	{
		struct esp_q keep;

		es_cpy((u8 *)&keep, (const u8 *)&eq, sizeof eq);
		es_q_fill(CH_WIFI, EQF_POLL, lv);
		if (ldr_q_esp_post(CH_WIFI, now))
			es_cpy((u8 *)&eq, (const u8 *)&keep, sizeof eq);
	}
}

/* 2.6.0 (menu design §8): the ESP module as the menu header shows it — only from the menu poll above, no frames of its own.
 * -> ES_SEEN_WAIT ("ESP ..."), ES_SEEN_OK (the last poll was answered), ES_SEEN_ABSENT (ES_POLL_FAILS or more polls in a row
 * unanswered — the threshold that slows the poll to 10 s — and more than AE_BOOT_WAIT_MS since power-on). Between an answer and
 * the 8th failure in a row — "waiting" again: the module may be restarting. */
static u32 ldr_esp_seen(u32 now)
{
	if (es.poll_fails >= ES_POLL_FAILS && now > ES_BOOT_WAIT_MS)
		return ES_SEEN_ABSENT;
	return es.poll_seen && !es.poll_fails ? ES_SEEN_OK : ES_SEEN_WAIT;
}

/* ---- dispatcher (from proto_cmd, before ldr_gate: own admission) ---- */
static int es_dispatch(uint16_t cmd, const u8 *p, u32 n, struct cmd_result *r, u32 now)
{
	int st;

	if (cmd > C_ESP_LAST_USED)
		return E_UNKNOWN_CMD;
	es_settle();                               /* window of an unanswered poll: the environment — only when closed */
	st = es_admit(cmd, r);
	if (st != OK)
		return st;
	es.have_dsu = 0;
	switch (cmd) {
	case C_ESP_STATE:
		return n ? es_fail(r, E_BAD_LEN, ED_BAD_REQ, "empty request") : es_cmd_state(r);
	case C_ESP_NET_SET:
		return es_cmd_net_set(p, n, r);
	case C_ESP_NET_FORGET: {
		static const u8 f[16] = { 3 };
		return n ? es_fail(r, E_BAD_LEN, ED_BAD_REQ, "empty request") : es_cfg(r, 3, f, 16);
	}
	case C_ESP_FW_BEGIN:
		return es_cmd_begin(p, n, r, now);
	case C_ESP_FW_DATA:
		return es_cmd_data(p, n, r, now);
	case C_ESP_FW_APPLY:
		return es_cmd_apply(p, n, r, now);
	case C_ESP_FW_CONFIRM:
		return n ? es_fail(r, E_BAD_LEN, ED_BAD_REQ, "empty request") : es_cmd_confirm(r, now);
	case C_ESP_FW_STAT:
		if (n)
			return es_fail(r, E_BAD_LEN, ED_BAD_REQ, "empty request");
		es_read_dsu();
		es_settle();
		return es_fw_block(r, now);
	case C_ESP_RESTART:
		return n ? es_fail(r, E_BAD_LEN, ED_BAD_REQ, "empty request") : es_cmd_restart(r);
	case C_ESP_FW_CANCEL:
		return n ? es_fail(r, E_BAD_LEN, ED_BAD_REQ, "empty request") : es_cmd_cancel(r, now);
	case C_ESP_KEY_RELEASE:                    /* L4-B */
		return n ? es_fail(r, E_BAD_LEN, ED_BAD_REQ, "empty request") : es_cmd_key_release(r);
	case C_ESP_FACTORY_RESET:                  /* 3.1.0: the request — the question on the screen */
		return n ? es_fail(r, E_BAD_LEN, ED_BAD_REQ, "empty request") : es_cmd_rst(r, now);
	case C_ESP_FACTORY_RESET_STAT:             /* 3.1.0: no exchange with the ESP module */
		return n ? es_fail(r, E_BAD_LEN, ED_BAD_REQ, "empty request") : es_rst_block(r, now);
	}
	return E_UNKNOWN_CMD;
}

/* Copies of an ESP_NET_SET request (password of op 1, 2, 4). */
static void es_wipe_request(const u8 *p, u32 n)
{
	es_wipe((volatile u8 *)p, n);              /* p points into lin (proto.c) — wiped through a non-const pointer */
	es_wipe((volatile u8 *)es_port_fbuf(), ES_FBUF_BYTES);
	es_env_wipe_secret();
}

static void ldr_esp_refused_early(uint16_t cmd, const u8 *p, u32 n)
{
	if (cmd == C_ESP_NET_SET)
		es_wipe_request(p, n);
}

static int proto_esp_cmd(uint16_t cmd, const u8 *p, u32 n, struct cmd_result *r, u32 now)
{
	int st = es_dispatch(cmd, p, n, r, now);

	es_settle();                               /* S-7: the PC reply — only with the window closed */
	if (cmd == C_ESP_NET_SET)                  /* request copies — wiped on any exit */
		es_wipe_request(p, n);
	es.poll_t = es_port_ms();
	es.poll_on = 1;
	return st;
}
