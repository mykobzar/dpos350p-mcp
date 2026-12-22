/* The channel to the ESP module over SPI0 (dpos350p/docs/32_esp_module.md §3.3): the same protocol as USB, carried to TCP by the module.
 * Shared by the launcher and the apps, runs once per frame from usb_service(), and only touches SPI0 from the main loop, as the firmware
 * does, so the two never meet. The ESP is a slave: frames go with CS = 1 (the NOR is not selected), a short CS = 0 without clocks ends one.
 * Exchange: REQ frame (bytes accepted so far) → the ESP prepares its reply and opens MISO for at most 20 ms → 256 dummy bytes move its
 * queue on to a transaction that sees the fresh reply → the reply is read. Nothing answering: back off to once a second; USB works on. */
#define EL_TCR 0x01c68008u
#define EL_FCR 0x01c68018u
#define EL_FSR 0x01c6801cu
#define EL_CCR 0x01c68024u
#define EL_MBC 0x01c68030u
#define EL_MTC 0x01c68034u
#define EL_BCC 0x01c68038u
#define EL_TXD 0x01c68200u
#define EL_RXD 0x01c68300u
#define EL_CLK_N 2u                     /* 200 MHz / 6 = 33 MHz; 50 MHz gave no more throughput on real traffic (2026-11-07) */
#define EL_MAGIC 0x314c5344u            /* "DSL1" */
#define EL_REPLY_MAGIC 0x31525344u      /* "DSR1" */
#define EL_REPLY 4096u
#define EL_FRAME 8192u
#define EL_ACK_READ 256u                /* while a response goes out only the confirmation is needed */
#define EL_BUDGET_MS 400u               /* per main-loop frame */
#define EL_REPLY_WAIT_US 400u
#define EL_FRAME_WAIT_US 1200u          /* after a data frame: the ESP takes 0.9 ms on average to store it, and answers in order */
#define EL_LINGER_MS 8u                 /* after activity keep asking: the PC's next request arrives within milliseconds */
#define EL_TICKS_US 24u                 /* generic counter, 24 MHz */

static u32 el_buf[EL_FRAME / 4], el_reply[EL_REPLY / 4];
static u32 el_seq, el_taken, el_conn, el_credit, el_fail, el_last_ms, el_peek_ms, el_ccr, el_ok, el_dseq, el_pend;
u32 el_why, el_why_seq, el_why_got;   /* where the last exchange failed, for reading over USB */

static inline u32 el_cnt(void)
{
	u32 lo, hi;

	__asm__ volatile("mrrc p15, 0, %0, %1, c14" : "=r"(lo), "=r"(hi));
	(void)hi;
	return lo;
}

static void el_delay(u32 us)
{
	u32 t = el_cnt();

	while (el_cnt() - t < us * EL_TICKS_US)
		;
}

static void el_cs_pulse(void)
{
	REG32(EL_TCR) = REG32(EL_TCR) & 0xffffff4fu;
	el_delay(2);
	REG32(EL_TCR) = (REG32(EL_TCR) & 0xffffff4fu) | 0x80;
	el_delay(80);                        /* the ESP needs tens of microseconds to set up the next transaction */
}

/* len: multiple of 32. out = 0: dummy bytes; in = 0: received bytes dropped. */
static int el_xfer(const u32 *out, u32 *in, u32 len)
{
	u32 t = out ? len : 0, r = len, start = el_cnt(), i;

	REG32(EL_MBC) = len;
	REG32(EL_MTC) = t;
	REG32(EL_BCC) = t;
	REG32(EL_TCR) |= 0x80000000u;
	while (t || r) {
		if (t && ((REG32(EL_FSR) >> 16) & 0xff) < 0x20) {
			for (i = 0; i < 8; i++)
				REG32(EL_TXD) = *out++;
			t -= 32;
		}
		if (r && (REG32(EL_FSR) & 0xff) >= 0x20) {
			for (i = 0; i < 8; i++) {
				u32 w = REG32(EL_RXD);

				if (in)
					*in++ = w;
			}
			r -= 32;
		}
		if (el_cnt() - start > 50000 * EL_TICKS_US)
			return -1;
	}
	while (REG32(EL_TCR) & 0x80000000u)
		if (el_cnt() - start > 50000 * EL_TICKS_US)
			return -1;
	return 0;
}

static void el_bus_on(void)
{
	el_ccr = REG32(EL_CCR);
	REG32(EL_CCR) = EL_CLK_N | 0x1000;
	REG32(EL_FCR) |= 0x80008000u;
}

static void el_bus_off(void)
{
	REG32(EL_FCR) |= 0x80008000u;
	REG32(EL_CCR) = el_ccr;
}

/* One REQ and its reply; 1 = a good reply is in el_reply. */
static int el_exchange(u32 want)
{
	u32 b[8], len, c;

	b[0] = EL_MAGIC;
	b[1] = ++el_seq;
	b[2] = 2;
	b[3] = 8;
	b[4] = el_taken;
	b[5] = want;
	b[6] = proto_crc32((const uint8_t *)&b[4], 8);
	b[7] = 0;
	el_cs_pulse();
	if (el_xfer(b, 0, 32)) {
		el_why = 1;
		return 0;
	}
	el_cs_pulse();
	el_delay(out_frame ? EL_FRAME_WAIT_US : EL_REPLY_WAIT_US);
	if (el_xfer(0, 0, 256)) {
		el_why = 2;
		return 0;
	}
	el_cs_pulse();
	if (el_xfer(0, el_reply, want)) {
		el_why = 3;
		return 0;
	}
	el_cs_pulse();
	el_why_seq = el_seq;
	el_why_got = el_reply[1];
	if (el_reply[0] != EL_REPLY_MAGIC) {
		el_why = 4;
		return 0;
	}
	if (el_reply[1] != el_seq) {
		el_why = 5;
		return 0;
	}
	len = el_reply[4];
	if (len > want - 32) {
		el_why = 6;
		return 0;
	}
	c = proto_crc32((const uint8_t *)el_reply + 4, 24 + len);
	if (((const u8 *)el_reply)[28 + len] != (u8)c || ((const u8 *)el_reply)[29 + len] != (u8)(c >> 8) ||
	    ((const u8 *)el_reply)[30 + len] != (u8)(c >> 16) || ((const u8 *)el_reply)[31 + len] != (u8)(c >> 24)) {
		el_why = 7;
		return 0;
	}
	el_ok++;
	return 1;
}

/* Bytes of the reply to the protocol, while no response is pending. 1 = more bytes are left in this reply. */
static int el_take(void)
{
	u32 base = el_reply[3], len = el_reply[4], off, n;
	const u8 *d = (const u8 *)el_reply + 28;

	if (el_reply[2] != el_conn) {        /* a new client on the module: a fresh stream */
		el_conn = el_reply[2];
		el_taken = 0;
		el_pend = 0;
		out_frame = 0;
		out_spi = 0;
		proto_init();
	}
	el_credit = el_reply[5];
	if (el_pend && el_reply[6] == el_dseq) {   /* the module has our frame: on to the next piece */
		out_off += el_pend;
		el_pend = 0;
		if (out_off == out_len) {
			out_frame = 0;
			out_spi = 0;
			out_frames++;
		}
	}
	while (!out_frame) {
		off = el_taken - base;
		if (off >= len)
			return 0;
		n = len - off;
		if (n > proto_room())
			n = proto_room();
		el_feeding = 1;
		proto_feed(d + off, n);
		el_feeding = 0;
		el_taken += n;
	}
	return el_taken - base < len;
}

/* One piece of the pending response. It stays pending until a reply confirms it; a lost frame goes again with the same number. */
static void el_send(void)
{
	u32 n, total, i, c;
	u8 *q = (u8 *)&el_buf[4];

	if (!out_frame || !out_spi)
		return;
	n = el_pend;
	if (!n) {
		n = out_len - out_off;
		if (n > EL_FRAME - 52)
			n = EL_FRAME - 52;
		if (n > el_credit)
			n = el_credit;
		if (!n)
			return;
		if (!++el_dseq)
			el_dseq = 1;
		el_pend = n;
		for (i = 0; i < n; i++)
			q[i] = out_frame[out_off + i];
		c = proto_crc32(q, n);
		q[n] = (u8)c; q[n + 1] = (u8)(c >> 8); q[n + 2] = (u8)(c >> 16); q[n + 3] = (u8)(c >> 24);
		el_buf[0] = EL_MAGIC;
		el_buf[1] = el_dseq;
		el_buf[2] = 3;
		el_buf[3] = n;
	}
	total = (n + 20 + 31) & ~31u;
	el_cs_pulse();
	if (!el_xfer(el_buf, 0, total))
		el_cs_pulse();
}

static void el_service(void)
{
	u32 t0 = REG32(FW_TICK_MS), active = t0;

	if (el_fail >= 8 && t0 - el_last_ms < 1000)
		return;
	el_last_ms = t0;
	if (out_frame && !out_spi)           /* a USB response is going out: not now */
		return;
	el_bus_on();
	for (;;) {
		int more;
		u32 now;

		if (!el_exchange(out_frame ? EL_ACK_READ : EL_REPLY)) {
			el_fail++;
			if (el_fail >= 8 || REG32(FW_TICK_MS) - t0 >= EL_BUDGET_MS)
				break;
			continue;
		}
		el_fail = 0;
		more = el_take();
		el_send();
		now = REG32(FW_TICK_MS);
		if (out_frame)
			out_spi_ms = now;
		if (more || out_frame || el_reply[4])
			active = now;
		if (now - t0 >= EL_BUDGET_MS || now - active >= EL_LINGER_MS || !el_reply[2])
			break;
	}
	el_bus_off();
}

/* For the capture wait: is the module holding a request? Bytes stay at the module until the main loop takes them. */
static int __attribute__((unused)) el_pending(void)
{
	u32 now = REG32(FW_TICK_MS);
	int got = 0;

	if (now - el_peek_ms < 30 || el_fail >= 8)
		return 0;
	el_peek_ms = now;
	el_bus_on();
	if (el_exchange(EL_REPLY))
		got = el_reply[2] && el_reply[2] == el_conn && el_reply[4] && el_taken - el_reply[3] < el_reply[4];
	el_bus_off();
	return got;
}
