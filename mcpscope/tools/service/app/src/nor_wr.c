/* Erasing and writing the calibration sectors (nor_wr.h).  The controller is set up by nor_open() of nor.c: 25 MHz, mode 0, chip
 * select by software.  A page goes out in bursts of at most 32 bytes that lie in the FIFO before the clocks start, with the chip
 * select low from the first burst to the last, so the transmit FIFO cannot run empty in the middle of the data. */
#include "nor_wr.h"
#include "nor.h"

#ifdef NOR_HOST                                 /* PC tests: model of the controller and the flash */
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

#define OP_PAGE   0x02u
#define OP_STATUS 0x05u
#define OP_ENABLE 0x06u
#define OP_ERASE  0x20u                         /* 4 KB */
#define OP_JEDEC  0x9Fu

#define SPI_GCR   0x01c68004u
#define SPI_TCR   0x01c68008u
#define SPI_FCR   0x01c68018u
#define SPI_FSR   0x01c6801cu
#define SPI_CCR   0x01c68024u
#define SPI_MBC   0x01c68030u
#define SPI_MTC   0x01c68034u
#define SPI_BCC   0x01c68038u
#define SPI_TXD   0x01c68200u
#define SPI_RXD   0x01c68300u

/* the values of nor.c */
#define GCR_ON    0x83u
#define GCR_SRST  (1u << 31)
#define TCR_XCH   (1u << 31)
#define TCR_HIGH  0xC4u                         /* mode 0, chip select by software, active low, high now */
#define TCR_LOW   0x44u
#define FCR_RST   ((1u << 31) | (1u << 15))
#define CCR_25M   0x1003u

#define BURST     32u                           /* half of the FIFO */
#define XFER_US   2000u                         /* a burst takes 10 us */
#define PAGE_US   10000u                        /* W25Q16JV: page program at most 3 ms */

#define SR_BUSY   1u
#define SR_WEL    2u

static const u32 sector_at[NOR_WR_SECTORS] = {
	0x1EB000u,                                  /* ADC clock phases */
	0x1EC000u, 0x1ED000u, 0x1EE000u, 0x1EF000u, /* spectrum analyser */
	0x1F0000u, 0x1F1000u,                       /* calibration by the generator */
	0x1F2000u,                                  /* factory test, generator */
	0x1FB000u, 0x1FC000u, 0x1FD000u, 0x1FE000u, 0x1FF000u       /* gain and offset */
};

u32 nor_wr_addr(u32 sector) { return sector < NOR_WR_SECTORS ? sector_at[sector] : 0; }

int nor_wr_permit(u32 addr, u32 n)
{
	if (!n || n > NOR_WR_SECTOR)
		return 0;
	return (addr >= 0x1EB000u && addr < 0x1F3000u && n <= 0x1F3000u - addr) ||
	       (addr >= 0x1FB000u && addr < 0x200000u && n <= 0x200000u - addr);
}

/* W25Q16JV only: the chip of our device.  Another chip is added after our own write was proven on it. */
int nor_wr_chip(const u8 j[3]) { return j[0] == 0xEF && j[1] == 0x40 && j[2] == 0x15; }

/* n <= BURST bytes out of b, the answer into b.  The chip select is low before and after. */
static int burst(u8 *b, u32 n)
{
	u32 i, got = 0, t0;

	WR(SPI_FCR, RD(SPI_FCR) | FCR_RST);
	WR(SPI_MBC, n);
	WR(SPI_MTC, n);
	WR(SPI_BCC, n);
	for (i = 0; i < n; i++)
		WR8(SPI_TXD, b[i]);
	WR(SPI_TCR, TCR_LOW | TCR_XCH);
	t0 = time_us();
	while (got < n || (RD(SPI_TCR) & TCR_XCH)) {
		if (got < n && (RD(SPI_FSR) & 0xffu))
			b[got++] = RD8(SPI_RXD);
		else if ((u32)(time_us() - t0) > XFER_US)
			return -1;
	}
	return 0;
}

/* One command with the chip select low once: op and na <= 4 further bytes, their answer into a; then nd bytes of data.
 * The opcode comes only from the callers in this file, as a constant. */
static __attribute__((noinline, noclone)) int wr_cmd(u32 op, u8 *a, u32 na, const u8 *data, u32 nd)
{
	u8 b[BURST];
	u32 k, t0;
	int r;

	if (RD(SPI_TCR) != TCR_HIGH || na > 4)      /* nor_open() leaves exactly this */
		return NWE_XFER;
	WR(SPI_TCR, TCR_LOW);
	b[0] = (u8)op;
	for (k = 0; k < na; k++)
		b[1 + k] = a[k];
	r = burst(b, 1 + na);
	for (k = 0; k < na; k++)
		a[k] = b[1 + k];
	for (; nd && !r; nd -= k, data += k) {
		k = nd < BURST ? nd : BURST;
		memcpy(b, data, k);
		r = burst(b, k);
	}
	if (r) {                                    /* stop the clocks before the chip select moves */
		WR(SPI_GCR, GCR_ON | GCR_SRST);
		t0 = time_us();
		while ((RD(SPI_GCR) & GCR_SRST) && (u32)(time_us() - t0) < 1000u)
			;
		WR(SPI_GCR, GCR_ON);
		WR(SPI_CCR, CCR_25M);
	}
	WR(SPI_TCR, TCR_HIGH);
	delay_us(1);
	return r ? NWE_XFER : NWE_OK;
}

static int status(u8 *s)
{
	*s = 0;
	return wr_cmd(OP_STATUS, s, 1, 0, 0);
}

/* The right chip, idle, writing enabled.  The bus is open. */
static int prepare(void)
{
	u8 s, j[3] = { 0, 0, 0 };
	int r;

	if ((r = status(&s)))
		return r;
	if (s == 0xff)
		return NWE_CHIP;                        /* nobody drives the line */
	if (s & SR_BUSY)
		return NWE_BUSY;
	if ((r = wr_cmd(OP_JEDEC, j, 3, 0, 0)))
		return r;
	if (!nor_wr_chip(j))
		return NWE_CHIP;
	if ((r = wr_cmd(OP_ENABLE, 0, 0, 0, 0)) || (r = status(&s)))
		return r;
	return (s & (SR_WEL | SR_BUSY)) == SR_WEL ? NWE_OK : NWE_ENABLE;
}

static void put_addr(u8 a[3], u32 addr) { a[0] = (u8)(addr >> 16), a[1] = (u8)(addr >> 8), a[2] = (u8)addr; }

int nor_wr_erase(u32 sector)
{
	u32 addr = nor_wr_addr(sector);
	u8 a[3];
	int r;

	if (!nor_wr_permit(addr, NOR_WR_SECTOR) || (addr & (NOR_WR_SECTOR - 1)))
		return NWE_ARG;
	if (nor_open())
		return NWE_BUS;
	put_addr(a, addr);
	r = prepare();
	if (!r)
		r = wr_cmd(OP_ERASE, a, 3, 0, 0);
	nor_close();
	return r;
}

int nor_wr_busy(void)
{
	u8 s;
	int r;

	if (nor_open())
		return NWE_BUS;
	r = status(&s);
	nor_close();
	return r ? r : s == 0xff ? NWE_CHIP : (s & SR_BUSY) != 0;
}

int nor_wr_page(u32 sector, u32 page, const u8 *data)
{
	u32 addr = nor_wr_addr(sector), t0;
	u8 a[3], s;
	int r;

	if (!addr || page >= NOR_WR_PAGES || !data)
		return NWE_ARG;
	addr += page * NOR_WR_PAGE;
	if (!nor_wr_permit(addr, NOR_WR_PAGE))
		return NWE_ARG;
	if (nor_open())
		return NWE_BUS;
	put_addr(a, addr);
	r = prepare();
	if (!r)
		r = wr_cmd(OP_PAGE, a, 3, data, NOR_WR_PAGE);
	for (t0 = time_us(); !r; ) {
		r = status(&s);
		if (r || !(s & SR_BUSY))
			break;
		if ((u32)(time_us() - t0) > PAGE_US)
			r = NWE_BUSY;
	}
	nor_close();
	return r;
}
