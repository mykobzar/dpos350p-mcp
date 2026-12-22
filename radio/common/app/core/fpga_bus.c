/* FPGA register bus on port E — mcpscope test app, stage C1 (description and rules — fpga_bus.h).
 * Basis: the mcpscope loader bus (mcpscope/loader/src/pe_bus.c — P-E5, two-byte address, slow strobe, P-E2,
 * data register by read-modify-write; passed gates L3, L4) and streaming entry/exit of the earlier core
 * (pull-ups at idle, 1 and 5 us pauses; worked on the device). Differences from the earlier core:
 *  - the first access is P-E5 (fpga_bus_acquire), not "PE0…PE3 as outputs with one write";
 *  - the address is always two bytes, including for 0x00XX; the strobe is slow (≥ 1 us), except fpga_w16_fast (F1 step (3):
 *    ≥ 40 ns, only with the ADC clock of an admitted family design — checked by fpga_cmds.c c1_fast_write via 0x0040);
 *  - the read and write access rules are applied here too, as the last line (the commands check them earlier and answer with a reason).
 * Port E is written only by the functions of this file. For the PC (port E test, bus model) FB_DELAY_US and FB_BARRIER are substituted. */
#include "fpga_bus.h"

#define PE_CFG0 0x01C20890u      /* PE0…PE7, 4 bits each: 0 input, 1 output, 2 CSI function */
#define PE_CFG1 0x01C20894u      /* PE8…PE15 = D0…D7 */
#define PE_DAT  0x01C208A0u
#define PE_PUL0 0x01C208ACu      /* pull-ups PE0…PE15, 2 bits each: 01 up, 10 down */
/* PE_CFG2 0x01C20898, PE_CFG3 0x01C2089C, PE_PUL1 0x01C208B0 (PE16…PE24, touch PE22/PE24) — not written */
#define PUL_IDLE 0xA1u           /* PE0 up, PE1 none, PE2 down, PE3 down (pe_bus.h) */

#ifndef FB_DELAY_US
#define FB_DELAY_US(us) delay_us(us)
#endif
#ifndef FB_BARRIER
#if defined(__arm__)
#define FB_BARRIER() __asm__ volatile("dsb" : : : "memory")
#else
#define FB_BARRIER() __asm__ volatile("" : : : "memory")
#endif
#endif

static int bus_ok;               /* P-E5 done, PE1 — output 0 */
static int csi_mode = -1;        /* −1 unknown (before P-E5), 0 registers, 1 CSI function */
static int d_out;                /* D — CPU outputs (only between put and idle) */
static int fast;                 /* 1 — fpga_w16_fast in progress: short strobes (F1) */
static int admitted;             /* the family design is identified (fpga_cmds.c) */
static u32 refusals;
static const char *refusal = "";
int fpga_kind;
u8 fpga_sig[8];
u8 fpga_why;

void fpga_bus_host_reset(void)
{
	bus_ok = 0;
	csi_mode = -1;
	d_out = 0;
	fast = 0;
	admitted = 0;
	refusals = 0;
	refusal = "";
	fpga_kind = 0;
	fpga_why = 0;
	for (int i = 0; i < 8; i++)
		fpga_sig[i] = 0;
}

static void wr(u32 reg, u32 v)
{
	REG32(reg) = v;
	FB_BARRIER();
}

static void bit(u32 p, int v)    /* one line PE0…PE3 in the data register; other bits — as read (PE22, PE24 the same) */
{
	u32 d = REG32(PE_DAT);

	wr(PE_DAT, v ? d | 1u << p : d & ~(1u << p));
}

/* ---- P-E5: order without reordering ---- */
int fpga_bus_acquire(void)
{
	bus_ok = 0;
	/* 1 (a): D — inputs, with the first write */
	wr(PE_CFG1, 0);
	d_out = 0;
	/* 1 (b): idle pull-ups; the direction of PE0, PE2, PE3 does not change yet */
	wr(PE_PUL0, (REG32(PE_PUL0) & ~0xffu) | PUL_IDLE);
	/* 1 (c): PE2 and PE3 — inputs; pause at least 5 us */
	wr(PE_CFG0, REG32(PE_CFG0) & ~0x0000ff00u);
	FB_DELAY_US(5);
	/* 1 (d): PE0 — input */
	wr(PE_CFG0, REG32(PE_CFG0) & ~0x0000000fu);
	/* 2: PE1 = 0 into the data register, then PE1 — output */
	wr(PE_DAT, REG32(PE_DAT) & ~0x2u);
	wr(PE_CFG0, (REG32(PE_CFG0) & ~0x000000f0u) | 0x00000010u);
	/* 3: pause at least 5 us. Reading PE1 back — as in the loader (pe_bus.c): per the datasheet an output returns what was written and
	 * proves nothing, but the port E test L1-B requires a stop on "PE1 reads 1" (scenario pe1_stuck) */
	FB_DELAY_US(5);
	if (REG32(PE_DAT) & 0x2u) {
		csi_mode = -1;
		return -1;                       /* lines — inputs with idle pull-ups, PE1 — output 0; there will be no exchanges */
	}
	/* 4: idle levels PE0 = 1, PE2 = PE3 = 0, then PE0, PE2, PE3 — outputs, then the pull-ups removed; D — inputs */
	wr(PE_DAT, (REG32(PE_DAT) & ~0xdu) | 0x1u);
	wr(PE_CFG0, (REG32(PE_CFG0) & ~0x0000ff0fu) | 0x00001101u);
	wr(PE_PUL0, REG32(PE_PUL0) & ~0xffu);
	FB_DELAY_US(1);
	csi_mode = 0;
	bus_ok = 1;
	return 0;                            /* 5: the first exchange starts with two address bytes (all exchanges of this file do) */
}

int fpga_bus_ok(void) { return bus_ok; }

/* ---- bytes ---- */
/* Fast strobe (F1 step (3)): low and high level at least 2 SCLK cycles with the ADC clock running
 * — 40.0 ns at 800 MS/s, less at 850…1000. Timing by the 24 MHz counter (time_ticks): wait until the count moves
 * k = ⌈ns · 24 / 1000⌉ + 1 from the value read — at least k − 1 full counter cycles have passed (41.7 ns each), that is at least
 * ns at any CPU frequency (bounded below, not above: up to 2 extra counter cycles). Only for fpga_w16_fast —
 * the caller (fpga_cmds.c) checks the ADC clock via 0x0040 before every series. For the PC (port E test, model) it is substituted. */
#ifndef FB_DELAY_NS
static void fb_delay_ns(u32 ns)
{
	u64 k = ((u64)ns * 24u + 999u) / 1000u + 1u, t0 = time_ticks();

	while (time_ticks() - t0 < k)
		;
}
#define FB_DELAY_NS(ns) fb_delay_ns(ns)
#endif
#define FAST_NS 40u

static void strobe(void)         /* low and high level at least 1 us; after the edge — 1 us before a read */
{
	if (fast) {                  /* write only (put): a read is never fast */
		FB_DELAY_NS(FAST_NS);
		bit(0, 0);
		FB_DELAY_NS(FAST_NS);
		bit(0, 1);
		FB_DELAY_NS(FAST_NS);
		return;
	}
	FB_DELAY_US(1);
	bit(0, 0);
	FB_DELAY_US(1);
	bit(0, 1);
	FB_DELAY_US(1);
}

static void put(int command, u32 b)      /* command: 1 — address byte (PE3 = 1, always with PE2 = 1), 0 — data byte */
{
	if (!d_out) {
		bit(2, 1);                       /* P-E2: first PE2 = 1 — the design releases D */
		FB_DELAY_US(1);                  /* pause at least 1 us */
		wr(PE_CFG1, 0x11111111u);        /* then D — outputs */
		d_out = 1;
	}
	bit(3, command);
	wr(PE_DAT, (REG32(PE_DAT) & 0xffff00ffu) | (b & 0xffu) << 8);
	strobe();
}

static void idle(void)                   /* idle = read: D — inputs, then PE3 = 0, then PE2 = 0 */
{
	wr(PE_CFG1, 0);
	d_out = 0;
	bit(3, 0);
	bit(2, 0);
}

static void addr2(u32 a)                 /* two address bytes, high first */
{
	put(1, (a >> 8) & 0xffu);
	put(1, a & 0xffu);
}

/* ---- streaming (P-E3) ---- */
static void from_csi(void)
{
	/* PE0, PE2, PE3 — inputs with idle pull-ups (D — inputs too), pause ≥ 1 us, PE1 = 0 (PE1 — output), pause ≥ 5 us,
	 * then idle levels and PE0, PE2, PE3 — outputs (as the earlier core) */
	wr(PE_PUL0, (REG32(PE_PUL0) & ~0xffu) | PUL_IDLE);
	wr(PE_CFG0, REG32(PE_CFG0) & ~0x0000ff0fu);
	wr(PE_CFG1, 0);
	d_out = 0;
	FB_DELAY_US(1);
	bit(1, 0);
	FB_DELAY_US(5);
	wr(PE_DAT, (REG32(PE_DAT) & ~0xdu) | 0x1u);
	wr(PE_CFG0, (REG32(PE_CFG0) & ~0x0000ff0fu) | 0x00001101u);
	wr(PE_PUL0, REG32(PE_PUL0) & ~0xffu);
	FB_DELAY_US(1);
	csi_mode = 0;
}

void fpga_bus_gpio(void)
{
	if (!bus_ok || csi_mode < 0) {
		fpga_bus_acquire();              /* state unknown — only P-E5 */
		return;
	}
	if (csi_mode == 1)
		from_csi();
	else if (d_out)
		idle();
}

void fpga_bus_release(void)              /* P-E4: idle */
{
	if (!bus_ok)
		return;
	if (csi_mode == 1)
		from_csi();
	else if (d_out)
		idle();
}

void fpga_bus_csi(void)
{
	if (!admitted) {                     /* streaming is enabled only for a family design (the bus stays in register mode) */
		refusals++;
		refusal = "CSI: no family design admitted";
		return;
	}
	if (!bus_ok || csi_mode != 0)
		fpga_bus_gpio();
	if (!bus_ok || csi_mode != 0)
		return;
	/* the last address is 0x0001 (identification port, read only): a stray strobe while the functions change is harmless (earlier core park) */
	addr2(FPGA_ID_REG);
	idle();
	/* P-E3: idle pull-ups, PE0, PE2, PE3 and D — receive function (inputs); PE1 stays output 0 until fpga_stream(1) */
	wr(PE_PUL0, (REG32(PE_PUL0) & ~0xffu) | PUL_IDLE);
	wr(PE_CFG1, 0x22222222u);
	wr(PE_CFG0, (REG32(PE_CFG0) & ~0x0000ff0fu) | 0x00002202u);
	csi_mode = 1;
}

void fpga_stream(int on)
{
	if (!bus_ok || csi_mode != 1)
		return;
	if (on) {
		if (!admitted) {
			refusals++;
			refusal = "PE1 = 1: no family design admitted";
			return;
		}
		FB_DELAY_US(1);                  /* P-E3: inputs, pause at least 1 us, then PE1 = 1 */
		bit(1, 1);
	} else if (REG32(PE_DAT) & 0x2u) {
		bit(1, 0);                       /* lines — inputs with pull-ups (receive function); to outputs — only via from_csi */
		FB_DELAY_US(5);
	}
}

int fpga_bus_is_csi(void) { return csi_mode == 1; }

/* ---- access rules ---- */
int fpga_is_port(u32 a)
{
	return a == 0x0001u || a == 0x0024u || a == 0x006Cu || a == 0x0103u || a == 0x0104u;
}

/* Addresses an exchange touches: a port — only itself; otherwise a…a+n−1 without a port and without the 0xFFFF → 0x0000 wrap. */
static int span_ok(u32 a, u32 n)
{
	u32 i;

	if (!n || a > 0xffffu)
		return 0;
	if (fpga_is_port(a))
		return 1;
	if (n > 0x10000u - a)
		return 0;
	for (i = 1; i < n; i++)
		if (fpga_is_port(a + i))
			return 0;
	return 1;
}

static int span_hits_power(u32 a, u32 n)
{
	u32 e = fpga_is_port(a) ? a : a + n - 1;

	return (a <= 0x0003u && e >= 0x0003u) || (a <= 0x006Cu && e >= 0x006Cu) || (a <= 0x0BFFu && e >= 0x0B00u);
}

static int refuse(const char *why)
{
	refusals++;
	refusal = why;
	return 0;
}

int fpga_bus_read_ok(u32 a, u32 n)
{
	if (!span_ok(a, n))
		return refuse("read: range crosses a port or 0xFFFF");
	if (!admitted && !((a == 0x0001u && n <= 8) || (a == 0x0002u && n == 1)))
		return refuse("read: not a family design - only 0x0001 (<= 8) and 0x0002 (1)");
	return 1;
}

int fpga_bus_write_ok(u32 a, u32 n)
{
	if (!admitted)
		return refuse("write: not a family design");
	if (!span_ok(a, n))
		return refuse("write: range crosses a port or 0xFFFF");
	if (span_hits_power(a, n))
		return refuse("write: 0x0003, 0x006C, 0x0B00..0x0BFF - power procedure only");
	return 1;
}

void fpga_bus_admit(int on) { admitted = on != 0; }
int fpga_bus_admitted(void) { return admitted; }
u32 fpga_bus_refusals(void) { return refusals; }
const char *fpga_bus_refusal_text(void) { return refusal; }

/* ---- exchange without access rules (identification, power) and with them ---- */
static int ready(void)                   /* registers available: the bus is usable, not streaming (not with PE1 = 1) */
{
	if (!bus_ok || csi_mode != 0)
		fpga_bus_gpio();
	return bus_ok && csi_mode == 0;
}

static int rd_raw(u32 a, u8 *d, u32 n)
{
	u32 i;

	if (!ready()) {
		for (i = 0; i < n; i++)
			d[i] = 0;
		return -1;
	}
	addr2(a);
	idle();
	for (i = 0; i < n; i++) {
		strobe();
		d[i] = (u8)(REG32(PE_DAT) >> 8);
	}
	return 0;
}

static int wr_raw(u32 a, const u8 *d, u32 n)
{
	u32 i;

	if (!ready())
		return -1;
	addr2(a);
	for (i = 0; i < n; i++)
		put(0, d[i]);
	idle();
	return 0;
}

u8 fpga_seen_bit7;

int fpga_r16(u16 a, u8 *d, u32 n)
{
	u32 i;

	if (!fpga_bus_read_ok(a, n)) {
		for (i = 0; i < n; i++)
			d[i] = 0;
		return -1;
	}
	i = (u32)rd_raw(a, d, n);
	if (!i && a <= 0x0040 && (u32)a + n > 0x0040 && !fpga_is_port(a) && (d[0x0040 - a] & 0x80))
		fpga_seen_bit7 = 1;                 /* P-8 B3: bit 7 of 0x0040 is cleared by a read; DESIGN_GET reports that the app saw it */
	return (int)i;
}

int fpga_w16(u16 a, const u8 *d, u32 n)
{
	if (!fpga_bus_write_ok(a, n))
		return -1;
	return wr_raw(a, d, n);
}

/* Fast write (F1 step (3)): the same access rules and line order (P-E1, P-E2) as fpga_w16, short strobes. The address is two
 * bytes. The condition "the ADC clock is running" is checked by the caller via 0x0040 (fpga_cmds.c c1_fast_write). */
int fpga_w16_fast(u16 a, const u8 *d, u32 n)
{
	int r;

	if (!fpga_bus_write_ok(a, n))
		return -1;
	if (!ready())                        /* P-E5 / leaving streaming — the usual way, before short strobes */
		return -1;
	fast = 1;
	r = wr_raw(a, d, n);
	fast = 0;
	return r;
}

void fpga_w16_1(u16 a, u8 v) { fpga_w16(a, &v, 1); }
void fpga_regw(u8 reg, const u8 *d, u32 n) { fpga_w16(reg, d, n); }
void fpga_regw1(u8 reg, u8 v) { fpga_w16(reg, &v, 1); }
void fpga_regw_slow(u8 reg, const u8 *d, u32 n) { fpga_w16(reg, d, n); }
void fpga_regr(u8 reg, u8 *d, u32 n) { fpga_r16(reg, d, n); }

/* ---- identification: loader rules (mcpscope/loader/src/fpga_id.c:52-130) ---- */
static const u8 fid_maps[] = { 0x10 };   /* versions of the common map (register map: "now one — 0x10") */

static int is_ours_id(const u8 id[8])    /* A5 A5 5A 5A in a cycle (register 0x0001) */
{
	for (u32 i = 0; i < 8; i++)
		if (id[i] != (i & 2 ? 0x5Au : 0xA5u))
			return 0;
	return 1;
}

static int is_stock_id(const u8 id[8])   /* the stock design's answer (fpga_id.c:42-50) */
{
	static const u8 stock[8] = { 0xA5, 0xA5, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A };

	for (u32 i = 0; i < 8; i++)
		if (id[i] != stock[i])
			return 0;
	return 1;
}

int fpga_id_read(u8 id[FPGA_ID_LEN])
{
	u32 t, i, x = 0;

	for (i = 0; i < 8; i++)
		fpga_sig[i] = 0;
	fpga_kind = 0;
	if (rd_raw(FPGA_ID_REG, id, FPGA_ID_LEN)) {
		fpga_why = FWHY_BUS;
		goto not_family;
	}
	if (is_stock_id(id)) {
		fpga_why = FWHY_LETTERS;
		fpga_bus_admit(0);
		return FID_STOCK;                /* 0x006C is not sent to the stock design (fpga_id.c:71-75) */
	}
	if (!is_ours_id(id)) {
		fpga_why = FWHY_ID;
		goto not_family;
	}
	for (t = 0; t < 3; t++) {            /* the checksum did not match — the signature again from the address byte, up to three times */
		if (rd_raw(0x006Cu, fpga_sig, 8)) {
			fpga_why = FWHY_BUS;
			goto other;
		}
		for (i = 0, x = 0; i < 8; i++)
			x ^= fpga_sig[i];
		if (!x)
			break;
	}
	if (x) {
		fpga_why = FWHY_SUM;
		goto other;
	}
	if (fpga_sig[0] != 'S' || fpga_sig[1] != '9') {
		fpga_why = FWHY_LETTERS;
		goto other;
	}
	for (i = 0; i < sizeof fid_maps; i++)
		if (fpga_sig[2] == fid_maps[i])
			break;
	if (i == sizeof fid_maps) {
		fpga_why = FWHY_MAP;
		goto other;
	}
	fpga_why = FWHY_OK;
	fpga_kind = FPGA_KIND_FAMILY;
	return FID_FAMILY;
other:
	fpga_bus_admit(0);
	return FID_OTHER;
not_family:
	fpga_bus_admit(0);
	return FID_NONE;
}

/* ---- power-off: the stock form — address byte 0x03 as one byte and data 0x01 (as fpga_write_cmd(3) +
 * fpga_write_data(1) of the stock firmware, the "exception" of the access rules); 0xA5 → 0x0003 — with two address bytes, a separate exchange.
 * Family design — 0xA5 first, otherwise the stock form first; 0.3 s between them ("exception for the loader":
 * order and pause are described for the loader; the app keeps the same — a finding of C1-B). There is no return: the device goes dark. */
static void stock_form_off(void)
{
	put(1, 0x03);
	put(0, 0x01);
	idle();
}

void fpga_bus_power_off(int family, void (*between)(void))
{
	static const u8 a5 = 0xA5;

	if (!ready())
		return;
	if (family)
		wr_raw(0x0003u, &a5, 1);
	else
		stock_form_off();
	FB_DELAY_US(300000);
	if (between)
		between();                       /* the device did not go dark from the first form within 0.3 s (power.c: say so on the screen) */
	if (!ready())
		return;
	if (family)
		stock_form_off();
	else
		wr_raw(0x0003u, &a5, 1);
}

/* F1 step (5): "value 0x01 in 0x0003 does not power the device off" (register 0x0003, Pwr-5). 0x01 → 0x0003 with two address bytes,
 * a separate exchange, only to a family design identified right before the write (fpga_cmds.c c1_power_probe01 — on a touch of
 * the screen, not from the PC: safety rule 12). For the stock design this value is power-off: the same check here once more, as the last line. */
int fpga_bus_power_probe01(void)
{
	static const u8 one = 0x01;
	u8 id[FPGA_ID_LEN];

	if (!ready() || fpga_id_read(id) != FID_FAMILY)
		return -1;
	return wr_raw(0x0003u, &one, 1);
}
