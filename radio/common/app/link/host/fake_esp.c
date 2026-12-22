/* R4-zh, PC checks: fake ESP and core (fake.h). Host build only (-DLINK_HOST). */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "fake.h"
#include "hwhost.h"
#include "spi_esp.h"

/* ---- freestanding core helpers (in hw.h under other names: -Dmemcpy=hmemcpy …, so as not to clash with libc) ---- */
void *hmemcpy(void *d, const void *s, unsigned int n) { return memcpy(d, s, n); }
void *hmemset(void *d, int c, unsigned int n) { return memset(d, c, n); }
int hmemcmp(const void *a, const void *b, unsigned int n) { return memcmp(a, b, n); }
unsigned int hstrlen(const char *s) { return (unsigned int)strlen(s); }
int ksnprintf(char *buf, u32 size, const char *fmt, ...)
{
	va_list ap;
	int n;
	va_start(ap, fmt);
	n = vsnprintf(buf, size, fmt, ap);
	va_end(ap);
	return n;
}

/* ---- time ---- */
int fh_realtime;
static uint64_t vt_us = 1000000;               /* virtual clock, starts at 1 s */
static uint64_t real_us(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}
void fh_advance_us(uint32_t us) { vt_us += us; }
u32 time_us(void) { return (u32)(fh_realtime ? real_us() : vt_us); }
u32 time_ms(void) { return (u32)((fh_realtime ? real_us() : vt_us) / 1000u); }
void delay_us(u32 us)
{
	if (fh_realtime) {
		uint64_t t = real_us() + us;
		while (real_us() < t)
			;
	} else
		vt_us += us;
}

/* ---- screen, battery ---- */
uint16_t fh_fb[600][1022];
static const struct fb_info fbi = { FH_FB_ADDR, 1022, 600, 2044, FB_FMT_RGB565 };
const struct fb_info *fb_info(void) { return &fbi; }
uint32_t fh_batt_mv = 3900, fh_batt_level = 7, fh_guard_state;
u32 batt_mv(void) { return fh_batt_mv; }
u32 batt_mv_comp(void) { return fh_batt_mv + 20; }
u32 batt_level(void) { return fh_batt_level; }
u32 batt_pct(void) { return fh_batt_level * 10; }
u32 batt_flags(void) { return 0; }
u32 batt_minutes(void) { return 123; }
u32 batt_code_q8(void) { return 40u << 8; }
int batt_guard_state(void) { return (int)fh_guard_state; }

/* ---- device addresses ↔ pointers (link.c A2P/P2A with LINK_HOST) ---- */
static struct { const void *p; u32 a; } map[8];
static int nmap;
u32 link_host_addr(const void *p)
{
	if (p == (const void *)fh_fb)
		return FH_FB_ADDR;
	for (int i = 0; i < nmap; i++)
		if (map[i].p == p)
			return map[i].a;
	map[nmap].p = p;
	map[nmap].a = 0x43f00000u + 0x4000u * (u32)nmap;   /* in DRAM, outside the frame */
	return map[nmap++].a;
}
const u8 *link_host_ptr(u32 a)
{
	if (a >= FH_FB_ADDR && a < FH_FB_ADDR + sizeof fh_fb)
		return (const u8 *)fh_fb + (a - FH_FB_ADDR);
	for (int i = 0; i < nmap; i++)
		if (a >= map[i].a && a < map[i].a + 0x4000u)
			return (const u8 *)map[i].p + (a - map[i].a);
	return 0;
}

/* ---- ESP module ---- */
#define RXCAP (1u << 20)
static uint8_t rx[RXCAP];                      /* PC → device: bytes from number base */
static uint32_t rx_base, rx_n, cur_conn, last_dseq;
static uint8_t tx[4u << 20];                   /* device → PC */
static size_t tx_n;
int fe_fail_every, fe_drop_frame_every, fe_refuse_open;
/* V2: the module is busy handing data to TCP after every accepted data frame: fe_busy_bps B/s (0 — not busy); a request whose reply
 * would fall into the busy time stays without the "DSR1" signature (why 4 — like the 442 "nomagic" on the device). */
uint32_t fe_busy_bps, fe_busy_nomagic;
static uint64_t fe_busy_until;
uint32_t fe_credit = SPI_ESP_MAXDATA, fe_requests, fe_frames, fe_frames_dropped, fe_dups, fe_open_calls;

void fe_connect(uint32_t id)
{
	cur_conn = id;
	rx_base += rx_n;                           /* bytes of the previous client are lost; base moves on (as in the module) */
	rx_n = 0;
	tx_n = 0;                                  /* new TCP connection: old bytes do not go to the new client */
}
void fe_pc_send(const void *b, size_t n)
{
	if (rx_n + n > RXCAP)
		n = RXCAP - rx_n;
	memcpy(rx + rx_n, b, n);
	rx_n += (uint32_t)n;
}
size_t fe_pc_recv(void *b, size_t cap)
{
	size_t k = tx_n < cap ? tx_n : cap;
	memcpy(b, tx, k);
	memmove(tx, tx + k, tx_n - k);
	tx_n -= k;
	return k;
}

int spi_esp_open(enum spi_esp_clk clk) { (void)clk; fe_open_calls++; return fe_refuse_open ? -1 : 0; }
int spi_esp_set_clocks(enum spi_esp_clk base, enum spi_esp_clk data) { (void)base; (void)data; return 0; }

static u32 crc32(const void *p, u32 n)
{
	const u8 *b = p;
	u32 c = ~0u;
	while (n--) {
		c ^= *b++;
		for (int j = 0; j < 8; j++)
			c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
	}
	return ~c;
}

int spi_esp_frame(u32 type, u32 seq, const void *data, u32 len, u32 gap_us)
{
	delay_us(gap_us + (len + 52) / 12);         /* ~100 MHz: 12.5 B/µs */
	if (type != 3 || len > SPI_ESP_MAXDATA)
		return -1;
	fe_frames++;
	if (fe_drop_frame_every && fe_frames % (u32)fe_drop_frame_every == 0) {
		fe_frames_dropped++;
		return 0;                              /* "did not take": last_dseq unchanged → the device sends again */
	}
	if (seq == last_dseq) {
		fe_dups++;
		return 0;
	}
	if (len > fe_credit)
		return 0;
	if (cur_conn && tx_n + len <= sizeof tx) {
		memcpy(tx + tx_n, data, len);
		tx_n += len;
	}
	last_dseq = seq;
	if (fe_busy_bps) {
		uint64_t now = time_us(), start = fe_busy_until > now ? fe_busy_until : now;
		fe_busy_until = start + (uint64_t)len * 1000000u / fe_busy_bps;
	}
	return 0;
}

int spi_esp_request(u32 seq, u32 ack, u32 want, u32 wait_us, u32 *reply, u32 *why)
{
	u32 have, c;
	u8 *rb = (u8 *)reply;

	*why = 0;
	fe_requests++;
	delay_us(wait_us + 80 * 3 + (32 + 256 + want) / 5);   /* ~40 MHz: 5 B/µs */
	if (want < 64 || want > 4096 || (want & 31))
		return *why = 8, 0;
	if (ack > rx_base && ack <= rx_base + rx_n) {          /* acknowledged: drop what was taken */
		u32 k = ack - rx_base;
		memmove(rx, rx + k, rx_n - k);
		rx_n -= k;
		rx_base = ack;
	}
	if (fe_fail_every && fe_requests % (u32)fe_fail_every == 0)
		return *why = 4, 0;
	if (fe_busy_bps && time_us() < fe_busy_until) {
		fe_busy_nomagic++;
		return *why = 4, 0;
	}
	have = rx_n < want - 32 ? rx_n : want - 32;
	if (!cur_conn)
		have = 0;
	reply[0] = SPI_ESP_RMAGIC; reply[1] = seq; reply[2] = cur_conn; reply[3] = rx_base; reply[4] = have;
	reply[5] = fe_credit; reply[6] = last_dseq;
	memcpy(rb + 28, rx, have);
	c = crc32(rb + 4, 24 + have);
	rb[28 + have] = (u8)c; rb[29 + have] = (u8)(c >> 8); rb[30 + have] = (u8)(c >> 16); rb[31 + have] = (u8)(c >> 24);
	return 1;
}
