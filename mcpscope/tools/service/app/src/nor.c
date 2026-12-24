/* SPI NOR reading (nor.h).  Registers: V3s datasheet 1.0, 8.2.5 (SPI), 4.3.5.23 (SPI0 clock); the way of using them is that of
 * core/spi_esp.c, which works on the device.
 *
 * Clock and sampling are exactly those with which the stock firmware reads this flash (dpos350p/dpos_named.c):
 *   FUN_40042e8c: SPI0_CLK_REG = 0x01000002 | gate: PLL_PERIPH0 (600 MHz) / 3 = 200 MHz;
 *   FUN_40042f00: the smallest divider with SCLK <= 25 MHz: CCR = 0x1000 | 3 = 200 / (2 * 4) = 25 MHz; mode 0, chip select by
 *   software; above 24 MHz SDM = 0 and SDC = 0 (sample half a cycle later).
 * The limits of the chip are higher: Read Data 0x03 of W25Q16JV up to 50 MHz (Winbond datasheet, AC characteristics, fR). */
#include "nor.h"

#ifdef NOR_HOST                                 /* PC tests: model of the controller, the flash and the module */
u32 spiemu_rd(u32 a, u32 size, u32 who);
void spiemu_wr(u32 a, u32 v, u32 size, u32 who);
#define RD(a)     spiemu_rd((a), 4, 1)
#define WR(a, v)  spiemu_wr((a), (v), 4, 1)
#define RD8(a)    ((u8)spiemu_rd((a), 1, 1))
#define WR8(a, v) spiemu_wr((a), (v), 1, 1)
#else
#define RD(a)     REG32(a)
#define WR(a, v)  (REG32(a) = (v))
#define RD8(a)    REG8(a)
#define WR8(a, v) (REG8(a) = (v))
#endif

#define OP_READ   0x03u
#define OP_STATUS 0x05u
#define OP_SFDP   0x5Au
#define OP_JEDEC  0x9Fu

#define SPI_GCR   0x01c68004u
#define SPI_TCR   0x01c68008u
#define SPI_IER   0x01c68010u
#define SPI_ISR   0x01c68014u
#define SPI_FCR   0x01c68018u
#define SPI_FSR   0x01c6801cu
#define SPI_CCR   0x01c68024u
#define SPI_MBC   0x01c68030u
#define SPI_MTC   0x01c68034u
#define SPI_BCC   0x01c68038u
#define SPI_TXD   0x01c68200u
#define SPI_RXD   0x01c68300u
#define CCU_GATE0 0x01c20060u                   /* bit 20 SPI0 */
#define CCU_SPI0  0x01c200a0u
#define CCU_RST0  0x01c202c0u                   /* bit 20 SPI0 */
#define PC_CFG0   0x01c20848u                   /* PC0..PC3: function 3 = SPI0; only read here */

#define GCR_ON    0x83u                         /* EN, MASTER, TP (the clock pauses while the RX FIFO is full) */
#define GCR_SRST  (1u << 31)
#define TCR_SPOL  (1u << 2)                     /* chip select active low */
#define TCR_SSSEL (3u << 4)
#define TCR_SSOWN (1u << 6)                     /* chip select level by software */
#define TCR_SSLVL (1u << 7)
#define TCR_XCH   (1u << 31)
#define TCR_IDLE  (TCR_SPOL | TCR_SSOWN | TCR_SSLVL)    /* mode 0, MSB first, SDM = SDC = 0, chip select high */
#define FCR_RST   ((1u << 31) | (1u << 15))
#define BIT_SPI0  (1u << 20)

#define CLK_200M  0x81000002u
#define CCR_25M   0x00001003u

#define CHUNK     32768u                        /* one transfer: 10.5 ms */
#define XFER_US   50000u
#define WIP_US    40000u

static struct { u32 clk, ccr, tcr, gcr, ier; u8 open, wip_seen; } st;
static u32 hold_t, hold_ms;

void nor_bus_hold(u32 ms)
{
	hold_t = time_ms();
	hold_ms = ms;
}

int nor_open(void)
{
	u32 tcr;

	if (st.open)
		return -1;
	if (hold_ms) {
		if ((u32)(time_ms() - hold_t) <= hold_ms)
			return -2;
		hold_ms = 0;
	}
	if ((RD(PC_CFG0) & 0xffffu) != 0x3333u)     /* the stock firmware set the pins; this file never writes them */
		return -1;
	if (!(RD(CCU_GATE0) & BIT_SPI0) || !(RD(CCU_RST0) & BIT_SPI0))
		return -1;
	tcr = RD(SPI_TCR);
	if ((tcr & TCR_XCH) || !(tcr & TCR_SPOL) || ((tcr & TCR_SSOWN) && !(tcr & TCR_SSLVL)))
		return -1;                              /* a transfer runs, or the chip select is low now */
	st.clk = RD(CCU_SPI0);
	st.ccr = RD(SPI_CCR);
	st.tcr = tcr;
	st.gcr = RD(SPI_GCR);
	st.ier = RD(SPI_IER);
	WR(SPI_TCR, TCR_IDLE);                      /* first of all: chip select ours and high, in one write */
	WR(SPI_IER, 0);
	WR(SPI_ISR, ~0u);
	WR(SPI_GCR, GCR_ON);
	WR(SPI_FCR, RD(SPI_FCR) | FCR_RST);
	WR(CCU_SPI0, CLK_200M);
	WR(SPI_CCR, CCR_25M);
	st.open = 1;
	st.wip_seen = 0;
	return 0;
}

void nor_close(void)
{
	if (!st.open)
		return;
	/* every transfer ends with the controller idle and the chip select high, so there is nothing to wait for */
	WR(SPI_FCR, RD(SPI_FCR) | FCR_RST);
	WR(CCU_SPI0, st.clk);
	WR(SPI_CCR, st.ccr);
	WR(SPI_GCR, st.gcr);
	WR(SPI_ISR, ~0u);
	WR(SPI_IER, st.ier);
	WR(SPI_TCR, st.tcr);                        /* checked in nor_open(): idle, chip select high */
	st.open = 0;
}

/* One command: op, na address and dummy bytes, then n bytes to dst.  The opcode comes only from the callers in this file. */
static int cmd(u32 op, const u8 *a, u32 na, u8 *dst, u32 n)
{
	u32 skip = 1 + na, left = skip + n, t0, k, w;
	int r = 0;

	if (!st.open || n > CHUNK || (RD(SPI_TCR) & TCR_XCH))
		return -1;
	WR(SPI_FCR, RD(SPI_FCR) | FCR_RST);
	WR(SPI_MBC, left);
	WR(SPI_MTC, skip);
	WR(SPI_BCC, skip);
	WR(SPI_TCR, TCR_IDLE & ~TCR_SSLVL);         /* chip select low, no clocks yet */
	WR8(SPI_TXD, op);
	for (k = 0; k < na; k++)
		WR8(SPI_TXD, a[k]);
	WR(SPI_TCR, (TCR_IDLE & ~TCR_SSLVL) | TCR_XCH);
	t0 = time_us();
	while (left) {
		k = RD(SPI_FSR) & 0xffu;
		if (!k && (u32)(time_us() - t0) > XFER_US) {
			r = -1;
			break;
		}
		if (k > left)
			k = left;
		while (k) {
			if (skip) {                         /* received while the command went out */
				(void)RD8(SPI_RXD);
				skip--, k--, left--;
			} else if (k >= 4 && !((u32)(unsigned long)dst & 3u)) {
				w = RD(SPI_RXD);
				*(u32 *)(void *)dst = w;
				dst += 4, k -= 4, left -= 4;
			} else {
				*dst++ = RD8(SPI_RXD);
				k--, left--;
			}
		}
	}
	while (!r && (RD(SPI_TCR) & TCR_XCH))
		if ((u32)(time_us() - t0) > 2 * XFER_US)
			r = -1;
	if (r) {                                    /* stop the clocks before the chip select moves (SRST clears XCH) */
		WR(SPI_GCR, GCR_ON | GCR_SRST);
		t0 = time_us();
		while ((RD(SPI_GCR) & GCR_SRST) && (u32)(time_us() - t0) < 1000u)
			;
		WR(SPI_GCR, GCR_ON);
		WR(SPI_CCR, CCR_25M);
	}
	WR(SPI_TCR, TCR_IDLE);
	delay_us(1);                                /* chip select high between commands: 100 ns are enough for any flash */
	return r;
}

/* An unfinished write of whoever used the flash before (the stock firmware saves settings): reads would be ignored.
 * FF is no status, the chip does not know the command or is silent; go on then. Once per nor_open(). */
static int wait_ready(void)
{
	u32 t0 = time_us();
	u8 s;

	if (st.wip_seen)
		return 0;
	for (;;) {
		if (cmd(OP_STATUS, 0, 0, &s, 1))
			return -1;
		if (!(s & 1u) || s == 0xff)
			break;
		if ((u32)(time_us() - t0) > WIP_US)
			return -1;
	}
	st.wip_seen = 1;
	return 0;
}

int nor_read(u32 addr, u8 *dst, u32 n)
{
	u8 a[3];
	u32 k;

	if (!st.open || addr >= NOR_MAX_BYTES || n > NOR_MAX_BYTES - addr || wait_ready())
		return -1;
	for (; n; n -= k, addr += k, dst += k) {
		k = n < CHUNK ? n : CHUNK;
		a[0] = (u8)(addr >> 16), a[1] = (u8)(addr >> 8), a[2] = (u8)addr;
		if (cmd(OP_READ, a, 3, dst, k))
			return -1;
	}
	return 0;
}

/* ---------------------------------------------------------------- size (app plan, section 3) */
static int blank(const u8 *p, u32 n)            /* only FF or only 00 */
{
	if (p[0] != 0xff && p[0] != 0)
		return 0;
	for (u32 i = 1; i < n; i++)
		if (p[i] != p[0])
			return 0;
	return 1;
}

static int sfdp(u32 addr, u8 *dst, u32 n)
{
	u8 a[4] = { (u8)(addr >> 16), (u8)(addr >> 8), (u8)addr, 0 };      /* the fourth byte: eight dummy clocks */

	return cmd(OP_SFDP, a, 4, dst, n);
}

static u32 le32(const u8 *p) { return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }

/* JESD216: header "SFDP", then parameter headers; the first is the basic table (ID 0xFF00), its second word is the density. */
static int sfdp_size(u32 *bytes)
{
	u8 h[16], w[4];
	u32 d;

	*bytes = 0;
	if (sfdp(0, h, 16))
		return -1;
	if (le32(h) != 0x50444653u || h[8] != 0 || h[11] < 2)
		return 0;
	if (sfdp((h[12] | (u32)h[13] << 8 | (u32)h[14] << 16) + 4, w, 4))
		return -1;
	d = le32(w);
	if (d & 0x80000000u) {                      /* 2^N bits */
		d &= 0x7fffffffu;
		if (d >= 19 && d <= 34)
			*bytes = 1u << (d - 3);
	} else if ((d & 7u) == 7u && d >= 0x7ffffu) {
		*bytes = (d >> 3) + 1;                  /* the word holds the number of bits minus one */
	}
	return 0;
}

static u32 jedec_size(const u8 *j)
{
	if (j[2] >= 0x10 && j[2] <= 0x1f)
		return 1u << j[2];
	if (j[2] >= 0x20 && j[2] <= 0x22)           /* 512 Mbit and more are coded without the gap 1A..1F */
		return 0x4000000u << (j[2] - 0x20);
	return 0;
}

#define SMP_N  32u                              /* places compared per candidate */
#define SMP_B  256u

/* Do the data at size + x repeat those at x?  1 yes, 0 no (or nothing but blank places to compare), <0 error. */
static int repeats(u32 size)
{
	static u8 a[SMP_B] ALIGNED(4), b[SMP_B] ALIGNED(4);
	u32 solid = 0;

	for (u32 i = 0; i < SMP_N; i++) {
		u32 x = size / SMP_N * i;

		if (nor_read(x, a, SMP_B) || nor_read(size + x, b, SMP_B))
			return -1;
		if (memcmp(a, b, SMP_B))
			return 0;
		solid += !blank(a, SMP_B);
	}
	return solid != 0;
}

/* Are there data in [lo, hi)?  Only places are looked at. */
static int has_data(u32 lo, u32 hi)
{
	static u8 a[SMP_B] ALIGNED(4);

	for (u32 i = 0; i < 2 * SMP_N; i++) {
		if (nor_read(lo + (hi - lo) / (2 * SMP_N) * i, a, SMP_B))
			return -1;
		if (!blank(a, SMP_B))
			return 1;
	}
	return 0;
}

int nor_probe(struct nor_info *i)
{
	u32 s, claim;
	int r;

	memset(i, 0, sizeof *i);
	if (!st.open || wait_ready() || cmd(OP_JEDEC, 0, 0, i->jedec, 3) || sfdp_size(&i->sfdp_bytes))
		return -1;
	if (!blank(i->jedec, 3))
		i->jedec_bytes = jedec_size(i->jedec);
	for (s = 0x10000u; s < NOR_MAX_BYTES; s <<= 1) {
		r = repeats(s);
		if (r < 0)
			return -1;
		if (r) {
			i->wrap_bytes = s;
			break;
		}
	}
	claim = i->sfdp_bytes > i->jedec_bytes ? i->sfdp_bytes : i->jedec_bytes;
	if (blank(i->jedec, 3) && !i->sfdp_bytes && !i->wrap_bytes) {
		r = has_data(0, NOR_MAX_BYTES);
		if (r < 0)
			return -1;
		if (!r) {
			i->silent = 1;
			return 0;
		}
	}
	i->bytes = claim > i->wrap_bytes ? claim : i->wrap_bytes;      /* they disagree: the largest */
	if (i->bytes > NOR_MAX_BYTES) {
		i->bytes = NOR_MAX_BYTES;
		i->incomplete = 1;
	} else if (!i->wrap_bytes && i->bytes < NOR_MAX_BYTES) {
		/* Nothing repeats.  Without a size from the chip everything is kept.  With one, other data behind the claimed end
		 * mean that the claim is too small; a blank rest is a chip that answers FF there. */
		r = claim ? has_data(claim, NOR_MAX_BYTES) : 1;
		if (r < 0)
			return -1;
		if (r) {
			i->bytes = NOR_MAX_BYTES;
			i->undetermined = 1;
		}
	}
	return 0;
}
