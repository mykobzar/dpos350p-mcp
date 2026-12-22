/* Target of the port E rules test for the power-off path (review remark C1-B M-1): the same bus of the test app
 * (mcpscope/tools/c1/app/core/fpga_bus.c, included as a whole), but each model "write" is
 * fpga_bus_power_off(family) alternately with family = 0 and 1 (the stock form with one address byte 0x03 / data 0x01, pause
 * 0.3 s, then 0xA5 to 0x0003 per the FPGA register map), and the exit from output mode is directly by power-off
 * (PE1 = 1: power_off → fpga_bus_gpio → ready).
 * Model — the independent target t_pwr.c (difference: output mode has its own counter, so that both forms
 * are gone through from output mode — with a shared counter form 0 from output mode may not occur); the pemodel.c tool is not
 * modified. Expected: violations only of kind ADDR2 and only at address 0x0003 — this is exactly the stock power-off form
 * (finding No. 141), no other violations. */
#include "target.h"
#define FB_DELAY_US(us) chk_delay_us(us)
#define FB_DELAY_NS(ns) chk_delay_ns(ns)
#define FB_BARRIER() __asm__ volatile("" : : : "memory")
#include "fpga_bus.c"

const char *tgt_name = "C1 test app, power-off path: fpga_bus_power_off (mcpscope/tools/c1/app/core/fpga_bus.c)";
const int tgt_has_init = 1;
const int tgt_has_stream = 1;
static int k, ks;                /* own counters for writes and output mode: both forms (family 0 and 1) are also gone through from output mode */

void tgt_reset(void) { fpga_bus_host_reset(); }
int tgt_init(void) { return fpga_bus_acquire(); }
void tgt_read(u16 a, u8 *d, u32 n) { rd_raw(a, d, n); }
void tgt_write(u16 a, const u8 *d, u32 n) { (void)a; (void)d; (void)n; fpga_bus_power_off(k++ & 1, 0); }
void tgt_handover(void) { fpga_bus_release(); }
void tgt_stream(int on)
{
	fpga_bus_admit(1);
	if (on) {
		fpga_bus_csi();
		fpga_stream(1);
	} else
		fpga_bus_power_off(ks++ & 1, 0);  /* power-off directly from output mode */
}
