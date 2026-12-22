/* Loader C4 inside the launcher (dpos350p/docs/57_loader_c4.md; 41 §2, §5b). Included by launcher.c after usblink.c
 * (esplink.c: el_xfer, el_cs_pulse, el_bus_on/off, el_delay) and files.c (ffil, fsize).
 * For an app image already read and checked by start_app():
 *   1. find its descriptor (struct app_desc, magic "DAX1") in the payload; none → an old app, start as before;
 *   2. the design: if the app needs USERCODE U and U is not running (bus signature 0x6C), read /fpga/0000UUUU.bin, hand it to
 *      the ESP over SPI0 (frames type 7), ESP: arm + load (type 8; JTAG, SRAM only, holding the button key), wait;
 *   3. check: bus ID (reg 0x01) and signature 0x6C = 'S' '8' … USERCODE U, XOR 0;
 *   4. /cal/<SID>_0000UUUU.cal into the boot area (optional unless the descriptor needs it);
 *   5. the boot information block at BOOTINFO_ADDR.
 * Nothing here writes to the disk or to NOR. On any refusal: the reason in c4_msg (screen, GET_STATUS, APP_LIST) and the menu
 * comes back; after a failed load the ESP has put the stock design back (57 §6), the stock UI then needs a restart. */
#include "../../fw/core/bootinfo_abi.h"

#ifndef C4_IMG_ADDR                      /* the PC model (host/tests/c4_xfer_model.c) puts it elsewhere */
#define C4_IMG_ADDR   0x43200000u        /* staging for the design: MCP snapshot area, unused by the launcher (26 §4) */
#endif
#define C4_IMG_MAX    0x00100000u        /* = FL_MAX at the ESP */
#define C4_PIECE      4064u              /* design bytes per type-7 frame: 12-byte piece header + data fit fbuf (4096);
                                          * frame = 16 + 4076 + 4 CRC < SL_BUF 8192 at the ESP */
#define C4_T_PIECE    7u
#define C4_T_CMD      8u
#define C4_REPLY_MAGIC 0x31465344u       /* "DSF1" */
#define C4_OP_STATUS  0u
#define C4_OP_ARM     1u
#define C4_OP_LOAD    2u
#define C4_ST_HAVE    2u                 /* ESP states (57 §6) */
#define C4_ST_ARMED   3u
#define C4_ST_LOADING 4u
#define C4_ST_DONE    5u
#define C4_ST_FAILED  6u
#define C4_E_BUSY     11u                /* ESP result FS_E_BUSY: another JTAG user (HTTP load/read, 0.13.2), a flash write of the
                                          * ESP (OTA/NVS, 0.13.9) or a pending ESP restart (0.13.6) — or our own LOAD running */
#define C4_BUSY_WAIT_MS 15000u           /* how long LOAD is asked again while the ESP is busy (HTTP load ~3.5 s, run-r7 1d) */
#define C4_BUSY_STEP_MS 250u
#define C4_ANSWER_WAIT_MS 3000u          /* first STATUS: an ESP flash write stalls its tasks up to ~2 s (main.c 0.13.9 comment) */
#define C4_KEY_MS     60000u             /* the key is released by the ESP right after the load; this is the upper bound */
#define C4_LOAD_WAIT_MS 20000u
/* 1.0.4 (W-8): STATUS after a batch of pieces. After the LAST piece the ESP checks the CRC of the whole image in its SPI task
 * (fpgaspi.c fs_piece: esp_rom_crc32_le over s_fl_buf in PSRAM, 444 426 B for C2DA): ≥ 11 ms even at the PSRAM bus limit
 * (quad 80 MHz = 40 MB/s), likely 15…30 ms. c4_cmd gave up after 3 tries in ~8 ms ("ESP stopped answering during the design
 * transfer", run r7, S3) although the ESP had the whole image. Now: ask again every C4_STATUS_STEP_MS for up to C4_STATUS_WAIT_MS
 * (an ESP flash write stalls its tasks up to ~2 s), the wait for the reply grows 400 → 2000 us. Lost or late replies are harmless:
 * STATUS changes nothing at the ESP, a stale reply has another seq and is refused. */
#define C4_STATUS_WAIT_MS 3000u
#define C4_STATUS_STEP_MS 10u
#define C4_REPLY_WAIT_MAX_US 2000u
#define C4_BATT_MIN   5u                 /* safety rule 19: FPGA design load only at >= 5/10 (the launcher's own level) */
#define C4_BATT_WAIT_MS 1500u            /* no fresh level (< 3 s old): measure now, lb_poll averages over 1 s */

static char c4_msg[96];                  /* last refusal, "" = none */
static u32 c4_refused;
static u32 c4_reason;                    /* BI_REASON_* of the start being prepared */
static u32 c4_frame_buf[(C4_PIECE + 64) / 4] __attribute__((aligned(8)));
static u32 c4_reply[16];

/* 1.0.4: what the last C4 transfer did, for MEM_READ (address of c4_dbg in launcher8-r7j.syms; W-8 report §5). Kept until the
 * next C4 start; zeroed at its start. Written only inside c4_load_fpga (c4_dbg_on): c4_btn_poll's exchanges later do not touch
 * it (1.0.5, SEC-W-8 F4). */
#define C4_DBG_MAGIC 0x31443443u         /* "C4D1" */
static struct {
	u32 magic, n, crc, off;              /* image length, its CRC, bytes the ESP confirmed (rx_next) */
	u32 batches, resends;                /* STATUS rounds after batches; rounds that went back to rx_next */
	u32 st_calls, st_tries, st_fails;    /* c4_cmd_wait calls, all its tries, failed tries */
	u32 st_max_ms, st_max_tries;         /* the longest wait (ms, tries) of one c4_cmd_wait */
	u32 st_last_ms, st_last_tries;       /* the last one (the last batch: the ESP checks the whole CRC there) */
	u32 why, why_seq, why_got;           /* last failed exchange: 1 send, 2 dummy read, 3 read, 4 magic, 5 seq, 6 CRC */
	u32 esp_state, esp_result, esp_rx_next;   /* the last good reply */
	u32 t_start, t_sent, t_end;          /* FW_TICK_MS: start, all pieces confirmed, end of c4_load_fpga */
	u32 stage;                           /* 1 first STATUS, 2 pieces, 3 ARM, 4 LOAD, 5 load wait, 6 done, 0x80 | stage on refusal */
	u32 batt;                            /* 1.0.5: battery level used for the check before ARM (0xFF = not measured) */
	u32 lock;                            /* 1.0.5: 0x6C: 0 not written, 1 written and read back on, 2 not ours at the re-read,
	                                      * 3 written but not read back on (refused before LOAD), 4 (1.0.6/1.0.7) design not
	                                      * known — no signature and not the exact stock ID (refused before LOAD) */
} c4_dbg;
static u32 c4_dbg_on;

/* ---- small text helpers ---- */
static char *c4_cat(char *d, const char *s, char *end)
{
	while (*s && d + 1 < end)
		*d++ = *s++;
	*d = 0;
	return d;
}

static char *c4_hex(char *d, u32 v, int digits, char *end)
{
	static const char h[] = "0123456789ABCDEF";
	while (digits-- > 0 && d + 1 < end)
		*d++ = h[(v >> (4 * digits)) & 15];
	*d = 0;
	return d;
}

static int c4_fail(const char *a, u32 v, const char *b)
{
	char *d = c4_msg, *e = c4_msg + sizeof c4_msg;
	d = c4_cat(d, a, e);
	if (b) {
		d = c4_hex(d, v, 8, e);
		c4_cat(d, b, e);
	}
	c4_refused = 1;
	return -1;
}

static void c4_put_str(char *d, const char *s, u32 n)   /* NUL-padded copy of at most n-1 chars */
{
	u32 i;
	for (i = 0; i + 1 < n && s[i]; i++)
		d[i] = s[i];
	for (; i < n; i++)
		d[i] = 0;
}

/* ---- FPGA register bus on port E: own read path, the same as fw/core/fpga_bus.c (1 us strobes). The firmware keeps the
 * bus in its GPIO mode outside fpga_read_lane (fpga_bus_mode(0), dpos_named.c:31912), and our menu loop is the main loop. */
#define C4_PE_CFG1 0x01C20894u
#define C4_PE_DAT  0x01C208A0u

static void c4_pe(u32 p, int v)
{
	if (v)
		REG32(C4_PE_DAT) |= 1u << p;
	else
		REG32(C4_PE_DAT) &= ~(1u << p);
}

static void c4_strobe(void)
{
	el_delay(1);
	c4_pe(0, 0);
	el_delay(1);
	c4_pe(0, 1);
	el_delay(1);
}

static void c4_put(int command, u32 b)
{
	c4_pe(2, 1);                         /* FPGA lets go of D first */
	el_delay(1);
	REG32(C4_PE_CFG1) = 0x11111111u;
	c4_pe(3, command);
	REG32(C4_PE_DAT) = (REG32(C4_PE_DAT) & 0xffff00ffu) | (b & 0xff) << 8;
	c4_strobe();
}

static void c4_idle(void)
{
	REG32(C4_PE_CFG1) = 0;               /* D in, then read state: the FPGA drives D */
	c4_pe(3, 0);
	c4_pe(2, 0);
}

static void c4_regr(u32 reg, u8 *d, u32 n)
{
	u32 i;

	c4_put(1, reg);
	c4_idle();
	for (i = 0; i < n; i++) {
		c4_strobe();
		d[i] = (u8)(REG32(C4_PE_DAT) >> 8);
	}
}

static void c4_regw1(u32 reg, u32 v)
{
	c4_put(1, reg);
	c4_put(0, v);
	c4_idle();
}

/* → 16-bit USERCODE from a valid signature, or -1 (stock design / older scope8 / nothing). 0x6C is read only when all 8 ID
 * bytes are A5 A5 5A 5A A5 A5 5A 5A (our designs), as fw/core/fpga_bus.c fpga_id_read: the stock design never gets the
 * 0x6C command (the stock firmware does not use it, 46 §5). */
static int c4_sig_usercode(u8 id[8], u8 sig[8])
{
	u32 i, x = 0;

	for (i = 0; i < 8; i++)
		sig[i] = 0;
	c4_regr(0x01, id, 8);
	for (i = 0; i < 8; i++)
		if (id[i] != (i & 2 ? 0x5A : 0xA5))
			return -1;
	c4_regr(0x6C, sig, 8);
	for (i = 0; i < 8; i++)
		x ^= sig[i];
	if (sig[0] != 'S' || sig[1] != '8' || x)
		return -1;
	return sig[3] << 8 | sig[4];
}

/* ---- ESP over SPI0: frames type 7/8 (57 §6), the same framing as esplink.c el_send (header 16, payload, CRC-32) ---- */
static int c4_why(u32 w)
{
	if (c4_dbg_on)
		c4_dbg.why = w;
	return -1;
}

/* reply_wait_us = 0: no reply (a piece); else the wait before the reads (the ESP handles frames in order, then opens MISO). */
static int c4_frame(u32 type, const u8 *pl, u32 n, u32 reply_wait_us)
{
	u8 *q = (u8 *)&c4_frame_buf[4];
	u32 i, c, total = (n + 20 + 31) & ~31u;

	for (i = 0; i < n; i++)
		q[i] = pl[i];
	c = proto_crc32(q, n);
	q[n] = (u8)c; q[n + 1] = (u8)(c >> 8); q[n + 2] = (u8)(c >> 16); q[n + 3] = (u8)(c >> 24);
	c4_frame_buf[0] = EL_MAGIC;
	c4_frame_buf[1] = ++el_seq;
	c4_frame_buf[2] = type;
	c4_frame_buf[3] = n;
	el_cs_pulse();
	if (el_xfer(c4_frame_buf, 0, total))
		return c4_why(1);
	el_cs_pulse();
	if (!reply_wait_us) {
		el_delay(EL_FRAME_WAIT_US);      /* the ESP stores the piece before the next one */
		return 0;
	}
	el_delay(reply_wait_us);
	if (el_xfer(0, 0, 256))
		return c4_why(2);
	el_cs_pulse();
	if (el_xfer(0, c4_reply, 64))
		return c4_why(3);
	el_cs_pulse();
	if (c4_dbg_on) {
		c4_dbg.why_seq = el_seq;
		c4_dbg.why_got = c4_reply[1];
	}
	if (c4_reply[0] != C4_REPLY_MAGIC)
		return c4_why(4);
	if (c4_reply[1] != el_seq)
		return c4_why(5);
	if (proto_crc32((const u8 *)c4_reply + 4, 44) != c4_reply[12])
		return c4_why(6);
	if (c4_dbg_on) {
		c4_dbg.esp_state = c4_reply[2];
		c4_dbg.esp_rx_next = c4_reply[3];
		c4_dbg.esp_result = c4_reply[6];
	}
	return 0;
}

/* op + 3 args; reply in c4_reply: [2] state [3] rx_next [4] total [5] crc [6] result [7] jtag usercode [8] jtag status
 * [9] load_ms [10] stock restored [11] key held. Up to 3 tries (a lost reply is harmless: every op is idempotent but LOAD,
 * which the ESP refuses while loading/after it). */
static int c4_cmd(u32 op, u32 a, u32 b, u32 c)
{
	u32 p[4] = { op, a, b, c }, t;

	for (t = 0; t < 3; t++) {
		el_bus_on();
		int r = c4_frame(C4_T_CMD, (const u8 *)p, sizeof p, EL_REPLY_WAIT_US);
		el_bus_off();
		if (!r)
			return 0;
		el_delay(2000);
	}
	return -1;
}

static void c4_sleep_ms(u32 ms);

/* A command (STATUS, or ARM: both change nothing when repeated) until the ESP answers, at most max_ms (C4_STATUS_STEP_MS
 * between tries, the reply wait growing to C4_REPLY_WAIT_MAX_US). Bounded by the tick and by the number of tries (each try takes
 * ≥ C4_STATUS_STEP_MS), so a stopped tick cannot make it endless. Never for LOAD. → 0 a good reply in c4_reply, -1 none. */
static int c4_cmd_wait(u32 op, u32 a, u32 max_ms)
{
	u32 p[4], t, t0 = REG32(FW_TICK_MS), wait = EL_REPLY_WAIT_US, ms;
	int r;

	p[0] = op; p[1] = a; p[2] = 0; p[3] = 0;
	c4_dbg.st_calls++;
	for (t = 1;; t++) {
		el_bus_on();
		r = c4_frame(C4_T_CMD, (const u8 *)p, sizeof p, wait);
		el_bus_off();
		ms = REG32(FW_TICK_MS) - t0;
		c4_dbg.st_tries++;
		if (r)
			c4_dbg.st_fails++;
		if (!r || ms >= max_ms || t * C4_STATUS_STEP_MS >= max_ms) {
			c4_dbg.st_last_ms = ms;
			c4_dbg.st_last_tries = t;
			if (ms > c4_dbg.st_max_ms)
				c4_dbg.st_max_ms = ms;
			if (t > c4_dbg.st_max_tries)
				c4_dbg.st_max_tries = t;
			return r;
		}
		c4_sleep_ms(C4_STATUS_STEP_MS);
		wait = wait * 2 < C4_REPLY_WAIT_MAX_US ? wait * 2 : C4_REPLY_WAIT_MAX_US;
	}
}

static const char *const c4_esp_err[] = {
	"ok", "idcode", "no edit mode", "not erased", "status error", "not done", "usercode differs", "crc mismatch",
	"not armed", "instrument off", "bad image", "busy", "no memory", "edit mode stuck",
};

/* A note over the menu while the launcher waits (design transfer and load take seconds; the menu loop does not run). */
static void c4_note(const char *s)
{
	gfx_target_back();
	gfx_set_color(0x20406a);
	gfx_fill_rect(PANEL_X, PANEL_Y + PANEL_H - 40, PANEL_W, 40);
	gfx_set_color(0xffffff);
	gfx_draw_text(PANEL_X + 12, PANEL_Y + PANEL_H - 30, s);
	gfx_present();
}

static void c4_sleep_ms(u32 ms)
{
	while (ms--)
		el_delay(1000);
}

/* 0x6C = 1 (the button does not power off, 46 §5) written for a LOAD that may not have happened. Cleared only on our own
 * design (signature read again; the stock design never gets 0x6C) and only when the ESP says it is not loading and its key is
 * up; else left pending for c4_btn_poll in the menu. */
static u32 c4_btn_pending, c4_btn_t;

/* 1.0.7 (SEC-W-8 review 3, H1/H2): THE one rule for "which design runs", used before 0x6C = 1 (c4_load_fpga_do) and when the
 * lock is cleared (c4_btn_enable ← every refusal, c4_btn_poll). → 1 ours: our ID and a valid signature (sig filled);
 * 0 the stock design: exactly its ID A5 A5 5A 5A 5A 5A 5A 5A (44:53; the stock firmware compares the first word with 0xA5A55A5A,
 * 02:102) in C4_STOCK_READS reads in a row, 1 ms apart; -1 not known: anything else (0xFF/0x00 garbage, our ID without a
 * signature, another pattern, no design). Garbage never counts as "another design": -1 means no LOAD before the lock, and the
 * lock is taken as still on (c4_btn_pending stays, the text stays on the screen). */
#define C4_STOCK_READS 3u
static int c4_fpga_kind(u8 sig[8])
{
	static const u8 stock[8] = { 0xA5, 0xA5, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A };
	u8 id[8];
	u32 t, i, n_stock = 0;

	for (t = 0; t < 2 * C4_STOCK_READS + 2; t++) {
		if (t)
			el_delay(1000);
		if (c4_sig_usercode(id, sig) >= 0)
			return 1;
		for (i = 0; i < 8 && id[i] == stock[i]; i++)
			;
		if (i < 8) {
			n_stock = 0;                               /* not the exact stock pattern: the run starts again */
			continue;
		}
		if (++n_stock >= C4_STOCK_READS)
			return 0;
	}
	return -1;
}

/* → 0 the prohibition is off (read back: signature status byte sig[6] bit 2 = 0, 46 §5), 1 the stock design runs (c4_fpga_kind:
 * it never got 0x6C, nothing written), -1 still on / not known (pending stays). One bad bus read of our design never counts as
 * "off": up to 3 tries, each needs a valid signature. */
static int c4_btn_enable(void)
{
	u8 id[8], sig[8];
	u32 t;
	int k;

	if (c4_reply[2] == C4_ST_LOADING || c4_reply[11])
		return -1;                                     /* the key may be down: 0x6C must stay 1 */
	for (t = 0; t < 3; t++) {
		k = c4_fpga_kind(sig);
		if (k == 0) {
			c4_btn_pending = 0;
			return 1;
		}
		if (k < 0)
			return -1;                                 /* not known: the lock is taken as still on */
		if (sig[6] & 4)
			c4_regw1(0x6C, 0);                         /* our design: the button powers off again (after ≥ 8.8 ms up) */
		if (c4_sig_usercode(id, sig) >= 0 && !(sig[6] & 4)) {
			c4_btn_pending = 0;
			return 0;
		}
	}
	return -1;
}

static int c4_esp_fail(const char *what)
{
	char *d = c4_msg, *e = c4_msg + sizeof c4_msg;
	u32 r = c4_reply[6];

	d = c4_cat(d, what, e);
	d = c4_cat(d, ": ", e);
	d = c4_cat(d, r < sizeof c4_esp_err / sizeof c4_esp_err[0] ? c4_esp_err[r] : "?", e);
	if (c4_reply[10])
		c4_cat(d, "; stock design back, restart", e);
	c4_refused = 1;
	return -1;
}

/* The launcher's own battery level (launcher.c lb_poll: LRADC, 1-s average, stock level table), fresh = measured < 3 s ago
 * (as C_BATTERY "fresh"). Not fresh → measure now for up to C4_BATT_WAIT_MS. → 0..10, 0xFF = not measured. */
static u32 c4_batt_level(void)
{
	u32 i, s0 = lb_seq;

	if (lb_seq && REG32(FW_TICK_MS) - lb_t_done < 3000)
		return REG8(FW_BATT_LEVEL);
	for (i = 0; i < C4_BATT_WAIT_MS / 20 && lb_seq == s0; i++) {
		c4_sleep_ms(20);
		lb_poll();
	}
	return lb_seq != s0 ? REG8(FW_BATT_LEVEL) : 0xFFu;
}

/* Send the design and load it. → 0 ok (bi filled), -1 refused (c4_msg). */
static int c4_load_fpga_do(u32 uc, int ours_now, struct bootinfo *bi)
{
	char path[24], *d = path, *e = path + sizeof path;
	u8 *img = (u8 *)C4_IMG_ADDR;
	u32 n, br = 0, crc, off, tries, t0, lv, locked = 0;
	int dn;
	u8 id[8], sig[8];

	d = c4_cat(d, "/fpga/", e);
	d = c4_hex(d, uc, 8, e);
	c4_cat(d, ".bin", e);
	if (ff_open(ffil, path, FA_READ) != 0)
		return c4_fail("no /fpga/", uc, ".bin");
	n = fsize(ffil);
	if (n < 1024 || n > C4_IMG_MAX || ff_read(ffil, img, n, &br) != 0 || br != n) {
		ff_close(ffil);
		return c4_fail("cannot read /fpga/", uc, ".bin");
	}
	ff_close(ffil);
	crc = proto_crc32(img, n);
	c4_dbg.n = n;
	c4_dbg.crc = crc;
	c4_dbg.stage = 1;
	c4_note("FPGA design: sending to the ESP...");
	for (tries = 0; c4_cmd(C4_OP_STATUS, 0, 0, 0); tries++) {
		if (tries >= C4_ANSWER_WAIT_MS / C4_BUSY_STEP_MS)
			return c4_fail("ESP does not answer (C4 frames need ESP >= 0.13.0)", 0, 0);
		c4_sleep_ms(C4_BUSY_STEP_MS);
	}
	/* pieces in order from what the ESP has; resend from its rx_next after a lost frame */
	c4_dbg.stage = 2;
	for (tries = 0, off = 0; off < n && tries < 4;) {
		u32 k, p0 = off;
		el_bus_on();
		for (k = 0; k < 16 && off < n; k++) {
			u32 len = n - off < C4_PIECE ? n - off : C4_PIECE;
			u32 *h = (u32 *)fbuf;                       /* piece header + data, then c4_frame copies it */
			u32 i;
			h[0] = n; h[1] = off; h[2] = crc;
			for (i = 0; i < len; i++)
				fbuf[12 + i] = img[off + i];
			if (c4_frame(C4_T_PIECE, fbuf, 12 + len, 0))
				break;
			off += len;
		}
		el_bus_off();
		c4_dbg.batches++;
		if (c4_cmd_wait(C4_OP_STATUS, 0, C4_STATUS_WAIT_MS))         /* after the last piece the ESP checks the whole CRC: tens of ms */
			return c4_fail("ESP silent in design transfer, sent to ", off, "");
		if (c4_reply[4] != n || c4_reply[3] > n) {
			/* the first batch: piece 0 (it starts the image at the ESP) may be lost, the ESP then still shows an older one */
			if (p0 || ++tries >= 4)
				return c4_esp_fail("ESP image");
			c4_dbg.resends++;
			off = 0;
			continue;
		}
		c4_dbg.off = c4_reply[3];
		if (c4_reply[3] != off)                        /* something was lost: go on from what arrived */
			c4_dbg.resends++;
		off = c4_reply[3];
		if (off <= p0)                                 /* no progress (lost pieces, or a piece that would not go out) */
			tries++;
	}
	if (off < n)
		return c4_esp_fail("design transfer to the ESP failed");   /* the ESP's reason: bad image, no memory, CRC */
	c4_dbg.t_sent = REG32(FW_TICK_MS);
	if (c4_reply[2] != C4_ST_HAVE || c4_reply[5] != crc)
		return c4_esp_fail("ESP image check");
	c4_dbg.stage = 3;
	/* 1.0.5 (SEC-W-8 F5): battery before anything that leads to the key press; the launcher's own level (lb_poll) */
	lv = c4_batt_level();
	c4_dbg.batt = lv;
	if (lv == 0xFF)
		return c4_fail("Battery not measured: FPGA design not loaded", 0, 0);
	if (lv < C4_BATT_MIN) {
		char *d = c4_msg, *e = c4_msg + sizeof c4_msg;
		d = c4_cat(d, "Battery ", e);
		d = c4_hex(d, lv, 2, e);
		c4_cat(d, "/10: FPGA load needs >= 5/10, charge first", e);
		c4_refused = 1;
		return -1;
	}
	/* 1.0.5 (F3): ARM is safe to repeat; silence is its own refusal, not the reason of an older reply */
	if (c4_cmd_wait(C4_OP_ARM, crc, C4_STATUS_WAIT_MS))
		return c4_fail("ESP: no answer to ARM - try again", 0, 0);
	if (c4_reply[2] != C4_ST_ARMED)
		return c4_esp_fail("ESP arm");
	/* 1.0.5 (F2, safety rule 12): 0x6C = 1 only to a design whose signature is read again right now (the design may have
	 * changed during the transfer: HTTP load/reload at the ESP). The stock design now (c4_fpga_kind, exact ID) → nothing written:
	 * it never gets 0x6C; not known → no LOAD. Written → read back: bit 2 must be on, else no LOAD (no key press). */
	dn = c4_fpga_kind(sig);
	if (dn < 0) {                                      /* 1.0.7: neither ours with a signature nor exactly stock — no LOAD */
		c4_dbg.lock = 4;
		return c4_fail("FPGA design not known (no signature, not stock): no load, try again", 0, 0);
	}
	if (dn > 0) {
		c4_regw1(0x6C, 1);                             /* our design: the key press must not arm power-off (46 §5) */
		locked = 1;
		if (c4_sig_usercode(id, sig) < 0 || !(sig[6] & 4)) {
			c4_dbg.lock = 3;
			if (c4_btn_enable() < 0) {
				c4_btn_pending = 1;
				return c4_fail("Lock 0x6C not read back; button won't power off till lock clears", 0, 0);
			}
			return c4_fail("Lock 0x6C not read back: no load", 0, 0);
		}
		c4_dbg.lock = 1;
	} else
		c4_dbg.lock = ours_now ? 2 : 0;
	/* LOAD (ESP fpgaspi.c fs_cmd). FS_E_BUSY means two things: state LOADING — our LOAD was taken and only its reply was lost
	 * (c4_cmd sent it again): go on to the wait; state ARMED — someone else holds the ESP (HTTP JTAG/load, a flash write of the
	 * ESP, a pending restart): ask again every 250 ms for up to C4_BUSY_WAIT_MS. No answer meanwhile (a flash write stalls the
	 * ESP's tasks; a restart) is waited out the same way. State DONE after a resend: our load already finished. Anything else
	 * (e.g. NOT_ARMED after an ESP restart lost the image) → refusal with the ESP's reason; a tap starts it all again. */
	c4_dbg.stage = 4;
	for (tries = 0, t0 = REG32(FW_TICK_MS);; tries++) {
		int r = c4_cmd(C4_OP_LOAD, crc, uc, C4_KEY_MS);
		if (!r && (c4_reply[2] == C4_ST_LOADING || c4_reply[2] == C4_ST_DONE))
			break;
		if (!r && c4_reply[6] != C4_E_BUSY) {          /* the ESP answered and refused: no key press */
			if (locked && c4_btn_enable() < 0) {
				c4_btn_pending = 1;
				return c4_fail("ESP refused LOAD; button won't power off till lock clears", 0, 0);
			}
			return c4_esp_fail("ESP LOAD");
		}
		if (REG32(FW_TICK_MS) - t0 > C4_BUSY_WAIT_MS || tries >= C4_BUSY_WAIT_MS / C4_BUSY_STEP_MS) {
			if (r) {                                   /* LOAD may have been taken: 0x6C stays 1 (a press then must not arm) */
				c4_btn_pending = locked;
				return c4_fail(locked ? "No LOAD answer: button won't power off till ESP answers"
				                        : "ESP: no answer to LOAD", 0, 0);
			}
			if (locked && c4_btn_enable() < 0) {
				c4_btn_pending = 1;
				return c4_fail("ESP busy; button won't power off till lock clears", 0, 0);
			}
			return c4_fail("ESP busy (JTAG, flash write or restart) - try again", 0, 0);
		}
		if (!tries)
			c4_note("ESP busy: waiting...");
		c4_sleep_ms(C4_BUSY_STEP_MS);
	}
	c4_dbg.stage = 5;
	c4_note("FPGA design: loading (ESP holds the key)...");
	for (tries = 0, t0 = REG32(FW_TICK_MS);; tries++) {
		c4_sleep_ms(50);                               /* the firmware tick may stop while the FPGA reloads: count tries too */
		if (!c4_cmd(C4_OP_STATUS, 0, 0, 0) && c4_reply[2] != C4_ST_LOADING)
			break;
		if (REG32(FW_TICK_MS) - t0 > C4_LOAD_WAIT_MS || tries >= C4_LOAD_WAIT_MS / 50) {
			c4_btn_pending = locked;                   /* still loading or silent: the key may be down, 0x6C stays 1 */
			return c4_fail(locked ? "Load unfinished: button won't power off till ESP answers"
			                        : "ESP: load did not finish", 0, 0);
		}
	}
	if (c4_reply[2] != C4_ST_DONE) {
		/* 1.0.5 (F1): FAILED before the SRAM was erased (idcode, no memory: fpgaspi.c fs_task) leaves our design with 0x6C = 1;
		 * after an erase the stock design is back (0x6C = 0) or none runs. Clear it as in the other refusals. */
		if (locked && c4_btn_enable() < 0) {
			c4_btn_pending = 1;
			return c4_fail("FPGA load failed; button won't power off till lock clears", 0, 0);
		}
		return c4_esp_fail("FPGA load");
	}
	bi->flags |= BI_F_FPGA_LOADED;
	bi->fpga_jtag_usercode = c4_reply[7];
	bi->fpga_jtag_status = c4_reply[8];
	bi->fpga_load_ms = c4_reply[9];
	bi->fpga_image_len = n;
	bi->fpga_image_crc = crc;
	c4_dbg.stage = 6;
	return 0;
}

static int c4_load_fpga(u32 uc, int ours_now, struct bootinfo *bi)
{
	u32 i;
	int r;

	for (i = 0; i < sizeof c4_dbg / 4; i++)
		((volatile u32 *)&c4_dbg)[i] = 0;
	c4_dbg.magic = C4_DBG_MAGIC;
	c4_dbg.t_start = REG32(FW_TICK_MS);
	c4_dbg_on = 1;
	r = c4_load_fpga_do(uc, ours_now, bi);
	c4_dbg_on = 0;
	c4_dbg.t_end = REG32(FW_TICK_MS);
	if (r)
		c4_dbg.stage |= 0x80;
	return r;
}

static const struct app_desc *c4_find_desc(u32 base, u32 size, u32 *off)
{
	u32 i, k, s;

	for (i = 0; i + sizeof(struct app_desc) <= size; i += 4) {
		const u32 *w = (const u32 *)(base + i);
		if (w[0] != APPDESC_MAGIC || w[2] != sizeof(struct app_desc))
			continue;
		for (k = 0, s = 0; k < 7; k++)
			s += w[k];
		if (s + w[7] == APPDESC_CHECK_BASE) {
			*off = i;
			return (const struct app_desc *)w;
		}
	}
	return 0;
}

static int c4_read_cal(struct bootinfo *bi, u32 uc)
{
	char path[64], *d = path, *e = path + sizeof path;
	u32 i, n, br = 0;
	u8 *dst = (u8 *)BOOTINFO_DATA;

	d = c4_cat(d, "/cal/", e);
	for (i = 0; i < 4; i++)
		d = c4_hex(d, bi->sid[i], 8, e);
	d = c4_cat(d, "_", e);
	d = c4_hex(d, uc, 8, e);
	c4_cat(d, ".cal", e);
	if (ff_open(ffil, path, FA_READ) != 0)
		return 0;                                      /* no calibration: allowed unless the app needs it */
	n = fsize(ffil);
	if (n == 0 || n > BOOTINFO_END - BOOTINFO_DATA || ff_read(ffil, dst, n, &br) != 0 || br != n) {
		ff_close(ffil);
		return -1;
	}
	ff_close(ffil);
	bi->cal.addr = BOOTINFO_DATA;
	bi->cal.len = n;
	bi->cal_crc = proto_crc32(dst, n);
	bi->flags |= BI_F_CAL;
	return 1;
}

/* Called by start_app() after the image is in place and its sum is right. → 0 go, -1 refused (c4_msg set). */
static int c4_prepare(const struct app_hdr *h, const char *path)
{
	struct bootinfo *bi = (struct bootinfo *)BOOTINFO_ADDR;
	const struct app_desc *ad;
	u32 i, off = 0xFFFFFFFFu;
	u8 id[8], sig[8];
	int uc_now, cal;

	c4_msg[0] = 0;
	c4_refused = 0;
	for (i = 0; i < BOOTINFO_SIZE / 4; i++)
		((volatile u32 *)bi)[i] = 0;
	ad = c4_find_desc(h->load_addr, h->size, &off);
	if (ad && ad->contract > BOOTINFO_CONTRACT)
		return c4_fail("app needs a newer launcher", 0, 0);
	bi->magic = 0;                                     /* set last */
	bi->contract = BOOTINFO_CONTRACT;
	bi->size = BOOTINFO_SIZE;
	c4_put_str(bi->launcher, PLUGIN_BUILD, 16);
	bi->reason = c4_reason;
	bi->fw_check = fw_check;
	bi->app.addr = h->load_addr;
	bi->app.len = h->size;
	bi->app_entry = h->entry;
	bi->app_sum = h->sum;
	bi->app_desc_off = ad ? off : 0xFFFFFFFFu;
	c4_put_str(bi->app_path, path, 48);
	for (i = 0; i < 4; i++)
		bi->sid[i] = REG32(SID_BASE + 4 * i);
	bi->flags |= BI_F_SID;
	uc_now = c4_sig_usercode(id, sig);
	if (ad && ad->fpga_usercode) {
		u32 uc = ad->fpga_usercode & 0xffff;
		bi->fpga_usercode = uc;
		if (uc_now != (int)uc || (ad->flags & APPDESC_RELOAD_FPGA)) {
			if (c4_load_fpga(uc, uc_now >= 0, bi))
				return -1;
			bi->esp_link = 1;
			uc_now = c4_sig_usercode(id, sig);
		}
		if (uc_now != (int)uc)
			return c4_fail(uc_now < 0 ? "no signature 0x6C after the load, want " : "wrong design running, want ", uc,
			               "");
	}
	for (i = 0; i < 8; i++) {
		bi->fpga_id[i] = id[i];
		bi->fpga_sig[i] = uc_now >= 0 ? sig[i] : 0;
	}
	if (uc_now >= 0)
		bi->flags |= BI_F_FPGA_SIG;
	cal = c4_read_cal(bi, bi->fpga_usercode);
	if (cal < 0)
		return c4_fail("cannot read the calibration file", 0, 0);
	if (!cal && ad && (ad->flags & APPDESC_NEED_CAL))
		return c4_fail("no /cal/<SID>_", bi->fpga_usercode, ".cal");
	if (REG8(FW_USB_TYPE) == USB_CDC)
		bi->flags |= BI_F_USB_ON;
	if (REG32(FW_USB_CONNECTED))
		bi->flags |= BI_F_USB_HOST;
	if (REG8(FW_CHARGE_FLAG) & 1)
		bi->flags |= BI_F_CHARGING;
	bi->fb_addr = FW_FB_FRONT;
	bi->fb_w = FB_W;
	bi->fb_h = FB_H;
	bi->fb_stride = FB_STRIDE;
	bi->fb_format = 1;
	bi->n_used = 1;
	bi->used[0].addr = BOOTINFO_ADDR;
	bi->used[0].len = BOOTINFO_END - BOOTINFO_ADDR;
	bi->tick_ms = REG32(FW_TICK_MS);
	bi->crc = proto_crc32((const u8 *)bi + 16, BOOTINFO_SIZE - 16);
	bi->magic = BOOTINFO_MAGIC;
	return 0;
}

/* Menu loop, once a second while 0x6C = 1 is pending: ESP answers, not loading, key up → clear it (c4_btn_enable). */
static void c4_btn_poll(void)
{
	u32 now = REG32(FW_TICK_MS);

	if (!c4_btn_pending || now - c4_btn_t < 1000)
		return;
	c4_btn_t = now;
	int r;

	if (c4_cmd(C4_OP_STATUS, 0, 0, 0) || (r = c4_btn_enable()) < 0)
		return;                                        /* the message on screen still says the button is disabled */
	{
		char *d = c4_msg, *e = c4_msg + sizeof c4_msg;
		c4_cat(d, r ? "Stock FPGA design runs: no power-off lock" : "Lock 0x6C read back off: power button works", e);
	}
}

/* 1.0.6 (SEC-W-8 G2): a start (tap or APP_START) while c4_btn_pending — the app would take over the main loop and nobody would
 * clear 0x6C = 1. The menu stays, c4_btn_poll goes on asking the ESP; once the lock is read back off, starts work again. */
#define C4_LOCK_WAIT_TEXT "Power-button lock 0x6C still on: wait until it clears, then start"
static void c4_lock_refuse(void)
{
	char *d = c4_msg, *e = c4_msg + sizeof c4_msg;
	c4_cat(d, C4_LOCK_WAIT_TEXT, e);
	c4_refused = 1;
}

/* The refusal over the menu title (the menu is back after a refusal). */
static void c4_draw_msg(void)
{
	if (!c4_refused)
		return;
	gfx_set_color(0x802020);
	gfx_fill_rect(PANEL_X, PANEL_Y + PANEL_H - 40, PANEL_W, 40);
	gfx_set_color(0xffffff);
	gfx_draw_text(PANEL_X + 12, PANEL_Y + PANEL_H - 30, c4_msg);
}
