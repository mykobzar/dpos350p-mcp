/* L4-A: two loader protocol parsers on the PC — a separate compilation unit of the end-to-end Wi-Fi channel model
 * (host/wifimodel.py). As on the device (loader.c): proto.c (unmodified) — the USB parser, ldr_wproto.c — the Wi-Fi parser (the same
 * proto.c with the wl_ prefix), a SHARED reply buffer (PROTO_TX_ADDR). Names of the first instance have the hu_ prefix (the compilation
 * unit host/files.c already has proto_crc32 and crc32_table of the L0-B model). Also here — the USB channel model on the device side
 * (usblink.c: the reply goes out until the PC takes it; a request is taken only when there is no reply over either USB or Wi-Fi —
 * take_requests) and the USB PC side. There is no loader logic here. */
#include <stdint.h>
#include <string.h>

#define MAX_REQ  4096u                     /* loader.c */
#define MAX_RESP (2u << 20)                /* loader.c */
static uint8_t hx_tx[16 + MAX_RESP + 4];
#define PROTO_TX_ADDR ((uintptr_t)hx_tx)

#define proto_crc32       hu_proto_crc32
#define pstats            hu_pstats
#define proto_init        hu_proto_init
#define proto_room        hu_proto_room
#define proto_feed        hu_proto_feed
#define proto_tick        hu_proto_tick
#define proto_out         hu_proto_out
#define proto_cmd         hu_proto_cmd
#define proto_payload_buf hu_proto_payload_buf
#include "proto.c"
#undef proto_crc32
#undef pstats
#undef proto_init
#undef proto_room
#undef proto_feed
#undef proto_tick
#undef proto_out
#undef proto_cmd
#undef proto_payload_buf
void wh_wl_reject(uint16_t cmd);           /* host/wifi_host.c → the real wl_reject_hook (ldr_wifi.c; return 1 of L4-S, M-5) */
#define WL_PROTO_REJECT_HOOK(cmd) wh_wl_reject(cmd)
#include "ldr_wproto.c"

int wh_wl_busy(void);                      /* host/wifi_host.c: wl_tx_busy */
int wh_usb_dispatch(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r);

int hu_proto_cmd(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r) { return wh_usb_dispatch(cmd, p, n, r); }

/* ---- USB channel (usblink.c in terms of order): the reply goes out for hu_delay ticks, the PC takes it whole ---- */
static struct {
	const uint8_t *out;
	uint32_t out_len, left;
	uint32_t delay;                        /* how many menu ticks the reply takes to go out (test: slow PC) */
	uint8_t pc_in[1u << 16];               /* PC → device (receive ring) */
	uint32_t in_wr, in_rd;
	uint8_t pc_out[4u << 20];              /* device → PC */
	uint32_t out_wr, out_rd;
	uint32_t busy_drops, frames;
} U;

void hu_proto_out(const uint8_t *frame, uint32_t len)
{
	if (U.out) { U.busy_drops++; return; }
	U.out = frame;
	U.out_len = len;
	U.left = U.delay;
}
int hu_busy(void) { return U.out != 0; }

/* usb_service tick: the reply advances (after U.delay ticks — the PC has taken it), then requests — while there is no reply anywhere. */
void hu_service(void)
{
	uint32_t n;

	if (U.out) {
		if (U.left) {
			U.left--;
			return;
		}
		if (U.out_wr + U.out_len <= sizeof U.pc_out) {
			memcpy(U.pc_out + U.out_wr, U.out, U.out_len);
			U.out_wr += U.out_len;
		}
		U.out = 0;
		U.frames++;
	}
	for (;;) {
		if (U.out || wh_wl_busy())
			break;
		n = U.in_wr - U.in_rd;
		if (n > 512) n = 512;
		if (n > hu_proto_room()) n = hu_proto_room();
		if (hu_proto_feed(U.pc_in + U.in_rd, n) || !n) {
			U.in_rd += n;
			break;
		}
		U.in_rd += n;
	}
	hu_proto_tick();
}
void hu_drop(void) { U.out = 0; }          /* usb_drop_out: USB off */
void hu_reset(void) { memset(&U, 0, sizeof U); hu_proto_init(); }
void hu_set_delay(uint32_t t) { U.delay = t; }
uint32_t usb_pc_send(const uint8_t *b, uint32_t n)
{
	if (U.in_wr + n > sizeof U.pc_in) {    /* the ring as a linear buffer: shift */
		memmove(U.pc_in, U.pc_in + U.in_rd, U.in_wr - U.in_rd);
		U.in_wr -= U.in_rd;
		U.in_rd = 0;
	}
	if (U.in_wr + n > sizeof U.pc_in) return 0;
	memcpy(U.pc_in + U.in_wr, b, n);
	U.in_wr += n;
	return n;
}
uint32_t usb_pc_recv(uint8_t *b, uint32_t cap)
{
	uint32_t n = U.out_wr - U.out_rd;
	if (n > cap) n = cap;
	memcpy(b, U.pc_out + U.out_rd, n);
	U.out_rd += n;
	if (U.out_rd == U.out_wr) U.out_rd = U.out_wr = 0;
	return n;
}
const uint8_t *wh_tx_base(void) { return hx_tx; }
uint32_t wh_wlin_has(const uint8_t *pat, uint32_t m)       /* test: the bytes are still in the Wi-Fi parse buffer */
{
	for (uint32_t i = 0; m && i + m <= sizeof wl_lin; i++)
		if (!memcmp(wl_lin + i, pat, m)) return 1;
	return 0;
}
