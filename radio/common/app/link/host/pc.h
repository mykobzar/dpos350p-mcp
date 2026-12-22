/* R4-zh, PC checks: the PC side of the DPOS-PC frame (as host/dposlib/proto.py of the base) on top of the fake ESP. */
#pragma once
#include <stdint.h>
#include <stddef.h>

struct pc_frame { uint8_t ver, flags; uint16_t cmd, seq, status; uint32_t len; uint8_t *pl; int crc_ok; };

size_t pc_encode(uint8_t *out, uint8_t ver, uint16_t cmd, uint16_t seq, const void *pl, uint32_t n);
/* Send a request and spin link_poll (virtual clock +1 ms per pass) until the reply with this cmd/seq arrives.
 * 0 — arrived (f filled in, pl — internal buffer until the next call), −1 — not within max_ms. */
int pc_request(uint16_t cmd, uint16_t seq, const void *pl, uint32_t n, struct pc_frame *f, uint32_t max_ms);
int pc_wait(uint16_t cmd, uint16_t seq, struct pc_frame *f, uint32_t max_ms);
void pc_reset(void);
extern uint32_t pc_budget_us;                 /* link_poll budget in pc_request (default 3000) */
extern uint32_t pc_poll_max_us;               /* longest time of one link_poll (virtual) */
