/* Copied from patch/plugin/proto.c (2026-11-08, A3) for the bare core: pure C, no firmware calls. Keep in sync by hand. */
/* Command handling for our oscilloscope (dpos350p/docs/21_protocol.md §2–4).
 * The old firmware only sends every received USB packet back unchanged; this file is the replacement behaviour:
 * the PC sends a request frame, the instrument answers with a response frame. Same frame format as the PC side
 * (host/dposlib/proto.py), so both sides are checked by the same tests. Compiled into the plugin (ARM) and for PC tests (x86). */
#include "proto.h"

/* ---- part 1: checksums (CRC-16/CCITT-FALSE for the header, CRC-32/ISO-HDLC for the payload) ---- */

static uint32_t crc32_table[256];

static void crc32_init(void)
{
	uint32_t i, j, c;

	for (i = 0; i < 256; i++) {
		for (c = i, j = 0; j < 8; j++)
			c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
		crc32_table[i] = c;
	}
}

/* The table is built on first use, not only in proto_ctx_init(): bootinfo_init() (core.c step 5) checks the launcher's
 * block before any transport is set up. With the table still zero every CRC came out 0xFFFFFFFF and a good block was
 * rejected as "info block invalid" (r7, W-9). crc32_table[1] is 0x77073096 once built. */
uint32_t proto_crc32(const uint8_t *p, uint32_t n)
{
	uint32_t c = 0xffffffffu;

	if (!crc32_table[1])
		crc32_init();
	while (n--)
		c = crc32_table[(c ^ *p++) & 0xff] ^ (c >> 8);
	return ~c;
}

static uint16_t crc16(const uint8_t *p, uint32_t n)
{
	uint16_t c = 0xffff;
	int i;

	while (n--) {
		c ^= (uint16_t)(*p++ << 8);
		for (i = 0; i < 8; i++)
			c = (c & 0x8000) ? (uint16_t)((c << 1) ^ 0x1021) : (uint16_t)(c << 1);
	}
	return c;
}

/* ---- part 2: building a response frame ---- */

struct proto_stats pstats;

/* All state lives in the selected context (proto.h struct proto_ctx). */
static struct proto_ctx proto_default;
struct proto_ctx *proto_cur = &proto_default;
#define tx (proto_cur->tx)
#define lin (proto_cur->lin)
#define lin_n (proto_cur->lin_n)
#define idle_ticks (proto_cur->idle_ticks)
#define fed_since_tick (proto_cur->fed_since_tick)
#define last (proto_cur->last)
uint8_t *proto_payload_buf(void) { return tx + 16; }

static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }
static uint32_t get16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t get32(const uint8_t *p) { return get16(p) | get16(p + 2) << 16; }

/* Remembered last answer (≤ 256 bytes of payload): a repeated request with the same (cmd, seq) gets the same answer
 * without doing the command again (21_protocol.md §3.3). */

/* The payload is already in tx + 16; add header and CRC, hand the frame to the platform. */
static void send_frame(uint16_t cmd, uint16_t seq, uint16_t status, uint32_t len, uint8_t flags)
{
	uint8_t *h = tx;
	uint32_t total = 16 + len, i;

	h[0] = 0xa5; h[1] = 0x35; h[2] = PROTO_MAJOR; h[3] = F_RESPONSE | flags;
	put16(h + 4, cmd); put16(h + 6, seq); put16(h + 8, status); put32(h + 10, len);
	put16(h + 14, crc16(h, 14));
	if (len) {
		put32(tx + 16 + len, proto_crc32(tx + 16, len));
		total += 4;
	}
	if (!(flags & F_CACHED)) {
		last.valid = len <= sizeof last.pl;
		last.cmd = cmd; last.seq = seq; last.status = status; last.len = len;
		for (i = 0; last.valid && i < len; i++)
			last.pl[i] = tx[16 + i];
	}
	pstats.tx_bytes += total;
	proto_cur->out(tx, total);
}

/* Event frame (docs/45 §0.5) into buf (16 + n + 4 bytes): flags F_EVENT, seq 0, status 0. The transports send it between
 * responses (events.c); the PC need not answer. */
uint32_t proto_event_frame(uint8_t *buf, uint16_t code, const uint8_t *p, uint32_t n)
{
	uint32_t i;

	buf[0] = 0xa5; buf[1] = 0x35; buf[2] = PROTO_MAJOR; buf[3] = F_EVENT;
	put16(buf + 4, code); put16(buf + 6, 0); put16(buf + 8, 0); put32(buf + 10, n);
	put16(buf + 14, crc16(buf, 14));
	for (i = 0; i < n; i++)
		buf[16 + i] = p[i];
	if (!n)
		return 16;
	put32(buf + 16 + n, proto_crc32(buf + 16, n));
	return 16 + n + 4;
}

static void send_error(uint16_t cmd, uint16_t seq, uint16_t status, uint16_t detail, const char *text)
{
	uint8_t *p = tx + 16;
	uint32_t n = 2;

	put16(p, detail);
	while (text && *text && n < 2 + 64)
		p[n++] = (uint8_t)*text++;
	send_frame(cmd, seq, status, n, 0);
}

/* ---- part 3: one complete, checked request ---- */

static void do_request(uint8_t ver, uint16_t cmd, uint16_t seq, const uint8_t *p, uint32_t n)
{
	struct cmd_result r;
	uint8_t *out = tx + 16;
	uint32_t i;
	int st;

	if (ver != PROTO_MAJOR) {
		send_error(cmd, seq, E_VERSION, PROTO_MAJOR, "protocol major version");
		return;
	}
	if (last.valid && last.cmd == cmd && last.seq == seq) {   /* the PC repeated a request: same answer again */
		pstats.dup_hits++;
		for (i = 0; i < last.len; i++)
			out[i] = last.pl[i];
		send_frame(cmd, seq, last.status, last.len, F_CACHED);
		return;
	}
	pstats.frames_ok++;
	if (cmd == C_PING) {
		for (i = 0; i < n; i++)
			out[i] = p[i];
		send_frame(cmd, seq, OK, n, 0);
		return;
	}
	if (cmd == C_GET_LINK_STATS) {
		const uint32_t *s = (const uint32_t *)&pstats;
		for (i = 0; i < sizeof pstats / 4; i++)
			put32(out + 4 * i, s[i]);
		send_frame(cmd, seq, OK, sizeof pstats, 0);
		return;
	}
	r.out = out; r.out_len = 0; r.detail = 0; r.text = 0;
	st = proto_cmd(cmd, p, n, &r);
	if (st == OK)
		send_frame(cmd, seq, OK, r.out_len, 0);
	else
		send_error(cmd, seq, (uint16_t)st, r.detail, r.text ? r.text : (st == E_UNKNOWN_CMD ? "unknown command" : ""));
}

/* ---- part 4: incoming byte stream → requests ---- */

#define LIN_SIZE PROTO_LIN_SIZE

static const char ver_line[] = "#OK,DPOS350P-MCP,plugin=1.0,fw=2025-06-19,proto=2.0\r\n";
static const char err_line[] = "#ERR,UNKNOWN\r\n";

static void drop(uint32_t k)
{
	uint32_t i;

	for (i = k; i < lin_n; i++)
		lin[i - k] = lin[i];
	lin_n -= k;
}

/* Text probe for terminals: "#VER" + CR/LF → one text line (21_protocol.md §2.2).
 * Returns 0: need more bytes, 1: answered (a line was queued), 2: it was not text, one byte dropped. */
static int ascii_probe(void)
{
	uint32_t i;
	int is_ver;

	for (i = 0; i < lin_n && i <= 32; i++) {
		if (lin[i] == '\r' || lin[i] == '\n') {
			is_ver = i == 4 && lin[1] == 'V' && lin[2] == 'E' && lin[3] == 'R';
			proto_cur->out((const uint8_t *)(is_ver ? ver_line : err_line), is_ver ? sizeof ver_line - 1 : sizeof err_line - 1);
			drop(i + 1);
			return 1;
		}
		if (lin[i] < 0x20 || lin[i] >= 0x7f) {
			drop(1);                    /* not text after all */
			return 2;
		}
	}
	if (lin_n > 32) {
		drop(1);
		return 2;
	}
	return 0;
}

/* Look for one complete frame in lin and act on it. Returns 1 if a response was queued (caller must wait until it is sent). */
static int parse_one(void)
{
	uint32_t i, len, need;

	while (lin_n) {
		if (lin[0] == '#') {
			int r = ascii_probe();
			if (r != 2)
				return r;               /* 0: wait for the rest of the line, 1: answered */
			continue;
		}
		for (i = 0; i + 1 < lin_n && !(lin[i] == 0xa5 && lin[i + 1] == 0x35); i++)
			;
		if (i)
			drop(i);
		if (lin_n < 16)
			return 0;
		if (crc16(lin, 14) != get16(lin + 14)) {
			pstats.bad_hdr++;
			drop(1);
			continue;
		}
		len = get32(lin + 10);
		if (len > MAX_REQ) {
			uint16_t cmd = (uint16_t)get16(lin + 4), seq = (uint16_t)get16(lin + 6);
			drop(16);                   /* payload of an oversized frame is not taken: resync on the next start */
			send_error(cmd, seq, E_BAD_LEN, MAX_REQ, "request payload too long");
			return 1;
		}
		need = 16 + len + (len ? 4 : 0);
		if (lin_n < need)
			return 0;
		if (len && proto_crc32(lin + 16, len) != get32(lin + 16 + len)) {
			pstats.bad_crc++;
			send_error((uint16_t)get16(lin + 4), (uint16_t)get16(lin + 6), E_BAD_CRC, 0, "");
			drop(need);
			return 1;
		}
		do_request(lin[2], (uint16_t)get16(lin + 4), (uint16_t)get16(lin + 6), lin + 16, len);
		drop(need);
		return 1;
	}
	return 0;
}

void proto_ctx_init(struct proto_ctx *c, void (*out)(const uint8_t *frame, uint32_t len))
{
	if (!crc32_table[1])
		crc32_init();
	struct proto_ctx *keep = proto_cur;
	proto_cur = c;                      /* the field names are macros on proto_cur in this file */
	proto_cur->out = out;
	lin_n = idle_ticks = fed_since_tick = 0;
	last.valid = 0;
	proto_cur = keep;
}

void proto_select(struct proto_ctx *c)
{
	proto_cur = c ? c : &proto_default;
}

void proto_init(void)
{
	proto_ctx_init(&proto_default, proto_out);
}

uint32_t proto_room(void)
{
	return LIN_SIZE - lin_n;
}

/* Add bytes (at most proto_room()) and handle at most one request. Returns 1 if a response was queued. */
int proto_feed(const uint8_t *data, uint32_t n)
{
	uint32_t i;

	if (n > LIN_SIZE - lin_n)
		n = LIN_SIZE - lin_n;
	for (i = 0; i < n; i++)
		lin[lin_n + i] = data[i];
	lin_n += n;
	fed_since_tick += n;
	pstats.rx_bytes += n;
	return parse_one();
}

void proto_tick(void)
{
	if (lin_n && !fed_since_tick && ++idle_ticks >= 8) {
		pstats.resync_drops++;          /* half a frame and silence: start over */
		lin_n = 0;
	}
	if (fed_since_tick)
		idle_ticks = 0;
	fed_since_tick = 0;
}
