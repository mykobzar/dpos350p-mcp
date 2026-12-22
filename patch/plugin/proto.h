/* DPOS-PC v1 protocol core (dpos350p/docs/21_protocol.md §2–4), shared by the plugin (ARM) and the PC tests (x86).
 * No device access here: the platform provides proto_out() (queue a finished frame) and proto_cmd() (device commands). */
#pragma once
#include <stdint.h>

#define PROTO_MAJOR 1
#define PROTO_MINOR 0
#ifndef MAX_REQ
#define MAX_REQ  1024u                  /* a plugin may raise it; the PC reads it from GET_INFO */
#endif
#ifndef MAX_RESP
#define MAX_RESP 65536u                 /* a plugin may raise it (and place the buffer with PROTO_TX_ADDR) */
#endif

enum { OK = 0, E_BAD_CRC = 1, E_BAD_LEN = 2, E_UNKNOWN_CMD = 3, E_BAD_ARG = 4, E_UNSUPPORTED = 5, E_BUSY = 7,
       E_STATE = 8, E_VERSION = 11, E_OVERFLOW = 12, E_RANGE = 13, E_INTERNAL = 255 };
enum { C_PING = 0x0001, C_GET_INFO = 0x0002, C_GET_STATUS = 0x0003, C_GET_LINK_STATS = 0x0004, C_MEM_READ = 0x0F10 };
#define F_RESPONSE 1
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

/* provided by proto.c */
void proto_init(void);
uint32_t proto_room(void);                               /* free space for proto_feed */
int proto_feed(const uint8_t *data, uint32_t n);         /* add ≤ proto_room() bytes, handle ≤ 1 request; 1 = response queued */
void proto_tick(void);                                   /* once per frame: drops a half-received frame after silence */
uint32_t proto_crc32(const uint8_t *p, uint32_t n);
uint8_t *proto_payload_buf(void);                        /* where proto_cmd writes its answer (MAX_RESP bytes) */
