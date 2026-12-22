/* Event queue (events.h). Producers: ev_post() from modules (p1frame.c) and ev_poll() watching state through public getters,
 * so modules owned by others need no edits. Nothing here touches the FPGA bus (P1/P2/CSI own it between steps): the
 * trigger event comes from p1frame.c with each segment. Consumers: usb_link.c and esp_link.c, each with its own cursor. */
#include "hw.h"
#include "proto.h"
#include "events.h"
#include "analog.h"

/* optional modules (weak: linked in or not) */
int p2_recording(void) __attribute__((weak));
int p2_has_record(void) __attribute__((weak));
u32 p2_frame_count(void) __attribute__((weak));
u32 p2_frame_bytes(void) __attribute__((weak));
int p4_busy(void) __attribute__((weak));

static struct { u16 code; u16 n; u8 p[8 + EV_PAYLOAD]; } q[EV_SLOTS];
static u32 head;                        /* number of the next event to post */
static u32 frames_ready;                /* GET_STATUS capture_seq: +1 per P1 segment read (also CAPTURE), EV_TRIGGER */
/* Gaps are merged (review b1d1d82 № 3): a burst of kind-3 blocks must not push the rare events out of the ring. */
#define GAP_MERGE_MS 100u
static struct { u8 on, p[16]; u16 count; u32 samples; } gap;
static u32 gap_last_ms, gap_posted;

static void put32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }

static void post(u16 code, const void *p, u32 n);

static void gap_flush(u32 now)
{
	if (!gap.on)
		return;
	gap.p[2] = (u8)gap.count; gap.p[3] = (u8)(gap.count >> 8);
	put32(gap.p + 12, gap.samples);
	post(EV_GAP, gap.p, 16);
	gap.on = 0;
	gap_last_ms = now;
	gap_posted = 1;
}

/* EV_GAP: merged per stream and cause, at most one event per GAP_MERGE_MS (u16 count at 2, samples summed, first = first gap) */
static void gap_add(const u8 *p, u32 n)
{
	u32 now = time_ms(), ns;

	if (n < 16)
		return;
	ns = p[12] | (u32)p[13] << 8 | (u32)p[14] << 16 | (u32)p[15] << 24;
	if (gap.on && (gap.p[0] != p[0] || gap.p[1] != p[1]))
		gap_flush(now);                 /* another stream or cause: the merged one goes first */
	if (!gap.on) {
		for (u32 i = 0; i < 16; i++)
			gap.p[i] = p[i];
		gap.on = 1;
		gap.count = 0;
		gap.samples = 0;
	}
	if (gap.count < 0xFFFF)
		gap.count++;
	gap.samples = gap.samples + ns < gap.samples ? 0xFFFFFFFFu : gap.samples + ns;
	if (!gap_posted || now - gap_last_ms >= GAP_MERGE_MS)
		gap_flush(now);
}

void ev_post(u16 code, const void *p, u32 n)
{
	if (code == EV_GAP) {
		gap_add(p, n);
		return;
	}
	if (code == EV_TRIGGER)
		frames_ready++;
	post(code, p, n);
}

u32 ev_frames_ready(void) { return frames_ready; }

static void post(u16 code, const void *p, u32 n)
{
	u32 k = head % EV_SLOTS, i;
	const u8 *s = p;

	if (n > EV_PAYLOAD)
		n = EV_PAYLOAD;
	q[k].code = code;
	q[k].n = (u16)(8 + n);
	put32(q[k].p, time_ms());
	put32(q[k].p + 4, head);
	for (i = 0; i < n; i++)
		q[k].p[8 + i] = s[i];
	head++;
}

u32 ev_head(void) { return head; }

u32 ev_next(u32 *cursor, u8 *buf)
{
	u32 k;

	if (*cursor == head)
		return 0;
	if (head - *cursor > EV_SLOTS)
		*cursor = head - EV_SLOTS;
	k = *cursor % EV_SLOTS;
	(*cursor)++;
	return proto_event_frame(buf, q[k].code, q[k].p, q[k].n);
}

/* T-050: how many events wait for a consumer at `cursor` (at most EV_SLOTS kept), and whether any is more than a per-segment
 * trigger (a frame state, settings, battery, ...): such an event is not held back for batching by esp_link.c. */
u32 ev_pending(u32 cursor, int *urgent)
{
	u32 n = head - cursor, i;

	if (n > EV_SLOTS) {
		n = EV_SLOTS;
		cursor = head - EV_SLOTS;
	}
	*urgent = 0;
	for (i = 0; i < n; i++) {
		u16 c = q[(cursor + i) % EV_SLOTS].code;
		if (c != EV_TRIGGER && c != EV_GAP)
			*urgent = 1;
	}
	return n;
}

/* ---- watching ---- */

void ev_poll(u32 now_ms)
{
	static u32 last_ms, seq0, bl0 = 0xFF, bg0 = 0xFF, p2rec0, p4b0, inited;
	u8 b[24];
	u32 v;

	if (gap.on && now_ms - gap_last_ms >= GAP_MERGE_MS)
		gap_flush(now_ms);
	if (inited && now_ms - last_ms < 20)
		return;
	last_ms = now_ms;
	v = analog_settings_seq();
	if (inited && v != seq0) {
		put32(b, v);
		b[4] = 0; b[5] = 0; b[6] = b[7] = 0;    /* who: not tracked by analog.c yet */
		ev_post(EV_SETTINGS, b, 8);
	}
	seq0 = v;
	if (batt_mv()) {
		u32 lv = batt_level(), g = (u32)batt_guard_state();
		if (g != bg0 || (lv != bl0 && (lv <= 3 || bl0 <= 3 || bl0 == 0xFF))) {
			b[0] = (u8)lv; b[1] = (u8)g;
			if (inited)
				ev_post(EV_BATTERY, b, 2);
			bl0 = lv;
			bg0 = g;
		}
	}
	if (p2_recording) {
		v = (u32)p2_recording();
		if (inited && p2rec0 && !v && p2_has_record && p2_has_record()) {
			put32(b, p2_frame_count ? p2_frame_count() : 0);
			put32(b + 4, p2_frame_bytes ? p2_frame_bytes() : 0);
			ev_post(EV_DEEP_DONE, b, 8);
		}
		p2rec0 = v;
	}
	if (p4_busy) {
		v = (u32)p4_busy();
		if (inited && v != p4b0) {
			b[0] = (u8)v; b[1] = b[2] = b[3] = 0;
			ev_post(EV_ACCUM, b, 4);
		}
		p4b0 = v;
	}
	inited = 1;
}
