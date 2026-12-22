/* scope9 trigger block V registers (fpga_map_trig.h). Addresses: trig_blk.v (reg_a decode), docs/55 §4. */
#include "hw.h"
#include "fpga_bus.h"
#include "fpga_map.h"
#include "fpga_map_trig.h"

#define B9 FM_TRIG_BASE

static int ok9(void) { return FM_S9_TRIG && fpga_map_kind() == FM_SCOPE9; }

static void put32le(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }

static void unit_bytes(const struct fm_trig_unit *u, u8 b[16])
{
	b[0] = u->typ & 7;
	b[1] = (u8)((u->pol & 1) | (u->esel & 3) << 1 | (u->sub & 3) << 3 | (u->src & 1) << 5);
	b[2] = u->cmode & 3;
	b[3] = u->lgc & 0x1f;
	b[4] = u->lu; b[5] = u->ll; b[6] = u->hyst; b[7] = u->lq;
	put32le(b + 8, u->t1);
	put32le(b + 12, u->t2);
}

int fm_trig_caps(u32 *caps)
{
	u8 v = 0;
	if (!ok9())
		return FM_UNSUPPORTED;
	fpga_r16((u16)(B9 + 0x50), &v, 1);
	*caps = v;
	return 0;
}

int fm_trig_off(void)
{
	if (!ok9())
		return FM_UNSUPPORTED;
	fpga_w16_1((u16)B9, 0);
	return 0;
}

int fm_trig_set(const struct fm_trig_cfg *c)
{
	u8 b[16];
	if (!ok9())
		return FM_UNSUPPORTED;
	fpga_w16_1((u16)B9, 0);                     /* off while the settings change: no half-set unit fires */
	unit_bytes(&c->a, b);
	fpga_w16((u16)(B9 + 0x10), b, 16);
	unit_bytes(&c->b, b);
	fpga_w16((u16)(B9 + 0x20), b, 16);
	put32le(b, c->hold);
	put32le(b + 4, c->seqd);
	fpga_w16((u16)(B9 + 0x30), b, 8);
	fpga_w16_1((u16)B9, (u8)(1 | (c->seq & 1) << 1 | (c->seq_cnt & 1) << 2 | (c->hold_cnt & 1) << 3));
	return 0;
}

int fm_trig_force(void)
{
	if (!ok9())
		return FM_UNSUPPORTED;
	fpga_w16_1((u16)(B9 + 0x38), 1);
	return 0;
}

int fm_trig_read(struct fm_trig_res *r)
{
	u8 b[8];
	if (!ok9())
		return FM_UNSUPPORTED;
	fpga_r16((u16)(B9 + 0x40), b, 4);           /* reading 0x40 snapshots the count; 0x41..43 from the snapshot */
	r->count = b[0] | (u32)b[1] << 8 | (u32)b[2] << 16 | (u32)b[3] << 24;
	fpga_r16((u16)(B9 + 0x48), b, 8);           /* 0x48 frac (snapshots sample and flags), 0x49..4E sample, 0x4F flags */
	r->frac256 = b[0];
	r->samp = 0;
	for (int i = 6; i >= 1; i--)
		r->samp = r->samp << 8 | b[i];
	r->fv = b[7] & 1;
	r->forced = b[7] >> 1 & 1;
	return 0;
}
