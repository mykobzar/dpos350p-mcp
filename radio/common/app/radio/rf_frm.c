/* RADIO, R4: parsing a RADIO design frame (rad_part.v: kind 4 — IQ, kind 5 — raw CH2 snapshot, Ch-R1).
 * Frame = one CSI line = 6 144 bytes: 16-byte header + 6 128 data bytes.
 *   bytes 0, 1 = 46 23; 2 = 0x14 (kind 4) / 0x15 (kind 5); 3 — flags (6 gap, 7 saturation); 4, 5 — number; 6…10 — timestamp
 *   (40 bits); 11 — R2; 12 — S; 13 — epoch; 14 = 0; 15 — XOR of bytes 0…14.
 * A frame with a wrong length, signature or checksum is not dropped silently — counter bad_frames (safety rule 27). */
#include "radio.h"

int rf_frame_parse(const u8 *p, u32 len, struct rf_frame *f)
{
	u8 x = 0;

	if (len < RF_FRAME)
		return RFE_LEN;
	if (p[0] != 0x46 || p[1] != 0x23)
		return RFE_MAGIC;
	for (u32 i = 0; i < 15; i++)
		x ^= p[i];
	if (x != p[15])
		return RFE_SUM;
	if (p[2] != 0x14 && p[2] != 0x15)
		return RFE_KIND;
	f->kind = p[2] & 0x0f;
	f->flags = p[3];
	f->no = (u16)(p[4] | p[5] << 8);
	f->ts = p[6] | (u64)p[7] << 8 | (u64)p[8] << 16 | (u64)p[9] << 24 | (u64)p[10] << 32;
	f->r2 = p[11] & 0x7f;
	f->s = p[12] & 0x1f;
	f->epoch = p[13];
	f->data = p + 16;
	return RFE_OK;
}
