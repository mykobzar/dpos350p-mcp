/* Target: the new loader (L1-A, branch mcpscope/L1-a, folder mcpscope/loader/). Attachment point — l1a_map.h: the name of the
 * file with the port E functions and the names of its functions. L1-A files are not changed; run_targets.py copies them into
 * a temporary folder. */
#include "../target.h"
#include "l1a_map.h"
#include L1A_SOURCE

const char *tgt_name = "new loader L1-A: " L1A_SOURCE;
const int tgt_has_init = 1;
const int tgt_has_stream = L1A_HAS_STREAM;
void tgt_reset(void) { L1A_RESET(); }
int tgt_init(void) { return L1A_INIT(); }
void tgt_read(u16 a, u8 *d, u32 n) { L1A_READ(a, d, n); }
void tgt_write(u16 a, const u8 *d, u32 n) { L1A_WRITE(a, d, n); }
void tgt_handover(void) { L1A_HANDOVER(); }
void tgt_stream(int on) { L1A_STREAM(on); }
