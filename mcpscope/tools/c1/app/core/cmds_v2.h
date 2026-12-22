/* Protocol-v2 commands of stage 1.3 (docs/45 §0.2–0.3, docs/53): GET_CAPS, channel and clock settings, autozero.
 * Called from proto_cmd() (esp_link.c) for every transport. E_UNKNOWN_CMD if the code is not one of these. */
#pragma once
#include "hw.h"
#include "proto.h"

#define C_GET_CAPS      0x0010          /* → JSON (docs/45 §0.2): inputs and clock part so far */
#define C_CH_SET        0x0100
#define C_CH_GET        0x0101
#define C_AUTOZERO      0x0102
#define C_AUTOZERO_STAT 0x0103
#define C_ZERO_GET      0x0104
#define C_SETTINGS_GET  0x0105          /* → JSON of the current analog/clock settings (for the record description) */
#define C_TB_SET        0x0110
#define C_TB_GET        0x0111

/* E_CONFLICT (14, docs/45 §0.1: expected settings_seq differs) is in proto.h */

int cmds_v2(u16 cmd, const u8 *p, u32 n, struct cmd_result *r);
