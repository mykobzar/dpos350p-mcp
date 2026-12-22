/* GET_CAPS 0x0010 (docs/45 §0.2): one JSON description of what this core can do, assembled from parts. The PC builds its MCP
 * tools from it (host/dpos2/mcp2, README «GET_CAPS»). Built in: core/protocol, FPGA (armed USERCODE), calibration state,
 * battery, transports, stream P3 (sources/codecs of stream.c), inputs and clock (analog_caps), the stage 1.3 commands of
 * cmds_v2.c. Modules add their own: a top-level part, a mode (P1/P2/P4) or a command descriptor.
 * Command descriptor (JSON object members, without braces and without "cmd"): "params":[field…],"reply":[field…],"doc":"…".
 * Field: name, type u8|u16|u32|u64|i8|i16|i32|f32, and any of: min, max, values [...], enum [...] (names → index),
 * index_of [...] (value → its index on the wire), add (wire = value + add), default, const (always this, not a parameter),
 * mask_of [names] (bit i set when names[i] is given), optional (left out when not given; with group: the whole group is sent
 * when any of its fields is given), unit, doc. Fields named _… are padding. */
#pragma once
#include "hw.h"

typedef int (*caps_fn)(char *buf, u32 size);    /* writes one JSON value, returns its length (< size) */

#define CAPS_PARTS_MAX 16
#define CAPS_CMDS_MAX  48

int caps_part(const char *key, caps_fn fn);     /* top level "key": value; the same key again replaces it. → 0 / -1 full */
int caps_mode(const char *mode, caps_fn fn);    /* "modes": {"P1": value, …} (P3 is built in) */
int caps_command(const char *name, u16 cmd, const char *members);   /* "commands": {"NAME": {"cmd": n, members}} */
u32 caps_build(char *buf, u32 size);            /* the whole JSON → its length; 0 if it did not fit */
