/* Copied from patch/plugin/proto.h (2026-11-08, A3) for the bare core. */
/* DPOS-PC v1 protocol core (dpos350p/docs/21_protocol.md §2–4), shared by the plugin (ARM) and the PC tests (x86).
 * No device access here: the platform provides proto_out() (queue a finished frame) and proto_cmd() (device commands). */
#pragma once
#include <stdint.h>

#define PROTO_MAJOR 2                   /* 2026-11-08: protocol v2 (docs/45 §0.1); a v1 request gets E_VERSION, detail 2 */
#define PROTO_MINOR 4                   /* P-8 B3: 2 — DESIGN_* 0x0040…0x0042 and channels 0x0100…0x0105; P-9 B1a: 3 — SERIES_*; P-10 Z1: 4 — TRIG_SET/TRIG_GET FAST */
#ifndef MAX_REQ
#define MAX_REQ  1024u                  /* a plugin may raise it; the PC reads it from GET_INFO */
#endif
#ifndef MAX_RESP
#define MAX_RESP 65536u                 /* a plugin may raise it (and place the buffer with PROTO_TX_ADDR) */
#endif

enum { OK = 0, E_BAD_CRC = 1, E_BAD_LEN = 2, E_UNKNOWN_CMD = 3, E_BAD_ARG = 4, E_UNSUPPORTED = 5, E_BUSY = 7,
       E_STATE = 8, E_VERSION = 11, E_OVERFLOW = 12, E_RANGE = 13, E_CONFLICT = 14 /* docs/45 §0.1 */,
       E_INTERNAL = 255 };
enum { C_PING = 0x0001, C_GET_INFO = 0x0002, C_GET_STATUS = 0x0003, C_GET_LINK_STATS = 0x0004, C_MEM_READ = 0x0F10 };
#define F_RESPONSE 1
#define F_EVENT    2                     /* event frame (docs/45 §0.5): seq 0, cmd = event code, no request */
#define F_CACHED   4

struct proto_stats {                    /* order = GET_LINK_STATS payload (host proto.LINK_STATS) */
	uint32_t rx_bytes, rx_overflow, bad_hdr, bad_crc, frames_ok, dup_hits, tx_bytes, tx_timeouts, resync_drops, usb_reinit;
};
extern struct proto_stats pstats;

/* Result of a device command: fill out[0..*out_len), return a status; on error set *detail and *text. */
struct cmd_result {
	uint8_t *out;
	uint32_t out_len;
	uint16_t detail;
	const char *text;
};

/* provided by the platform */
void proto_out(const uint8_t *frame, uint32_t len);       /* queue one complete response frame */
int proto_cmd(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r);   /* E_UNKNOWN_CMD if not known */

/* Per-transport state (2026-11-08: ESP and USB may both carry control at once, docs/50): parser, response buffer, last answer.
 * A transport calls proto_select(its ctx) before proto_feed()/proto_tick(); the response goes to ctx->out. Everything runs in
 * one thread. proto_init() sets up the default context (output = the platform's proto_out). */
#define PROTO_LIN_SIZE (16 + MAX_REQ + 4 + 64)
struct proto_ctx {
	void (*out)(const uint8_t *frame, uint32_t len);
	uint8_t tx[16 + MAX_RESP + 4];
	uint8_t lin[PROTO_LIN_SIZE];
	uint32_t lin_n, idle_ticks, fed_since_tick;
	struct { uint16_t cmd, seq, status; uint32_t len; uint8_t valid; uint8_t pl[256]; } last;
};
void proto_ctx_init(struct proto_ctx *c, void (*out)(const uint8_t *frame, uint32_t len));
void proto_select(struct proto_ctx *c);                  /* 0 = the default context */
extern struct proto_ctx *proto_cur;

/* provided by proto.c */
void proto_init(void);
uint32_t proto_room(void);                               /* free space for proto_feed */
int proto_feed(const uint8_t *data, uint32_t n);         /* add ≤ proto_room() bytes, handle ≤ 1 request; 1 = response queued */
void proto_tick(void);                                   /* once per frame: drops a half-received frame after silence */
uint32_t proto_crc32(const uint8_t *p, uint32_t n);
uint8_t *proto_payload_buf(void);                        /* where proto_cmd writes its answer (MAX_RESP bytes) */
uint32_t proto_event_frame(uint8_t *buf, uint16_t code, const uint8_t *p, uint32_t n);   /* → frame length (16 + n + 4) */
