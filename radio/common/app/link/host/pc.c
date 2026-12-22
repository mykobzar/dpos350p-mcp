/* R4-zh, PC checks: the PC side (pc.h). CRC-16/CCITT-FALSE of the header, CRC-32 of the data — as proto.c/proto.py. */
#include <string.h>
#include "pc.h"
#include "fake.h"

uint32_t proto_crc32(const uint8_t *p, uint32_t n);   /* from core/proto.c */
uint32_t link_poll(uint32_t budget_us);
unsigned int time_us(void);

uint32_t pc_budget_us = 3000, pc_poll_max_us;
static uint8_t buf[1u << 20];
static size_t nbuf;
static uint8_t pl[70000];

static uint16_t crc16(const uint8_t *p, uint32_t n)
{
	uint16_t c = 0xffff;
	while (n--) {
		c ^= (uint16_t)(*p++ << 8);
		for (int i = 0; i < 8; i++)
			c = (c & 0x8000) ? (uint16_t)((c << 1) ^ 0x1021) : (uint16_t)(c << 1);
	}
	return c;
}
static void p16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void p32(uint8_t *p, uint32_t v) { p16(p, v); p16(p + 2, v >> 16); }
static uint32_t g16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t g32(const uint8_t *p) { return g16(p) | g16(p + 2) << 16; }

size_t pc_encode(uint8_t *o, uint8_t ver, uint16_t cmd, uint16_t seq, const void *d, uint32_t n)
{
	o[0] = 0xa5; o[1] = 0x35; o[2] = ver; o[3] = 0;
	p16(o + 4, cmd); p16(o + 6, seq); p16(o + 8, 0); p32(o + 10, n);
	p16(o + 14, crc16(o, 14));
	if (!n)
		return 16;
	memcpy(o + 16, d, n);
	p32(o + 16 + n, proto_crc32(o + 16, n));
	return 16 + n + 4;
}

void pc_reset(void) { nbuf = 0; }

/* One frame from buf → f; 1 — present */
static int parse(struct pc_frame *f)
{
	size_t i;
	for (;;) {
		for (i = 0; i + 1 < nbuf && !(buf[i] == 0xa5 && buf[i + 1] == 0x35); i++)
			;
		if (i) {
			memmove(buf, buf + i, nbuf - i);
			nbuf -= i;
		}
		if (nbuf < 16)
			return 0;
		if (crc16(buf, 14) != g16(buf + 14)) {
			memmove(buf, buf + 1, --nbuf);
			continue;
		}
		f->ver = buf[2]; f->flags = buf[3]; f->cmd = (uint16_t)g16(buf + 4); f->seq = (uint16_t)g16(buf + 6);
		f->status = (uint16_t)g16(buf + 8); f->len = g32(buf + 10);
		size_t need = 16 + f->len + (f->len ? 4 : 0);
		if (nbuf < need)
			return 0;
		memcpy(pl, buf + 16, f->len);
		f->pl = pl;
		f->crc_ok = !f->len || proto_crc32(buf + 16, f->len) == g32(buf + 16 + f->len);
		memmove(buf, buf + need, nbuf - need);
		nbuf -= need;
		return 1;
	}
}

int pc_wait(uint16_t cmd, uint16_t seq, struct pc_frame *f, uint32_t max_ms)
{
	for (uint32_t t = 0; t < max_ms; t++) {
		uint32_t t0 = time_us(), d;
		link_poll(pc_budget_us);
		d = time_us() - t0;
		if (d > pc_poll_max_us)
			pc_poll_max_us = d;
		nbuf += fe_pc_recv(buf + nbuf, sizeof buf - nbuf);
		while (parse(f))
			if (f->cmd == cmd && f->seq == seq && (f->flags & 1))
				return 0;
		fh_advance_us(1000);
	}
	return -1;
}

int pc_request(uint16_t cmd, uint16_t seq, const void *d, uint32_t n, struct pc_frame *f, uint32_t max_ms)
{
	static uint8_t o[2048];
	size_t k = pc_encode(o, 2, cmd, seq, d, n);
	fe_pc_send(o, k);
	return pc_wait(cmd, seq, f, max_ms);
}
