/* Known FPGA designs of this core: ONE LINE PER DESIGN (T-064). Everything that depends on "which design" takes it from here:
 * FPGA_ARM (the list of USERCODEs it accepts, in both spellings), the signature check, register 0x57 (phase start of the ADC
 * lane clocks), GET_CAPS fpga.known / fpga.running, the app descriptor of an app built for one design (fw/apps/bare/main.c,
 * APP_FPGA_DESIGN). The PC keeps the same list with the file of each design (host/dpos2/fpga_designs.py; a test compares them).
 *
 * X(usercode16, family, sig_ver, flags)
 *   usercode16  the 16-bit USERCODE (signature 0x6C bytes 3..4, /fpga/0000XXXX.bin, /cal/<SID>_0000XXXX.cal);
 *   family      8 = scope8 register map (docs/46 §5), 9 = scope9 (docs/52);
 *   sig_ver     signature 0x6C byte 2 that FPGA_ARM requires; 0 = not checked (designs before T-064 keep their old behaviour);
 *   flags       FD_SIG: the design always answers its signature — FPGA_ARM without one (ID pattern only) is refused;
 *               FD_PHASE57: reg 0x57 (read only) = bit 7 "common start of the lane clocks done", bits 3:0 starts since load,
 *               read at FPGA_ARM and in FPGA_STATUS / GET_CAPS (patch/fpga/scope/scope8.v, cycle/reports/T-061.md).
 * Registers of a design that this table does not name are never touched because of it: adding a line only admits the design.
 * Not in the table → FPGA_ARM E_BAD_ARG; the stock design (0x84D0) is never admitted. */
#pragma once

#define FD_SIG     1u
#define FD_PHASE57 2u

#define FPGA_DESIGNS(X)                                                                                                     \
	X(0xC2D6, 8, 0, 0)                      /* scope8_gowin.bin, first own design (no signature) */                      \
	X(0xC2D7, 8, 0, 0)                                                                                                  \
	X(0xC2D8, 8, 0, 0)                                                                                                  \
	X(0xC2D9, 8, 0, 0)                                                                                                  \
	X(0xC2DA, 8, 0, 0)                      /* r3, on the device since r7 (scope8_c2da.bin) */                           \
	X(0xC2DB, 8, 4, FD_SIG | FD_PHASE57)    /* T-061: common start of FCLK, lane 6 on the grid, reg 0x57 */              \
	X(0xC300, 9, 0, 0)                      /* scope9 base (docs/52) */                                                  \
	X(0xC310, 9, 0, 0)                      /* scope9 F */                                                               \
	X(0xC320, 9, 0, 0)                      /* scope9 S */

struct fpga_design {
	unsigned short uc;                      /* 16-bit USERCODE */
	unsigned char family;                   /* 8 / 9 */
	unsigned char sig_ver;                  /* 0 = not checked */
	unsigned flags;                         /* FD_* */
};

/* → the entry of a 16-bit USERCODE, or 0 (unknown). */
static inline const struct fpga_design *fpga_design_find(unsigned uc16)
{
#define FD_ROW(u, f, v, fl) { (u), (f), (v), (fl) },
	static const struct fpga_design t[] = { FPGA_DESIGNS(FD_ROW) };
#undef FD_ROW
	for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++)
		if (t[i].uc == uc16)
			return &t[i];
	return 0;
}

/* compile-time membership (for the app descriptor): 1 if uc16 is a line of the table */
#define FD_IS(u, f, v, fl) || (APP_FPGA_DESIGN_CHECK == (u))
