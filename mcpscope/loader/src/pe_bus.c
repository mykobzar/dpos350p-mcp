/* FPGA register bus on port E (description and rules - pe_bus.h).
 * Basis - the bus of loader r7j (patch/plugin/loader_c4.c:105-160, commit 6270317) and of the core (fw/core/fpga_bus.c:19-140);
 * differences per the specification:
 *  - P-E5: the first access in every session - by steps (a)-(d), 2, 3, 4, PE1 - as an output explicitly and first;
 *  - the address is always two bytes (S1 A2.4; per the loader spec);
 *  - slow strobe: low and high level at least 1 us (S1 A2.3); read - no earlier than 1 us after the strobe (A2.1);
 *  - P-E2: first PE2 = 1, pause >= 1 us, then D - outputs; back - D inputs, then PE3 = 0, PE2 = 0;
 *  - the data register is written only by read-modify-write: bits 22 and 24 (touch) are written back unchanged (per the pin spec).
 * Port E is written only by the functions of this file. */
#include "pe_bus.h"

#ifndef PE_BARRIER
#if defined(__arm__)
#define PE_BARRIER() __asm__ volatile("dsb" : : : "memory")
#else
#define PE_BARRIER() __asm__ volatile("" : : : "memory")
#endif
#endif

#ifndef PE_DELAY_US
#define PE_DELAY_US(us) pe_delay_us(us)
/* Common timer counter (24 MHz), like el_cnt / el_delay of loader r7j (patch/plugin/esplink.c:31-46): pause no shorter than us. */
static inline u32 pe_cnt(void)
{
	u32 lo, hi;

	__asm__ volatile("mrrc p15, 0, %0, %1, c14" : "=r"(lo), "=r"(hi));
	(void)hi;
	return lo;
}

static void pe_delay_us(u32 us)
{
	u32 t = pe_cnt();

	while (pe_cnt() - t < us * 24u + 1u)
		;
}
#endif

#ifndef PE_HANDOVER
#define PE_HANDOVER() do { } while (0)
#endif

static void pe_wr(u32 reg, u32 v)
{
	REG32(reg) = v;
	PE_BARRIER();
}

static void pe_bit(u32 p, int v)              /* one line PE0...PE3 in the data register; other bits - as read */
{
	u32 d = REG32(PE_DAT);

	pe_wr(PE_DAT, v ? d | 1u << p : d & ~(1u << p));
}

static int pe_d_out;                          /* D - CPU outputs (only between pe_put and pe_idle) */

int pe_acquire(void)
{
	/* 1 (a): D - inputs, as the first write */
	pe_wr(PE_CFG1, 0);
	pe_d_out = 0;
	/* 1 (b): idle pulls: PE0 up, PE2 and PE3 down; the direction of PE0, PE2, PE3 does not change */
	pe_wr(PE_PUL0, (REG32(PE_PUL0) & ~0xffu) | PE_PUL_IDLE);
	/* 1 (c): PE2 and PE3 - inputs; pause at least 5 us */
	pe_wr(PE_CFG0, REG32(PE_CFG0) & ~0x0000ff00u);
	PE_DELAY_US(5);
	/* 1 (d): PE0 - input */
	pe_wr(PE_CFG0, REG32(PE_CFG0) & ~0x0000000fu);
	/* 2: PE1 = 0 in the data register, then PE1 - output */
	pe_wr(PE_DAT, REG32(PE_DAT) & ~0x2u);
	pe_wr(PE_CFG0, (REG32(PE_CFG0) & ~0x000000f0u) | 0x00000010u);
	/* 3: pause at least 5 us; PE1 reads back as 0 */
	PE_DELAY_US(5);
	if (REG32(PE_DAT) & 0x2u)
		return -1;                            /* the lines stay inputs with idle pulls, PE1 - output 0 */
	/* 4: idle levels PE0 = 1, PE2 = PE3 = 0, then PE0, PE2, PE3 - outputs, then pulls removed; D - inputs */
	pe_wr(PE_DAT, (REG32(PE_DAT) & ~0xdu) | 0x1u);
	pe_wr(PE_CFG0, (REG32(PE_CFG0) & ~0x0000ff0fu) | 0x00001101u);
	pe_wr(PE_PUL0, REG32(PE_PUL0) & ~0xffu);
	PE_DELAY_US(1);
	return 0;
}

static void pe_strobe(void)                   /* low and high level at least 1 us; after the edge - 1 us */
{
	PE_DELAY_US(1);
	pe_bit(0, 0);
	PE_DELAY_US(1);
	pe_bit(0, 1);
	PE_DELAY_US(1);
}

/* Write byte: command = 1 - address byte (PE3 = 1, always together with PE2 = 1), 0 - data byte. */
static void pe_put(int command, u32 b)
{
	if (!pe_d_out) {
		pe_bit(2, 1);                         /* P-E2: first PE2 = 1 — the FPGA design releases D */
		PE_DELAY_US(1);                       /* pause of at least 1 us */
		pe_wr(PE_CFG1, 0x11111111u);          /* then D — outputs */
		pe_d_out = 1;
	}
	pe_bit(3, command);
	pe_wr(PE_DAT, (REG32(PE_DAT) & 0xffff00ffu) | (b & 0xffu) << 8);
	pe_strobe();
}

static void pe_idle(void)                     /* idle = read: D - inputs, then PE3 = 0, then PE2 = 0 */
{
	pe_wr(PE_CFG1, 0);
	pe_d_out = 0;
	pe_bit(3, 0);
	pe_bit(2, 0);
}

static void pe_addr(u32 addr)                 /* the address is always two bytes, high byte first (S1 A2.2, A2.4) */
{
	pe_put(1, (addr >> 8) & 0xffu);
	pe_put(1, addr & 0xffu);
}

void pe_regr(u32 addr, u8 *d, u32 n)
{
	u32 i;

	pe_addr(addr);
	pe_idle();
	for (i = 0; i < n; i++) {
		pe_strobe();                          /* after the edge - 1 us before reading the port (S1 A2.1) */
		d[i] = (u8)(REG32(PE_DAT) >> 8);
	}
}

void pe_regw(u32 addr, const u8 *d, u32 n)
{
	u32 i;

	pe_addr(addr);
	for (i = 0; i < n; i++)
		pe_put(0, d[i]);
	pe_idle();
}

void pe_release(void)
{
	if (pe_d_out)
		pe_idle();                            /* P-E4: handover only in idle; we arrive here already idle */
}

int pe_session_regr(u32 addr, u8 *d, u32 n)
{
	u32 i;

	if (pe_acquire()) {
		for (i = 0; i < n; i++)
			d[i] = 0;
		PE_HANDOVER();
		return -1;
	}
	pe_regr(addr, d, n);
	pe_release();
	PE_HANDOVER();
	return 0;
}

int pe_session_regw(u32 addr, const u8 *d, u32 n)
{
	if (pe_acquire()) {
		PE_HANDOVER();
		return -1;
	}
	pe_regw(addr, d, n);
	pe_release();
	PE_HANDOVER();
	return 0;
}

/* L4.1 (fix S-1): a write to an FPGA design identified as stock - in its form: one address byte
 * (command), then data, like fpga_write_cmd / fpga_write_data of the stock firmware (dpos_named.c:32021-32054); lines - per P-E
 * (pe_acquire, pe_put: first PE2 = 1, pause, then D; idle). An exception from "address - two bytes" (per the loader spec; S1 A5,
 * "Exception for the loader"); called only by fpga_id.c fid_power_off_stock. */
int pe_session_regw_stock(u32 cmd, const u8 *d, u32 n)
{
	u32 i;

	if (pe_acquire()) {
		PE_HANDOVER();
		return -1;
	}
	pe_put(1, cmd & 0xffu);
	for (i = 0; i < n; i++)
		pe_put(0, d[i]);
	pe_idle();
	pe_release();
	PE_HANDOVER();
	return 0;
}
