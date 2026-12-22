/* Events (docs/45 §0.5): frames with F_EVENT the core sends without a request, on every control transport (USB EP2 and the
 * ESP link), between responses. Lost events are not resent: the PC restores state by GET_STATUS / *_STAT.
 * Payload of every event: u32 time_ms, u32 event number (+1 per event, gaps = lost), then the event's own fields below. */
#pragma once
#include "hw.h"

#define EV_FRAME     0x0E01     /* R1: u32 frame id, u8 state (P1_*), u8 0, u16 segments done, u16 N, u16 0 */
#define EV_DEEP_DONE 0x0E02     /* R2: u32 frames recorded, u32 bytes per frame */
#define EV_TRIGGER   0x0E03     /* from R1 per segment: u32 frame id, u16 segment, u8 crossed (0 = auto), u8 tpos, u64 sample of the trigger in the segment, u32 frac/256 (0 on scope8), u32 timestamp lo, u32 hi (24 MHz) */
#define EV_GAP       0x0E04     /* stream gaps, merged (≤ 1 per 100 ms per stream+cause): u8 stream id, u8 cause (kind 3: 1 overwritten,
                                   2 overflow, 3 rate change, 4 converted), u16 count merged, u64 first sample of the first, u32 samples summed */
#define EV_SETTINGS  0x0E05     /* u32 settings_seq, u8 who (0 core/unknown, 1 USB, 2 Wi-Fi), u8 0, u16 0 */
#define EV_BATTERY   0x0E06     /* u8 level 0..10, u8 guard (0 ok, 1 low 2/10, 2 streams stopped 1/10) */
#define EV_ERROR     0x0E07     /* u32 code, then text */
#define EV_ACCUM     0x0E08     /* R4: u8 busy now, u8 0, u16 0 */

#define EV_SLOTS     128u               /* T-050: 128 (was 16): at 450 P1 segments/s the Wi-Fi link takes events in batches every 40–80 ms */
#define EV_PAYLOAD   96u                /* bytes after the 8 common ones */
#define EV_FRAME_MAX (16u + 8u + EV_PAYLOAD + 4u)

void ev_post(u16 code, const void *p, u32 n);      /* queue (the oldest is dropped when full); n ≤ EV_PAYLOAD */
u32  ev_head(void);                                /* number of the next event: a new consumer starts here */
u32  ev_frames_ready(void);                        /* P1 segments read so far (CAPTURE included): GET_STATUS capture_seq */
/* Next event for a consumer with its own cursor: frame into buf (EV_FRAME_MAX), → length or 0 (none). A consumer that
 * fell behind by more than EV_SLOTS skips to the oldest kept (the gap shows in the event numbers). */
u32  ev_next(u32 *cursor, u8 *buf);
u32  ev_pending(u32 cursor, int *urgent);          /* T-050: events waiting for this cursor; urgent = any besides EV_TRIGGER/EV_GAP */
void ev_poll(u32 now_ms);                          /* main loop: watches state that has no hook (settings, battery, R2, R4) */
