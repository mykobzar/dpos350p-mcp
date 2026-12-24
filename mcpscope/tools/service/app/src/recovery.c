/* Entry into the recovery mode (recovery.h).  Registers and their use: nor.c, core/spi_esp.c; V3s datasheet 1.0, 8.2.5.
 *
 * Chip timing: SLEEP_US is a generous pause for entering and leaving the deep power-down.  Nothing depends on the exact value:
 * whether the chip sleeps is decided by reading, not by time.
 *
 * Asleep means: the chip no longer gives the code and the data it gave a moment before.  Not "only FF": nobody drives MISO
 * then and the CPU has no pull on that pin, so any level may be read. */
#include "recovery.h"
#include "nor.h"

#ifdef NOR_HOST                                 /* PC tests, as in nor.c */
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

#define OP_SLEEP  0xB9u
#define OP_WAKE   0xABu

#define SPI_TCR   0x01c68008u
#define SPI_FCR   0x01c68018u
#define SPI_FSR   0x01c6801cu
#define SPI_MBC   0x01c68030u
#define SPI_MTC   0x01c68034u
#define SPI_BCC   0x01c68038u
#define SPI_TXD   0x01c68200u
#define SPI_RXD   0x01c68300u
#define TCR_IDLE  0xC4u                         /* what nor_open() sets: mode 0, chip select by software and high */
#define TCR_LOW   0x44u
#define TCR_XCH   (1u << 31)
#define FCR_RST   ((1u << 31) | (1u << 15))

#define CCU_GATE0 0x01c20060u
#define CCU_RST0  0x01c202c0u
#define BIT_USB   (1u << 24)                    /* USB OTG controller, as usb_quiesce() in core/power.c */

#define XFER_US   1000u                         /* one byte at 25 MHz takes 0.3 us */
#define SLEEP_US  200u
#define SAMPLE    256u

/* One command of one byte.  The bus must be ours: between nor_open() and nor_close(), idle. */
static __attribute__((noinline, noclone)) int one_byte(u32 op)      /* one place for the pin gate to look at */
{
	u32 t0;
	int r = 0;

	if (RD(SPI_TCR) != TCR_IDLE)
		return -1;
	WR(SPI_FCR, RD(SPI_FCR) | FCR_RST);
	WR(SPI_MBC, 1);
	WR(SPI_MTC, 1);
	WR(SPI_BCC, 1);
	WR(SPI_TCR, TCR_LOW);
	WR8(SPI_TXD, op);
	WR(SPI_TCR, TCR_LOW | TCR_XCH);
	t0 = time_us();
	while ((RD(SPI_TCR) & TCR_XCH) || !(RD(SPI_FSR) & 0xffu))
		if ((u32)(time_us() - t0) > XFER_US) {
			r = -1;
			break;
		}
	if (!r)
		(void)RD8(SPI_RXD);
	WR(SPI_TCR, TCR_IDLE);                      /* the chip acts on the rising edge of the chip select */
	delay_us(SLEEP_US);
	return r;
}

struct id { u8 jedec[3], data[SAMPLE] ALIGNED(4); };

static int look(struct id *o)
{
	static struct nor_info i;

	if (nor_probe(&i) || nor_read(0, o->data, SAMPLE))
		return -1;
	memcpy(o->jedec, i.jedec, 3);
	return 0;
}

static int blank3(const u8 *p) { return p[0] == p[1] && p[1] == p[2] && (p[0] == 0 || p[0] == 0xff); }

int rec_check(const struct rec_env *e)
{
	if (e->disk_busy())
		return REC_E_DISK;
	if (RD(CCU_GATE0) & RD(CCU_RST0) & BIT_USB)
		return REC_E_USB;
	if (e->link_busy())
		return REC_E_LINK;
	return e->stock_design() ? REC_OK : REC_E_DESIGN;
}

int rec_enter(const struct rec_env *e)
{
	static struct id was, now;
	u32 t0 = time_ms();
	int r = rec_check(e), k;

	if (r)
		return r;
	while ((k = nor_open()) == -2) {            /* reply window of the module: it may still drive MISO */
		if ((u32)(time_ms() - t0) > REC_WINDOW_MS)
			return REC_E_LINK;
		wdog_feed();
		delay_us(1000);
	}
	if (k)
		return REC_E_BUS;
	wdog_feed();
	r = REC_E_BUS;
	if (look(&was) || look(&now))
		goto out;
	r = REC_E_CHIP;
	if (blank3(was.jedec) || memcmp(was.jedec, now.jedec, 3) || memcmp(was.data, now.data, SAMPLE))
		goto out;
	r = rec_check(e);                           /* the wait above took time */
	if (r)
		goto out;
	wdog_feed();
	r = REC_E_BUS;
	if (one_byte(OP_SLEEP))
		goto wake;
	for (k = 0; k < 3; k++) {
		if (look(&now))
			goto wake;
		if (!memcmp(was.jedec, now.jedec, 3) || !memcmp(was.data, now.data, SAMPLE)) {
			r = REC_E_AWAKE;
			goto wake;
		}
	}
	e->reset();                                 /* the bus stays idle, chip select high, until the reset */
	r = REC_E_RESET;
wake:                                           /* harmless for a chip that is awake */
	k = one_byte(OP_WAKE);
	if (r == REC_E_AWAKE && (k || look(&now) || memcmp(was.jedec, now.jedec, 3) || memcmp(was.data, now.data, SAMPLE)))
		r = REC_E_BUS;                          /* "works as before" only if it was seen */
out:
	nor_close();
	return r;
}

/* After these two nobody has seen that the chip woke up. */
int rec_must_switch_off(int code) { return code == REC_E_BUS || code == REC_E_RESET; }

const char *rec_text(int code)
{
	switch (code) {
	case REC_OK:       return "Ready";
	case REC_E_DISK:   return "Wait until saving is finished, then try again.";
	case REC_E_USB:    return "USB is still in use. Try again.";
	case REC_E_DESIGN: return "Switch the device off and on, then try again.";
	case REC_E_LINK:   return "The Wi-Fi module is busy. Try again.";
	case REC_E_CHIP:   return "The flash chip does not answer. Switch the device off and on.";
	case REC_E_AWAKE:  return "The device works as before.";
	default:           return "Unplug USB, switch the device off, wait 10 seconds and switch it on.";
	}
}
