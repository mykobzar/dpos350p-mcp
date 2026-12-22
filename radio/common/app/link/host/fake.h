/* R4-zh, PC checks: fake ESP module (SPI slave side) and core for link.c + proto.c (copies of the core).
 * ESP model — per the frame description in core/spi_esp.h and the reply parsing in esp_link.c/link.c:
 *   reply to a request: "DSR1", seq, conn, base (how many PC bytes are already acknowledged), have, credit, number of the last
 *   accepted data frame, data[have], CRC-32 of bytes 4…28+have;
 *   data frame of type 3 with a number ≠ the last accepted → the bytes go to the PC, the number is remembered; the same number — a repeat, dropped. */
#pragma once
#include <stddef.h>
#include <stdint.h>

/* ESP: PC → device */
void fe_connect(uint32_t id);                 /* id ≠ 0 — new client (like the ESP: connection number), 0 — disconnected */
void fe_pc_send(const void *b, size_t n);     /* bytes from the PC into the module window */
size_t fe_pc_recv(void *b, size_t cap);       /* bytes the module handed to the PC */
/* faults */
extern int fe_fail_every;                     /* every N-th request — no reply (0 — none) */
extern int fe_drop_frame_every;               /* every N-th data frame the module "did not take" (0 — none) */
extern uint32_t fe_credit;                    /* how many frame bytes the module is ready to take (default 8172) */
extern uint32_t fe_requests, fe_frames, fe_frames_dropped, fe_dups, fe_open_calls;
extern int fe_refuse_open;

/* core */
extern int fh_realtime;                       /* 0 — virtual time (delay_us advances the clock), 1 — real */
void fh_advance_us(uint32_t us);
extern uint16_t fh_fb[600][1022];             /* frame buffer: stride 2044 = 1022 × 2, as on the device */
#define FH_FB_ADDR 0x41f00000u                /* "device address" of the frame (as the stock front buffer) */
extern uint32_t fh_batt_mv, fh_batt_level, fh_guard_state;
