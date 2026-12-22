/* Second protocol parser of the loader - for the Wi-Fi channel (mcpscope loader, stage L4, task L4-A, new file).
 * Per the disk spec: "each channel has its own parser (that is how the protocol is built, fw/core/proto.h:41-43)"; per the loader spec: both channels
 * at the same time. There is no parsing code of its own here: the same proto.c (unedited) is included a second time, all its file-level names
 * are renamed with the prefix wl_. Owned by the second instance: receive buffer lin, remembered reply last (repeat (cmd, seq) - on
 * its own channel), counters pstats (GET_LINK_STATS), CRC table. Shared - the reply buffer tx: PROTO_TX_ADDR is set by the including
 * file (device - loader.c 0x43400000; PC - host/proto2_host.c), the tx macro is one and the same in both instances. Therefore the channel
 * takes a request only when the other channel's reply has already gone (ldr_wifi.c wl_take, usblink.c take_requests) - as in r7j
 * (patch/plugin/esplink.c el_service: «a USB response is going out: not now»).
 * The platform provides wl_proto_out (ldr_wifi.c: the reply goes to the ESP module in kind-3 frames) and wl_proto_cmd (ldr_wifi.c: Wi-Fi channel
 * admission, then the shared dispatcher). Included after the first #include "proto.c" (the hooks PROTO_SEEN_HOOK / PROTO_REJECT_HOOK
 * of the including file apply here too: "link present" - over any channel). */
#ifndef PROTO_TX_ADDR
#error "ldr_wproto.c: the two parsers share one response buffer — PROTO_TX_ADDR must be defined"
#endif
#define crc32_table      wl_crc32_table
#define crc32_init       wl_crc32_init
#define proto_crc32      wl_proto_crc32
#define crc16            wl_crc16
#define pstats           wl_pstats
#define proto_payload_buf wl_proto_payload_buf
#define put16            wl_put16
#define put32            wl_put32
#define get16            wl_get16
#define get32            wl_get32
#define last             wl_last
#define send_frame       wl_send_frame
#define send_error       wl_send_error
#define do_request       wl_do_request
#define lin              wl_lin
#define lin_n            wl_lin_n
#define idle_ticks       wl_idle_ticks
#define fed_since_tick   wl_fed_since_tick
#define ver_line         wl_ver_line
#define err_line         wl_err_line
#define drop             wl_drop
#define ascii_probe      wl_ascii_probe
#define parse_one        wl_parse_one
#define proto_init       wl_proto_init
#define proto_room       wl_proto_room
#define proto_feed       wl_proto_feed
#define proto_tick       wl_proto_tick
#define proto_out        wl_proto_out
#define proto_cmd        wl_proto_cmd
extern struct proto_stats wl_pstats;
void wl_proto_out(const uint8_t *frame, uint32_t len);
int wl_proto_cmd(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r);
void wl_proto_init(void);
uint32_t wl_proto_room(void);
int wl_proto_feed(const uint8_t *data, uint32_t n);
void wl_proto_tick(void);
uint32_t wl_proto_crc32(const uint8_t *p, uint32_t n);
uint8_t *wl_proto_payload_buf(void);
/* Return 1 L4-S, M-5 (L4 review): a request rejected by the Wi-Fi parser (CRC, length, repeat from the cache) - the Wi-Fi channel hook
 * WL_PROTO_REJECT_HOOK of the including file (loader.c: wl_reject_hook, ldr_wifi.c - Wi-Fi copies), not the USB hook (es_reject_hook
 * would wipe the USB buffers). No WL_PROTO_REJECT_HOOK - no hook. */
#pragma push_macro("PROTO_REJECT_HOOK")
#undef PROTO_REJECT_HOOK
#ifdef WL_PROTO_REJECT_HOOK
#define PROTO_REJECT_HOOK(cmd) WL_PROTO_REJECT_HOOK(cmd)
#endif
#include "proto.c"
#pragma pop_macro("PROTO_REJECT_HOOK")
#undef crc32_table
#undef crc32_init
#undef proto_crc32
#undef crc16
#undef pstats
#undef proto_payload_buf
#undef put16
#undef put32
#undef get16
#undef get32
#undef last
#undef send_frame
#undef send_error
#undef do_request
#undef lin
#undef lin_n
#undef idle_ticks
#undef fed_since_tick
#undef ver_line
#undef err_line
#undef drop
#undef ascii_probe
#undef parse_one
#undef proto_init
#undef proto_room
#undef proto_feed
#undef proto_tick
#undef proto_out
#undef proto_cmd
