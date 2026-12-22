/* Target of the port E rules test for the fast write (F1 step (3), task F1-B): the same bus of the test app
 * (mcpscope/tools/c1/app/core/fpga_bus.c, included as a whole), but each model "write" is fpga_w16_fast (short strobes
 * ≥ 40 ns, FB_DELAY_NS → chk_delay_ns: the model counts exactly what was requested, i.e. the lower bound). Reads are slow, as
 * in the app. The pemodel.c tool is not modified. Expected: violations only of kind STROBE (strobe shorter than 1 µs — the rule
 * of the slow exchange; the fast write with the ADC clock allows 2 SCLK cycles), no other violations
 * (CONTENTION, PE1, PE2, PE3*, PE4, PE5, ADDR2, A11, WR_NO_D, PE22_24, OTHER_*). Analysis — porte_run.fast_ok(). */
#include "target.h"
#define FB_DELAY_US(us) chk_delay_us(us)
#define FB_DELAY_NS(ns) chk_delay_ns(ns)
#define FB_BARRIER() __asm__ volatile("" : : : "memory")
#include "fpga_bus.c"

const char *tgt_name = "test app, fast write: fpga_w16_fast (mcpscope/tools/c1/app/core/fpga_bus.c)";
const int tgt_has_init = 1;
const int tgt_has_stream = 1;

void tgt_reset(void) { fpga_bus_host_reset(); }
int tgt_init(void) { return fpga_bus_acquire(); }
void tgt_read(u16 a, u8 *d, u32 n) { rd_raw(a, d, n); }
void tgt_write(u16 a, const u8 *d, u32 n)
{
	/* the tool's scenarios write 0x006C (button disable); the app's fast write only allows 0x0020…0x0025, so the same
	 * bytes go by fast write to 0x0020 — the port E rules do not depend on the address (the address is also bytes on D) */
	(void)a;
	fpga_bus_admit(1);                   /* the bus admission check is not part of the port rules */
	if (fpga_w16_fast(0x0020, d, n > 4 ? 4 : n))
		wr_raw(0x0020, d, n > 4 ? 4 : n);
}
void tgt_handover(void) { fpga_bus_release(); }
void tgt_stream(int on)
{
	fpga_bus_admit(1);
	if (on) {
		fpga_bus_csi();
		fpga_stream(1);
	} else {
		static int k;
		if (k++ & 1)
			fpga_stream(0);
		fpga_bus_gpio();
	}
}
