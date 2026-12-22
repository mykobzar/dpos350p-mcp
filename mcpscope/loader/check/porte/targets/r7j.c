/* Target: the launcher8 r7j loader, its own port E code — patch/plugin/loader_c4.c, the block
 * "---- FPGA register bus on port E" … up to "---- ESP over SPI0" (run_targets.py cuts it out into a temporary folder, the file
 * is not changed). r7j has no first access: port E was set up before it by the stock firmware (port E rules, loader.c:1-4). */
#include "../target.h"
static void el_delay(u32 us) { chk_delay_us(us); }
#include "r7j_porte.c"

const char *tgt_name = "launcher8 r7j (patch/plugin/loader_c4.c, own port E code)";
const int tgt_has_init = 0;
const int tgt_has_stream = 0;
void tgt_reset(void) {}
int tgt_init(void) { return 0; }
void tgt_read(u16 a, u8 *d, u32 n) { c4_regr(a & 0xFF, d, n); }      /* r7j: one address byte */
void tgt_write(u16 a, const u8 *d, u32 n) { for (u32 i = 0; i < n; i++) c4_regw1((a + i) & 0xFF, d[i]); }
void tgt_handover(void) {}
void tgt_stream(int on) { (void)on; }
