/* mcpscope loader, stage L4 (task L4-A): PC communication channel over Wi-Fi via the ESP module - interface.
 * Per the loader spec (Wi-Fi channel) and the ESP module spec (link, frames); frames of kinds 2, 3 of ESP module 0.15.0 -
 * mcpscope/esp/main/spilink.c:454-503 (the layout below follows the ESP module code, ✅).
 * Including file: device - loader.c after ldr_esp_dev.c (es_*, es_port_*, es_env_*); PC - host/wifi_host.c after
 * host/esp_port.c. Logic - ldr_wifi.c (one for the device and the PC); environment wl_env_* - ldr_wifi_dev.c (device) and
 * host/wifi_host.c (PC); the second protocol parser wl_proto_* - ldr_wproto.c (the same proto.c).
 *
 * Frame of kind 2 (request, 8 data bytes): u32 taken - how many bytes from the PC the CPU has already taken (acknowledgement), u32 want - how many
 * bytes the CPU will read as the reply (<= 4096). Reply "DSR1" (spilink.c:465-471): word 0 magic, 1 frame seq, 2 conn (TCP
 * client number, 0 - no client), 3 base (from which byte of the PC stream the data is), 4 have (how many data bytes, <= want - 32),
 * 5 room in the ESP module ring for bytes to the PC (credit; 0 - no client), 6 number of the last accepted kind-3 frame, from byte 28 -
 * data, followed by CRC-32 of bytes 4 ... 28 + have - 1.
 * Frame of kind 3 (data to the PC): number - its own count of data frames (the ESP module drops a repeat of the same number, spilink.c:492-503),
 * data <= 8140 bytes (per the ESP module spec), no reply and no MISO window; accepted - when the number arrives in word 6 of the "DSR1" reply. */
#pragma once

#define WL_T_REQ          2u
#define WL_T_DATA         3u
#define WL_REPLY_MAGIC    0x31525344u          /* "DSR1" */
#define WL_REPLY          4096u                /* reply read when bytes from the PC are flowing (SL_REPLY of the ESP module) */
#define WL_PEEK           256u                 /* reply read when idle (>= 256 - frame rules) */
#define WL_FRAME          8192u                /* kind-3 frame on the bus (ESP module slave buffer SL_BUF) */
#define WL_DATA_MAX       (WL_FRAME - 52u)     /* 8140 data bytes in a kind-3 frame (per the ESP module spec; r7j esplink.c EL_FRAME - 52) */
#define WL_IDLE_MS        250u                 /* no client: poll "is there a client" (per the L4-A polling calculation) */
#define WL_SLOW_MS        10000u               /* after WL_FAILS unanswered in a row (as for the ESP channel) */
#define WL_FAILS          8u
#define WL_BUDGET_MS      50u                  /* exchanges per menu tick no longer than this (the on-screen question measures holding in ticks) */
#define WL_LINGER_MS      8u                   /* after bytes from the PC keep asking: the next request arrives within milliseconds (r7j) */
#define WL_DATA_WAIT_US   1200u                /* after a kind-3 frame: the ESP module stores it in ~0.9 ms (r7j EL_FRAME_WAIT_US) */
#define WL_STALL_MS       5000u                /* the reply to the PC does not advance for 5 s - drop it (client not reading), channel free */
#define WL_DETAIL_DENY    32u                  /* detail of the "not accepted over Wi-Fi" refusal (L4-A author's choice, an addition to the refusal codes) */

/* ---- the channel provides ---- */
static void ldr_wifi_service(u32 now, int hold);   /* menu tick; hold - an action needing the NOR is waiting: do not take new ones */
static int wl_tx_busy(void);                   /* 1 - the reply to the PC over Wi-Fi is not yet accepted by the ESP module (shared reply buffer busy) */
void wl_proto_out(const uint8_t *frame, uint32_t len);                               /* for ldr_wproto.c */
int wl_proto_cmd(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r);  /* for ldr_wproto.c */

/* ---- second parser (ldr_wproto.c) ---- */
void wl_proto_init(void);
uint32_t wl_proto_room(void);
int wl_proto_feed(const uint8_t *data, uint32_t n);
void wl_proto_tick(void);

/* ---- environment (device - ldr_wifi_dev.c; PC - host/wifi_host.c) ---- */
static int wl_env_dispatch(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r);   /* shared dispatcher */
static int wl_env_usb_busy(void);              /* the USB reply is still being sent (shared reply buffer busy) */
static void wl_env_area(u32 *lo, u32 *hi);     /* MEM_READ over Wi-Fi: the only named area [lo, hi) */
