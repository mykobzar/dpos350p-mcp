/* Arbiter of the FPGA acquisition, the CSI bus mode and the capture memory (owner.h, docs/58 §8). */
#include "owner.h"
#include "proto.h"
#include "memmap.h"

static struct own {
	u8 on;
	u32 what, lo, hi;
	int (*alive)(void);
} tab[OW_N];

static const char *const busy_text[OW_N] = {
	[OW_STREAM_CSI] = "busy: a CSI stream holds the FPGA (STREAM_CLOSE first)",
	[OW_STREAM_BUF] = "busy: a stream reads this memory (STREAM_CLOSE / wait for its USB data)",
	[OW_STREAM_REC] = "busy: the Р2 record is being uploaded (STREAM_CLOSE first)",
	[OW_P1] = "busy: Р1 frames armed or held in this memory (FRAME_STOP 1 frees the buffer)",
	[OW_P2_REC] = "busy: Р2 is recording (DEEP_STOP 1 stops it)",
	[OW_P2_HOLD] = "busy: a Р2 record is held in this memory (DEEP_STOP 2 drops it)",
	[OW_P4] = "busy: Р4 accumulation running (ACCUM_STOP first)",
	[OW_CAPTURE] = "busy: CAPTURE in progress (wait for its frame stream, or FRAME_STOP)",
	[OW_BUF_WRITE] = "busy: BUF_WRITE in progress",
	[OW_BUF_STREAM] = "busy: BUF_STREAM reads this memory (wait / stop it)",
	[OW_AUTOZERO] = "busy: autozero running (wait for it)",
	[OW_CHARGE] = "busy: charge flag read",
	[OW_REGS] = "busy: register write",
	[OW_SERIES] = "busy: a FAST series runs or holds the capture memory (SERIES_STOP stops it, SERIES_STOP 1 frees the memory)",
};

/* who may run inside holder (it is driven by it / reads what it keeps) */
static int nested(int who, int holder)
{
	return (who == OW_P1 && holder == OW_P4) ||                 /* R4 drives R1 */
	       (who == OW_P1 && holder == OW_CAPTURE) ||            /* CAPTURE 0x0030 drives one R1 frame (capmeas.c) */
	       (who == OW_STREAM_REC && holder == OW_P2_HOLD) ||    /* upload of the kept record */
	       (who == OW_STREAM_BUF && holder == OW_P4) ||         /* ACCUM_READ while the result is kept */
	       (who == OW_P2_REC && holder == OW_P2_HOLD);          /* a new record replaces the kept one */
}

static int live(int i)
{
	if (!tab[i].on)
		return 0;
	if (tab[i].alive && !tab[i].alive()) {
		tab[i].on = 0;
		return 0;
	}
	return 1;
}

static int csi_mode(int i) { return i == OW_STREAM_CSI || i == OW_P2_REC || (i == OW_SERIES && (tab[i].what & OWN_ACQ)); }

static int mem_overlap(u32 wa, u32 la, u32 ha, u32 wb, u32 lb, u32 hb)
{
	if ((wa & OWN_REC) && (wb & OWN_REC))
		return 1;
	if (wa & OWN_REC)
		return memmap_rec_overlaps(lb, hb);
	if (wb & OWN_REC)
		return memmap_rec_overlaps(la, ha);
	return la < hb && lb < ha;
}

static int conflict(int who, u32 what, u32 lo, u32 hi)
{
	for (int i = 1; i < OW_N; i++) {
		struct own *e = &tab[i];
		if (i == who || !live(i) || nested(who, i))
			continue;
		if ((what & OWN_ACQ) && (e->what & OWN_ACQ))
			return i;
		if ((what & (OWN_REGS | OWN_ACQ)) && csi_mode(i))
			return i;
		if ((what & (OWN_MEM_W | OWN_MEM_R)) && (e->what & (OWN_MEM_W | OWN_MEM_R)) &&
		    ((what & OWN_MEM_W) || (e->what & OWN_MEM_W)) &&
		    mem_overlap(what, lo, hi, e->what, e->lo, e->hi))
			return i;
	}
	return OW_NONE;
}

int owner_check(int who, u32 what, u32 lo, u32 hi)
{
	if (who <= 0 || who >= OW_N)
		return OW_N;
	return conflict(who, what, lo, hi);
}

int owner_take(int who, u32 what, u32 lo, u32 hi, int (*alive)(void))
{
	int c = owner_check(who, what, lo, hi);
	if (c)
		return c;
	tab[who] = (struct own){ 1, what, lo, hi, alive };
	return OW_NONE;
}

void owner_release(int who)
{
	if (who > 0 && who < OW_N)
		tab[who].on = 0;
}

int owner_holder(u32 what)
{
	for (int i = 1; i < OW_N; i++)
		if (live(i) && (tab[i].what & what))
			return i;
	return OW_NONE;
}

const char *owner_busy_text(int who)
{
	return who > 0 && who < OW_N && busy_text[who] ? busy_text[who] : "busy";
}

int owner_regs_ok(void)
{
	for (int i = 1; i < OW_N; i++)
		if (csi_mode(i) && live(i))
			return 0;
	return 1;
}

int owner_acq_idle(void) { return !owner_holder(OWN_ACQ); }

int owner_take_cmd(int who, u32 what, u32 lo, u32 hi, int (*alive)(void), struct cmd_result *r)
{
	int c = owner_take(who, what, lo, hi, alive);
	if (!c)
		return OK;
	r->text = owner_busy_text(c);
	return E_BUSY;
}

int owner_check_cmd(int who, u32 what, u32 lo, u32 hi, struct cmd_result *r)
{
	int c = owner_check(who, what, lo, hi);
	if (!c)
		return OK;
	r->text = owner_busy_text(c);
	return E_BUSY;
}
