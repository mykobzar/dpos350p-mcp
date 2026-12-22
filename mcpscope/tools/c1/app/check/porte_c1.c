/* Target of the port E rules test (L1-B tool, mcpscope/loader/check/porte/pemodel.c — unmodified): the bus of the C1 test
 * app (mcpscope/tools/c1/app/core/fpga_bus.c). The adapter includes the bus file itself, so the real byte functions (put,
 * strobe, idle) are checked, not the admission wrappers: the bus admission check is not part of the port rules and is
 * checked by its own tests (tests/test_bus_model.py). Output mode (PE1 = 1) — entry and exit per P-E3 (fpga_bus_csi, fpga_stream). */
#include "target.h"
#define FB_DELAY_US(us) chk_delay_us(us)
#define FB_DELAY_NS(ns) chk_delay_ns(ns)
#define FB_BARRIER() __asm__ volatile("" : : : "memory")
#include "fpga_bus.c"

const char *tgt_name = "C1 test app: mcpscope/tools/c1/app/core/fpga_bus.c";
const int tgt_has_init = 1;
const int tgt_has_stream = 1;

void tgt_reset(void) { fpga_bus_host_reset(); }           /* static state of the file after the app is loaded */
int tgt_init(void) { return fpga_bus_acquire(); }         /* P-E5 (called from core_start before any other access) */
void tgt_read(u16 a, u8 *d, u32 n) { rd_raw(a, d, n); }
void tgt_write(u16 a, const u8 *d, u32 n) { wr_raw(a, d, n); }
void tgt_handover(void) { fpga_bus_release(); }           /* P-E4: before the CPU reset (wdog.c sys_reset → fpga_gen_safe(1)) */
void tgt_stream(int on)
{
	fpga_bus_admit(1);
	if (on) {
		fpga_bus_csi();
		fpga_stream(1);
	} else {
		/* two ways out of output mode, in turn: as fpga_csi.c capture (fpga_bus_gpio right away with PE1 = 1 — P-E3 entirely
		 * in from_csi) and via fpga_stream(0) (PE1 = 0, then fpga_bus_gpio) */
		static int k;
		if (k++ & 1)
			fpga_stream(0);
		fpga_bus_gpio();
	}
}
