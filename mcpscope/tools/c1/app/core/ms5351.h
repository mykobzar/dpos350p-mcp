/* MS5351M clock synthesizer (Si5351 register map) on a bit-banged I2C: SCL = PE20, SDA = PE21, address 0x60 (write byte 0xC0).
 * Source: stock firmware si5351_set_clk0 0x4005f1f0, si5351_write_pll 0x4005f55c, si5351_set_ms_int 0x4005f644,
 * clkgen_i2c_* 0x4005f014..0x4005f0bc (dpos_named.c:50146-50480); docs/13 §"DAC clocking", docs/26, docs/31 §7.
 * CLK0 (ADC clock): PLLA regs 26..33, MS0 regs 42..49, PLLA reset (177 bit 5), CLK0 control reg 16 — ms5351_set_clk0 only.
 * CLK1 (generator DAC, T-045, decision (5)): PLLB regs 34..41, MS1 regs 50..57, PLLB reset (177 = 0x80: bit 7 only),
 * CLK1 control reg 17 — ms5351_set_clk1 only, values as the stock si5351_set_clk1 0x4005f38c (plus reg 17 on the crystal
 * during the write, SEC-T-045 F1). The two never share a register
 * except 177, where each writes only its own self-clearing reset bit (AN619 rev 0.8, Register 177: bit 7 PLLB_RST, bit 5
 * PLLA_RST, the rest reserved "leave as default"). Registers common to all outputs (3 output enable, 15 PLL source,
 * 183 crystal load, 187 fanout, 149.. spread spectrum of PLLA) are written by neither.
 * Range 80..100 MHz (2026-11-14 and 2026-11-20, docs/48, SECURITY-RULES 10: 1000 MS/s is the top; above it
 * the data are not trustworthy). FPGA PLL: scope8/scope9 rPLL ×5, ODIV 2 → at 100 MHz in, CLKOUT 500 MHz and VCO 1000 MHz,
 * inside GW1N-9 C6/I5 limits (DS100-3.3.3E Table 3-21: FOUTMAX 600, FVCOMAX 1200). Enforced in ms5351_plan. */
#pragma once
#include "hw.h"

#define MS5351_CLK0_MIN  80000000u      /* 800 MS/s */
#define MS5351_CLK0_MAX 100000000u      /* 1000 MS/s (2026-11-20); the FPGA rPLL stays well inside its datasheet */
#define MS5351_XTAL      25000000u      /* SCTF 25.000 (docs/31 §7) */
#define MS5351_PLL_C      0xFFFFFu      /* PLLA denominator, as the stock code */

/* Divider plan for CLK0 = hz, computed as the stock si5351_set_clk0 does (its single-precision float for b is emulated
 * in integers: the same register bytes). Pure, no hardware access (host/tests/test_ms5351.py). */
struct ms5351_plan {
	u32 hz;                             /* asked */
	u32 div;                            /* MS0 integer divider (even) */
	u32 vco;                            /* nominal VCO = hz · div */
	u32 a, b, c;                        /* PLLA = a + b/c */
	u32 p1, p2;                         /* PLLA P1, P2 (P3 = c) */
	u32 ms_p1;                          /* MS0 P1 = 128·div − 512 (P2 = 0, P3 = 1) */
	u64 actual_mhz;                     /* CLK0 the chip makes from these registers, millihertz (25 MHz crystal assumed exact) */
	u32 actual_hz;                      /* the same, rounded to Hz */
	u8 pll[8];                          /* bytes for regs 26..33 */
	u8 ms0[8];                          /* bytes for regs 42..49 */
};

/* → 0 ok, -1 out of MS5351_CLK0_MIN..MAX (or the stock divider rule fails). */
int ms5351_plan(u32 hz, struct ms5351_plan *p);

#define MS5351_CLK0_SAFE  95000000u      /* the launcher's / stock clock: fallback after a write without ACK */

/* Set CLK0 to hz (ms5351_plan, then the stock write order). A write that misses an ACK is repeated at once; a second miss →
 * the MS5351_CLK0_SAFE plan (W-3 escalation, SECURITY-RULES 10: a half-written chip gives 65..158 MHz).
 * → 0 ok (every byte of hz ACKed), -1 out of range (nothing written), -3 hz not set but 95 MHz is (ACKed; ms5351_clk0()
 * says it), -2 not even 95 MHz ACKed: the clock is NOT known (ms5351_clk0() = 0, ms5351_clk0_failed() = 1) until a write
 * with every ACK. */
int ms5351_set_clk0(u32 hz);
/* Actual CLK0 last set here with every byte ACKed, Hz. 0 = not known to the core: never set by it (the launcher's 95 MHz is
 * only assumed — the launcher or a core started before may have left another clock) or the last write missed an ACK. */
u32 ms5351_clk0(void);
u64 ms5351_clk0_mhz(void);              /* the same in millihertz (0 = not known) */
u32 ms5351_nacks(void);                 /* bytes without ACK since start (diagnostics) */
int ms5351_clk0_failed(void);           /* 1: the last write missed an ACK — chip state unknown (TB_SET again) */

/* ---- CLK1: the generator DAC clock (scope8 pin 3 → DAC, docs/53a §7). Range: 2.5 kHz (stock si5351_set_clk1 lower clamp,
 * R1 = 128) .. 125 MHz (stock generator's DAC rate limit 0x42e428e0 = 125000000, docs/13 §1; the 14-bit DAC is 125 MS/s,
 * docs/33; scope8 0xC2DA r3 timing: clk_dac constrained 8 ns, Fmax 168.1 MHz — ROG fpga-work/c2da/r3 s.tr). Outside:
 * refused, nothing written (the stock code clamps instead). */
#define MS5351_CLK1_MIN      2500u
#define MS5351_CLK1_MAX 125000000u

struct ms5351_plan1 {
	u32 hz;                             /* asked */
	u32 r_log2;                         /* R1 = 2^r_log2 (0..7), R1_DIV bits 6:4 of reg 52 */
	u32 div;                            /* MS1 integer divider (even, 6..2048) */
	u32 vco;                            /* PLLB written: max(hz · R1 · div, 600 MHz) as the stock code */
	u32 a, b, c;                        /* PLLB = a + b/c */
	u32 p1, p2;                         /* PLLB P1, P2 (P3 = c) */
	u32 ms_p1;                          /* MS1 P1 = 128·div − 512 */
	u64 actual_mhz;                     /* CLK1 the chip makes from these registers, millihertz */
	u32 actual_hz;
	u8 pll[8];                          /* bytes for regs 34..41 */
	u8 ms1[8];                          /* bytes for regs 50..57 */
};

/* Plan for CLK1 = hz exactly as the stock si5351_set_clk1 0x4005f38c (dpos_named.c:50334; its floats emulated in integers).
 * → 0 ok, -1 outside MS5351_CLK1_MIN..MAX (or a divider outside AN619's valid range). Pure, no hardware access. */
int ms5351_plan_clk1(u32 hz, struct ms5351_plan1 *p);

/* Write CLK1 = hz: reg 17 = 0x63 (CLK1 from the crystal, 25 MHz), regs 34..41, 50..57, 177 = 0x80 (PLLB reset only), then
 * reg 17 = 0x6F (MS1 → CLK1) only if every frame before was ACKed (SEC-T-045 F1: a half-written MS1 / PLLB never reaches the
 * pin). Never touches a CLK0 register. A missed ACK → the same write again; again → CLK1 not known (ms5351_clk1() = 0) and
 * ms5351_clk1_failed() = 1 until a write with every ACK. The caller turns the generator output off first (fpga_cmds.c
 * C_GEN_CLK1). → 0 ok, -1 out of range (nothing written), -2 not ACKed (CLK1 on the crystal or unchanged; CLK0 untouched). */
int ms5351_set_clk1(u32 hz);
u32 ms5351_clk1(void);                  /* actual CLK1 last set here with every byte ACKed, Hz; 0 = not known (launcher's) */
u64 ms5351_clk1_mhz(void);
int ms5351_clk1_failed(void);           /* 1: the last CLK1 write missed an ACK — generator form refused until GEN_CLK1 succeeds */
