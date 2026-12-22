/* GT911 touch panel over bit-banged I2C: SDA = PG6, SCL = PG7, 7-bit address 0x5D (0xBA/0xBB), as the firmware
 * (FUN_40049350..FUN_40049700, gt911_read_point 0x400498e4). The firmware's GT911_Init already reset and configured the
 * chip; we only read. As in the firmware, the master drives SDA push-pull while it sends (bits, start, stop, its ACK)
 * and releases it (input, pull-up) only while the slave answers; SCL is push-pull. Only port G config/data/pull registers are touched (never port E: the FPGA bus). */
#include "hw.h"

#define PG_CFG0 0x01C208D8u              /* pins 0..7, 4 bits each */
#define PG_DAT  0x01C208E8u
#define SDA 6
#define SCL 7
#define HALF_US 3                        /* ~150 kHz; the firmware uses ~1-2 us half periods */
#define GT_ADDR 0x5D
#define GT_STATUS 0x814E
#define GT_POINT1 0x8150

static u32 errors, t_last;
static struct touch_pt last;

static void cfg(u32 pin, u32 func)
{
	u32 sh = pin * 4;
	REG32(PG_CFG0) = (REG32(PG_CFG0) & ~(0xfu << sh)) | (func << sh);
}

static void pin(u32 p, int v)
{
	if (v) REG32(PG_DAT) |= 1u << p;
	else REG32(PG_DAT) &= ~(1u << p);
}
static void sda(int v) { pin(SDA, v); cfg(SDA, 1); }      /* drive */
static void sda_release(void) { cfg(SDA, 0); }
static void scl(int v) { pin(SCL, v); }
static int sda_in(void) { return (REG32(PG_DAT) >> SDA) & 1; }
static void wait(void) { delay_us(HALF_US); }

static void i2c_setup(void)
{
	/* S1: the SDA pull-up (PG_PUL0) is not written — the stock firmware sets it; the loader spec does not name a pull-up for
	 * PG6/PG7, and the gate tool (loader/check/pincheck/pins_s0.py) does not allow it */
	sda(1);
	scl(1);
	cfg(SCL, 1);
}

static void start(void) { sda(1); scl(1); wait(); sda(0); wait(); scl(0); wait(); }
static void stop(void)  { sda(0); wait(); scl(1); wait(); sda(1); wait(); }

static int wbyte(u32 b)
{
	for (int i = 7; i >= 0; i--) {
		sda((b >> i) & 1);
		wait();
		scl(1); wait(); scl(0);
	}
	sda_release(); wait();
	scl(1); wait();
	int ack = !sda_in();
	scl(0); wait();
	if (!ack)
		errors++;
	return ack;
}

static u32 rbyte(int ack)
{
	u32 b = 0;
	sda_release();
	for (int i = 0; i < 8; i++) {
		wait();
		scl(1); wait();
		b = b << 1 | (u32)sda_in();
		scl(0);
	}
	sda(!ack); wait();
	scl(1); wait(); scl(0);
	sda_release();
	return b;
}

static int gt_read(u32 reg, u8 *buf, u32 n)
{
	int ok;
	start();
	ok = wbyte(GT_ADDR << 1) && wbyte(reg >> 8) && wbyte(reg & 0xff);
	if (ok) {
		start();
		ok = wbyte(GT_ADDR << 1 | 1);
		for (u32 i = 0; ok && i < n; i++)
			buf[i] = (u8)rbyte(i + 1 < n);
	}
	stop();
	return ok;
}

static int gt_write(u32 reg, const u8 *buf, u32 n)
{
	int ok;
	start();
	ok = wbyte(GT_ADDR << 1) && wbyte(reg >> 8) && wbyte(reg & 0xff);
	for (u32 i = 0; ok && i < n; i++)
		ok = wbyte(buf[i]);
	stop();
	return ok;
}

int touch_poll(struct touch_pt *t)
{
	static int ready;
	u32 now = time_ms();
	if (ready && now - t_last < 50) {
		*t = last;
		return 0;
	}
	if (!ready) {
		i2c_setup();
		ready = 1;
	}
	t_last = now;
	u8 st = 0, p[4], zero = 0;
	if (gt_read(GT_STATUS, &st, 1) && (st & 0x80)) {
		u32 n = st & 0x0f;
		if (n && gt_read(GT_POINT1, p, 4)) {
			u32 x = p[0] | p[1] << 8, y = p[2] | p[3] << 8;
			last.x = (u16)(x > 1021 ? 1021 : x);
			last.y = (u16)(y > 599 ? 599 : y);
			last.down = 1;
		} else
			last.down = 0;
		last.n = (u8)n;
		gt_write(GT_STATUS, &zero, 1);
	}
	*t = last;
	return 1;
}

u32 touch_errors(void) { return errors; }
