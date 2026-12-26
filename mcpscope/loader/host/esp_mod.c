/* ESP module model for the L2-A tests (mcpscope loader): the real ESP module code 0.14.2 — mcpscope/esp/main/upd_logic.c and
 * cfg_logic.c, built for the PC WITHOUT CHANGES (boundary, rule 2.3) — behind the SPI channel reply window model.
 * Window model (spilink.c:28, 370-406, 572-621; modeled after a separate wait-state model script):
 *  - CPU transfers arrive at the moments of transfer end; the channel task processes them in order; while it is busy
 *    processing a frame, transfers go into the driver queue (Q buffers), extra ones are lost;
 *  - frame (magic DSL1): wrong length or CRC-32 — dropped silently, the window is not touched; kinds 9–11 first close the window
 *    of the previous reply; kinds 5, 8, 10, 11 open the window after processing (skip = 1, 20 ms timer); kind 9 does not open a window;
 *  - a non-frame with the window open: the first one — idle (skip), the second one — a read, closes the window; outside the window — nothing;
 *  - MISO at the moment a read starts is driven by the ESP module only if the window is open (task free, opened and not closed): then
 *    the reply bytes of the frame that opened the window are returned; otherwise — zeros.
 * What the model does NOT reproduce: exact processing time (parameters), DMA and the "freshness" of the reply buffer,
 * the HTTP lock upd_lock (except injected refusals), ESP module sleep, the exact kind 8 reply (DSF1 — constant words),
 * s_changed of cfg_logic.c on ESP module restart (lives as long as the process). Kind 10 op 5 of ESP module 0.14.3 — a model per the ESP module spec
 * (there is no 0.14.3 code), enabled by mod_cfg(M_V0143, 1).
 * L4-B (the models did not know op 5/6): kind 10 op 6 "release the key" of ESP module 0.15.0 — a model per the code upd_esp.c:274-283
 * (upd_sl_frame: before the update logic lock, btn_cmd_release, reply upd_reply(seq, 6, OK)) and main.c:296-303
 * (btn_cmd_release: the key is released unconditionally); enabled by mod_cfg(M_V0150, 1). Without it op 6 goes into the real
 * upd_frame10 — `default`: BAD_ARG, as with an ESP module older than 0.15.0. Key and device: M.key (pressed), M.pin6 (the FPGA design holds pin 6);
 * released with pin6 = 0 — the device goes off (count S_POWER_OFF). Kind 8 reply (DSF1): word 2 — M.fstate, 6 — M.fresult,
 * 10 — M.fstock, 11 — M.key (FRAMES §7); other words — as before.
 * T8 (loader 3.1.0): cfg_logic.c is the code of ESP module 0.16.0 and needs auth_logic.c (start-up state, password rules, frame 11
 * op 4 and 5). By default the model answers frame 11 as an OLDER module does, so that the tests written for 0.14.2 … 0.15.0 keep
 * their meaning: op 4 and 5 — BAD_ARG, the DSC1 flags 7…9 — 0, and the module starts SET UP (a model admin password is in NVS:
 * with it op 1…3 behave as before). mod_cfg(M_V0160, 1) — frame 11 as 0.16.0 answers it. mod_start(nvs_ok) — the module starts
 * again with the NVS as it is (auth_start: the state is decided once). M_PASS_REFUSE — the module answers BAD_ARG to a password
 * write (op 2; op 4 of 0.16.0) and stores nothing: a value the loader let through and the module refuses. 0.16.0 as merged has no
 * such rule left (FRAMES 1.7 §4: "equal to the other password" and "the published password" are no longer refused), the loader
 * still tells this reply from "older than 0.16.0". M_CFG_LOCK — the settings lock is held by an HTTP request
 * (frame 11 op 1…5 answer BUSY_OTHER). A frame 11 that the module refuses writes nothing and is answered in 50 us. */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "upd_logic.h"
#include "cfg_logic.h"
#include "auth_logic.h"

#define PART 0x300000u
#define QMAX 64
#define WIN_US 20000
#define REPLY_MAX 256

/* ---------------- upd_logic / cfg_logic port ---------------- */
static uint32_t crc_tab[256];
static void crc_init(void)
{
	for (uint32_t i = 0; i < 256; i++) {
		uint32_t c = i;
		for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
		crc_tab[i] = c;
	}
}
uint32_t upd_port_crc32(uint32_t crc, const uint8_t *p, size_t n)
{
	crc = ~crc;
	while (n--) crc = crc_tab[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
	return ~crc;
}

struct nvkv { char ns[16], key[16], val[72]; int used; };

static struct {
	int64_t now;
	/* flash and firmware */
	uint8_t *part;
	uint32_t wrote, valid_len;
	int ota_open, verify_fail, setboot_fail, markvalid_fail;
	int fpga_busy, pending, boot_new;
	uint32_t run_len, run_crc, new_len, new_crc;
	char run_ver[32], new_ver[32], old_ver[32];
	uint32_t old_len, old_crc;
	int64_t trial_t0;
	int64_t restart_at, boot_until, rollback_at;
	int restarts;
	/* NVS */
	struct nvkv nv[16];
	int nvs_fail;
	/* channel */
	int silent;                     /* the ESP module does not answer (no channel power, RESET = 0): accepts nothing */
	int v0143;
	int v0150;                      /* L4-B: frame 10 op 6 (ESP module 0.15.0) */
	uint32_t key, pin6, fstate, fresult, fstock, power_off, key_cmd_rel;   /* L4-B: key, pin 6, DSF1, "device went off" */
	int v0160, cfg_lock, nvs_ok, nvs_formats;   /* T8: frame 11 of 0.16.0; settings lock held by HTTP; storage at start; formats */
	int pass_refuse;                           /* the module answers BAD_ARG to a password write (op 2, 4), storing nothing */
	int erase_fail_ap_none;                    /* the erase of "espcfg"/"ap_none" fails (the last key a reset erases) */
	uint32_t cnt_op11x[8];                      /* frame 11 by op 0…7 (cnt_op11 keeps its four) */
	int q;                          /* driver buffers */
	int64_t busy_until;
	struct ev { int64_t t; int frame; uint32_t len; uint8_t *d; } qe[QMAX];
	int qn;
	int win, skip;
	int64_t win_t;
	uint8_t reply[REPLY_MAX], prev[REPLY_MAX];   /* prev — the reply to the previous frame (for the "old reply" in the window) */
	int64_t stale_read;
	uint32_t reply_seq;
	/* counters and failures */
	uint32_t n_tx, n_frames, n_reads;
	int64_t drop_frame, nowin_frame, corrupt_read, silent_from_tx, deaf_a, deaf_b;
	uint32_t n_miso;
	uint32_t lost;
	uint32_t cnt_kind[16], cnt_op10[8], cnt_op11[4];
	int64_t delay[16][8];           /* processing time, µs: [kind][op] (op ≥ 7 — common for the kind) */
	int64_t last_window_close;
} M;

int64_t upd_port_now_us(void) { return M.now; }
bool upd_port_fpga_busy(void) { return M.fpga_busy; }
bool upd_port_flash_take(void) { return !M.fpga_busy; }
void upd_port_flash_give(void) {}
bool upd_port_pending(void) { return M.pending; }
int upd_port_trial_left_s(void) { int64_t l = 300 - (M.now - M.trial_t0) / 1000000; return l > 0 ? (int)l : 0; }
int upd_port_mark_valid(void)
{
	if (M.markvalid_fail) return -1;
	M.pending = 0;
	return 0;
}
uint32_t upd_port_part_size(void) { return PART; }
uint16_t upd_port_chip_id(void) { return 0x0017; }
bool upd_port_run_image(uint32_t *len, uint32_t *crc) { *len = M.run_len; *crc = M.run_crc; return true; }
int upd_port_ota_begin(void) { M.ota_open = 1; M.wrote = 0; return 0; }
int upd_port_ota_erase(uint32_t off) { (void)off; return 0; }
int upd_port_ota_write(const uint8_t *p, size_t n)
{
	if (M.wrote + n > PART) return -1;
	memcpy(M.part + M.wrote, p, n);
	M.wrote += (uint32_t)n;
	return 0;
}
int upd_port_ota_end(void) { M.ota_open = 0; if (M.verify_fail) return -1; M.valid_len = M.wrote; return 0; }
void upd_port_ota_abort(void) { M.ota_open = 0; M.wrote = 0; }
int upd_port_set_boot(void)
{
	if (M.setboot_fail) return -1;
	M.boot_new = 1;
	return 0;
}
void upd_port_restart(void) { M.restart_at = M.now + 500000; }
int64_t upd_port_link_since_us(void) { return 0; }
void upd_port_log(const char *fmt, ...) { (void)fmt; }

static struct nvkv *nv_find(const char *ns, const char *key)
{
	for (int i = 0; i < 16; i++)
		if (M.nv[i].used && !strcmp(M.nv[i].ns, ns) && !strcmp(M.nv[i].key, key)) return &M.nv[i];
	return NULL;
}
bool cfg_port_get(const char *ns, const char *key, char *buf, size_t len)
{
	struct nvkv *e = nv_find(ns, key);
	if (!e) return false;
	snprintf(buf, len, "%s", e->val);
	return true;
}
int cfg_port_set(const char *ns, const char *key, const char *val)
{
	if (M.nvs_fail) return -1;
	struct nvkv *e = nv_find(ns, key);
	for (int i = 0; !e && i < 16; i++)
		if (!M.nv[i].used) e = &M.nv[i];
	if (!e) return -1;
	e->used = 1;
	snprintf(e->ns, sizeof e->ns, "%s", ns);
	snprintf(e->key, sizeof e->key, "%s", key);
	snprintf(e->val, sizeof e->val, "%s", val);
	return 0;
}
int cfg_port_erase(const char *ns, const char *key)
{
	if (M.nvs_fail) return -1;
	if (M.erase_fail_ap_none && !strcmp(ns, "espcfg") && !strcmp(key, "ap_none")) return -1;
	struct nvkv *e = nv_find(ns, key);
	if (e) memset(e, 0, sizeof *e);
	return 0;
}
int cfg_port_read(const char *ns, const char *key, char *buf, size_t len)   /* T8 return 2: the model storage never fails to read */
{
	return cfg_port_get(ns, key, buf, len) ? CFG_RD_FOUND : CFG_RD_ABSENT;
}
int cfg_port_nvs_format(void)            /* T8: frame 11 op 5 without storage */
{
	if (M.nvs_fail) return -1;
	memset(M.nv, 0, sizeof M.nv);
	M.nvs_formats++;
	return 0;
}
bool cfg_port_lock(void) { return !M.cfg_lock; }   /* T8: never waits; held — an HTTP settings request is in progress */
void cfg_port_unlock(void) {}
bool cfg_port_fpga_busy(void) { return M.fpga_busy; }
bool cfg_port_flash_take(void) { return !M.fpga_busy; }
void cfg_port_flash_give(void) {}
bool cfg_port_update_busy(void)          /* like upd_esp.c:158-162 (s_ota_busy — HTTP receive — the model does not hold it) */
{
	int st = upd_state_peek();
	return M.pending || st == UPD_RX || st == UPD_READY || st == UPD_APPLYING;
}
void cfg_port_net(struct cfg_net *n) { memset(n, 0, sizeof *n); }
void cfg_port_log(const char *fmt, ...) { (void)fmt; }

/* ---------------- ESP module: start, restart ---------------- */
static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

#include "esp_tcp.c"                     /* L4-A: frames of kinds 2, 3 — TCP 5350 bridge (spilink.c:454-503) */

static void q_clear(void)
{
	for (int i = 0; i < M.qn; i++) free(M.qe[i].d);
	M.qn = 0;
}

static void mod_boot(void)               /* the ESP module started (after a restart): channel and update state — fresh */
{
	q_clear();
	M.win = 0;
	M.busy_until = M.now;
	T.tcp_on = 0;                         /* L4-A: ESP module restarted — the TCP client is disconnected, the data frame number is forgotten */
	T.d_seq = 0;
	tc_reply_on = 0;
	upd_init(M.run_ver);
	upd_refresh_run();                    /* upd_esp.c:192 (3 s after start; here — immediately) */
	auth_start(M.nvs_ok);                 /* T8: the state is decided once, at start */
}

void mod_reset(const char *run_ver, uint32_t run_len, uint32_t run_crc)
{
	uint8_t *part = M.part;
	q_clear();
	memset(&M, 0, sizeof M);
	M.part = part ? part : malloc(PART);
	crc_init();
	M.now = 5000000;
	snprintf(M.run_ver, sizeof M.run_ver, "%s", run_ver);
	M.run_len = run_len;
	M.run_crc = run_crc;
	M.q = 7;
	M.drop_frame = M.nowin_frame = M.corrupt_read = M.silent_from_tx = M.deaf_a = M.deaf_b = M.stale_read = -1;
	M.restart_at = M.boot_until = M.rollback_at = -1;
	for (int k = 0; k < 16; k++)
		for (int o = 0; o < 8; o++) M.delay[k][o] = 50;
	M.delay[9][7] = 45000;                /* sector erase + chunk write (tens of ms, not measured) */
	M.delay[3][7] = 900;                  /* L4-A: data frame to the PC — ≈ 0.9 ms (r7j esplink.c EL_FRAME_WAIT_US) */
	tcp_reset();
	M.delay[10][2] = M.delay[10][3] = 30000;   /* otadata */
	M.delay[11][1] = M.delay[11][2] = M.delay[11][3] = 30000;   /* NVS */
	M.delay[11][4] = M.delay[11][5] = 30000;
	M.nvs_ok = 1;
	cfg_port_set("espcfg", "admin_pass", "model-admin-0160");   /* T8: SET UP, as a module that works today */
	upd_init(M.run_ver);
	upd_refresh_run();
	auth_start(M.nvs_ok);
}

/* ESP module restart: after "apply" — into the new one on trial; rollback — into the previous one. The channel is silent for boot_us. */
static void do_restart(int to_new, int rollback)
{
	M.restarts++;
	if (to_new && M.boot_new) {
		memcpy(M.old_ver, M.run_ver, 32);
		M.old_len = M.run_len;
		M.old_crc = M.run_crc;
		memcpy(M.run_ver, M.new_ver, 32);
		M.run_len = M.new_len;
		M.run_crc = M.new_crc;
		M.pending = 1;
		M.trial_t0 = M.now;
		M.boot_new = 0;
	}
	if (rollback && M.pending) {
		memcpy(M.run_ver, M.old_ver, 32);
		M.run_len = M.old_len;
		M.run_crc = M.old_crc;
		M.pending = 0;
	}
	M.boot_until = M.now + 300000;
	mod_boot();
}

/* ---------------- transfer processing ---------------- */
static void win_close(int64_t at) { if (M.win) { M.win = 0; M.last_window_close = at; } }

static void win_open_after(int64_t t_end, uint64_t frame_idx)
{
	if ((int64_t)frame_idx == M.nowin_frame) return;   /* no window (flash write in progress, RESET, …) */
	M.win = 1;
	M.win_t = t_end;
	M.skip = 1;
}

static void reply_dss1(uint32_t seq)
{
	uint8_t *r = M.reply;
	memset(r, 0, REPLY_MAX);
	wr32(r, 0x31535344u); wr32(r + 4, seq); wr32(r + 8, 0); wr32(r + 12, 6); wr32(r + 16, 0); wr32(r + 20, 0);
	wr32(r + 24, 2); wr32(r + 28, 0);
	wr32(r + 32, upd_port_crc32(0, r + 4, 28));
	wr32(r + 36, 0x31545344u); wr32(r + 40, 452); wr32(r + 44, 30);
	wr32(r + 48, upd_port_crc32(0, r + 36, 12));
	/* L2-S: DLN1 at rest, as with the ESP module at work (lines.c ln_sl_status): reset (GPIO 0) = 1, line outputs not enabled (+8 = 0) —
	 * otherwise the PC installer (tools/l2, step 1 of the ESP module spec install procedure) rightly refuses; it was 0x1234 / 0x8 (the L2-A tests do not check the values) */
	wr32(r + 52, 0x314E4C44u); wr32(r + 56, 0x00001235u); wr32(r + 60, 0x00000000u); wr32(r + 64, 0x10u); wr32(r + 68, 0x28u);
	wr32(r + 72, 0);
	wr32(r + 76, upd_port_crc32(0, r + 56, 20));
}

static void reply_dsf1(uint32_t seq)
{
	uint8_t *r = M.reply;
	memset(r, 0, REPLY_MAX);
	wr32(r, 0x31465344u); wr32(r + 4, seq);
	for (int i = 2; i < 12; i++)
		wr32(r + 4 * i, (uint32_t)(i == 2 ? M.fstate : i == 6 ? M.fresult : i == 7 ? 0x00000901u : i == 10 ? M.fstock :
		                           i == 11 ? M.key : 0));
	wr32(r + 48, upd_port_crc32(0, r + 4, 44));
}

/* A frame at moment s; returns the processing time. */
static int64_t do_frame(int64_t s, uint8_t *b, uint32_t n)
{
	uint32_t seq = rd32(b + 4), type = rd32(b + 8), len = rd32(b + 12);
	uint64_t idx = M.n_frames++;
	int64_t d;
	if (len + 20 > n || len > 8192 - 20) return 0;
	if ((int64_t)idx == M.drop_frame || upd_port_crc32(0, b + 16, len) != rd32(b + 16 + len)) return 0;  /* silently */
	uint8_t *p = b + 16;
	if (type < 16) M.cnt_kind[type]++;
	if (type == 5 || type == 8 || type == 10 || type == 11) memcpy(M.prev, M.reply, REPLY_MAX);
	uint32_t op = len >= 4 ? rd32(p) : 0;
	if (type == 10 && len < 16) op = 0;
	d = M.delay[type < 16 ? type : 0][op < 7 && type != 9 && type != 2 && type != 3 ? op : 7];
	if (type == 2 && len == 8) {           /* L4-A: Wi-Fi channel request — "DSR1" reply in its own buffer (esp_tcp.c) */
		win_close(s);
		tc_frame2(p, seq);
		win_open_after(s + d, idx);
		return d;
	}
	if (type == 3) { tc_frame3(p, seq, len); return d; }   /* L4-A: data to the PC; no window */
	if (type == 5 || type == 8 || type == 10 || type == 11) tc_reply_on = 0;
	if (type == 9 || type == 10 || type == 11) {
		win_close(s);
		M.now = s;
		if (type == 9) {
			upd_frame9(p, len);
			return d;
		}
		if (type == 10) {
			if (op < 8) M.cnt_op10[op]++;
			if (op == 3 && M.v0160 && auth_state_now() == AUTH_LOCKED) {   /* T8 return 2 (upd_esp.c upd_sl_frame): a LOCKED trial is not confirmed */
				upd_reply(M.reply, seq, 3, UPD_E_STATE);
				d = 50;
			} else if (op == 6 && M.v0150) {      /* L4-B: upd_esp.c:276-283 (before the lock), main.c:296-303 */
				uint32_t was = M.key;
				M.key = 0;
				if (was) M.key_cmd_rel++;
				if (was && !M.pin6) M.power_off++;   /* the key alone held the device — the device powers off (the requester's decision) */
				upd_reply(M.reply, seq, 6, 0);
			} else if (op == 5 && M.v0143) {      /* model per the ESP module spec (since 0.14.3) */
				int st = upd_state_peek(), r = 0;
				if (st == UPD_RX || st == UPD_READY || st == UPD_APPLYING || st == UPD_PROBE_RX || st == UPD_PROBE_OK ||
				    M.pending)
					r = UPD_E_BUSY_UPDATE;
				else if (M.fpga_busy)
					r = UPD_E_BUSY_FPGA;
				upd_reply(M.reply, seq, 5, r);
				if (!r) M.restart_at = s + d + 500000;
			} else {
				upd_frame10(p, len, seq, M.reply);
				if (M.restart_at == s + 500000) M.restart_at += d;   /* restart — not earlier than 0.5 s after the reply */
				if (op == 2 && upd_state_peek() == UPD_APPLYING) {   /* "apply" accepted: what will start */
					M.new_len = rd32(p + 4);
					M.new_crc = rd32(p + 8);
					memcpy(M.new_ver, M.reply + 76, 32);
				}
			}
		} else {
			if (op < 4) M.cnt_op11[op]++;
			if (op < 8) M.cnt_op11x[op]++;
			int refuse = M.pass_refuse && (op == 2 || (op == 4 && M.v0160));
			if ((!M.v0160 && (op == 4 || op == 5)) || refuse) wr32(p, 99);   /* older than 0.16.0: an unknown op — BAD_ARG, nothing wiped */
			cfg_frame11(p, len, seq, M.reply);
			if (!M.v0160 || refuse) {      /* … and its reply: the op as sent; older than 0.16.0 — no flags 7…9 */
				wr32(M.reply + 8, op);
				if (!M.v0160) wr32(M.reply + 16, rd32(M.reply + 16) & ~0x380u);
				wr32(M.reply + 68, upd_port_crc32(0, M.reply + 4, 64));
			}
			if (rd32(M.reply + 12) && rd32(M.reply + 12) != UPD_E_WRITE) d = 50;   /* refused before any write */
		}
		win_open_after(s + d, idx);
		return d;
	}
	if (type == 5) { win_close(s); reply_dss1(seq); win_open_after(s + d, idx); return d; }
	if (type == 8) { win_close(s); reply_dsf1(seq); win_open_after(s + d, idx); return d; }
	return d;
}

static void do_nonframe(int64_t s)
{
	if (M.win && s >= M.win_t && s < M.win_t + WIN_US) {
		if (M.skip) M.skip--;
		else { win_close(s); M.n_reads++; }
	}
}

/* Process everything the channel task starts no later than t; restart events. */
static void run_to(int64_t t)
{
	for (;;) {
		int64_t next_ev = M.qn ? (M.qe[0].t > M.busy_until ? M.qe[0].t : M.busy_until) : INT64_MAX;
		int64_t next_sys = INT64_MAX;
		if (M.win && M.win_t + WIN_US < next_sys) next_sys = M.win_t + WIN_US;
		if (M.restart_at >= 0 && M.restart_at < next_sys) next_sys = M.restart_at;
		if (M.rollback_at >= 0 && M.rollback_at < next_sys) next_sys = M.rollback_at;
		if (M.boot_until >= 0 && M.boot_until < next_sys) next_sys = M.boot_until;
		int64_t nx = next_ev < next_sys ? next_ev : next_sys;
		if (nx > t) break;
		if (next_sys <= next_ev) {
			if (M.win && M.win_t + WIN_US == next_sys) { win_close(next_sys); continue; }
			M.now = next_sys;
			if (M.restart_at == next_sys) { M.restart_at = -1; do_restart(1, 0); continue; }
			if (M.rollback_at == next_sys) { M.rollback_at = -1; do_restart(0, 1); continue; }
			if (M.boot_until == next_sys) { M.boot_until = -1; continue; }
			continue;
		}
		struct ev e = M.qe[0];
		memmove(M.qe, M.qe + 1, sizeof(M.qe[0]) * (size_t)(--M.qn));
		M.now = next_ev;
		if (e.frame) M.busy_until = next_ev + do_frame(next_ev, e.d, e.len);
		else do_nonframe(next_ev), M.busy_until = next_ev;
		free(e.d);
	}
	if (t > M.now) M.now = t;
}

static int mod_deaf(void)
{
	return M.silent || M.boot_until >= 0 || (M.silent_from_tx >= 0 && (int64_t)M.n_tx >= M.silent_from_tx) ||
	       ((int64_t)M.n_tx >= M.deaf_a && (int64_t)M.n_tx < M.deaf_b);
}

/* ---------------- CPU side ---------------- */
void mod_advance(int64_t us) { run_to(M.now + us); }
int64_t mod_now(void) { return M.now; }

/* A transfer ended now: a frame (data — the transfer bytes) or a non-frame (data = NULL). */
void mod_tx(const uint8_t *data, uint32_t n)
{
	run_to(M.now);
	int deaf = mod_deaf();
	M.n_tx++;
	if (deaf) return;
	if (M.qn >= M.q || M.qn >= QMAX) { M.lost++; return; }                   /* no armed buffers */
	struct ev *e = &M.qe[M.qn++];
	e->t = M.now;
	e->frame = data && n >= 16 && rd32(data) == 0x314c5344u;
	e->len = e->frame ? n : 0;
	e->d = e->frame ? malloc(n) : NULL;
	if (e->frame) memcpy(e->d, data, n);
	run_to(M.now);
}

/* What the CPU reads on MISO when starting a read now. */
void mod_miso(uint8_t *out, uint32_t n)
{
	run_to(M.now);
	memset(out, 0, n);
	int driven = !mod_deaf() && M.win && M.win_t <= M.now && M.now < M.win_t + WIN_US && M.busy_until <= M.now;
	if (driven && tc_reply_on) memcpy(out, tc_reply, n < TC_REPLY ? n : TC_REPLY);   /* L4-A: reply to kind 2 */
	else if (driven) memcpy(out, M.reply, n < REPLY_MAX ? n : REPLY_MAX);
	if ((int64_t)M.n_miso == M.corrupt_read) out[8] ^= 0x55;
	if ((int64_t)M.n_miso == M.stale_read) memcpy(out, M.prev, n < REPLY_MAX ? n : REPLY_MAX);   /* valid but old */
	M.n_miso++;
}

/* S-7, physics: the window is open now or will open (a frame in the queue or being processed). */
int mod_window_risk(void)
{
	run_to(M.now);
	if (M.win && M.now < M.win_t + WIN_US) return 1;
	for (int i = 0; i < M.qn; i++) if (M.qe[i].frame) return 1;
	return 0;
}

/* ---------------- configuration and reading from tests ---------------- */
enum { M_SILENT = 1, M_V0143, M_Q, M_FPGA, M_NVS_FAIL, M_VERIFY_FAIL, M_SETBOOT_FAIL, M_DROP_FRAME, M_NOWIN_FRAME,
       M_CORRUPT_READ, M_SILENT_FROM_TX, M_ROLLBACK_IN_US, M_MARKVALID_FAIL, M_PENDING, M_STALE_READ,
       M_V0150, M_KEY, M_PIN6, M_FSTATE, M_FRESULT, M_FSTOCK,     /* L4-B: 16…21 */
       M_V0160, M_CFG_LOCK,                                      /* T8: 22, 23 */
       M_PASS_REFUSE, M_ERASE_FAIL_AP_NONE };                    /* 24, 25 */
void mod_cfg(int what, int64_t v)
{
	switch (what) {
	case M_SILENT: M.silent = (int)v; break;
	case M_V0143: M.v0143 = (int)v; break;
	case M_Q: M.q = (int)v; break;
	case M_FPGA: M.fpga_busy = (int)v; break;
	case M_NVS_FAIL: M.nvs_fail = (int)v; break;
	case M_VERIFY_FAIL: M.verify_fail = (int)v; break;
	case M_SETBOOT_FAIL: M.setboot_fail = (int)v; break;
	case M_DROP_FRAME: M.drop_frame = v; break;               /* frame number from the start (mod_stat S_FRAMES) */
	case M_NOWIN_FRAME: M.nowin_frame = v; break;
	case M_CORRUPT_READ: M.corrupt_read = v; break;
	case M_SILENT_FROM_TX: M.silent_from_tx = v; break;        /* from transfer no. v (S_TX) the ESP module is deaf */
	case M_ROLLBACK_IN_US: M.rollback_at = M.now + v; break;
	case M_MARKVALID_FAIL: M.markvalid_fail = (int)v; break;
	case M_PENDING: M.pending = (int)v; M.trial_t0 = M.now; break;
	case M_STALE_READ: M.stale_read = v; break;
	case M_V0150: M.v0150 = (int)v; break;
	case M_KEY: M.key = (uint32_t)v; break;
	case M_PIN6: M.pin6 = (uint32_t)v; break;
	case M_FSTATE: M.fstate = (uint32_t)v; break;
	case M_FRESULT: M.fresult = (uint32_t)v; break;
	case M_FSTOCK: M.fstock = (uint32_t)v; break;
	case M_V0160: M.v0160 = (int)v; break;
	case M_CFG_LOCK: M.cfg_lock = (int)v; break;
	case M_PASS_REFUSE: M.pass_refuse = (int)v; break;
	case M_ERASE_FAIL_AP_NONE: M.erase_fail_ap_none = (int)v; break;
	}
}
void mod_deaf_range(int64_t a, int64_t b) { M.deaf_a = a; M.deaf_b = b; }   /* deaf for transfers no. a … b−1 */
void mod_delay(int kind, int op, int64_t us) { M.delay[kind & 15][op & 7] = us; }

enum { S_TX = 0, S_FRAMES, S_READS, S_LOST, S_STATE, S_RXNEXT, S_PENDING, S_RESTARTS, S_K9, S_K11, S_OP10 /* +op */ = 16,
       S_OP11 = 24, S_WIN = 28, S_QN, S_K5, S_K8, S_MISO, S_KEY, S_POWER_OFF, S_KEY_CMD_REL,     /* L4-B: 33…35 */
       S_OP11X = 40 /* +op 0…7 */, S_NVS_FORMATS = 48, S_AUTH_STATE };                           /* T8 */
int64_t mod_stat(int what)
{
	run_to(M.now);
	if (what >= S_OP10 && what < S_OP10 + 8) return M.cnt_op10[what - S_OP10];
	if (what >= S_OP11 && what < S_OP11 + 4) return M.cnt_op11[what - S_OP11];
	if (what >= S_OP11X && what < S_OP11X + 8) return M.cnt_op11x[what - S_OP11X];
	if (what == S_NVS_FORMATS) return M.nvs_formats;
	if (what == S_AUTH_STATE) return auth_state_now();
	switch (what) {
	case S_TX: return M.n_tx;
	case S_FRAMES: return M.n_frames;
	case S_READS: return M.n_reads;
	case S_LOST: return M.lost;
	case S_STATE: return upd_state_peek();
	case S_RXNEXT: return upd_rx_next();
	case S_PENDING: return M.pending;
	case S_RESTARTS: return M.restarts;
	case S_K9: return M.cnt_kind[9];
	case S_K11: return M.cnt_kind[11];
	case S_WIN: return M.win;
	case S_QN: return M.qn;
	case S_K5: return M.cnt_kind[5];
	case S_K8: return M.cnt_kind[8];
	case S_MISO: return M.n_miso;
	case S_KEY: return M.key;
	case S_POWER_OFF: return M.power_off;
	case S_KEY_CMD_REL: return M.key_cmd_rel;
	}
	return -1;
}
/* L4-B: the FPGA design load by frames 7/8 goes, in the launch tests, through the ah_* substitute (host/l3a/files.c); its outcome — into the ESP module: key,
 * stock design returned, DSF1 state and outcome, whether the FPGA design holds pin 6. */
void mod_key_set(uint32_t key, uint32_t stock, uint32_t fstate, uint32_t fresult, uint32_t pin6)
{
	M.key = key;
	M.fstock = stock;
	M.fstate = fstate;
	M.fresult = fresult;
	M.pin6 = pin6;
}
const char *mod_run_ver(void) { return M.run_ver; }
uint32_t mod_run_len(void) { return M.run_len; }
uint32_t mod_run_crc(void) { return M.run_crc; }
int mod_nv_get(const char *ns, const char *key, char *buf, int n) { return cfg_port_get(ns, key, buf, (size_t)n) ? 1 : 0; }
void mod_nv_set(const char *ns, const char *key, const char *val) { int f = M.nvs_fail; M.nvs_fail = 0; cfg_port_set(ns, key, val); M.nvs_fail = f; }
void mod_nv_erase(const char *ns, const char *key) { int f = M.nvs_fail; M.nvs_fail = 0; cfg_port_erase(ns, key); M.nvs_fail = f; }
/* T8: the module starts again with the NVS as it is now (nvs_ok = 0 — the storage could not be initialised). No silence, no update
 * state change: only the start-up state and "changed since the start". */
void mod_start(int nvs_ok) { run_to(M.now); M.nvs_ok = nvs_ok; auth_start(nvs_ok); }

/* Image over HTTP (source 2) — by the same code as upd_esp.c upd_http_update: "begin", chunks. → result of the last call. */
int mod_http_image(const uint8_t *img, uint32_t n, uint32_t crc, const char *ver)
{
	run_to(M.now);
	int r = upd_begin(UPD_SRC_HTTP, n, crc, 0, ver);
	for (uint32_t off = 0; r == UPD_OK && off < n;) {
		uint32_t k = n - off < 4096 ? n - off : 4096;
		r = upd_piece(UPD_SRC_HTTP, n, off, crc, img + off, k);
		off += k;
	}
	return r;
}
int mod_cpu_begin(uint32_t n, uint32_t crc, uint32_t flags, const char *ver) { run_to(M.now); return upd_begin(UPD_SRC_CPU, n, crc, flags, ver); }
