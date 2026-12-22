/* RADIO, R4-zh (RF-12): link with the PC via the ESP (link.h). Port of the base
 * mcpscope/tools/c1/app/core/esp_link.c (exchange take/send_piece/exchange, rule no. 122 on a new client),
 * but only with the commands RADIO needs:
 *   0x0001 PING, 0x0004 GET_LINK_STATS — in proto.c (copy of the core);
 *   0x0002 GET_INFO     — 64 B as in the base: build "RADIO link 1", caps MEM_READ | TOUCH, screen and snap_base/size = frame;
 *   0x0003 GET_STATUS   — 0…39 layout v2 of the base (battery — read only, no protection here), 40…79 link, 80… app block;
 *   0x0F10 MEM_READ     — windows only: frame buffer, app state block, link log ring (otherwise E_RANGE);
 *   0x0410 TOUCH_INJECT — u8 action (1 press-release, 2 press, 3 release), u8 0, u16 x, u16 y [, u16 hold — not
 *                         used]: only puts the touch into the app queue; format = the protocol TOUCH command and
 *                         Dpos.touch() of the dposlib library, so the library works unchanged;
 *   0x0512 REBOOT       — reply OK, then (once the ESP confirmed delivery) link_take_reboot() = 1: exit — the app's path.
 * None of: streams, SPI_CLOCK, USB_MODE, GET_CAL, FPGA commands, events, batt_guard (the only protection is radio/radio_batt.c). */
#include "link.h"

#if LINK_ENABLE

#include "spi_esp.h"
#include "proto.h"

#define C_REBOOT        0x0512
#define C_TOUCH         0x0410
#define CAP_MEM_READ    (1u << 0)
#define CAP_TOUCH       (1u << 6)       /* dposlib proto.CAP_TOUCH */

#define LINK_CLK        SPI_ESP_40M     /* as esp_link.c ESP_CLK_DEFAULT: reads at 40 MHz (limit of the ESP slave) */
#define LINK_CLK_DATA   SPI_ESP_100M    /* as esp_link.c ESP_CLK_DATA: frames are write-only (checked by the base 2026-11-08) */
#define IDLE_MS         250u            /* no client: one short exchange (as ESP_IDLE_MS) */
#define QUIET_MS        10u             /* the client asked recently (as ESP_QUIET_MS) */
#define SILENT_MS       50u             /* client connected but silent longer than HOT_MS */
#define HOT_MS          1000u
#define LINGER_MS       8u              /* after a request keep asking: the next PC request comes within milliseconds */
#define BACKOFF_MS      1000u           /* 8 failed exchanges in a row: the ESP is silent */
#define OPEN_RETRY_MS   1000u
#define REPLY_MAX       4096u
#define REPLY_IDLE      256u
#define ACK_READ        256u
#define GAP_US          20u             /* as ESP_GAP_US */
#define REPLY_WAIT_US   400u            /* as ESP_REPLY_WAIT_US */
#define FRAME_WAIT_US   1200u           /* as ESP_FRAME_WAIT_US: the ESP puts a frame in ~0.9 ms */
#define STEP_US         2400u           /* worst step estimate: request + 1.2 ms + 256 + 256 B + 8 KB frame at 100 MHz */
#define STATUS_HDR      80u
#define STATUS_MAX      8192u
#define TQ_N            16u

/* Device address ↔ pointer. On ARM — the same thing; on the PC (tests) — the fake's table (host/fake_esp.c). */
#ifdef LINK_HOST
const u8 *link_host_ptr(u32 a);
u32 link_host_addr(const void *p);
#define A2P(a) link_host_ptr(a)
#define P2A(p) link_host_addr(p)
#else
#define A2P(a) ((const u8 *)(a))
#define P2A(p) ((u32)(p))
#endif

static u32 reply[REPLY_MAX / 4];
static u32 seq, taken, conn, credit, fails, last_ms, active_ms, dseq, pend, inited, open_try_ms, open_tried, cur_base;
static u32 link_ok, link_fail, step_max_us;
/* V1 item 3: "ESP exchange failures 224" — without the per-step cause it could not be analysed. Count by cause of spi_esp_request (*why:
 * 1 request, 2 queue shift, 3 reply read — SPI error; 4 no reply signature — the ESP did not manage to put the reply within
 * REPLY_WAIT_US/FRAME_WAIT_US; 5 reply to an earlier request; 6 length; 7 CRC), and separately — failures while sending a frame (screen
 * snapshot) and with no client. Once per 10 s, if something was added, — a line into the link log (radio_pc log). */
static u32 why_n[9], fail_frame, fail_noconn, why_logged_fail, why_log_ms;
/* V2: "nomagic" 442 of 468 failures, 415 — while sending a reply to the PC in frame chunks (MEM_READ screenshot 1.2 MB; it also grows
 * with the app in ERROR — snapshots were taken). Cause: after a data frame (8 KB at 100 MHz) the loop sends a request at once; the ESP module
 * is still handing the previous frames to TCP at that time (slave queue — 3 transfers ≈ 3.4 ms, mcpscope/tools/c1/app/core/spi_esp.md; the channel task is busy) and
 * does not put the "DSR1" reply within FRAME_WAIT_US → no signature. An immediate retry — busy again. Fix: after a failure while
 * sending — a pause before the next request after EVERY frame (not by waiting in a loop: polling is simply skipped); the pause doubles
 * on failure (2 → 4 → 8 ms) and shrinks by 1/32 on success — this is the pace at which the module manages to hand data to TCP. */
#define FRAME_BACKOFF_MIN_US 2000u
#define FRAME_BACKOFF_MAX_US 8000u
static u32 fr_backoff_us, fr_hold_t0;
static const u8 *out_frame;
static u32 out_len, out_off;
static u8 reboot_state;                 /* 0 none, 1 reply not yet delivered, 2 handed to the app (link_take_reboot) */
u32 link_why;                           /* last failed exchange step (spi_esp_request *why) */

static const u8 *st_p;                  /* app state block */
static u32 st_len;

static struct { u16 x, y; u8 ev; } tq[TQ_N];
static u32 tq_head, tq_tail;            /* head — write, tail — read; count = head − tail */
static u32 t_taken, t_refused, t_dropped;
static struct { int x, y, w, h; } guard[LINK_GUARDS];

/* Log ring: magic "LLOG", head (total bytes written), size, text. The PC reads it whole with MEM_READ. */
static struct { u32 magic, head, size, rsv; char buf[LINK_LOG_SIZE]; } lg;
#define LOG_MAGIC 0x474f4c4cu

static void put32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }
static u32 get32(const u8 *p) { return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }
static u32 get16(const u8 *p) { return p[0] | (u32)p[1] << 8; }

void link_log(const char *s)
{
	char b[24];
	u32 n, i, k;

	lg.magic = LOG_MAGIC;
	lg.size = LINK_LOG_SIZE;
	n = (u32)ksnprintf(b, sizeof b, "[%u.%03u] ", time_ms() / 1000u, time_ms() % 1000u);
	for (k = 0; k < 2; k++) {
		const char *q = k ? s : b;
		for (i = 0; q && q[i] && (k || i < n); i++)
			lg.buf[lg.head++ % LINK_LOG_SIZE] = q[i];
	}
	lg.buf[lg.head++ % LINK_LOG_SIZE] = '\n';
}

static void logf2(const char *fmt, u32 a, u32 b)
{
	char t[96];
	ksnprintf(t, sizeof t, fmt, a, b);
	link_log(t);
}

/* ---- MEM_READ windows ---- */

struct win { u32 addr, len; };

static int wins(struct win *w)
{
	const struct fb_info *fb = fb_info();
	int n = 0;

	if (fb && fb->addr)
		w[n].addr = fb->addr, w[n++].len = fb->stride * fb->height;
	if (st_p && st_len)
		w[n].addr = P2A(st_p), w[n++].len = st_len;
	w[n].addr = P2A(&lg), w[n++].len = sizeof lg;
	return n;
}

/* 1 — [a, a + len) entirely within one window */
static int mem_ok(u32 a, u32 len)
{
	struct win w[3];
	int n = wins(w);

	for (int i = 0; i < n; i++)
		if (a >= w[i].addr && a - w[i].addr < w[i].len && len <= w[i].len - (a - w[i].addr))
			return 1;
	return 0;
}

/* ---- touches ---- */

static int guarded(int x, int y)
{
	for (u32 i = 0; i < LINK_GUARDS; i++)
		if (guard[i].w > 0 && guard[i].h > 0 && x >= guard[i].x && x < guard[i].x + guard[i].w && y >= guard[i].y &&
		    y < guard[i].y + guard[i].h)
			return 1;
	return 0;
}

void link_guard(u32 id, int x, int y, int w, int h)
{
	if (id >= LINK_GUARDS)
		return;
	guard[id].x = x; guard[id].y = y;
	guard[id].w = w > 0 && h > 0 ? w : 0;
	guard[id].h = w > 0 && h > 0 ? h : 0;
}

static void tq_put(u32 x, u32 y, u32 ev)
{
	tq[tq_head % TQ_N].x = (u16)x;
	tq[tq_head % TQ_N].y = (u16)y;
	tq[tq_head % TQ_N].ev = (u8)ev;
	tq_head++;
}

int link_take_touch(int *x, int *y, int *ev)
{
	while (tq_head != tq_tail) {
		u32 i = tq_tail++ % TQ_N, e = tq[i].ev | LINK_EV_REMOTE;
		int g = guarded(tq[i].x, tq[i].y);   /* once more: the guard could have been enabled while the touch waited in the queue */

		if (g && LINK_TOUCH_GUARD == 0) {
			t_dropped++;
			link_log("touch dropped: guarded area became active while queued");
			continue;
		}
		if (g && LINK_TOUCH_GUARD == 1)
			e |= LINK_EV_GUARDED;
		*x = tq[i].x;
		*y = tq[i].y;
		*ev = (int)e;
		t_taken++;
		return 1;
	}
	return 0;
}

static int touch_cmd(const u8 *p, u32 n, struct cmd_result *r)
{
	const struct fb_info *fb = fb_info();
	u32 act, x, y, w = fb && fb->width ? fb->width : 1022u, h = fb && fb->height ? fb->height : 600u;
	u32 need, room = TQ_N - (tq_head - tq_tail);

	if (n < 6)
		return E_BAD_LEN;
	act = p[0];
	x = get16(p + 2);
	y = get16(p + 4);
	if (act < 1 || act > 3)
		return E_BAD_ARG;
	if (x >= w || y >= h) {
		r->text = "touch outside the screen";
		return E_RANGE;
	}
	if (LINK_TOUCH_GUARD == 0 && guarded((int)x, (int)y)) {
		t_refused++;
		logf2("touch refused at %u,%u: guarded (UNMUTE only by hand)", x, y);
		r->detail = 1;
		r->text = "guarded area (UNMUTE): only by hand on the device";
		return E_STATE;
	}
	need = act == 1 ? 2u : 1u;
	if (room < need) {
		r->text = "touch queue full";
		return E_BUSY;
	}
	if (act != 3)
		tq_put(x, y, LINK_EV_DOWN);
	if (act != 2)
		tq_put(x, y, 0);
	logf2("touch queued %u,%u", x, y);
	return OK;
}

/* ---- platform for proto.c ---- */

void proto_out(const uint8_t *frame, uint32_t len)
{
	out_frame = frame;
	out_len = len;
	out_off = 0;
	pend = 0;
}

void link_set_status(const void *p, u32 len)
{
	u32 a = P2A(p);

	if (!p || !len || a < DRAM_LO || a >= DRAM_HI || len > DRAM_HI - a)
		len = 0, p = 0;
	if (len > STATUS_MAX)
		len = STATUS_MAX;
	st_p = (const u8 *)p;
	st_len = len;
}

int proto_cmd(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	u8 *o = r->out;
	u32 a, len;

	switch (cmd) {
	case C_GET_INFO: {
		const struct fb_info *fb = fb_info();
		static const char build[16] = "RADIO link 1";

		memset(o, 0, 64);
		o[0] = PROTO_MAJOR; o[1] = PROTO_MINOR;
		o[2] = (u8)MAX_REQ; o[3] = (u8)(MAX_REQ >> 8);
		put32(o + 4, MAX_RESP);
		put32(o + 8, CAP_MEM_READ | CAP_TOUCH);
		put32(o + 12, 0x00000001);
		memcpy(o + 16, build, 16);
		put32(o + 32, 0x20250619);
		if (fb) {
			o[40] = (u8)fb->width; o[41] = (u8)(fb->width >> 8);
			o[42] = (u8)fb->height; o[43] = (u8)(fb->height >> 8);
			o[44] = (u8)fb->stride; o[45] = (u8)(fb->stride >> 8);
			o[46] = (u8)fb->format;
			put32(o + 56, fb->addr);        /* snap_base: frame for MEM_READ */
			put32(o + 60, fb->stride * fb->height);
		}
		o[47] = 2;
		r->out_len = 64;
		return OK;
	}
	case C_GET_STATUS: {
		u32 mv = batt_mv(), mvc = batt_mv_comp(), mn = batt_minutes(), k = st_len;

		memset(o, 0, STATUS_HDR);
		put32(o, time_ms() / 20);           /* frame: ms / 20 (Dpos.touch waits on it) */
		o[12] = 1;                          /* run_state (v2 fields of the base; RADIO has no streams over the link) */
		o[13] = (u8)(batt_code_q8() >> 8);
		o[14] = 255;                        /* mode */
		o[16] = (u8)batt_level();
		o[17] = (u8)batt_guard_state();     /* radio/radio_batt.c — the only battery protection */
		o[18] = (u8)mv; o[19] = (u8)(mv >> 8);
		o[24] = mv ? (u8)batt_pct() : 255;
		o[25] = (u8)batt_flags();
		o[26] = (u8)mn; o[27] = (u8)(mn >> 8);
		o[36] = (u8)mvc; o[37] = (u8)(mvc >> 8);
		o[38] = 0x00; o[39] = 0x80;         /* ESP temperature: not polled (−32768 = none) */
		put32(o + 40, st_p ? P2A(st_p) : 0);
		put32(o + 44, st_len);
		put32(o + 48, P2A(&lg));
		put32(o + 52, sizeof lg);
		put32(o + 56, lg.head);
		o[60] = (u8)(tq_head - tq_tail);
		o[61] = LINK_TOUCH_GUARD;
		for (u32 i = 0; i < LINK_GUARDS; i++)
			o[62] |= (u8)((guard[i].w > 0) << i);
		o[63] = reboot_state;
		put32(o + 64, t_taken);
		put32(o + 68, t_refused + t_dropped);
		put32(o + 72, link_fail);
		put32(o + 76, step_max_us);
		if (k > MAX_RESP - STATUS_HDR)
			k = MAX_RESP - STATUS_HDR;
		if (k)
			memcpy(o + STATUS_HDR, st_p, k);
		r->out_len = STATUS_HDR + k;
		return OK;
	}
	case C_MEM_READ:
		if (n != 8)
			return E_BAD_LEN;
		a = get32(p);
		len = get32(p + 4);
		if (len > MAX_RESP || !mem_ok(a, len)) {
			r->text = "RADIO: only screen, app status, link log";
			return E_RANGE;
		}
		memcpy(o, A2P(a), len);
		r->out_len = len;
		return OK;
	case C_TOUCH:
		return touch_cmd(p, n, r);
	case C_REBOOT:
		if (!reboot_state) {
			reboot_state = 1;               /* to the app — after the PC received the reply */
			link_log("REBOOT asked by the PC");
		}
		return OK;
	}
	return E_UNKNOWN_CMD;
}

/* ---- exchange (as esp_link.c take/send_piece/exchange) ---- */

/* ESP reply bytes → parser, while there is no unsent reply. 1 — bytes are still left in the window. */
static int take(void)
{
	u32 base = reply[3], len = reply[4], off, k;
	const u8 *d = (const u8 *)reply + 28;

	if (reply[2] != conn) {             /* new module client: stream from the start (esp_link.c, finding no. 122) */
		conn = reply[2];
		taken = conn ? base : 0;
		dseq = reply[6];
		pend = 0;
		out_frame = 0;
		fr_backoff_us = 0;
		proto_init();
		link_log(conn ? "PC connected" : "PC disconnected");
	}
	cur_base = base;
	if (!conn)
		return 0;
	credit = reply[5];
	if (pend && reply[6] == dseq) {     /* the module took our frame: next chunk */
		out_off += pend;
		pend = 0;
		if (out_off == out_len)
			out_frame = 0;                /* the pace (fr_backoff_us) stays until the client changes: the next reply goes to the same module */
	}
	proto_select(0);
	while (!out_frame) {
		off = taken - base;
		if (off >= len)
			return 0;
		k = len - off;
		if (k > proto_room())
			k = proto_room();
		proto_feed(d + off, k);
		taken += k;
	}
	return taken - base < len;
}

/* Reply chunk; waits for confirmation, a lost frame is resent with the same number. */
static void send_piece(void)
{
	u32 k;

	if (!out_frame)
		return;
	k = pend;
	if (!k) {
		k = out_len - out_off;
		if (k > SPI_ESP_MAXDATA - 32)
			k = SPI_ESP_MAXDATA - 32;
		if (k > credit)
			k = credit;
		if (!k)
			return;
		if (!++dseq)
			dseq = 1;
		pend = k;
	}
	spi_esp_frame(3, dseq, out_frame + out_off, k, GAP_US);
}

static int exchange(u32 want)
{
	if (spi_esp_request(++seq, taken != cur_base ? taken : 0, want, out_frame ? FRAME_WAIT_US : REPLY_WAIT_US, reply, &link_why)) {
		link_ok++;
		fr_backoff_us -= fr_backoff_us / 32u;   /* the module keeps up — the pause gets a little shorter (the pace adapts) */
		if (fr_backoff_us < 250u)
			fr_backoff_us = 0;
		return 1;
	}
	link_fail++;
	why_n[link_why < 9 ? link_why : 0]++;
	if (out_frame) {
		fail_frame++;
#ifndef LINK_HOST_NO_PACING
		fr_backoff_us = fr_backoff_us ? fr_backoff_us * 2u : FRAME_BACKOFF_MIN_US;
		if (fr_backoff_us > FRAME_BACKOFF_MAX_US)
			fr_backoff_us = FRAME_BACKOFF_MAX_US;
		fr_hold_t0 = time_us();
#endif
	}
	if (!conn)
		fail_noconn++;
	return 0;
}

static void why_log(u32 now)
{
	char t[120];

	if (link_fail == why_logged_fail || now - why_log_ms < 10000u)
		return;
	why_log_ms = now;
	why_logged_fail = link_fail;
	ksnprintf(t, sizeof t, "ESP ok %u fail %u: spi %u/%u/%u nomagic %u oldseq %u len %u crc %u; sending reply %u, no client %u", link_ok,
	          link_fail, why_n[1], why_n[2], why_n[3], why_n[4], why_n[5], why_n[6], why_n[7], fail_frame, fail_noconn);
	link_log(t);
}

void link_init(void)
{
	tq_head = tq_tail = 0;
	reboot_state = 0;
	for (u32 i = 0; i < LINK_GUARDS; i++)
		guard[i].w = guard[i].h = 0;
	link_log("link init");
}

int link_take_reboot(void)
{
	if (reboot_state != 1 || out_frame)
		return 0;
	reboot_state = 2;
	link_log("REBOOT handed to the app (its EXIT path)");
	return 1;
}

u32 link_poll(u32 budget_us)
{
	u32 now = time_ms(), t0, t1, period;

	if (!inited) {
		if (open_tried && now - open_try_ms < OPEN_RETRY_MS)
			return 0;
		open_tried = 1;
		open_try_ms = now;
		if (spi_esp_open(LINK_CLK) || spi_esp_set_clocks(LINK_CLK, LINK_CLK_DATA)) {
			link_log("SPI0 open refused");
			return 0;
		}
		proto_init();
		inited = 1;
		link_log("SPI0 open: 40 MHz reads, 100 MHz data frames");
	}
	period = !conn ? IDLE_MS : now - active_ms < HOT_MS ? QUIET_MS : SILENT_MS;
	if (out_frame && fr_backoff_us && time_us() - fr_hold_t0 < fr_backoff_us)
		return (tq_head != tq_tail ? LINK_P_TOUCH : 0u) | (conn ? LINK_P_CLIENT : 0u);   /* the module is busy sending — wait */
	if (fails >= 8 ? now - last_ms >= BACKOFF_MS :      /* ESP silent: once per second, even with an unsent reply */
	    out_frame || now - last_ms >= period || now - active_ms < LINGER_MS) {
		last_ms = now;
		proto_select(0);
		proto_tick();
		t0 = time_us();
		for (;;) {
			u32 want = out_frame ? ACK_READ : conn && time_ms() - active_ms < HOT_MS ? REPLY_MAX : REPLY_IDLE;
			int more;

			t1 = time_us();
			if (!exchange(want)) {
				if (++fails >= 8 || time_us() - t0 + STEP_US > budget_us || out_frame)
					break;               /* while sending — do not retry at once: pause (fr_backoff_us) */
				continue;
			}
			fails = 0;
			more = take();
			send_piece();
			if (out_frame && fr_backoff_us) {
				fr_hold_t0 = time_us();      /* after a frame — keep the module pace until the next request */
				break;
			}
			if (time_us() - t1 > step_max_us)
				step_max_us = time_us() - t1;
			now = time_ms();
			if (more || out_frame || reply[4])
				active_ms = now;
			if (!reply[2] || now - active_ms >= LINGER_MS || time_us() - t0 + STEP_US > budget_us)
				break;
		}
	}
	why_log(time_ms());
	return (tq_head != tq_tail ? LINK_P_TOUCH : 0u) | (reboot_state == 1 && !out_frame ? LINK_P_REBOOT : 0u) |
	       (conn ? LINK_P_CLIENT : 0u);
}

#else /* LINK_ENABLE == 0: no link, SPI/ESP do not get into the image */

void link_init(void) {}
u32 link_poll(u32 budget_us) { (void)budget_us; return 0; }
void link_set_status(const void *p, u32 len) { (void)p; (void)len; }
int link_take_touch(int *x, int *y, int *ev) { (void)x; (void)y; (void)ev; return 0; }
void link_guard(u32 id, int x, int y, int w, int h) { (void)id; (void)x; (void)y; (void)w; (void)h; }
int link_take_reboot(void) { return 0; }
void link_log(const char *s) { (void)s; }

#endif
