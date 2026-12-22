/* MS5351M CLK0 (ADC clock) and CLK1 (generator DAC clock, T-045), see ms5351.h. Bit-banged I2C as the stock clkgen_i2c_* (dpos_named.c:50146-50225) with two
 * differences: half-period 2 us instead of 1 us, and SDA is an input during the ACK clock (the stock code drives SDA high
 * while the chip pulls it low for ACK — a short push-pull fight; here nobody drives it and the ACK is read). */
#include "hw.h"
#include "ms5351.h"

#define PE_CFG2 0x01C20898u             /* PE16..23: PE20 bits 18:16, PE21 bits 22:20 */
#define PE_DAT  0x01C208A0u
/* PE_PUL1 0x01C208B0 (PE16..31) — not written (gpio_init) */
#define SCL 20
#define SDA 21
#define HALF_US 2u

static u32 nacks;
static u64 clk1_mhz;                    /* actual CLK1 last set with every byte ACKed, mHz; 0 = not known */
static int clk1_failed;                 /* SEC-T-045 F1: the last CLK1 write missed an ACK (CLK1 on the crystal or old) */
static u64 clk0_mhz;                    /* actual CLK0 last set with every byte ACKed, mHz; 0 = not known */
static int clk0_failed;                 /* W-3 (ESK): the last write missed an ACK — the chip state is unknown */
static int gpio_ready;

static void pin(int p, int v)
{
	if (v)
		REG32(PE_DAT) |= 1u << p;
	else
		REG32(PE_DAT) &= ~(1u << p);
}

static void sda_dir(int out)
{
	u32 c = REG32(PE_CFG2) & ~(7u << 20);
	REG32(PE_CFG2) = c | (out ? 1u << 20 : 0u);
}

static void gpio_init(void)                     /* as clkgen_gpio_init 0x4005f1bc: both outputs; idle high first */
{
	pin(SCL, 1);
	pin(SDA, 1);
	/* F1-B (mcpscope test app): the PE20/PE21 pull-ups are not written. The earlier core did PE_PUL1 &= ~(0xf << 8) here
	 * ("no pulls", like the stock clkgen_gpio_init — it already removed them at device start; after a CPU reset they are 0 too:
	 * "Z, NO PULL", R11 datasheet:2544-2572). The gate pin table (loader/check/pincheck) does not allow PE20/PE21
	 * pull-ups, and PE_PUL1 also holds the touch PE22/PE24 pull-ups: the needless write to it was removed. */
	REG32(PE_CFG2) = (REG32(PE_CFG2) & ~(7u << 16 | 7u << 20)) | 1u << 16 | 1u << 20;
	gpio_ready = 1;
}

static void i2c_start(void)                     /* clkgen_i2c_start: SDA, SCL high; SDA low; SCL low */
{
	pin(SDA, 1);
	pin(SCL, 1);
	delay_us(HALF_US);
	pin(SDA, 0);
	delay_us(HALF_US);
	pin(SCL, 0);
	delay_us(HALF_US);
}

static void i2c_stop(void)                      /* clkgen_i2c_stop */
{
	pin(SCL, 0);
	pin(SDA, 0);
	delay_us(HALF_US);
	pin(SCL, 1);
	delay_us(HALF_US);
	pin(SDA, 1);
	delay_us(HALF_US);
}

static void i2c_byte(u32 b)                     /* clkgen_i2c_byte: MSB first, data changes while SCL low */
{
	int i, ack;

	for (i = 0; i < 8; i++) {
		pin(SCL, 0);
		pin(SDA, (b & 0x80) != 0);
		delay_us(HALF_US);
		pin(SCL, 1);
		delay_us(HALF_US);
		b <<= 1;
	}
	pin(SCL, 0);
	sda_dir(0);                                 /* release SDA for the ACK */
	delay_us(HALF_US);
	pin(SCL, 1);
	delay_us(HALF_US);
	ack = !(REG32(PE_DAT) >> SDA & 1);
	pin(SCL, 0);
	delay_us(1);                                /* the chip lets go of SDA after SCL falls: no fight when we drive it */
	pin(SDA, 1);
	sda_dir(1);
	delay_us(HALF_US);
	if (!ack)
		nacks++;
}

static void wr(u32 reg, u32 v)                  /* si5351_write_reg 0x4005f164 */
{
	i2c_start();
	i2c_byte(0xC0);
	i2c_byte(reg & 0xff);
	i2c_byte(v & 0xff);
	i2c_stop();
}

/* IEEE-754 single rounding (to nearest, ties to even — the FPSCR default) of n/d, n > 0, d > 0: → m · 2^e with
 * 2^23 <= m < 2^24. Callers keep n · 2^(−e) and m · d below 2^63 (here: n < 2^45, d <= 25e6). */
static u32 f32_div(u64 n, u64 d, int *e)
{
	u64 q, r, dd;
	int k = 0;

	while (n >= (d << 24)) {                    /* n/d >= 2^24: scale the divisor up */
		d <<= 1;
		k++;
	}
	while (n < (d << 23)) {                     /* n/d < 2^23: scale the dividend up */
		n <<= 1;
		k--;
	}
	q = n / d;
	r = n % d;
	dd = r << 1;
	if (dd > d || (dd == d && (q & 1)))
		q++;
	if (q >> 24) {
		q >>= 1;
		k++;
	}
	*e = k;
	return (u32)q;
}

static u64 f32_trunc(u32 m, int e)              /* vcvt.u32.f32 (toward zero) of m · 2^e */
{
	return e >= 0 ? (u64)m << e : (u64)(m >> -e);
}

/* Stock b (si5351_set_clk0 0x4005f320..0x4005f348): s0 = (float)rem; s1 = s0 · 1048575.0f; s2 = s1 / 25e6f; b = (u32)s2. */
static u32 stock_b(u32 rem)
{
	int e;
	u32 m;
	u64 f, p;

	if (!rem)
		return 0;
	m = f32_div(rem, 1, &e);                    /* (float)rem: rem < 2^25 may lose its last bit */
	f = f32_trunc(m, e);                        /* exact integer (e >= 0 here) */
	m = f32_div(f * MS5351_PLL_C, 1, &e);       /* product rounded to float */
	p = f32_trunc(m, e);
	m = f32_div(p, MS5351_XTAL, &e);            /* quotient rounded to float */
	return (u32)f32_trunc(m, e);
}

int ms5351_plan(u32 hz, struct ms5351_plan *p)
{
	u32 f, rem;

	memset(p, 0, sizeof *p);
	p->hz = hz;
	/* The stock code (2.5..150 MHz there) uses no R divider and no DIVBY4 in this range: R0 = 1, r4 = 0. */
	if (hz < MS5351_CLK0_MIN || hz > MS5351_CLK0_MAX)
		return -1;
	p->div = 900000000u / hz;                   /* largest even divider with VCO <= 900 MHz, as the stock code */
	if (p->div & 1)
		p->div--;
	p->vco = hz * p->div;
	if (p->vco < 600000000u || p->vco > 900000000u)
		return -1;
	p->a = p->vco / MS5351_XTAL;
	rem = p->vco % MS5351_XTAL;
	p->b = stock_b(rem);
	p->c = MS5351_PLL_C;
	/* si5351_write_pll 0x4005f55c: P1 = 128a + f - 512, P2 = 128b - c·f, P3 = c (AN619 §3.2), f = floor(128b/c).
	 * The stock code gets f from a float b/c; over 80..100 MHz in 1 kS/s steps it equals the floor (host/tests/test_ms5351.py). */
	f = (u32)(((u64)p->b << 7) / p->c);
	p->p1 = (p->a << 7) + f - 512u;
	p->p2 = (p->b << 7) - f * p->c;
	p->ms_p1 = (p->div << 7) - 512u;            /* si5351_set_ms_int 0x4005f644: P2 = 0, P3 = 1 */
	/* What the chip makes: VCO = 25 MHz · (P1 + 512 + P2/P3) / 128; CLK0 = VCO / div. 25e6 · 1000 / 128 = 195312500. */
	p->actual_mhz = (195312500ull * ((u64)(p->p1 + 512u) * p->c + p->p2) + (u64)p->c * p->div / 2) / ((u64)p->c * p->div);
	p->actual_hz = (u32)((p->actual_mhz + 500u) / 1000u);
	p->pll[0] = (u8)(p->c >> 8); p->pll[1] = (u8)p->c;
	p->pll[2] = (u8)(p->p1 >> 16 & 3); p->pll[3] = (u8)(p->p1 >> 8); p->pll[4] = (u8)p->p1;
	p->pll[5] = (u8)((p->p2 >> 16 & 0xf) | (p->c >> 12 & 0xf0)); p->pll[6] = (u8)(p->p2 >> 8); p->pll[7] = (u8)p->p2;
	p->ms0[0] = 0; p->ms0[1] = 1;
	p->ms0[2] = (u8)(p->ms_p1 >> 16 & 3); p->ms0[3] = (u8)(p->ms_p1 >> 8); p->ms0[4] = (u8)p->ms_p1;
	p->ms0[5] = p->ms0[6] = p->ms0[7] = 0;
	return 0;
}

static int write_plan(const struct ms5351_plan *p)   /* → 1 every byte ACKed */
{
	u32 i, n0 = nacks;

	for (i = 0; i < 8; i++)
		wr(26 + i, p->pll[i]);                  /* PLLA (MSNA), si5351_write_pll order */
	for (i = 0; i < 8; i++)
		wr(42 + i, p->ms0[i]);                  /* MS0, R0 = 1, si5351_set_ms_int order */
	wr(177, 0x20);                              /* reset PLLA only (bit 5), as the stock code */
	wr(16, 0x4F);                               /* CLK0: powered, MS0 integer, source PLLA, MS0 → CLK0, 8 mA */
	return nacks == n0;
}

/* W-3 escalation (SECURITY-RULES 10: ADC clock only 80..100 MHz): a write that missed an ACK may leave a mix of old and new
 * registers — CLK0 65..158 MHz (review W-3d mix.py). So at once: the same write again; again a NACK → the 95 MHz plan (the
 * launcher's, inside every design's PLL range); only if that also misses an ACK the clock is unknown (clk0_failed: streams
 * and R2 refused, GET_STATUS 59 bit 5) — a power cycle brings the launcher's 95 MHz back. */
int ms5351_set_clk0(u32 hz)
{
	struct ms5351_plan p;

	if (ms5351_plan(hz, &p))
		return -1;
	if (!gpio_ready)
		gpio_init();
	if (write_plan(&p) || write_plan(&p)) {
		clk0_mhz = p.actual_mhz;
		clk0_failed = 0;
		return 0;
	}
	if (!ms5351_plan(MS5351_CLK0_SAFE, &p) && write_plan(&p)) {
		clk0_mhz = p.actual_mhz;
		clk0_failed = 0;
		return hz == MS5351_CLK0_SAFE ? 0 : -3;
	}
	clk0_mhz = 0;                               /* neither the new nor the old one for sure: not known */
	clk0_failed = 1;
	return -2;
}

u32 ms5351_clk0(void) { return (u32)((clk0_mhz + 500u) / 1000u); }
u64 ms5351_clk0_mhz(void) { return clk0_mhz; }
u32 ms5351_nacks(void) { return nacks; }
int ms5351_clk0_failed(void) { return clk0_failed; }

/* ---- CLK1 (T-045). Stock si5351_set_clk1 0x4005f38c (dpos_named.c:50334-50415), inside 2.5 kHz..125 MHz:
 *   2500..3499 Hz: R1 = 128, VCO limit 600 MHz; 3500..15999: R1 = 128; 16000..1023999: R1 = 64 .. 2 by octave; above: R1 = 1;
 *   f = hz · R1; div = limit / f, made even; VCO = f · div, below 600 MHz → 600 MHz (2500..3499 only); PLLB = VCO / 25 MHz
 *   with b by the same float as CLK0 (stock_b); MS1 integer, R1 bits 6:4 of reg 52 (AN619 Register 52). The DIVBY4 branch
 *   (f > 150 MHz) is never reached below 125 MHz.
 * One deliberate difference: f of write_pll (0x4005f55c) is floor(128·b / c) here. The stock float trunc(float(b)/float(c)·128)
 * rounds up across an integer for some b (e.g. CLK1 631611 Hz: f one too big, P2 = 128b − f·c = −3, written as the 20-bit
 * 0xFFFFD) — the PLLB then runs ≈ 1/128 of 25 MHz high (≈ 2e-4). With floor P2 is always 0..c−1 (AN619 §3.2) and the
 * registers give the asked VCO; host/tests/test_gen_clk1.py counts those points and checks the rest byte by byte. */
int ms5351_plan_clk1(u32 hz, struct ms5351_plan1 *p)
{
	u32 lim = 900000000u, r, f, q, i;
	u64 den;

	memset(p, 0, sizeof *p);
	p->hz = hz;
	if (hz < MS5351_CLK1_MIN || hz > MS5351_CLK1_MAX)
		return -1;
	if (hz < 3500u) {
		lim = 600000000u;
		r = 7;
	} else if (hz < 16000u)
		r = 7;
	else {
		for (r = 6, i = 16000u; r && hz >= 2u * i; r--, i <<= 1)
			;                                   /* [16000·2^k, 32000·2^k) → R1 = 64 / 2^k; ≥ 1024000 → 1 */
	}
	f = hz << r;
	p->r_log2 = r;
	p->div = lim / f;
	if (p->div & 1)
		p->div--;
	if (p->div < 6 || p->div > 2048)            /* AN619 §1: integer 4, 6, 8 or 8..2048 (even in integer mode) */
		return -1;
	p->vco = f * p->div;
	if (p->vco < 600000000u)
		p->vco = 600000000u;
	if (p->vco > 900000000u)
		return -1;                              /* cannot happen (f · div <= lim); the stock code would write 900 MHz */
	p->a = p->vco / MS5351_XTAL;
	p->b = stock_b(p->vco % MS5351_XTAL);
	p->c = MS5351_PLL_C;
	q = (u32)(((u64)p->b << 7) / p->c);       /* floor, not the stock float (see above) */
	p->p1 = (p->a << 7) + q - 512u;
	p->p2 = (p->b << 7) - q * p->c;
	p->ms_p1 = (p->div << 7) - 512u;
	den = (u64)p->c * p->div << r;
	p->actual_mhz = (195312500ull * ((u64)(p->p1 + 512u) * p->c + p->p2) + den / 2) / den;
	p->actual_hz = (u32)((p->actual_mhz + 500u) / 1000u);
	p->pll[0] = (u8)(p->c >> 8); p->pll[1] = (u8)p->c;
	p->pll[2] = (u8)(p->p1 >> 16 & 3); p->pll[3] = (u8)(p->p1 >> 8); p->pll[4] = (u8)p->p1;
	p->pll[5] = (u8)((p->p2 >> 16 & 0xf) | (p->c >> 12 & 0xf0)); p->pll[6] = (u8)(p->p2 >> 8); p->pll[7] = (u8)p->p2;
	p->ms1[0] = 0; p->ms1[1] = 1;
	p->ms1[2] = (u8)(r << 4 | (p->ms_p1 >> 16 & 3)); p->ms1[3] = (u8)(p->ms_p1 >> 8); p->ms1[4] = (u8)p->ms_p1;
	p->ms1[5] = p->ms1[6] = p->ms1[7] = 0;
	return 0;
}

/* The only CLK1 write. Register numbers are constants here: 34..41, 50..57, 177, 17 — none of CLK0's (16, 26..33, 42..49)
 * and 177 gets 0x80 (PLLB_RST only; PLLA_RST = bit 5 stays 0).
 * SEC-T-045 F1: while PLLB / MS1 are half written the chip may divide by 4 without DIVBY4 (MS1 P1 = 0 between regs 52 and 53,
 * e.g. 1.74 MHz → 125 MHz gives ≈ 187.5 MHz, above Fmax 168.1 MHz of the DAC domain) or run an unlocked PLLB. So, unlike the
 * stock code, CLK1 is first switched to the crystal: reg 17 = 0x63 (CLK1_SRC = 00 "XTAL", AN619 Register 17; the rest as 0x6F),
 * a fixed 25 MHz, below every limit. Only when that frame and every PLLB / MS1 / reset frame of this pass was ACKed, reg 17 =
 * 0x6F puts MS1 back on the pin. A pass that stops anywhere (NACK, reset, watchdog) leaves CLK1 = 25 MHz or — if even the
 * first frame missed its ACK — the old, complete state (nothing else is written then). → 1 every frame ACKed. */
#define REG_MSNB   34u
#define REG_MS1    50u
#define REG_RESET 177u
#define RST_PLLB  0x80u
#define REG_CLK1   17u
#define CLK1_CTRL 0x6Fu                         /* powered, MS1 integer, PLLB, not inverted, MS1 → CLK1, 8 mA (stock) */
#define CLK1_XTAL 0x63u                         /* the same, but CLK1 = XTAL 25 MHz (CLK1_SRC 00) while MS1 / PLLB change */

static int wr_ok(u32 reg, u32 v)                /* → 1 all three bytes ACKed */
{
	u32 n0 = nacks;

	wr(reg, v);
	return nacks == n0;
}

static int write_plan1(const struct ms5351_plan1 *p)
{
	u32 i, n0;

	if (!wr_ok(REG_CLK1, CLK1_XTAL) && !wr_ok(REG_CLK1, CLK1_XTAL))
		return 0;                               /* not even the switch to XTAL: nothing else is written */
	n0 = nacks;
	for (i = 0; i < 8; i++)
		wr(REG_MSNB + i, p->pll[i]);            /* PLLB (MSNB), si5351_write_pll(0x22, …) order */
	for (i = 0; i < 8; i++)
		wr(REG_MS1 + i, p->ms1[i]);             /* MS1 + R1, si5351_set_ms_int(0x32, …) */
	wr(REG_RESET, RST_PLLB);
	if (nacks != n0)
		return 0;                               /* a frame missed: CLK1 stays on the crystal */
	return wr_ok(REG_CLK1, CLK1_CTRL);
}

int ms5351_set_clk1(u32 hz)
{
	struct ms5351_plan1 p;

	if (ms5351_plan_clk1(hz, &p))
		return -1;
	if (!gpio_ready)
		gpio_init();
	if (write_plan1(&p) || write_plan1(&p)) {
		clk1_mhz = p.actual_mhz;
		clk1_failed = 0;
		return 0;
	}
	clk1_mhz = 0;                               /* CLK1 = XTAL 25 MHz (or the old state): not what was asked */
	clk1_failed = 1;                            /* the generator form stays refused until a CLK1 write with every ACK */
	return -2;
}

int ms5351_clk1_failed(void) { return clk1_failed; }
u32 ms5351_clk1(void) { return (u32)((clk1_mhz + 500u) / 1000u); }
u64 ms5351_clk1_mhz(void) { return clk1_mhz; }
