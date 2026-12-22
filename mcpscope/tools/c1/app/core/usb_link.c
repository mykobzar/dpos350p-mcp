/* Control channel over USB EP2 (docs/50 "Channels and generator"): the same DPOS-PC frames as over the ESP, own protocol context
 * (parser, response buffer, last answer), so the PC can drive the scope over USB and Wi-Fi at the same time. Commands are the
 * shared proto_cmd (esp_link.c). One response at a time: the next request is parsed only after the previous response left. */
#include "hw.h"
#include "proto.h"
#include "usb_musb.h"
#include "usb_link.h"
#include "stream.h"
#include "events.h"

static struct proto_ctx ctx;
static int inited;
static const u8 *pend_p;
static u32 pend_len, last_tick_ms;
static u8 inbuf[512];
static u8 evbuf[EV_FRAME_MAX];           /* an event frame going out (never ctx.tx: that holds the last answer) */
static u32 ev_cur;

static void out(const uint8_t *frame, uint32_t len)
{
	pend_p = frame;
	pend_len = len;
	if (usb_ctl_send(pend_p, pend_len))
		pend_p = 0;
}

void usb_link_poll(void)
{
	u32 now;
	if (!usb_ready())
		return;
	if (stream_running() && stream_on_usb())
		stream_step(2000);                      /* protocol-v2 stream on EP1: keep the driver's DMA queue full */
	if (!inited) {
		proto_ctx_init(&ctx, out);
		inited = 1;
		ev_cur = ev_head();                     /* events from now on: no backlog from before the host came */
	}
	if (pend_p) {
		if (!usb_ctl_send(pend_p, pend_len))
			return;
		pend_p = 0;
	}
	if (usb_ctl_busy())
		return;                                 /* ctx.tx is still going out */
	{                                           /* events between responses (docs/45 §0.5), one per round */
		u32 k = ev_next(&ev_cur, evbuf);
		if (k) {
			out(evbuf, k);
			return;
		}
	}
	proto_select(&ctx);
	for (int i = 0; i < 4; i++) {               /* take what came, answer at most one request per round */
		u32 room = proto_room(), n;
		if (room > sizeof inbuf)
			room = sizeof inbuf;
		n = room ? usb_ctl_rx(inbuf, room) : 0;
		if (proto_feed(inbuf, n) || !n)
			break;
	}
	now = time_ms();
	if (now - last_tick_ms >= 20) {
		last_tick_ms = now;
		proto_tick();
	}
	proto_select(0);
}

void usb_link_reset(void)
{
	inited = 0;
	pend_p = 0;
}
