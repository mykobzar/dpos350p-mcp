/* PC model for src/recovery.c with the real src/nor.c: SPI0, a flash chip that can sleep, the clock.  Bytes move only as the
 * FIFOs allow.  Everything that could disturb a real board counts as a violation. */
#include "hw.h"

static u32 vt, tick;                            /* model time, us */
static u32 gcr, tcr, ier, isr, fcr, ccr, mbc, mtc, bcc, sclk_, gate, rst, pcfg;
static u8 txf[64], rxf[64];
static u32 txn, rxn, at, running;
static u32 viol, ops[256], fed;
static char ev[64];
static u32 evn;

/* flash: mode of behaviour */
enum { M_GOOD, M_NEVER_SLEEPS, M_SILENT, M_UNSTABLE, M_LATE, M_SLOW };      /* M_SLOW: answers one look after 0xB9, then sleeps, and 0xAB does not wake it */
static u32 mode, floating, asleep, op, pos, addr, noise, jam_after, sleeps, looks;

static void event(char c) { if (evn < sizeof ev - 1) ev[evn++] = c, ev[evn] = 0; }
static u8 content(u32 a) { a &= 0x1fffff; return (u8)(a * 7 + (a >> 8) * 13 + (a >> 16) + 1); }
static u8 nobody(void)                          /* MISO that nobody drives */
{
	noise = noise * 1103515245u + 12345u;
	return floating == 2 ? (u8)(noise >> 16) : floating ? 0 : 0xff;
}

static u8 chip(u8 in)
{
	static const u8 id[3] = { 0xef, 0x40, 0x15 };
	u32 i = pos++;

	if (!i) {
		op = in, addr = 0, ops[in]++;
		if (in == 0xb9) event('S');
		if (in == 0xab) event('W');
		if (in == 0x9f) looks++;
		return nobody();
	}
	if (asleep || mode == M_SILENT) return nobody();
	switch (op) {
	case 0x05: return 0;
	case 0x9f: return i > 3 ? 0 : (u8)(id[i - 1] ^ (mode == M_UNSTABLE && i == 3 ? looks : 0));
	case 0x03:
		if (i <= 3) { addr = addr << 8 | in; return nobody(); }
		return content(addr + i - 4);
	}
	return nobody();
}

static int low(u32 t) { return (t & 0x40) && !(t & 0x80); }
static void deselect(void)                      /* rising edge of the chip select: a command of exactly one byte acts */
{
	if (pos == 1 && op == 0xb9 && mode != M_NEVER_SLEEPS && mode != M_SILENT) asleep = mode == M_LATE ? ++sleeps > 1 : 1;
	if (mode == M_SLOW && op == 0xb9) asleep = 0;
	if (mode == M_SLOW && op == 0x03 && ops[0xb9]) asleep = 1;
	if (pos >= 1 && op == 0xab && mode != M_SLOW) asleep = 0;
	pos = 0;
}

static void pump(void)
{
	if (!running || (jam_after && ops[0xb9] && jam_after == 1)) return;
	while (at < mbc) {
		u8 out = 0, in;

		if (rxn == 64) return;
		if (at < mtc) {
			if (!txn) return;
			out = txf[0];
			memmove(txf, txf + 1, --txn);
		}
		if (!low(tcr)) viol++;                  /* clocks without the flash selected: the module would listen */
		in = chip(out);
		rxf[rxn++] = in;
		if (!(++at & 3)) vt++;
	}
	running = 0;
	tcr &= ~(1u << 31);
}

u32 spiemu_rd(u32 a, u32 size, u32 who)
{
	u32 v = 0, i;

	(void)who;
	if (!(++tick & 7)) vt++;
	pump();
	switch (a) {
	case 0x01c68004: v = gcr; gcr &= 0x7fffffffu; return v;
	case 0x01c68008: return tcr;
	case 0x01c68010: return ier;
	case 0x01c68018: return fcr;
	case 0x01c6801c: return rxn | txn << 16;
	case 0x01c68024: return ccr;
	case 0x01c68300:
		if (rxn < size) { viol++; return 0; }
		for (i = 0; i < size; i++) v |= (u32)rxf[i] << 8 * i;
		rxn -= size;
		memmove(rxf, rxf + size, rxn);
		return v;
	case 0x01c200a0: return sclk_;
	case 0x01c20060: return gate;
	case 0x01c202c0: return rst;
	case 0x01c20848: return pcfg;
	}
	viol++;
	return 0;
}

void spiemu_wr(u32 a, u32 v, u32 size, u32 who)
{
	u32 i, old = tcr;

	(void)who;
	pump();
	if (running && a != 0x01c68200 && !(a == 0x01c68004 && v >> 31) && !(jam_after && a == 0x01c68008)) viol++;
	switch (a) {
	case 0x01c68004: if (v >> 31) running = 0, tcr &= ~(1u << 31), txn = rxn = 0; gcr = v; return;
	case 0x01c68008:
		tcr = v;
		if (!(v & 4) || (v & 3) || (v & 0x2000)) viol++;
		if (!(v >> 31)) running = 0;
		if (low(old) && !low(v)) deselect();
		if (v >> 31) running = 1, at = 0;
		return;
	case 0x01c68010: ier = v; return;
	case 0x01c68014: isr &= ~v; return;
	case 0x01c68018: if (v >> 31) txn = 0; if (v & 0x8000) rxn = 0; fcr = v & ~0x80008000u; return;
	case 0x01c68024: ccr = v; return;
	case 0x01c68030: mbc = v; return;
	case 0x01c68034: mtc = v; return;
	case 0x01c68038: bcc = v; return;
	case 0x01c68200:
		if (txn + size > 64) { viol++; return; }
		for (i = 0; i < size; i++) txf[txn++] = (u8)(v >> 8 * i);
		return;
	case 0x01c200a0: sclk_ = v; return;
	}
	viol++;                                     /* pins, gates, resets: not to be written here */
}

u32 time_us(void) { return ++vt; }
u32 time_ms(void) { return ++vt / 1000; }
void delay_us(u32 us) { vt += us; }
void wdog_feed(void) { fed = vt; }

void m_start(u32 how, u32 miso, u32 usb, u32 jam)
{
	gcr = 0x83, tcr = 0xc4, ier = 0, fcr = 0x400001, ccr = 0x1003, sclk_ = 0x81000002u, pcfg = 0x77773333u;
	gate = rst = 1u << 20 | (usb ? 1u << 24 : 0);
	txn = rxn = running = viol = evn = asleep = pos = sleeps = looks = 0;
	ev[0] = 0;
	memset(ops, 0, sizeof ops);
	mode = how, floating = miso, jam_after = jam;
}
void m_pins(u32 v) { pcfg = v; }
void m_time(u32 us) { vt += us; }
void m_event(int c) { event((char)c); }
const char *m_events(void) { return ev; }
u32 m_op(u32 i) { return ops[i]; }
u32 m_viol(void) { return viol; }
u32 m_asleep(void) { return asleep; }
u32 m_tcr(void) { return tcr; }
u32 m_now(void) { return vt; }
