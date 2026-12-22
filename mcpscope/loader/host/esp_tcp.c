/* L4-A: TCP 5350 bridge ↔ frames of kinds 2, 3 of the ESP module model (host/esp_mod.c includes this file; a fake ESP module transmitter for
 * the loader Wi-Fi channel tests). Repeats the ESP module code 0.15.0 mcpscope/esp/main/spilink.c:439-503 (sl_frame, kinds 2, 3) and
 * :507-560 (sl_tcp_serve: rings PC → device 8 KB, device → PC 256 KB, new client — client number + 1, rings reset) —
 * following the code line by line; the ESP module checks the DPOSAUTH line password itself and does not pass it on (here the connection is already past it).
 * PC side (test): tcp_connect, tcp_send, tcp_recv, tcp_close; the TCP client is instantaneous (the network is not modeled). */
#define TC_P2D 8192u                       /* SL_P2D */
#define TC_D2P (256u * 1024u)              /* SL_D2P */
#define TC_REPLY 4096u                     /* SL_REPLY */

static struct {
	uint8_t p2d[TC_P2D], d2p[TC_D2P];
	uint32_t p2d_wr, p2d_rd, d2p_wr, d2p_rd, conn, d_seq;
	int tcp_on;
	uint32_t reqs, d_frames, d_no_room, seq_gaps, conn_base;
	uint32_t hold_d2p;                     /* test: the ESP module does not forward into TCP (the client is not reading) */
} T;

/* "DSR1" reply to a kind 2 frame — spilink.c:454-472. The model puts the reply into M.reply (REPLY_MAX 256 in L2) — here an own buffer
 * of 4096, mod_miso returns it if the window was opened by this frame (tc_reply_on). */
static uint8_t tc_reply[TC_REPLY];
static int tc_reply_on;

static void tc_frame2(const uint8_t *p, uint32_t seq)
{
	uint32_t ack = rd32(p), want = rd32(p + 4);
	T.reqs++;
	if ((int32_t)(ack - T.p2d_rd) > 0 && (int32_t)(T.p2d_wr - ack) >= 0) T.p2d_rd = ack;
	uint32_t base = T.p2d_rd, have = T.p2d_wr - base, room = (want > TC_REPLY ? TC_REPLY : want) - 32;
	if (have > room) have = room;
	memset(tc_reply, 0, sizeof tc_reply);
	for (uint32_t i = 0; i < have; i++) tc_reply[28 + i] = T.p2d[(base + i) % TC_P2D];
	wr32(tc_reply, 0x31525344u); wr32(tc_reply + 4, seq); wr32(tc_reply + 8, T.tcp_on ? T.conn : 0);
	wr32(tc_reply + 12, base); wr32(tc_reply + 16, have);
	wr32(tc_reply + 20, T.tcp_on ? TC_D2P - (T.d2p_wr - T.d2p_rd) : 0);
	wr32(tc_reply + 24, T.d_seq);
	wr32(tc_reply + 28 + have, upd_port_crc32(0, tc_reply + 4, 24 + have));
	tc_reply_on = 1;
}

/* Kind 3 frame — spilink.c:492-503: accepted only if there is a client, the number is not a repeat and there is room. */
static void tc_frame3(const uint8_t *p, uint32_t seq, uint32_t len)
{
	if (seq == T.d_seq) { T.seq_gaps++; return; }
	if (!T.tcp_on) return;
	if (TC_D2P - (T.d2p_wr - T.d2p_rd) < len) { T.d_no_room++; return; }
	T.d_frames++;
	for (uint32_t i = 0; i < len; i++) T.d2p[(T.d2p_wr + i) % TC_D2P] = p[i];
	T.d2p_wr += len;
	T.d_seq = seq;
}

/* ---- PC side ---- */
void tcp_connect(void)                     /* sl_tcp_serve after the DPOSAUTH line: rings reset, client number + 1 */
{
	T.tcp_on = 0;
	T.p2d_rd = T.p2d_wr = 0;
	T.d2p_rd = T.d2p_wr = 0;
	T.conn++;
	if (!T.conn) T.conn = 1;
	T.tcp_on = 1;
}
void tcp_close(void) { T.tcp_on = 0; }
uint32_t tcp_send(const uint8_t *b, uint32_t n)   /* → how many bytes fit into the PC → device ring */
{
	if (!T.tcp_on) return 0;
	uint32_t room = TC_P2D - (T.p2d_wr - T.p2d_rd);
	if (n > room) n = room;
	for (uint32_t i = 0; i < n; i++) T.p2d[(T.p2d_wr + i) % TC_P2D] = b[i];
	T.p2d_wr += n;
	return n;
}
uint32_t tcp_recv(uint8_t *b, uint32_t cap)
{
	if (T.hold_d2p) return 0;
	uint32_t have = T.d2p_wr - T.d2p_rd;
	if (have > cap) have = cap;
	for (uint32_t i = 0; i < have; i++) b[i] = T.d2p[(T.d2p_rd + i) % TC_D2P];
	T.d2p_rd += have;
	return have;
}
enum { TS_CONN = 0, TS_ON, TS_REQS, TS_DFRAMES, TS_NOROOM, TS_SEQGAPS, TS_DSEQ, TS_P2D_PEND, TS_D2P_PEND };
int64_t tcp_stat(int what)
{
	switch (what) {
	case TS_CONN: return T.conn;
	case TS_ON: return T.tcp_on;
	case TS_REQS: return T.reqs;
	case TS_DFRAMES: return T.d_frames;
	case TS_NOROOM: return T.d_no_room;
	case TS_SEQGAPS: return T.seq_gaps;
	case TS_DSEQ: return T.d_seq;
	case TS_P2D_PEND: return T.p2d_wr - T.p2d_rd;
	case TS_D2P_PEND: return T.d2p_wr - T.d2p_rd;
	}
	return -1;
}
void tcp_set_dseq(uint32_t v) { T.d_seq = v; }           /* test: the number the ESP module remembers from the previous session */
void tcp_hold(int on) { T.hold_d2p = (uint32_t)on; }      /* test: the client is not reading */
void tcp_reset(void) { memset(&T, 0, sizeof T); tc_reply_on = 0; }
