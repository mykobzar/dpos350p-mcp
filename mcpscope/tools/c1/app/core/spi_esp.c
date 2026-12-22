/* SPI0 master → ESP32-C5 slave (fw/core/spi_esp.h, fw/core/spi_esp.md). Registers: V3s Datasheet 1.0 §8.2.5 (SPI),
 * §4.3.5 (CCU), §4.14 (PIO); behaviour cross-checked with Linux drivers/spi/spi-sun6i.c (sun8i-h3-spi, used for V3s). */
#include "spi_esp.h"

/* SPI0 controller, 0x01C68000 */
#define SPI0       0x01c68000u
#define SPI_GCR    (SPI0 + 0x04)
#define SPI_TCR    (SPI0 + 0x08)
#define SPI_IER    (SPI0 + 0x10)
#define SPI_ISR    (SPI0 + 0x14)
#define SPI_FCR    (SPI0 + 0x18)
#define SPI_FSR    (SPI0 + 0x1c)
#define SPI_CCR    (SPI0 + 0x24)
#define SPI_MBC    (SPI0 + 0x30)
#define SPI_MTC    (SPI0 + 0x34)
#define SPI_BCC    (SPI0 + 0x38)
#define SPI_TXD    (SPI0 + 0x200)
#define SPI_RXD    (SPI0 + 0x300)

#define GCR_EN     (1u << 0)
#define GCR_MASTER (1u << 1)
#define GCR_TP     (1u << 7)        /* stop sending while the RX FIFO is full */
#define TCR_CPHA   (1u << 0)
#define TCR_CPOL   (1u << 1)
#define TCR_SPOL   (1u << 2)        /* CS active low */
#define TCR_SSCTL  (1u << 3)
#define TCR_SSSEL  (3u << 4)
#define TCR_SSOWN  (1u << 6)        /* CS level by software */
#define TCR_SSLVL  (1u << 7)        /* CS level: 1 = high = NOR not selected */
#define TCR_DHB    (1u << 8)        /* discard received bursts outside the dummy period (TX only) */
#define TCR_DDB    (1u << 9)
#define TCR_RPSM   (1u << 10)
#define TCR_SDC    (1u << 11)
#define TCR_FBS    (1u << 12)
#define TCR_SDM    (1u << 13)       /* 1 = normal sampling (≤ 24 MHz), 0 = half a cycle later */
#define TCR_XCH    (1u << 31)
#define FCR_RF_RST (1u << 15)
#define FCR_TF_RST (1u << 31)
#define FSR_RF(x)  ((x) & 0xffu)
#define FSR_TF(x)  (((x) >> 16) & 0xffu)
#define CCR_DRS    (1u << 12)       /* 1: SCLK = mod / (2 (n + 1)) (CDR2); 0: SCLK = mod / 2^n (CDR1, bits 11:8) */
#define FIFO       64u

/* CCU, 0x01C20000 */
#define CCU_PLL_PERIPH1 0x01c20044u
#define CCU_BUS_GATE0   0x01c20060u
#define CCU_SPI0_CLK    0x01c200a0u
#define CCU_BUS_RST0    0x01c202c0u
#define BIT_SPI0        (1u << 20)

/* PIO port C: PC0 MISO, PC1 CLK, PC2 CS, PC3 MOSI, function 3 (datasheet pin table; docs/32 §8.1) */
#define PIO_PC_CFG0     0x01c20848u

#define XFER_TIMEOUT_US 50000u
#define CS_LOW_US       2u

struct spi_esp_stats spi_esp_stats;

static struct {
	u32 open, clk_reg, ccr, tcr, hz, dirty, pll1_ours;
	u32 base, data, cur;                         /* enum spi_esp_clk: reads/control at base, long write-only frames at data */
} st;

static const struct { u32 hz, src, n, m, ccr; } clk_tab[SPI_ESP_CLK_N] = {
	[SPI_ESP_25M]      = { 25000000, 1, 0, 2,  CCR_DRS | 3 },
	[SPI_ESP_33M]      = { 33333333, 1, 0, 2,  CCR_DRS | 2 },
	[SPI_ESP_37M5]     = { 37500000, 1, 0, 7,  CCR_DRS | 0 },
	[SPI_ESP_40M]      = { 40000000, 1, 0, 14, 0 },             /* CDR1, n = 0: SCLK = module clock */
	[SPI_ESP_40M_PLL1] = { 40000000, 2, 0, 5,  CCR_DRS | 0 },
	[SPI_ESP_50M]      = { 50000000, 1, 0, 2,  CCR_DRS | 1 },
	[SPI_ESP_60M]      = { 60000000, 1, 0, 4,  CCR_DRS | 0 },
	[SPI_ESP_75M]      = { 75000000, 1, 0, 7,  0 },             /* CDR1, n = 0 */
	[SPI_ESP_86M]      = { 85714285, 1, 0, 6,  0 },
	[SPI_ESP_100M]     = { 100000000, 1, 0, 5, 0 },
};

static int wait_idle(void)
{
	u32 t = time_us();

	while (REG32(SPI_TCR) & TCR_XCH)
		if (time_us() - t > XFER_TIMEOUT_US) {
			spi_esp_stats.timeouts++;
			return -1;
		}
	return 0;
}

/* PLL_PERIPH1 = 24 MHz * N * K / 2 = 480 MHz (N = 20, K = 2). Only if it was off: then nothing else depends on it. */
static int pll1_480(void)
{
	u32 v = REG32(CCU_PLL_PERIPH1), t;

	if (v & (1u << 31))
		return (((v >> 8) & 0x1f) + 1) * (((v >> 4) & 3) + 1) * 12 == 480 ? 0 : -1;
	v = (v & ~((0x1fu << 8) | (3u << 4))) | (19u << 8) | (1u << 4);
	REG32(CCU_PLL_PERIPH1) = v;
	REG32(CCU_PLL_PERIPH1) = v | (1u << 31);
	t = time_us();
	while (!(REG32(CCU_PLL_PERIPH1) & (1u << 28)))
		if (time_us() - t > 2000)
			return -1;
	st.pll1_ours = 1;
	return 0;
}

int spi_esp_set_clock(enum spi_esp_clk clk)
{
	u32 tcr;

	if (clk == SPI_ESP_KEEP || clk >= SPI_ESP_CLK_N)
		return clk == SPI_ESP_KEEP ? 0 : -1;
	if (wait_idle())
		return -1;
	if (clk_tab[clk].src == 2 && pll1_480())
		return -2;
	REG32(CCU_SPI0_CLK) = (1u << 31) | clk_tab[clk].src << 24 | clk_tab[clk].n << 16 | clk_tab[clk].m;
	REG32(SPI_CCR) = clk_tab[clk].ccr;
	tcr = REG32(SPI_TCR) & ~(TCR_SDM | TCR_SDC);
	if (clk_tab[clk].hz <= 24000000)
		tcr |= TCR_SDM;
	REG32(SPI_TCR) = tcr;
	st.hz = clk_tab[clk].hz;
	st.cur = clk;
	return 0;
}

/* Base clock for everything with a read (control, status); the data clock for write-only transfers ≥ 1 KiB. The ESP slave
 * reads fine above its 40 MHz spec but its replies do not (2026-11-08: 60 MHz broke the control link, 50 MHz: status fails ×15),
 * so only the data frames go fast; every frame carries a CRC and the PC asks again for a bad block. */
int spi_esp_set_clocks(enum spi_esp_clk base, enum spi_esp_clk data)
{
	if (base == SPI_ESP_KEEP || base >= SPI_ESP_CLK_N || data >= SPI_ESP_CLK_N)
		return -1;
	if (spi_esp_set_clock(base))
		return -1;
	st.base = base;
	st.data = data == SPI_ESP_KEEP ? base : data;
	return 0;
}

static void use_clock(u32 clk)
{
	if (clk && clk != st.cur)
		spi_esp_set_clock((enum spi_esp_clk)clk);
}

u32 spi_esp_hz(void)
{
	return st.hz;
}

int spi_esp_open(enum spi_esp_clk clk)
{
	u32 tcr, cfg;

	if (st.open)
		return spi_esp_set_clock(clk);
	if (!(REG32(CCU_BUS_GATE0) & BIT_SPI0))
		REG32(CCU_BUS_GATE0) |= BIT_SPI0;
	if (!(REG32(CCU_BUS_RST0) & BIT_SPI0))
		REG32(CCU_BUS_RST0) |= BIT_SPI0;        /* out of reset: registers at defaults, CS by hardware, idle high */
	if (wait_idle())
		return -1;
	st.clk_reg = REG32(CCU_SPI0_CLK);
	st.ccr = REG32(SPI_CCR);
	st.tcr = REG32(SPI_TCR);
	st.hz = 0;
	/* CS first: software-owned and high in one write, so the pin never goes low here. Mode 0 (the ESP slave's mode). */
	tcr = st.tcr & ~(TCR_CPHA | TCR_CPOL | TCR_SSCTL | TCR_SSSEL | TCR_DHB | TCR_DDB | TCR_RPSM | TCR_FBS);
	REG32(SPI_TCR) = tcr | TCR_SPOL | TCR_SSOWN | TCR_SSLVL;
	REG32(SPI_IER) = 0;
	REG32(SPI_ISR) = ~0u;
	REG32(SPI_GCR) = GCR_EN | GCR_MASTER | GCR_TP;
	REG32(SPI_FCR) = FCR_RF_RST | FCR_TF_RST;
	if (!(REG32(CCU_SPI0_CLK) & (1u << 31)) && clk == SPI_ESP_KEEP)
		clk = SPI_ESP_33M;                      /* no module clock at all: pick one */
	if (spi_esp_set_clock(clk))
		return -2;
	/* Pins last, and only if not already SPI0 (the firmware leaves them so): no glitch on CS. */
	cfg = REG32(PIO_PC_CFG0);
	if ((cfg & 0xffffu) != 0x3333u)
		REG32(PIO_PC_CFG0) = (cfg & ~0xffffu) | 0x3333u;
	st.open = 1;
	st.dirty = 1;
	return 0;
}

void spi_esp_close(void)
{
	if (!st.open || wait_idle())
		return;
	REG32(CCU_SPI0_CLK) = st.clk_reg;
	REG32(SPI_CCR) = st.ccr;
	/* Mode bits as found; CS stays high and software-owned if it was. */
	REG32(SPI_TCR) = st.tcr & TCR_SSOWN ? st.tcr | TCR_SSLVL : st.tcr;
	REG32(SPI_FCR) = FCR_RF_RST | FCR_TF_RST;
	st.open = 0;
}

void spi_esp_cs_pulse(u32 gap_us)
{
	u32 tcr;

	if (wait_idle())
		return;                                  /* never move CS while clocks may run */
	tcr = REG32(SPI_TCR) & ~(TCR_SSSEL | TCR_SSLVL);
	REG32(SPI_TCR) = tcr;                        /* CS = 0, no clocks: the NOR sees select + deselect, nothing else */
	delay_us(CS_LOW_US);
	REG32(SPI_TCR) = tcr | TCR_SSLVL;
	spi_esp_stats.cs_pulses++;
	st.dirty = 0;
	if (gap_us)
		delay_us(gap_us);                        /* the ESP queues its next transaction (tens of us, docs/32 §7b) */
}

static int guard_ok(void)
{
	if ((REG32(SPI_TCR) & (TCR_SSOWN | TCR_SSLVL | TCR_SSSEL)) == (TCR_SSOWN | TCR_SSLVL))
		return 1;
	spi_esp_stats.guard_refusals++;
	return 0;
}

int spi_esp_xfer(const u32 *out, u32 *in, u32 len)
{
	u32 t, r, tcr, start, fsr, k;

	if (!st.open || (len & 3) || !len || len > 0xffffffu || wait_idle() || !guard_ok())
		return -1;
	if (st.base)
		use_clock((out && !in && len >= 1024) ? st.data : st.base);
	t = out ? len : 0;                           /* bytes still to put into the TX FIFO */
	r = (out && !in) ? 0 : len;                  /* bytes to take from the RX FIFO (dropped if in = 0) */
	REG32(SPI_FCR) = FCR_RF_RST | FCR_TF_RST;
	REG32(SPI_MBC) = len;
	REG32(SPI_MTC) = t;
	REG32(SPI_BCC) = t;                          /* single-bit mode: STC = MTC */
	tcr = REG32(SPI_TCR) & ~TCR_DHB;
	if (out && !in)
		tcr |= TCR_DHB;
	REG32(SPI_TCR) = tcr;
	for (k = 0; t && k < FIFO / 4; k++, t -= 4)  /* prefill */
		REG32(SPI_TXD) = *out++;
	REG32(SPI_TCR) = tcr | TCR_XCH;
	start = time_us();
	while (t || r) {
		fsr = REG32(SPI_FSR);
		if (t) {
			k = (FIFO - FSR_TF(fsr)) / 4;
			if (k * 4 > t)
				k = t / 4;
			t -= k * 4;
			while (k--)
				REG32(SPI_TXD) = *out++;
		}
		if (r) {
			k = FSR_RF(fsr) / 4;
			if (k * 4 > r)
				k = r / 4;
			r -= k * 4;
			if (in)
				while (k--)
					*in++ = REG32(SPI_RXD);
			else
				while (k--)
					(void)REG32(SPI_RXD);
		}
		if (time_us() - start > XFER_TIMEOUT_US) {
			spi_esp_stats.timeouts++;
			return -1;
		}
	}
	if (wait_idle())
		return -1;
	st.dirty = 1;
	spi_esp_stats.xfers++;
	if (out)
		spi_esp_stats.bytes_out += len;
	else
		spi_esp_stats.bytes_in += len;
	return 0;
}

/* ---- CRC-32 (zlib) ---- */
static u32 crc_tab[256];

u32 spi_esp_crc32(const void *p, u32 n)
{
	return spi_esp_crc32_cont(0, p, n);
}

/* Continue a CRC: spi_esp_crc32(a || b) == spi_esp_crc32_cont(spi_esp_crc32(a), b) (zlib crc32() convention). */
u32 spi_esp_crc32_cont(u32 crc, const void *p, u32 n)
{
	const u8 *b = p;
	u32 c = ~crc, i, j, x;

	if (!crc_tab[1])
		for (i = 0; i < 256; i++) {
			for (x = i, j = 0; j < 8; j++)
				x = (x & 1) ? 0xedb88320u ^ (x >> 1) : x >> 1;
			crc_tab[i] = x;
		}
	while (n--)
		c = crc_tab[(c ^ *b++) & 0xff] ^ (c >> 8);
	return ~c;
}

/* ---- frames ---- */
static u32 fbuf[SPI_ESP_FRAME / 4];

int spi_esp_frame(u32 type, u32 seq, const void *data, u32 len, u32 gap_us)
{
	u32 total = (len + 20 + 31) & ~31u, c;
	u8 *q = (u8 *)&fbuf[4];

	if (len > SPI_ESP_MAXDATA)
		return -1;
	fbuf[0] = SPI_ESP_MAGIC;
	fbuf[1] = seq;
	fbuf[2] = type;
	fbuf[3] = len;
	if (len)
		memcpy(q, data, len);
	c = spi_esp_crc32(q, len);
	q[len] = (u8)c; q[len + 1] = (u8)(c >> 8); q[len + 2] = (u8)(c >> 16); q[len + 3] = (u8)(c >> 24);
	memset(q + len + 4, 0, total - 20 - len);
	if (st.dirty)
		spi_esp_cs_pulse(gap_us);
	if (spi_esp_xfer(fbuf, 0, total))
		return -1;
	spi_esp_cs_pulse(gap_us);
	return 0;
}

int spi_esp_request(u32 seq, u32 ack, u32 want, u32 wait_us, u32 *reply, u32 *why)
{
	u32 b[8], len, c;
	const u8 *rb = (const u8 *)reply;

	*why = 0;
	if (want < 64 || want > 4096 || (want & 31))
		return *why = 8, 0;
	b[0] = SPI_ESP_MAGIC; b[1] = seq; b[2] = 2; b[3] = 8; b[4] = ack; b[5] = want;
	b[6] = spi_esp_crc32(&b[4], 8);
	b[7] = 0;
	if (st.dirty)
		spi_esp_cs_pulse(80);
	if (spi_esp_xfer(b, 0, 32))
		return *why = 1, 0;
	spi_esp_cs_pulse(80);
	delay_us(wait_us);                          /* the ESP prepares the reply and opens MISO */
	if (spi_esp_xfer(0, 0, 256))                /* moves its queue on to a transaction that holds the fresh reply */
		return *why = 2, 0;
	spi_esp_cs_pulse(80);
	if (spi_esp_xfer(0, reply, want))
		return *why = 3, 0;
	spi_esp_cs_pulse(80);                        /* this read closes the MISO window on the ESP */
	if (reply[0] != SPI_ESP_RMAGIC)
		return *why = 4, 0;
	if (reply[1] != seq)
		return *why = 5, 0;
	len = reply[4];
	if (len > want - 32)
		return *why = 6, 0;
	c = spi_esp_crc32(rb + 4, 24 + len);
	if (rb[28 + len] != (u8)c || rb[29 + len] != (u8)(c >> 8) || rb[30 + len] != (u8)(c >> 16) || rb[31 + len] != (u8)(c >> 24))
		return *why = 7, 0;
	return 1;
}

/* ---- pattern stream (type 4) ---- */

void spi_esp_stream_start(struct spi_esp_stream *s, u32 total, u32 frame, u32 gap_us)
{
	memset(s, 0, sizeof(*s));
	frame &= ~3u;
	if (frame < 4 || frame > SPI_ESP_MAXDATA)
		frame = SPI_ESP_MAXDATA;
	s->total = total & ~3u;
	s->frame = frame;
	s->gap_us = gap_us;
	s->running = 1;
	s->t0_us = time_us();
}

/* One type-4 frame, words generated straight into the TX FIFO (no buffer, no CRC: the ESP checks the counter). */
static int stream_frame(struct spi_esp_stream *s, u32 n)
{
	u32 total = (n + 20 + 31) & ~31u, words = total / 4, i = 0, k, start, first = s->next_word;
	u32 hdr[4] = { SPI_ESP_MAGIC, s->seq, 4, n };

	if (wait_idle() || !guard_ok())
		return -1;
	if (st.base)
		use_clock(st.data);                      /* write-only data frame */
	REG32(SPI_FCR) = FCR_RF_RST | FCR_TF_RST;
	REG32(SPI_MBC) = total;
	REG32(SPI_MTC) = total;
	REG32(SPI_BCC) = total;
	REG32(SPI_TCR) |= TCR_DHB;
	for (; i < 4; i++)
		REG32(SPI_TXD) = hdr[i];
	REG32(SPI_TCR) |= TCR_XCH;
	start = time_us();
	while (i < words) {
		k = (FIFO - FSR_TF(REG32(SPI_FSR))) / 4;
		if (k > words - i)
			k = words - i;
		for (; k; k--, i++)
			REG32(SPI_TXD) = i < 4 + n / 4 ? first + (i - 4) : 0;
		if (time_us() - start > XFER_TIMEOUT_US) {
			spi_esp_stats.timeouts++;
			return -1;
		}
	}
	if (wait_idle())
		return -1;
	spi_esp_stats.xfers++;
	spi_esp_stats.bytes_out += total;
	st.dirty = 1;
	s->next_word = first + n / 4;
	return 0;
}

/* One type-4 frame with given payload words (pre[npre] then data[nd]), straight from memory into the TX FIFO (no copy, no CRC).
 * The ESP takes the first payload word as the stream counter (frame k must start with the word index of its first word). */
int spi_esp_frame4(u32 seq, const u32 *pre, u32 npre, const u32 *data, u32 nd)
{
	u32 n = (npre + nd) * 4, total = (n + 20 + 31) & ~31u, words = total / 4, i = 0, k, start;
	u32 hdr[4] = { SPI_ESP_MAGIC, seq, 4, n };

	if (n > SPI_ESP_MAXDATA || wait_idle() || !guard_ok())
		return -1;
	if (st.base)
		use_clock(st.data);                      /* write-only data frame */
	if (st.dirty)
		spi_esp_cs_pulse(80);
	REG32(SPI_FCR) = FCR_RF_RST | FCR_TF_RST;
	REG32(SPI_MBC) = total;
	REG32(SPI_MTC) = total;
	REG32(SPI_BCC) = total;
	REG32(SPI_TCR) |= TCR_DHB;
	for (; i < 4; i++)
		REG32(SPI_TXD) = hdr[i];
	REG32(SPI_TCR) |= TCR_XCH;
	start = time_us();
	while (i < words) {
		k = (FIFO - FSR_TF(REG32(SPI_FSR))) / 4;
		if (k > words - i)
			k = words - i;
		for (; k; k--, i++) {
			u32 j = i - 4;
			REG32(SPI_TXD) = j < npre ? pre[j] : j < npre + nd ? data[j - npre] : 0;
		}
		if (time_us() - start > XFER_TIMEOUT_US) {
			spi_esp_stats.timeouts++;
			return -1;
		}
	}
	if (wait_idle())
		return -1;
	spi_esp_stats.xfers++;
	spi_esp_stats.bytes_out += total;
	st.dirty = 1;
	return 0;
}

int spi_esp_stream_step(struct spi_esp_stream *s, u32 budget_us)
{
	u32 t0 = time_us(), n, used;

	if (!s->running || !st.open)
		return 0;
	if (st.dirty)
		spi_esp_cs_pulse(s->gap_us);
	if (!s->flow_checked) {
		s->flow_checked = 1;
		spi_esp_flow_init(&s->fl, s->gap_us);
	}
	while ((used = time_us() - t0) < budget_us) {
		if (s->fl.on && !spi_esp_flow_wait(&s->fl, s->seq, s->gap_us, budget_us - used))
			break;
		n = s->frame;
		if (s->total && s->total - s->sent < n)
			n = (u32)(s->total - s->sent);
		if (!n) {
			s->running = 0;
			break;
		}
		if (stream_frame(s, n)) {
			s->errors++;
			spi_esp_cs_pulse(s->gap_us);
			if (s->errors > 16) {
				s->running = 0;
				break;
			}
			continue;
		}
		spi_esp_cs_pulse(s->gap_us);
		s->sent += n;
		s->frames++;
		s->seq++;
	}
	s->t1_us = time_us();
	return s->running;
}

/* ---- flow control: credit from the ESP (type-5 status, ESP 0.10.2) ---- */

static struct { u32 ok, fan, t_ms; s32 t_x10; } esp_t;

int spi_esp_temp(s32 *t_x10, u32 *fan, u32 *age_ms)
{
	if (!esp_t.ok)
		return 0;
	*t_x10 = esp_t.t_x10;
	*fan = esp_t.fan;
	*age_ms = time_ms() - esp_t.t_ms;
	return 1;
}

int spi_esp_status(struct spi_esp_flow *f, u32 gap_us)
{
	u32 r[16], wait = f->wait_status_us ? f->wait_status_us : 80;

	f->polls++;
	if (spi_esp_frame(5, ++f->seq, 0, 0, gap_us))  /* 32 bytes, CS pulse before (if needed) and after */
		goto fail;
	delay_us(wait);                              /* the ESP handles frames in order, then opens MISO */
	if (spi_esp_xfer(0, 0, 256))                 /* the transaction loaded before the reply holds old data */
		goto fail;
	spi_esp_cs_pulse(gap_us);
	if (spi_esp_xfer(0, r, 64))
		goto fail;
	spi_esp_cs_pulse(gap_us);
	if (r[0] != SPI_ESP_SMAGIC || r[1] != f->seq || spi_esp_crc32(&r[1], 28) != r[8] || r[3] == 0 || r[3] > 64)
		goto fail;
	f->done = r[2];
	f->cap = r[3];
	f->overruns = r[5];
	if (r[9] == SPI_ESP_TMAGIC && spi_esp_crc32(&r[9], 12) == r[12]) {   /* ESP 0.13.3+: temperature and fan */
		esp_t.t_x10 = (s32)r[10];
		esp_t.fan = r[11];
		esp_t.t_ms = time_ms();
		esp_t.ok = 1;
	}
	if (f->wait_status_us > 80)
		f->wait_status_us -= 20;                 /* creep back towards the short wait */
	return 1;
fail:
	f->poll_fail++;
	f->cap = 0;                                  /* ESP 0.10.4 may have lowered the credit in the reply we missed: none until a good one */
	f->wait_status_us = wait < 1000 ? wait * 2 : 1000;
	return 0;
}

int spi_esp_flow_init(struct spi_esp_flow *f, u32 gap_us)
{
	int i;

	memset(f, 0, sizeof(*f));
	for (i = 0; i < 3; i++)
		if (spi_esp_status(f, gap_us)) {
			f->on = 1;
			return 1;
		}
	return 0;                                    /* an older ESP: no credit, frames go as before */
}

int spi_esp_flow_wait(struct spi_esp_flow *f, u32 next_seq, u32 gap_us, u32 budget_us)
{
	u32 t0 = time_us(), waited = 0;
	s32 inflight;

	for (;;) {
		inflight = (s32)(next_seq - f->done);
		if (inflight < 0)
			inflight = 0;                        /* a status from before this stream started */
		if ((u32)inflight < f->cap)
			break;
		if (time_us() - t0 >= budget_us)
			return 0;
		if (waited++)
			delay_us(100);                       /* the ESP is still sending: give it a moment before asking again */
		spi_esp_status(f, gap_us);
	}
	if (waited) {
		f->waits++;
		f->wait_us += time_us() - t0;
	}
	return 1;
}

/* ---- frame from memory segments (stream.c: DPS2 blocks straight from the resend ring) ---- */

int spi_esp_frame_segs(u32 type, u32 seq, const struct spi_esp_seg *seg, u32 nseg)
{
	u32 n = 0, total, words, i = 0, k, start, si = 0, sj = 0;
	u32 hdr[4];

	for (k = 0; k < nseg; k++)
		n += seg[k].words * 4;
	total = (n + 20 + 31) & ~31u;
	words = total / 4;
	hdr[0] = SPI_ESP_MAGIC; hdr[1] = seq; hdr[2] = type; hdr[3] = n;
	if (n > SPI_ESP_MAXDATA || wait_idle() || !guard_ok())
		return -1;
	if (st.base)
		use_clock(st.data);                      /* write-only data frame */
	if (st.dirty)
		spi_esp_cs_pulse(20);
	REG32(SPI_FCR) = FCR_RF_RST | FCR_TF_RST;
	REG32(SPI_MBC) = total;
	REG32(SPI_MTC) = total;
	REG32(SPI_BCC) = total;
	REG32(SPI_TCR) |= TCR_DHB;
	for (; i < 4; i++)
		REG32(SPI_TXD) = hdr[i];
	REG32(SPI_TCR) |= TCR_XCH;
	start = time_us();
	while (i < words) {
		k = (FIFO - FSR_TF(REG32(SPI_FSR))) / 4;
		if (k > words - i)
			k = words - i;
		for (; k; k--, i++) {
			u32 v = 0;

			while (si < nseg && sj >= seg[si].words) {
				si++;
				sj = 0;
			}
			if (si < nseg)
				v = seg[si].p[sj++];
			REG32(SPI_TXD) = v;              /* the frame CRC word and padding: 0 (type 6 carries CRCs per block) */
		}
		if (time_us() - start > XFER_TIMEOUT_US) {
			spi_esp_stats.timeouts++;
			return -1;
		}
	}
	if (wait_idle())
		return -1;
	spi_esp_stats.xfers++;
	spi_esp_stats.bytes_out += total;
	st.dirty = 1;
	return 0;
}
