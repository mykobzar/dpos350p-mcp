/* R4-zh: checks of link.c + proto.c (copy of the core) on the PC with the fake ESP. Built three times: LINK_TOUCH_GUARD = 0, 1, 2
 * (run_tests.sh). Result: "ok N" or the first failure with its line number, exit code ≠ 0. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "fake.h"
#include "pc.h"
#include "hwhost.h"

static int nok, nfail;
#define CHECK(c) do { if (c) nok++; else { nfail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static uint16_t seqn = 100;
static void p16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void p32(uint8_t *p, uint32_t v) { p16(p, v); p16(p + 2, v >> 16); }
static uint32_t g16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t g32(const uint8_t *p) { return g16(p) | g16(p + 2) << 16; }

static int req(uint16_t cmd, const void *d, uint32_t n, struct pc_frame *f)
{
	return pc_request(cmd, ++seqn, d, n, f, 3000);
}
static int memrd(uint32_t a, uint32_t n, struct pc_frame *f)
{
	uint8_t q[8];
	p32(q, a); p32(q + 4, n);
	return req(0x0F10, q, 8, f);
}
static int touch(int act, int x, int y, struct pc_frame *f)
{
	uint8_t q[8] = { (uint8_t)act, 0 };
	p16(q + 2, (uint32_t)x); p16(q + 4, (uint32_t)y); p16(q + 6, 2);
	return req(0x0410, q, 8, f);
}

static char status_txt[256] = "state=PLAY\nf_khz=101700\naudio=OFF\n";

int main(void)
{
	struct pc_frame f;
	uint8_t q[64];
	int x, y, ev;

	for (int r = 0; r < 600; r++)
		for (int c = 0; c < 1022; c++)
			fh_fb[r][c] = (uint16_t)(r * 1022 + c);
	link_init();
	link_set_status(status_txt, (uint32_t)strlen(status_txt));

	/* ---- no client: rare polling, immediate return ---- */
	{
		uint32_t r0;
		fe_refuse_open = 1;                    /* the bus did not open: a new attempt at most once per second */
		link_poll(2000);
		link_poll(2000);
		CHECK(fe_open_calls == 1 && fe_requests == 0);
		fh_advance_us(1000000);
		fe_refuse_open = 0;
		link_poll(2000);                       /* bus open */
		CHECK(fe_open_calls == 2);
		r0 = fe_requests;
		for (int i = 0; i < 1000; i++) {
			link_poll(2000);
			fh_advance_us(1000);
		}
		CHECK(fe_requests - r0 >= 3 && fe_requests - r0 <= 6);   /* once per 250 ms */
	}
	fe_connect(7);

	/* ---- frame: PING, repeat with the same seq, bad CRCs, #VER probe, long request, version ---- */
	CHECK(req(0x0001, "radio", 5, &f) == 0 && f.status == 0 && f.len == 5 && !memcmp(f.pl, "radio", 5) && f.crc_ok);
	{
		uint8_t o[64];
		size_t k = pc_encode(o, 2, 0x0001, seqn, "radio", 5);   /* same seq → reply from memory, flag 4 */
		fe_pc_send(o, k);
		CHECK(pc_wait(0x0001, seqn, &f, 1000) == 0 && (f.flags & 4) && f.len == 5);
		k = pc_encode(o, 2, 0x0001, ++seqn, "abc", 3);
		o[20] ^= 1;                                             /* data CRC corrupted → E_BAD_CRC */
		fe_pc_send(o, k);
		CHECK(pc_wait(0x0001, seqn, &f, 1000) == 0 && f.status == 1);
		k = pc_encode(o, 2, 0x0001, ++seqn, "abc", 3);
		o[14] ^= 1;                                             /* header CRC → skipped, then a correct frame */
		fe_pc_send("\x01\x02", 2);
		fe_pc_send(o, k);
		k = pc_encode(o, 2, 0x0001, ++seqn, "xyz", 3);
		fe_pc_send(o, k);
		CHECK(pc_wait(0x0001, seqn, &f, 1000) == 0 && f.status == 0 && !memcmp(f.pl, "xyz", 3));
		k = pc_encode(o, 1, 0x0002, ++seqn, 0, 0);              /* version 1 → E_VERSION, detail 2 (this is how dposlib detects v2) */
		fe_pc_send(o, k);
		CHECK(pc_wait(0x0002, seqn, &f, 1000) == 0 && f.status == 11 && g16(f.pl) == 2);
		k = pc_encode(o, 2, 0x0001, ++seqn, 0, 0);              /* length > MAX_REQ → E_BAD_LEN */
		p32(o + 10, 5000); p16(o + 14, 0);
		{                                                       /* recompute the header CRC-16 */
			uint16_t c = 0xffff;
			for (int i = 0; i < 14; i++) {
				c ^= (uint16_t)(o[i] << 8);
				for (int j = 0; j < 8; j++)
					c = (c & 0x8000) ? (uint16_t)((c << 1) ^ 0x1021) : (uint16_t)(c << 1);
			}
			p16(o + 14, c);
		}
		fe_pc_send(o, 16);
		CHECK(pc_wait(0x0001, seqn, &f, 1000) == 0 && f.status == 2);
		CHECK(req(0x0F40, 0, 0, &f) == 0 && f.status == 3);   /* base stream: not here */
		CHECK(req(0x0F11, q, 8, &f) == 0 && f.status == 3);   /* MEM_WRITE: none */
		CHECK(req(0x0513, "\x01", 1, &f) == 0 && f.status == 3); /* USB_MODE: none */
	}

	/* ---- GET_INFO ---- */
	CHECK(req(0x0002, 0, 0, &f) == 0 && f.status == 0 && f.len == 64);
	CHECK(f.pl[0] == 2 && g32(f.pl + 4) == 65536 && g32(f.pl + 8) == ((1u << 0) | (1u << 6)));
	CHECK(!memcmp(f.pl + 16, "RADIO link 1", 12));
	CHECK(g16(f.pl + 40) == 1022 && g16(f.pl + 42) == 600 && g16(f.pl + 44) == 2044 && f.pl[46] == 1);
	CHECK(g32(f.pl + 56) == FH_FB_ADDR && g32(f.pl + 60) == 2044u * 600u);

	/* ---- GET_STATUS ---- */
	fh_guard_state = 1;
	CHECK(req(0x0003, 0, 0, &f) == 0 && f.status == 0 && f.len == 80 + strlen(status_txt));
	CHECK(f.pl[16] == 7 && f.pl[17] == 1 && g16(f.pl + 18) == 3900 && f.pl[24] == 70 && g16(f.pl + 26) == 123);
	CHECK(g16(f.pl + 38) == 0x8000 && f.pl[61] == LINK_TOUCH_GUARD && f.pl[63] == 0);
	CHECK(g32(f.pl + 44) == strlen(status_txt) && !memcmp(f.pl + 80, status_txt, strlen(status_txt)));
	uint32_t st_addr = g32(f.pl + 40), log_addr = g32(f.pl + 48), log_len = g32(f.pl + 52);
	CHECK(st_addr >= 0x40000000u && log_len == 16 + LINK_LOG_SIZE);
	fh_guard_state = 0;

	/* ---- MEM_READ: windows only ---- */
	{
		uint32_t fb_end = FH_FB_ADDR + 2044u * 600u;
		CHECK(memrd(FH_FB_ADDR, 64, &f) == 0 && f.status == 0 && f.len == 64 && g16(f.pl + 2) == 1);
		CHECK(memrd(fb_end - 2, 2, &f) == 0 && f.status == 0 && g16(f.pl) == (uint16_t)(599 * 1022 + 1021));
		CHECK(memrd(fb_end - 2, 4, &f) == 0 && f.status == 13);          /* past the end of the frame */
		CHECK(memrd(FH_FB_ADDR - 4, 8, &f) == 0 && f.status == 13);      /* before the start */
		CHECK(memrd(FH_FB_ADDR, 65537, &f) == 0 && f.status == 13);      /* > MAX_RESP */
		CHECK(memrd(0x40000000u, 16, &f) == 0 && f.status == 13);        /* other DRAM */
		CHECK(memrd(0x43ff0000u, 16, &f) == 0 && f.status == 13);        /* crash record — also not */
		CHECK(memrd(0x01c20000u, 4, &f) == 0 && f.status == 13);         /* registers — no */
		CHECK(memrd(0xfffffff0u, 0x20, &f) == 0 && f.status == 13);      /* wrap through 0 */
		CHECK(memrd(st_addr, (uint32_t)strlen(status_txt), &f) == 0 && f.status == 0 && !memcmp(f.pl, status_txt, f.len));
		CHECK(memrd(st_addr, (uint32_t)strlen(status_txt) + 1, &f) == 0 && f.status == 13);
		CHECK(memrd(log_addr, log_len, &f) == 0 && f.status == 0 && g32(f.pl) == 0x474f4c4cu);
		CHECK(memrd(log_addr + log_len, 1, &f) == 0 && f.status == 13);
		CHECK(req(0x0F10, q, 7, &f) == 0 && f.status == 2);
		CHECK(memrd(FH_FB_ADDR, 0, &f) == 0 && f.status == 0 && f.len == 0);
	}

	/* ---- whole snapshot through bus failures and lost frames ---- */
	{
		static uint8_t shot[2044 * 600];
		uint32_t n = sizeof shot, off = 0, polls0;
		int bad = 0;
		fe_fail_every = 5;
		fe_drop_frame_every = 3;
		polls0 = fe_frames_dropped;
		while (off < n) {
			uint32_t k = n - off < 65536 ? n - off : 65536;
			if (memrd(FH_FB_ADDR + off, k, &f) || f.status || f.len != k || !f.crc_ok) {
				bad = 1;
				break;
			}
			memcpy(shot + off, f.pl, k);
			off += k;
		}
		CHECK(!bad && !memcmp(shot, fh_fb, n));
		CHECK(fe_frames_dropped > polls0);           /* there were losses and they were resent */
		CHECK(pc_poll_max_us <= 3000 + 2600);        /* budget 3 ms + at most one step on top */
		fe_fail_every = fe_drop_frame_every = 0;
	}

	/* ---- V2: the module is busy handing data to TCP (2 MB/s) — whole snapshot; few "nomagic" failures (pause after a failure) ---- */
	{
		static uint8_t shot2[2044 * 600];
		extern uint32_t fe_busy_bps, fe_busy_nomagic;
		uint32_t n = sizeof shot2, off = 0, req0 = fe_requests, nm0;
		int bad = 0;
		fe_busy_bps = 2000000;
		nm0 = fe_busy_nomagic;
		while (off < n) {
			uint32_t k = n - off < 65536 ? n - off : 65536;
			if (memrd(FH_FB_ADDR + off, k, &f) || f.status || f.len != k || !f.crc_ok) {
				bad = 1;
				break;
			}
			memcpy(shot2 + off, f.pl, k);
			off += k;
		}
		printf("busy ESP 2 MB/s: snapshot %u B, requests %u, nomagic %u (%.1f %%)\n", n, fe_requests - req0, fe_busy_nomagic - nm0,
		       100.0 * (fe_busy_nomagic - nm0) / (fe_requests - req0));
		CHECK(!bad && !memcmp(shot2, fh_fb, n));
#ifndef LINK_HOST_NO_PACING
		CHECK((fe_busy_nomagic - nm0) * 20u < fe_requests - req0);   /* < 5 % of requests without a signature (V2: ≈ 19 %) */
#endif
		fe_busy_bps = 0;
	}

	/* ---- touches ---- */
	while (link_take_touch(&x, &y, &ev))
		;
	CHECK(touch(1, 100, 200, &f) == 0 && f.status == 0);
	CHECK(link_poll(1000) & 1);
	CHECK(link_take_touch(&x, &y, &ev) == 1 && x == 100 && y == 200 && ev == (LINK_EV_DOWN | LINK_EV_REMOTE));
	CHECK(link_take_touch(&x, &y, &ev) == 1 && x == 100 && y == 200 && ev == LINK_EV_REMOTE);
	CHECK(link_take_touch(&x, &y, &ev) == 0);
	CHECK(touch(2, 5, 6, &f) == 0 && f.status == 0 && link_take_touch(&x, &y, &ev) == 1 && ev == (LINK_EV_DOWN | LINK_EV_REMOTE));
	CHECK(touch(3, 7, 8, &f) == 0 && f.status == 0 && link_take_touch(&x, &y, &ev) == 1 && ev == LINK_EV_REMOTE && x == 7);
	CHECK(touch(1, 1022, 10, &f) == 0 && f.status == 13);
	CHECK(touch(1, 10, 600, &f) == 0 && f.status == 13);
	CHECK(touch(0, 10, 10, &f) == 0 && f.status == 4);
	CHECK(touch(4, 10, 10, &f) == 0 && f.status == 4);
	CHECK(req(0x0410, "\x01\x00\x05\x00", 4, &f) == 0 && f.status == 2);
	CHECK(req(0x0410, "\x01\x00\x05\x00\x06\x00", 6, &f) == 0 && f.status == 0);   /* hold — optional */
	while (link_take_touch(&x, &y, &ev))
		;
	for (int i = 0; i < 8; i++)
		CHECK(touch(1, 10 + i, 10, &f) == 0 && f.status == 0);
	CHECK(touch(1, 50, 10, &f) == 0 && f.status == 7);   /* 16 slots occupied */
	CHECK(touch(3, 50, 10, &f) == 0 && f.status == 7);
	for (int i = 0; i < 16; i++)
		CHECK(link_take_touch(&x, &y, &ev) == 1 && x == 10 + i / 2 && !!(ev & LINK_EV_DOWN) == !(i & 1));

	/* ---- UNMUTE guard ---- */
	link_guard(0, 903, 524, 112, 64);              /* as btn[8] of RADIO: UI_X(56), UI_Y(16), 7×16, 2×32 */
	CHECK(req(0x0003, 0, 0, &f) == 0 && f.pl[62] == 1);
	{
		int r1 = touch(1, 950, 550, &f), st = f.status, det = f.len >= 2 ? (int)g16(f.pl) : -1;
		int got = link_take_touch(&x, &y, &ev);
#if LINK_TOUCH_GUARD == 0
		CHECK(r1 == 0 && st == 8 && det == 1 && got == 0);
		CHECK(touch(2, 903, 524, &f) == 0 && f.status == 8);          /* corner — inside */
		CHECK(touch(3, 1014, 587, &f) == 0 && f.status == 8);
#elif LINK_TOUCH_GUARD == 1
		(void)det;
		CHECK(r1 == 0 && st == 0 && got == 1 && ev == (LINK_EV_DOWN | LINK_EV_REMOTE | LINK_EV_GUARDED));
		CHECK(link_take_touch(&x, &y, &ev) == 1 && ev == (LINK_EV_REMOTE | LINK_EV_GUARDED));
#else
		(void)det;
		CHECK(r1 == 0 && st == 0 && got == 1 && ev == (LINK_EV_DOWN | LINK_EV_REMOTE));
		CHECK(link_take_touch(&x, &y, &ev) == 1 && ev == LINK_EV_REMOTE);
#endif
	}
	CHECK(touch(1, 1015, 550, &f) == 0 && f.status == 0);              /* right of the area — allowed */
	CHECK(touch(1, 902, 550, &f) == 0 && f.status == 0);               /* left — allowed */
	while (link_take_touch(&x, &y, &ev))
		CHECK(!(ev & LINK_EV_GUARDED));
	link_guard(0, 0, 0, 0, 0);
	CHECK(touch(1, 950, 550, &f) == 0 && f.status == 0);               /* guard removed (sound already on: the button = MUTE) */
	link_guard(0, 903, 524, 112, 64);              /* the guard was enabled while the touch waited in the queue */
	{
		int got = link_take_touch(&x, &y, &ev);
#if LINK_TOUCH_GUARD == 0
		CHECK(got == 0);                           /* dropped when handed out */
#elif LINK_TOUCH_GUARD == 1
		CHECK(got == 1 && (ev & LINK_EV_GUARDED));
		while (link_take_touch(&x, &y, &ev))
			;
#else
		CHECK(got == 1 && !(ev & LINK_EV_GUARDED));
		while (link_take_touch(&x, &y, &ev))
			;
#endif
	}
	link_guard(9, 0, 0, 100, 100);                 /* wrong number — no effect */
	link_guard(0, 0, 0, 0, 0);
	CHECK(req(0x0003, 0, 0, &f) == 0 && f.pl[62] == 0 && g32(f.pl + 64) > 0);

	/* ---- REBOOT: to the app — only after the reply was delivered, once ---- */
	{
		uint8_t o[32];
		size_t k = pc_encode(o, 2, 0x0512, ++seqn, 0, 0);
		fe_pc_send(o, k);
		link_poll(0);                              /* request accepted, the reply went to the module but is not acknowledged */
		CHECK(link_take_reboot() == 0);
		CHECK(pc_wait(0x0512, seqn, &f, 1000) == 0 && f.status == 0);
		{
			int got = 0;
			for (int i = 0; i < 20 && !got; i++) {    /* the next exchange confirms delivery (after the module pace pause, if active) */
				link_poll(0);
				got = link_take_reboot() == 1;
				if (!got)
					delay_us(1000);
			}
			CHECK(got);
		}
		CHECK(link_take_reboot() == 0);
		CHECK(req(0x0003, 0, 0, &f) == 0 && f.pl[63] == 2);
	}

	/* ---- new client in the middle of a large reply ---- */
	{
		uint8_t o[32];
		size_t k;
		p32(q, FH_FB_ADDR); p32(q + 4, 65536);
		k = pc_encode(o, 2, 0x0F10, ++seqn, q, 8);
		fe_pc_send(o, k);
		for (int i = 0; i < 3; i++) {             /* part of the reply has gone */
			link_poll(3000);
			fh_advance_us(1000);
		}
		fe_connect(8);
		pc_reset();
		CHECK(req(0x0001, "new", 3, &f) == 0 && f.status == 0 && !memcmp(f.pl, "new", 3));
	}

	/* ---- log ---- */
	CHECK(req(0x0003, 0, 0, &f) == 0);
	log_addr = g32(f.pl + 48);
	CHECK(memrd(log_addr, 16 + LINK_LOG_SIZE, &f) == 0 && f.status == 0);
	{
		uint32_t head = g32(f.pl + 4);
		char t[LINK_LOG_SIZE + 1];
		uint32_t n = head < LINK_LOG_SIZE ? head : LINK_LOG_SIZE;
		for (uint32_t i = 0; i < n; i++)
			t[i] = (char)f.pl[16 + (head - n + i) % LINK_LOG_SIZE];
		t[n] = 0;
		CHECK(strstr(t, "PC connected") && strstr(t, "REBOOT asked") && strstr(t, "touch queued"));
#if LINK_TOUCH_GUARD == 0
		CHECK(strstr(t, "guarded") != 0);
#endif
	}

	/* ---- ESP silent: back-off to once per second, does not disturb the loop ---- */
	{
		uint32_t r0, t0;
		fe_fail_every = 1;
		for (int i = 0; i < 20; i++) {
			link_poll(2000);
			fh_advance_us(1000);
		}
		r0 = fe_requests;
		t0 = time_us();
		for (int i = 0; i < 3000; i++) {
			link_poll(2000);
			fh_advance_us(1000);
		}
		printf("backoff: %u requests, %u us\n", fe_requests - r0, time_us() - t0);
		CHECK(fe_requests - r0 <= 3 * 8 + 8);
		CHECK(time_us() - t0 < 3000000u + 3 * 8 * 3000u + 30000u);
		fe_fail_every = 0;
		CHECK(req(0x0001, "back", 4, &f) == 0 && f.status == 0);   /* the ESP is back — the link comes up by itself */
	}

	printf("%s: guard=%d ok %d fail %d (poll max %u us)\n", nfail ? "FAIL" : "PASS", LINK_TOUCH_GUARD, nok, nfail, pc_poll_max_us);
	return nfail ? 1 : 0;
}
