/* Target: the current core fw/core/fpga_bus.c (read only; a copy is built in a temporary folder). Calibration of the test
 * per the pin spec: "in the scenario 'state unknown, PE1 released' it must show a P-E5 violation" — the core makes PE0…PE3
 * outputs with one write (fpga_bus.c:83) and relies on PE1 already being an output. */
#include "../target.h"
static void delay_us(u32 us) { chk_delay_us(us); }
#include "fpga_bus.c"

const char *tgt_name = "fw/core/fpga_bus.c (current core)";
const int tgt_has_init = 1;
const int tgt_has_stream = 1;
void tgt_reset(void) { csi_mode = -1; dir_out = -1; fpga_kind = 9; }
int tgt_init(void) { fpga_bus_gpio(); return 0; }   /* "state unknown": csi_mode = -1 */
void tgt_read(u16 a, u8 *d, u32 n) { fpga_kind = 9; fpga_r16(a, d, n); }
void tgt_write(u16 a, const u8 *d, u32 n)
{
	fpga_kind = 9;
	if (a < 0x100)
		fpga_regw_slow((u8)a, d, n);                /* slow path: 0x00, a, data with 1 us strobes */
	else
		fpga_w16(a, d, n);
}
void tgt_handover(void) {}
void tgt_stream(int on)
{
	if (on) {
		fpga_bus_csi();
		fpga_stream(1);
	} else {
		fpga_stream(0);
		fpga_bus_gpio();
	}
}
