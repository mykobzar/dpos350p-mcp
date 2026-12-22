/* Model of "the loader hands the bus over to the stock firmware" (review L1-A, N-1) — for a test on the PC.
 *
 * The real loader src/pe_bus.c and src/fpga_id.c are executed; port E registers are a model array; after each write
 * to a register (PE_BARRIER) the model computes the levels of PE0…PE3, who drives D (the CPU — per PE_CFG1, the FPGA design — when PE1 = PE2 =
 * PE3 = 0, per the FPGA bus spec) and catches the PE0 strobe edge when PE1 = 0: the write takes D if the CPU drives them, otherwise — a "floating"
 * byte (an error). Stock firmware — its bus functions, rewritten from dpos_named.c: fpga_bus_dir_in/out (:31947-31964),
 * fpga_read_byte (:31997-32009), fpga_write_data (:32019-32034), fpga_write_cmd (:32039-32054), gpio_set/clr —
 * read-modify-write of the data register. The stock firmware's D direction variable (0x42e68d18) — ho_var.
 * PE_HANDOVER is built in two variants: as on the device (L4.1: own write of the direction byte 0x42e68d18 = 0, loader.c; before 2.3.2 —
 * a call to fpga_bus_dir_in) and empty (as in the first L1-A build) — the second variant must show an error. This is not a test of the rules P-E1…P-E5 (task L1-B): only the bus handover. */
#include <stdint.h>
#include <string.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;

static u32 regs[0x400];                              /* 0x01C20800…0x01C20BFF */
#define REG32(a) (regs[((a) - 0x01C20800u) / 4])
static void ho_step(void);
#define PE_BARRIER() ho_step()
#define PE_DELAY_US(us) ((void)(us))
static u8 ho_var;                                    /* 0x42e68d18 of the stock firmware */
static void stock_dir_in(void);
#ifdef HO_NO_HANDOVER
#define PE_HANDOVER() do { } while (0)
#else
#define PE_HANDOVER() (ho_var = 0)                   /* L4.1: like loader.c — own write of byte 0x42e68d18 (D already inputs) */
#endif
#include "pe_bus.c"
#include "fpga_id.c"

#define DAT REG32(PE_DAT)
#define CFG0 REG32(PE_CFG0)
#define CFG1 REG32(PE_CFG1)
#define PUL0 REG32(PE_PUL0)

static int lvl[4], prev0;
static u32 n_float, n_conflict, n_writes;
static int last_kind, last_val;                      /* last write accepted by the FPGA design: 1 address / 0 data, byte (−1 — floating) */
static u32 fpga_seq;

static int pin_level(int p)
{
	u32 cfg = (CFG0 >> (4 * p)) & 0xf, pul = (PUL0 >> (2 * p)) & 3;

	if (cfg == 1)
		return (DAT >> p) & 1;
	if (pul == 1)
		return 1;
	if (pul == 2)
		return 0;
	return lvl[p];                                   /* released without pull: holds the previous level (capacitance) */
}

static void ho_step(void)
{
	int i, cpu_d = CFG1 == 0x11111111u, fpga_d;

	for (i = 0; i < 4; i++)
		lvl[i] = pin_level(i);
	fpga_d = !lvl[1] && !lvl[2] && !lvl[3];
	if (cpu_d && fpga_d)
		n_conflict++;
	if (!prev0 && lvl[0] && !lvl[1]) {               /* strobe edge */
		if (lvl[2]) {
			n_writes++;
			last_kind = lvl[3];
			last_val = cpu_d ? (int)((DAT >> 8) & 0xff) : -1;
			if (!cpu_d)
				n_float++;
		} else
			fpga_seq++;
	}
	prev0 = lvl[0];
	if (fpga_d && !cpu_d) {                          /* the FPGA design drives D: the CPU reads its byte (A5 A5 5A 5A in a loop) */
		static const u8 id[4] = { 0xA5, 0xA5, 0x5A, 0x5A };
		DAT = (DAT & ~0xff00u) | (u32)id[fpga_seq & 3] << 8;
	}
}

/* ---- stock firmware (dpos_named.c) ---- */
static void gpio_set(int p) { DAT |= 1u << p; ho_step(); }
static void gpio_clr(int p) { DAT &= ~(1u << p); ho_step(); }
static void stock_dir_in(void) { ho_var = 0; CFG1 = 0; ho_step(); }
static void stock_dir_out(void) { ho_var = 1; CFG1 = 0x11111111u; ho_step(); }
static void stock_write(int cmd, u32 b)
{
	if (!ho_var)
		stock_dir_out();
	gpio_set(2);
	if (cmd)
		gpio_set(3);
	else
		gpio_clr(3);
	DAT = (DAT & 0xffff00ffu) | (b & 0xff) << 8;
	ho_step();
	gpio_clr(0);
	gpio_set(0);
}
static u32 stock_read(void)
{
	if (ho_var)
		stock_dir_in();
	gpio_clr(2);
	gpio_clr(3);
	gpio_clr(0);
	gpio_set(0);
	return (DAT >> 8) & 0xff;
}
static void stock_init(void)                         /* fpga_bus_init_gpio: PE0…PE3 outputs, PE0 = 1, PE1 = 0, D inputs */
{
	memset(regs, 0, sizeof regs);
	CFG0 = 0x77771111u;                              /* PE4…PE7 — foreign nibbles, must be preserved */
	CFG1 = 0;
	REG32(0x01C20898u) = 0x00700000u;                /* PE_CFG2: PE21 = 7 (unknown value) — not touched */
	REG32(0x01C2089Cu) = 0x7u;
	REG32(0x01C208B0u) = 0x1234u;                    /* PE_PUL1 */
	DAT = 0x00400001u;                               /* PE22 = 1, PE0 = 1 */
	ho_var = 0;
	memset(lvl, 0, sizeof lvl);
	prev0 = 1;
	ho_step();
}

/* initial: 0 — after power-on; 1 — after a stock firmware write; 2 — after its read.
 * session: 0 identification, 1 charge flag S9, 2 power-off 0xA5.
 * → out[0] floating stock firmware writes after the session; out[2] agreement of
 *   ho_var with PE_CFG1 after the session (1 — yes); out[3] a write after the session accepted as (address 0x05, data 0x42) (1 — yes);
 *   out[4] foreign bits (PE4…PE7 in CFG0, CFG2, CFG3, PUL1, PE16…31 in DAT) unchanged (1 — yes);
 *   out[1] — output contentions only during the loader session; out[5] — contentions in the stock firmware code after the session
 *   (its fpga_write_* enable D before PE2 = 1 — finding F-5, not related to the loader). */
int ho_run(int initial, int session, u32 *out)
{
	struct fid f;
	u32 cfg2, cfg3, pul1, cfg0hi, dathi, fl;

	stock_init();
	n_float = n_conflict = n_writes = 0;
	if (initial == 1) {
		stock_write(1, 0x40);
		stock_write(0, 0x01);
	} else if (initial == 2) {
		stock_write(1, 0x0A);
		(void)stock_read();
	}
	cfg2 = REG32(0x01C20898u); cfg3 = REG32(0x01C2089Cu); pul1 = REG32(0x01C208B0u);
	cfg0hi = CFG0 & 0xffff0000u; dathi = DAT & 0xffff0000u;
	n_conflict = 0;
	if (session == 0)
		fid_identify(&f);
	else if (session == 1)
		(void)fid_charge_flag();
	else if (session == 2)
		(void)fid_power_off_s9();
	out[2] = ho_var == (CFG1 == 0x11111111u);
	out[1] = n_conflict;
	n_conflict = 0;
	fl = n_float;
	stock_write(1, 0x05);
	out[3] = last_kind == 1 && last_val == 0x05;
	stock_write(0, 0x42);
	out[3] = out[3] && last_kind == 0 && last_val == 0x42;
	(void)stock_read();
	out[0] = n_float - fl;
	out[5] = n_conflict;
	out[4] = cfg2 == REG32(0x01C20898u) && cfg3 == REG32(0x01C2089Cu) && pul1 == REG32(0x01C208B0u) &&
	         cfg0hi == (CFG0 & 0xffff0000u) && dathi == (DAT & 0xffff0000u);
	return 0;
}
