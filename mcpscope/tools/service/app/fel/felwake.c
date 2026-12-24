/* Wake program for the CPU recovery mode (FEL) of the DPOS350P.  Runs from SRAM, started by pc/service_recovery.py; own code.
 *
 *   FW_ID     wake the flash (0xAB), read its code (0x9F)
 *   FW_READ   read the code, then up to 16 KB (0x03) to 0xA000; no wake-up, FW_ID comes first
 *   FW_LEAVE  as FW_ID, then reset the CPU through the watchdog, only if the flash answers: the device starts normally
 *
 * The commands are constants here and the request has no field for one: the program can neither write nor erase.
 * Every wait is a counted loop; there is no clock that is certain to run in this mode.
 *
 * SPI0 is left idle, chip select high, bit 13 of TCR clear: with this bit set xfel reads garbage (app plan, 2.5).
 * Clock: 24 MHz crystal / 4 = 6 MHz, no PLL needed (sunxi-tools does the same).  Registers: V3s datasheet 1.0, 8.2.5, 4.3.5,
 * 4.5.4.16...20; watchdog sequence as sys_reset() in core/wdog.c.  Pins: PC0...PC3 = function 3 (SPI0), nothing else. */
typedef unsigned char u8;
typedef unsigned int u32;
#define REG32(a) (*(volatile u32 *)(a))
#define REG8(a)  (*(volatile u8 *)(a))

#define REQ       0x9000u
#define BUF       0xA000u
#define BUF_LEN   0x4000u
#define MAGIC     0x57414b45u

enum { FW_ID = 1, FW_READ = 2, FW_LEAVE = 3 };
enum { FS_OK = 0, FS_REQUEST = 1, FS_BUS = 2, FS_SILENT = 3 };

struct req {
	u32 magic, action, addr, len;               /* from the PC */
	u32 status, jedec, wakes, tcr;              /* to the PC; magic is inverted when the program has finished */
};
#define Q ((volatile struct req *)REQ)

#define OP_WAKE   0xABu
#define OP_JEDEC  0x9Fu
#define OP_READ   0x03u

#define CCU_GATE0 0x01c20060u
#define CCU_SPI0  0x01c200a0u
#define CCU_RST0  0x01c202c0u
#define PC_CFG0   0x01c20848u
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
#define WDOG_IRQ  0x01c20ca0u
#define WDOG_CTRL 0x01c20cb0u
#define WDOG_CFG  0x01c20cb4u
#define WDOG_MODE 0x01c20cb8u

#define BIT_SPI0  (1u << 20)
#define TCR_IDLE  0xC4u                         /* mode 0, MSB first, SDM = SDC = 0, chip select by software, high */
#define TCR_LOW   0x44u
#define XCH       (1u << 31)
#define SPINS     1000000u                      /* far more than one byte needs at any CPU clock */

static void pause(u32 n)
{
	while (n--)
		__asm__ volatile("nop");
}

static int spi_init(void)
{
	u32 n;

	REG32(CCU_GATE0) |= BIT_SPI0;
	REG32(CCU_RST0) |= BIT_SPI0;
	REG32(CCU_SPI0) = 1u << 31;                 /* 24 MHz crystal, / 1 */
	REG32(SPI_GCR) = (1u << 31) | 0x83u;        /* reset, enable, master, pause while the RX FIFO is full */
	for (n = SPINS; REG32(SPI_GCR) >> 31; n--)
		if (!n)
			return -1;
	REG32(SPI_TCR) = TCR_IDLE;
	REG32(SPI_CCR) = 0x1001u;                   /* 24 / (2 * 2) = 6 MHz */
	REG32(SPI_IER) = 0;
	REG32(SPI_ISR) = ~0u;
	REG32(SPI_FCR) |= (1u << 31) | (1u << 15);
	/* last, with the chip select already high inside the controller */
	REG32(PC_CFG0) = (REG32(PC_CFG0) & ~0xffffu) | 0x3333u;
	pause(100);
	return 0;
}

/* op, na address bytes, then n bytes to d */
static int cmd(u32 op, u32 addr, u32 na, u8 *d, u32 n)
{
	u32 skip = 1 + na, left = skip + n, spins = SPINS, k;
	int r = 0;

	REG32(SPI_FCR) |= (1u << 31) | (1u << 15);
	REG32(SPI_MBC) = left;
	REG32(SPI_MTC) = skip;
	REG32(SPI_BCC) = skip;
	REG32(SPI_TCR) = TCR_LOW;
	REG8(SPI_TXD) = (u8)op;
	for (k = na; k--;)
		REG8(SPI_TXD) = (u8)(addr >> 8 * k);
	REG32(SPI_TCR) = TCR_LOW | XCH;
	while (left) {
		k = REG32(SPI_FSR) & 0xffu;
		if (!k && !--spins) {
			r = -1;
			break;
		}
		if (k > left)
			k = left;
		if (k)
			spins = SPINS;
		for (; k; k--, left--) {
			u8 b = REG8(SPI_RXD);

			if (skip)
				skip--;
			else
				*d++ = b;
		}
	}
	for (spins = SPINS; !r && REG32(SPI_TCR) >> 31;)
		if (!--spins)
			r = -1;
	if (r) {                                    /* stop the clocks before the chip select moves */
		REG32(SPI_GCR) = (1u << 31) | 0x83u;
		pause(1000);
	}
	REG32(SPI_TCR) = TCR_IDLE;
	return r;
}

static u32 run(void)
{
	u32 act = Q->action, a = Q->addr, n = Q->len, k;
	u8 id[3], id2[3];

	Q->jedec = 0;
	Q->wakes = 0;
	if (act < FW_ID || act > FW_LEAVE)
		return FS_REQUEST;
	if (act == FW_READ && (!n || n > BUF_LEN || a >= 0x1000000u || n > 0x1000000u - a))
		return FS_REQUEST;
	if (spi_init())
		return FS_BUS;
	for (k = 1;; k++) {
		if (act != FW_READ) {                   /* FW_ID came first: no need to wake it for every block */
			if (cmd(OP_WAKE, 0, 0, 0, 0))
				return FS_BUS;
			Q->wakes = k;
			pause(150000);                      /* the chip needs microseconds; at 1.2 GHz this is still over 100 us */
		}
		if (cmd(OP_JEDEC, 0, 0, id, 3) || cmd(OP_JEDEC, 0, 0, id2, 3))
			return FS_BUS;
		Q->jedec = (u32)id[0] << 16 | (u32)id[1] << 8 | id[2];
		if (id[0] && id[0] != 0xff && id[0] == id2[0] && id[1] == id2[1] && id[2] == id2[2])
			break;                              /* maker codes 00 and FF do not exist */
		if (k == 3)
			return FS_SILENT;
	}
	if (act == FW_READ && cmd(OP_READ, a, 3, (u8 *)BUF, n))
		return FS_BUS;
	return FS_OK;
}

void fel_main(void)
{
	u32 s;

	if (Q->magic != MAGIC)
		return;
	s = run();
	Q->status = s;
	Q->tcr = REG32(SPI_TCR);
	Q->magic = ~MAGIC;
	if (s == FS_OK && Q->action == FW_LEAVE) {  /* 0.5 s from now: the PC still reads the answer */
		REG32(WDOG_IRQ) = 0;
		REG32(WDOG_CFG) = 1;
		REG32(WDOG_MODE) = 0;
		REG32(WDOG_CTRL) = (0xA57u << 1) | 1;
		REG32(WDOG_MODE) = 1;
	}
}
