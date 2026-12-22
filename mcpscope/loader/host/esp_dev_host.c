/* L2-S rework 1: the "device only" part of the channel (src/ldr_esp_dev.c) on the PC — check of the wipes of the ESP_NET_SET request copies
 * (in_buf, the free part of the ring, the stock firmware receive buffer g_usb_rx_buf; review N-2, N-5) and of MEM_READ refusals
 * (es_memread_ok). SPI0 registers and the time counter are stubs (their functions are not called here); the g_usb_rx_buf address is
 * an array of this file (FW_USB_RX_BUF redefined); interrupt disabling is empty. There is no loader logic here. */
#include <stdint.h>
#include <string.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;

uint8_t h_usb_rx_buf[2216];
#define FW_USB_RX_BUF ((uintptr_t)h_usb_rx_buf)
#define FW_USB_RX_BUF_LEN 512u
#define ES_IRQ_SAVE(c) ((c) = 0)
#define ES_IRQ_RESTORE(c) ((void)(c))
#define C_ESP_NET_SET 0x0531
#define ES_FBUF_BYTES 4128u
#include "ring.h"

static u32 el_seq;
static u32 ae_frame_buf[(4064 + 64) / 4];
static uint8_t in_buf[512];
static struct ring rx;
static uint8_t lin[4096 + 64];
static u32 es_reply[64];
static u32 ldr_mode, ldr_other_busy;
static struct { u32 on; } al_pend;
static u32 al_std_request;
static void el_bus_on(void) {}
static void el_bus_off(void) {}
static u32 h_pulses, h_xfers, h_xfer_fail, h_xch;
static u32 h_cnt;
static void el_cs_pulse(void) { h_pulses++; }
static int el_xfer(const u32 *t, u32 *r, u32 n) { (void)t; (void)r; (void)n; h_xfers++; return h_xfer_fail ? -1 : 0; }
static u32 el_cnt(void) { return h_cnt += 1000u; }
static int el_xch_busy(void) { return (int)h_xch; }
static void el_delay(u32 us) { (void)us; }
static int upd_busy(void) { return 0; }
static int ldr_q_busy(void) { return 0; }
static u32 ldr_batt_level(void) { return 7; }
#define REG32(a) (*(volatile u32 *)(a))
static u32 h_tick;
#undef FW_TICK_MS
#define FW_TICK_MS ((uintptr_t)&h_tick)
#include "ldr_esp_dev.c"

/* for tests */
u8 *h_in_buf(void) { return in_buf; }
u8 *h_lin(void) { return lin; }
u32 h_ring_put(const u8 *b, u32 n) { return ring_put(&rx, b, n); }
u32 h_ring_get(u8 *b, u32 n) { return ring_get(&rx, b, n); }
u8 *h_ring_buf(void) { return (u8 *)rx.buf; }
void h_wipe(void) { es_env_wipe_secret(); }
void h_reject(u16 cmd) { es_reject_hook(cmd); }
int h_memread_ok(uintptr_t a, u32 n) { return es_memread_ok((u32)a, n); }
void h_bus(u32 fail, u32 xch) { h_xfer_fail = fail; h_xch = xch; }
u32 h_pulses_get(void) { return h_pulses; }
int h_tx(void) { static u32 b[8]; return es_port_tx(b, 32); }
int h_rx(void) { static u32 b[64]; return es_port_rx(b, 256); }
u32 h_stuck(void) { return es_bus_stuck; }
