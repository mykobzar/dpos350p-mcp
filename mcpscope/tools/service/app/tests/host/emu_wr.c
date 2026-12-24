/* PC model of a flash that can be erased and written, on top of emu.c (disk, SPI0, time).  wrlib.py includes emu.c with two lines
 * changed: the bytes of the flash and the writes to the controller go through this file.
 *
 * Rules of the W25Q16JV: a command counts when the chip select goes high, only with its exact length and only after a write enable;
 * erasing 4 KB gives FF, writing only turns ones into zeros and wraps round inside a 256-byte page; while the chip works it knows
 * only the status command.  Everything else that is sent is counted (t_op) and does nothing.
 * Power cut: at the k-th erase or page the cells change only in part, and from then on the chip is dead until fw_power(). */
#define _GNU_SOURCE
#include "hw.h"
static u8 fw_byte(u8 in);
static void fw_wr(u32 a, u32 v, u32 size, u32 who);
#include "emu_split.c"

static u8 *fw;                                  /* 2 MB, owned by the test */
static u32 wel, b_op, b_len, b_addr, b_on, b_t0, b_us, pdata_n;
static u8 pdata[256];
static u32 n_ev, ev_kind[4096], ev_addr[4096], cut_at, cut_how, dead;
static u32 f_kind, f_at, f_n, n_kind[3], hung, er_us, pg_us, bad_len, n_en;
enum { F_NONE, F_ERASE_IGNORED, F_PAGE_BIT, F_HANG, F_NO_ENABLE };

static int busy(void)
{
	if (hung)
		return 1;
	if (b_on && (u32)(vt - b_t0) >= b_us)
		b_on = 0, wel = 0;
	return (int)b_on;
}

static u8 fw_byte(u8 in)
{
	u32 i = b_len++;

	if (dead)
		return 0xff;
	if (!i) {
		b_op = in, b_addr = 0, pdata_n = 0;
		memset(pdata, 0xff, sizeof pdata);
	} else if (i <= 3) {
		b_addr = b_addr << 8 | in;
	} else if (b_op == 0x02) {
		pdata[(b_addr + pdata_n++) & 255u] = in;    /* wraps inside the page */
	}
	if (b_op == 0x05) {
		flash_byte(in);
		return i ? (u8)(busy() | wel << 1) : 0xff;
	}
	if (busy() && i) {
		fpos_++;
		return 0xff;
	}
	return flash_byte(in);
}

static int faulty(u32 kind)
{
	return f_kind == kind && n_kind[0] >= f_at && n_kind[0] < f_at + f_n;
}

static void change(u32 kind, u32 addr)          /* 1 erase, 2 page */
{
	u32 i, n = kind == 1 ? 4096 : 256, a = kind == 1 ? addr & ~4095u : addr & ~255u, cut;
	u8 *p = fw + (a & 0x1fffffu);

	if (n_ev < 4096)
		ev_kind[n_ev] = kind, ev_addr[n_ev] = a;
	cut = ++n_ev == cut_at;
	n_kind[0]++;                                /* faults count erases and pages together */
	b_on = 1, b_t0 = vt, b_us = kind == 1 ? er_us : pg_us;
	if (faulty(F_HANG))
		hung = 1;
	if (kind == 1 && faulty(F_ERASE_IGNORED))
		return;
	for (i = 0; i < n; i++) {
		u8 to = kind == 1 ? 0xff : p[i] & pdata[i];

		if (cut && cut_how == 0)
			continue;                           /* nothing happened yet */
		if (cut && cut_how == 1 && i >= n / 2)
			continue;                           /* one half */
		if (cut && cut_how == 2)                /* single bits here and there */
			to = p[i] ^ ((p[i] ^ to) & (u8)(i * 73 + (i >> 3)));
		p[i] = to;
	}
	if (kind == 2 && faulty(F_PAGE_BIT))
		p[17] ^= 0x20;
	if (cut)
		dead = 1;
}

static void fw_deselect(void)
{
	u32 n = b_len;

	b_len = 0;
	if (!n || dead)
		return;
	if (b_op == 0x05 || busy())
		return;
	switch (b_op) {
	case 0x06:
		if (n == 1 && f_kind != F_NO_ENABLE) wel = 1;
		n_en++;
		if (n != 1) bad_len++;
		break;
	case 0x20:
		if (n != 4) bad_len++;
		else if (wel) change(1, b_addr);
		break;
	case 0x02:
		if (n < 5) bad_len++;
		else if (wel) change(2, b_addr);
		break;
	}
}

static void fw_wr(u32 a, u32 v, u32 size, u32 who)
{
	u32 was = cs_low(r_tcr);

	(void)size, (void)who;
	if (a == 0x01c68008 && was && !cs_low(v))
		fw_deselect();
}

/* The flash is `mem`; what is read comes from the same bytes. */
void fw_new(u8 *mem, u32 erase_us, u32 page_us)
{
	fw = mem;
	er_us = erase_us, pg_us = page_us;
	n_ev = cut_at = dead = wel = b_on = hung = b_len = f_kind = bad_len = n_en = 0;
	memset(n_kind, 0, sizeof n_kind);
}
void fw_cut(u32 at, u32 how) { cut_at = at, cut_how = how; }
void fw_fault(u32 kind, u32 at, u32 n) { f_kind = kind, f_at = at, f_n = n; }
u32 fw_dead(void) { return dead; }
u32 fw_events(void) { return n_ev; }
u32 fw_event(u32 i) { return ev_addr[i] | ev_kind[i]; }
u32 fw_bad_len(void) { return bad_len; }
void fw_disk_sector(u32 lba, const u8 *p) { memcpy(img + (size_t)lba * 512, p, 512); }
