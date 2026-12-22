/* P-10 Z1: descriptions of the parameters and replies of the app's commands for the commands section of GET_CAPS (format
 * host/dpos2/mcp2/caps.py, like CH_SET in chan.c): TB_SET/TB_GET (layout c1_cmds.c, fpga_cmds.c c1_tb_set/c1_tb_get), SERIES_*
 * (Ch-036 §2–§6, Ch-037 §6a), TRIG_SET/TRIG_GET (trig_fast.c, Ch-037 §2–§3). The strings are constant — there is no buffer for a description. */
#pragma once
#include "hw.h"

const char *c1_cmd_desc(u16 cmd);       /* ","doc":…,"params":[…],"reply":[…]" or 0 */
