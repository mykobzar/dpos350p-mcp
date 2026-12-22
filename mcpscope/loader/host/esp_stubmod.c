/* L2-S: frame-level ESP module stub of the channel (mod_* functions — like host/esp_mod.c) for the L2-B on-screen question tests
 * (tests/test_l2b.py) behind the REAL channel src/ldr_esp.c. Replaces the former L2-B stub host/esp_stub.c (that one stood in place of
 * the channel, via the temporary interface ldr_esp_iface.h, removed by the merge). The ESP module here is only the update-receive state
 * (FRAMES.md §2, DSU1), set by the test: image (state, len, crc, version, source), the running firmware, modes
 * "silent", the "apply" outcome (5 — APPLYING; 6 — FAILED with last_err; 8 — silent after "apply"), "silent on cancel".
 * Answers frame 10 (op 0, 2, 4; others — BAD_ARG) with DSU1 with number and CRC; the window — until an idle frame and a read (like spilink.c,
 * without processing time — time and queue are modeled only by esp_mod.c). Journal: S — op 0, A — op 2, C — op 4. */
#include <stdint.h>
#include <string.h>

#define SM_DSL1 0x314c5344u
#define SM_DSU1 0x31555344u

static struct {
	int64_t now;
	uint32_t silent, apply_res, apply_reason, cancel_silent, mute;   /* mute — "silent after apply" (outcome 8) */
	uint32_t st, len, crc, flags, src, last_err, run_len, run_crc;
	uint8_t ver[32], run_ver[32];
	uint32_t n_state, n_apply, n_cancel, apply_len, apply_crc;
	uint32_t key, no_op6, n_op6;           /* L4-B: key pressed; ESP module without op 6 (older than 0.15.0); op 6 count */
	uint8_t reply[256];
	int win, k;
	char log[1024];
	uint32_t log_n;
} sm;

static uint32_t sm_tab[256];
static uint32_t sm_crc(const uint8_t *p, uint32_t n)
{
	uint32_t c, i, k;

	if (!sm_tab[1])
		for (i = 0; i < 256; i++) {
			c = i;
			for (k = 0; k < 8; k++)
				c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
			sm_tab[i] = c;
		}
	c = 0xffffffffu;
	while (n--)
		c = sm_tab[(c ^ *p++) & 0xff] ^ (c >> 8);
	return ~c;
}
static uint32_t rd(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

static void sm_lg(char c)
{
	if (sm.log_n + 1 < sizeof sm.log) {
		sm.log[sm.log_n++] = c;
		sm.log[sm.log_n] = 0;
	}
}

static void sm_reply(uint32_t seq, uint32_t op, uint32_t result)
{
	uint8_t *d = sm.reply;

	memset(d, 0, sizeof sm.reply);
	wr(d + 0, SM_DSU1);
	wr(d + 4, seq);
	wr(d + 8, op);
	wr(d + 12, result);
	wr(d + 16, sm.st);
	wr(d + 24, sm.len);
	wr(d + 28, sm.crc);
	wr(d + 32, sm.flags);
	wr(d + 36, sm.run_len);
	wr(d + 40, sm.run_crc);
	wr(d + 68, sm.last_err);
	wr(d + 72, sm.src);
	memcpy(d + 76, sm.ver, 32);
	memcpy(d + 108, sm.run_ver, 32);
	wr(d + 140, sm_crc(d + 4, 136));
	sm.win = 1;
	sm.k = 0;
}

void mod_advance(int64_t us) { sm.now += us; }
int64_t mod_now(void) { return sm.now; }
int mod_window_risk(void) { return 0; }        /* without processing time — S-7 is checked by esp_mod.c (test_esp.py, test_l2int.py) */

void mod_tx(const uint8_t *b, uint32_t n)
{
	uint32_t seq, type, len, op;

	if (!b) {                                  /* not a frame: idle, then a read — closes the window */
		if (sm.win && ++sm.k >= 2)
			sm.win = 0;
		return;
	}
	if (sm.silent || sm.mute || n < 20 || rd(b) != SM_DSL1)
		return;
	seq = rd(b + 4);
	type = rd(b + 8);
	len = rd(b + 12);
	if (len + 20 > n || sm_crc(b + 16, len) != rd(b + 16 + len))
		return;
	sm.win = 0;
	if (type != 10 || len < 16)
		return;                                /* kinds 5, 8, 9, 11 are not needed by the stub (the L2-B tests do not send them) */
	op = rd(b + 16);
	switch (op) {
	case 0:
		sm_lg('S');
		sm.n_state++;
		sm_reply(seq, 0, 0);
		break;
	case 2:
		sm_lg('A');
		sm.n_apply++;
		sm.apply_len = rd(b + 20);
		sm.apply_crc = rd(b + 24);
		if (sm.apply_res == 5 && sm.st == 2 && sm.len == sm.apply_len && sm.crc == sm.apply_crc)
			sm.st = 3;
		else if (sm.apply_res == 6) {
			sm.st = 4;
			sm.last_err = sm.apply_reason;
		}
		if (sm.apply_res == 8) {
			sm.mute = 1;                       /* "apply" accepted, the ESP module went into restart and is silent */
			return;
		}
		sm_reply(seq, 2, 0);
		break;
	case 4:
		sm_lg('C');
		sm.n_cancel++;
		if (sm.cancel_silent)
			return;
		if (sm.st != 3) {
			sm.st = 0;
			sm.src = 0;
		}
		sm_reply(seq, 4, 0);
		break;
	case 6:                                    /* L4-B: "release the key" (like upd_esp.c:276-283 0.15.0; without op 6 — BAD_ARG) */
		sm_lg('K');
		sm.n_op6++;
		if (sm.no_op6) {
			sm_reply(seq, 6, 15);
			break;
		}
		sm.key = 0;
		sm_reply(seq, 6, 0);
		break;
	default:
		sm_reply(seq, op, 15);                 /* BAD_ARG */
	}
}

void mod_miso(uint8_t *out, uint32_t n)
{
	if (sm.win && sm.k == 1)
		memcpy(out, sm.reply, n < sizeof sm.reply ? n : sizeof sm.reply);
	else
		memset(out, 0, n);
}

/* ---- control from tests (names — as in the former L2-B stub) ---- */
void l2b_esp_reset(void)
{
	int64_t t = sm.now;

	memset(&sm, 0, sizeof sm);
	sm.now = t;
	sm.apply_res = 5;
}
void l2b_esp_image(uint32_t st, uint32_t len, uint32_t crc, const char *ver, uint32_t src)
{
	sm.st = st;
	sm.len = len;
	sm.crc = crc;
	memset(sm.ver, 0, 32);
	memcpy(sm.ver, ver, strlen(ver) < 32 ? strlen(ver) : 32);
	sm.src = src;
}
void l2b_esp_ver_raw(const uint8_t *ver32) { memcpy(sm.ver, ver32, 32); }
void l2b_esp_run(uint32_t flags, uint32_t len, uint32_t crc, const char *ver)
{
	sm.flags = flags;
	sm.run_len = len;
	sm.run_crc = crc;
	memset(sm.run_ver, 0, 32);
	memcpy(sm.run_ver, ver, strlen(ver) < 32 ? strlen(ver) : 32);
}
void l2b_esp_mode(uint32_t silent, uint32_t apply_res, uint32_t apply_reason, uint32_t cancel_silent)
{
	sm.silent = silent;
	sm.apply_res = apply_res;
	sm.apply_reason = apply_reason;
	sm.cancel_silent = cancel_silent;
	sm.mute = 0;
}
const char *l2b_esp_log(void) { return sm.log; }
/* L4-B: like esp_mod.c mod_key_set (the stub does not answer kind 8 — the key is visible only via op 6). */
void mod_key_set(uint32_t key, uint32_t stock, uint32_t fstate, uint32_t fresult, uint32_t pin6)
{
	(void)stock; (void)fstate; (void)fresult; (void)pin6;
	sm.key = key;
}
void l2b_esp_no_op6(uint32_t on) { sm.no_op6 = on; }
uint32_t l2b_esp_key(void) { return sm.key; }
uint32_t l2b_esp_op6(void) { return sm.n_op6; }
void l2b_esp_counts(uint32_t *o)
{
	o[0] = sm.n_state; o[1] = sm.n_apply; o[2] = sm.n_cancel; o[3] = sm.apply_len; o[4] = sm.apply_crc; o[5] = sm.st;
}
