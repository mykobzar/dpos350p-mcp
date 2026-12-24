/* PC models for the modules of the app "Service".
 *  1. Disk: the controller and card model of tools/c1/app/tests/caldisk/sdemu.c (included unchanged), with the card clock,
 *     bad sectors, silently spoiled writes and a journal of every sector written added around it.
 *  2. SPI0 with two devices: the flash listens while the chip select is low, the Wi-Fi module while it is high. Bytes move only
 *     as the FIFOs allow. Everything that could disturb a real board is counted as a violation.
 *  3. FPGA answers, screen address, DRAM at its real addresses, time. */
#define _GNU_SOURCE
#include <stdarg.h>
#include <sys/mman.h>
#include <unistd.h>
#define sdemu_rd c1_rd
#define sdemu_wr c1_wr
#include "sdemu.c"
#undef sdemu_rd
#undef sdemu_wr
#include "fpga_bus.h"
#include "spi_esp.h"

/* ------------------------------------------------------------ disk around sdemu.c */
static u32 pll = 0x90041810u, max_hz, bad_lba[8], n_bad, spoil_at, n_done, seen_wlog, sd_last_hz;
#define JMAX 8192
static u32 jsec[JMAX], jn, jon;
static u8 jdat[JMAX][512];

static u32 sd_hz(void)
{
	u32 src = sd0clk >> 24 & 3, f = src == 1 ? 600000000u : 24000000u;
	return f / (1u << (sd0clk >> 16 & 3)) / ((sd0clk & 15) + 1);
}

u32 sdemu_rd(u32 a) { return a == 0x01C20028u ? pll : c1_rd(a); }

void sdemu_wr(u32 a, u32 v)
{
	u32 op = v & 63, i;

	c1_wr(a, v);
	if (a == 0x01C0F018u && (v >> 31) && !(v & (1u << 21))) {
		sd_last_hz = sd_hz();
		vt += 48u * 2000000u / sd_last_hz;
		if ((op == 17 || op == 24) && fdir) {
			vt += 4096u * 10u / (sd_last_hz / 100000u) + 50;
			if (max_hz && sd_last_hz > max_hz && fdir == 1)
				fdir = 0, sd[0x38 / 4] |= 1u << 7;
			for (i = 0; i < n_bad && fdir == 1; i++)
				if (bad_lba[i] == flba)
					fdir = 0, sd[0x38 / 4] |= 1u << 9;
		}
	}
	if (n_wlog != seen_wlog) {
		seen_wlog = n_wlog;
		n_done++;
		vt += 200;
		if (spoil_at && n_done == spoil_at)
			img[(size_t)flba * 512 + 100] ^= 4;
		if (jon && jn < JMAX) {
			jsec[jn] = flba;
			memcpy(jdat[jn++], img + (size_t)flba * 512, 512);
		}
	}
}

void t_sd(u32 hz, u32 spoil, u32 pll_v) { max_hz = hz, spoil_at = spoil, n_done = 0, pll = pll_v, n_bad = 0; seen_wlog = n_wlog; jon = 1, jn = 0; }
void t_bad(u32 lba) { bad_lba[n_bad++] = lba; }
u32 t_sd_hz(void) { return sd_last_hz; }
u32 t_jlen(void) { return jn; }
u32 t_jsec(u32 i) { return jsec[i]; }
const void *t_jdat(u32 i) { return jdat[i]; }
void *t_img(void) { return img; }

/* ------------------------------------------------------------ SPI0 */
enum { W_NOR = 1, W_ESP = 2 };
static u32 r_gcr, r_tcr, r_ier, r_isr, r_fcr, r_ccr, r_mbc, r_mtc, r_bcc, s_clk, pc_cfg, s_gate, s_rst;
static u8 txf[64], rxf[64];
static u32 txn, rxn, at, running, stuck, runner, tick;
static u32 sviol, low_bytes[3], high_bytes[3], op_n[256], n_sel, contention, too_fast;
static double sbyte_us;

/* flash */
static const u8 *fl;
static u32 fl_size, fl_wrap, fl_blank, fl_busy, fl_flip_at, fl_flips, fl_reads;
static u8 fl_jedec[3], fl_sfdp[256];
static u32 fl_sfdp_n, fl_silent;
static u32 fpos_, fop, faddr;

static u8 flash_at(u32 a)
{
	a &= 0xffffffu;
	if (a >= fl_size) {
		if (!fl_wrap)
			return (u8)fl_blank;
		a %= fl_size;
	}
	if (fl_flips && a == fl_flip_at && ++fl_reads == fl_flips)
		return fl[a] ^ 0x10;
	return fl[a];
}

static u8 flash_byte(u8 in)
{
	u32 i = fpos_++;

	if (i == 0) {
		fop = in;
		op_n[in]++;
		faddr = 0;
		return 0xff;
	}
	if (fl_silent)
		return (u8)fl_blank;
	switch (fop) {
	case 0x05:
		if (fl_busy) { fl_busy--; return 1; }
		return 0;
	case 0x9f: return fl_busy ? 0xff : i <= 3 ? fl_jedec[i - 1] : 0;
	case 0x03:
		if (i <= 3) { faddr = faddr << 8 | in; return 0xff; }
		return fl_busy ? 0xff : flash_at(faddr + i - 4);
	case 0x5a:
		if (i <= 3) { faddr = faddr << 8 | in; return 0xff; }
		if (i == 4) return 0xff;
		return fl_sfdp_n && faddr + i - 5 < fl_sfdp_n ? fl_sfdp[faddr + i - 5] : 0xff;
	default: return 0xff;
	}
}

/* Wi-Fi module: 0 none, 1 frame 10 and 5, 2 frame 5 only, 3 answers with a wrong checksum, 4 answers too late to be read */
static u32 esp_mode, esp_none, win, win_skip, win_t, late_t, epos, frames[16];
static u8 ebuf[8192 + 64], etx[8192];

static void window(void) { win = 1, win_skip = 1, win_t = vt; }
static void win_timer(void)
{
	if (late_t && (s32)(vt - late_t) >= 0) { late_t = 0; win = 1, win_skip = 9, win_t = vt; }
	if (win && vt - win_t > 20000) win = 0;
}

static void esp_end(void)                       /* chip select went low: end of a transaction */
{
	u32 *h = (u32 *)ebuf, *r = (u32 *)etx, n = epos;

	epos = 0;
	if (!n)
		return;
	if (win) {
		if (win_skip) win_skip--;
		else win = 0;
	}
	if (n < 20 || h[0] != SPI_ESP_MAGIC || h[3] + 20 > n || spi_esp_crc32(ebuf + 16, h[3]) != *(u32 *)(ebuf + 16 + h[3]))
		return;
	frames[h[2] & 15]++;
	if (h[2] == 10 && (esp_mode == 1 || esp_mode == 3)) {
		memset(etx, 0, 256);
		r[0] = 0x31555344u, r[1] = h[1];
		strcpy((char *)&r[27], "0.15.0");
		r[35] = spi_esp_crc32(&r[1], 136) ^ (esp_mode == 3);
		window();
	} else if (h[2] == 5 && esp_mode) {
		memset(etx, 0, 256);
		r[0] = SPI_ESP_SMAGIC, r[1] = h[1], r[3] = 4;
		r[8] = spi_esp_crc32(&r[1], 28) ^ (esp_mode == 3);
		window();
	}
	if (esp_mode == 4)
		win = 0, late_t = (vt + 900000) | 1;
}

static u8 esp_byte(u8 in)
{
	u32 i = epos;

	if (epos < sizeof ebuf)
		ebuf[epos++] = in;
	return win && esp_mode != 4 && i < sizeof etx ? etx[i] : (u8)(esp_none == 2 ? i * 37 + vt : esp_none ? 0xff : 0);
}

static int cs_low(u32 tcr) { return (tcr & 0x40) ? !(tcr & 0x80) : 0; }

static void pump(void)
{
	win_timer();
	if (!running || stuck)
		return;
	while (at < r_mbc) {
		u8 out = 0, in;
		int rx = !(r_tcr & 0x100) || at >= r_mtc;

		if (rx && rxn == 64) return;            /* TP: the clock pauses */
		if (at < r_mtc) {
			if (!txn) return;
			out = txf[0];
			memmove(txf, txf + 1, --txn);
		}
		if (cs_low(r_tcr)) {
			if (win) contention++;
			low_bytes[runner]++;
			in = flash_byte(out);
		} else {
			high_bytes[runner]++;
			in = esp_byte(out);
		}
		if (rx) rxf[rxn++] = in;
		at++;
		sbyte_us += 8.0e6 / 25.0e6;
		if (sbyte_us >= 1) { u32 k = (u32)sbyte_us; vt += k; sbyte_us -= k; }
	}
	running = 0;
	r_tcr &= ~(1u << 31);
}

static u32 sclk(void)
{
	u32 src = s_clk >> 24 & 3, f = src ? 600000000u : 24000000u;
	f = f / (1u << (s_clk >> 16 & 3)) / ((s_clk & 15) + 1);
	return r_ccr & 0x1000 ? f / (2 * ((r_ccr & 255) + 1)) : f >> (r_ccr >> 8 & 15);
}

u32 spiemu_rd(u32 a, u32 size, u32 who)
{
	u32 v = 0, i;

	(void)who;
	if (!(++tick & 7)) vt++;
	pump();
	switch (a) {
	case 0x01c68004: v = r_gcr; r_gcr &= 0x7fffffffu; return v;
	case 0x01c68008: return r_tcr;
	case 0x01c68010: return r_ier;
	case 0x01c68014: return r_isr;
	case 0x01c68018: return r_fcr;
	case 0x01c6801c: return rxn | txn << 16;
	case 0x01c68024: return r_ccr;
	case 0x01c68300:
		if (rxn < size) { sviol++; return 0; }
		for (i = 0; i < size; i++) v |= (u32)rxf[i] << 8 * i;
		rxn -= size;
		memmove(rxf, rxf + size, rxn);
		return v;
	case 0x01c200a0: return s_clk;
	case 0x01c20060: return s_gate;
	case 0x01c202c0: return s_rst;
	case 0x01c20848: return pc_cfg;
	case 0x01c20044: return 0;
	}
	sviol++;
	return 0;
}

void spiemu_wr(u32 a, u32 v, u32 size, u32 who)
{
	u32 i, old;

	if (!(++tick & 7)) vt++;
	pump();
	if (running && a != 0x01c68200 && !(a == 0x01c68004 && v >> 31))
		sviol++;                                /* nothing may change while clocks run */
	switch (a) {
	case 0x01c68004:
		if (v >> 31) { running = 0; r_tcr &= ~(1u << 31); txn = rxn = 0; }
		r_gcr = v; return;
	case 0x01c68008:
		old = r_tcr;
		r_tcr = v;
		if (!(v & 4)) sviol++;                  /* polarity: the chip select would be active while high */
		if (cs_low(v) && !cs_low(old)) { n_sel++; fpos_ = 0; esp_end(); }
		if (v >> 31) {
			if (!(r_gcr & 1) || !(s_clk >> 31) || (v & 0x30) || (v & 3)) sviol++;
			if (cs_low(v) && sclk() > 25000000u) too_fast++;
			if (cs_low(v) != cs_low(old)) sviol++;  /* level and start in one write */
			running = 1, at = 0, runner = who;
		}
		return;
	case 0x01c68010: r_ier = v; return;
	case 0x01c68014: r_isr &= ~v; return;
	case 0x01c68018:
		if (v >> 31) txn = 0;
		if (v & 0x8000) rxn = 0;
		r_fcr = v & ~0x80008000u; return;
	case 0x01c68024: r_ccr = v; return;
	case 0x01c68030: r_mbc = v & 0xffffff; return;
	case 0x01c68034: r_mtc = v & 0xffffff; return;
	case 0x01c68038: r_bcc = v; return;
	case 0x01c68200:
		if (txn + size > 64) { sviol++; return; }
		for (i = 0; i < size; i++) txf[txn++] = (u8)(v >> 8 * i);
		return;
	case 0x01c200a0: s_clk = v; return;
	}
	sviol++;                                    /* pins, gates, resets, PLL: not to be written here */
}

/* The bus as the loader leaves it: the state of the stock firmware (dpos_named.c FUN_40042f00). */
void t_spi(u32 tcr)
{
	r_gcr = 0x83, r_tcr = tcr, r_ier = 0, r_fcr = 0x00400001, r_ccr = 0x1003, s_clk = 0x81000002u, pc_cfg = 0x77773333u;
	s_gate = s_rst = 1u << 20;
	txn = rxn = running = stuck = 0;
	sviol = contention = too_fast = n_sel = 0;
	memset(low_bytes, 0, sizeof low_bytes), memset(high_bytes, 0, sizeof high_bytes), memset(op_n, 0, sizeof op_n);
	win = late_t = epos = 0;
	memset(frames, 0, sizeof frames);
}
void t_flash(const u8 *p, u32 size, u32 wrap, u32 blank, const u8 *jedec, const u8 *sf, u32 sfn, u32 silent, u32 busy)
{
	fl = p, fl_size = size, fl_wrap = wrap, fl_blank = blank, fl_silent = silent, fl_busy = busy;
	memcpy(fl_jedec, jedec, 3);
	memcpy(fl_sfdp, sf, sfn);
	fl_sfdp_n = sfn;
	fl_flips = 0;
}
void t_flip(u32 addr, u32 nth) { fl_flip_at = addr, fl_flips = nth, fl_reads = 0; }
void t_esp(u32 mode, u32 none) { esp_mode = mode, esp_none = none; }
void t_clk(u32 clk, u32 ccr) { s_clk = clk, r_ccr = ccr; }
void t_stuck(u32 on) { stuck = on; }
void t_pins(u32 v) { pc_cfg = v; }
void t_spi_regs(u32 *o) { o[0] = r_gcr, o[1] = r_tcr, o[2] = r_ier, o[3] = r_ccr, o[4] = s_clk, o[5] = r_fcr; }
void t_spi_stats(u32 *o)
{
	o[0] = sviol, o[1] = contention, o[2] = too_fast, o[3] = low_bytes[W_NOR], o[4] = low_bytes[W_ESP], o[5] = high_bytes[W_NOR];
	o[6] = high_bytes[W_ESP], o[7] = n_sel, o[8] = frames[10], o[9] = frames[5], o[10] = frames[11];
}
u32 t_op(u32 i) { return op_n[i]; }
void t_time(u32 us) { vt += us; win_timer(); }

/* ------------------------------------------------------------ the rest */
volatile u32 *host_reg(u32 a) { static volatile u32 z; (void)a; z = 0; return &z; }
int ksnprintf(char *b, u32 n, const char *f, ...)
{
	va_list ap;
	int r;
	va_start(ap, f);
	r = vsnprintf(b, n, f, ap);
	va_end(ap);
	return r;
}
void dcache_clean_invalidate(void *p, u32 n) { (void)p; (void)n; vt += 300; }
static struct fb_info fbi = { 0x41fb8fe8u, 1022, 600, 0x7fc, 1 };
const struct fb_info *fb_info(void) { return &fbi; }
void t_fb(u32 a) { fbi.addr = a; }
u32 bootinfo_pool1_hi(void) { return bi_ok ? BOOTINFO_ADDR : MEM_POOL1_HI; }
void t_used(u32 a, u32 n)
{
	struct bootinfo *b = (struct bootinfo *)bi_buf;
	bi_ok = 1, b->n_used = 1, b->used[0].addr = a, b->used[0].len = n;
}

static u8 fid[2][8];
static u32 fid_n, fid_at;
void t_fpga(const u8 *a, const u8 *b, u32 change_at) { memcpy(fid[0], a, 8), memcpy(fid[1], b, 8); fid_at = change_at, fid_n = 0; }
int fpga_bus_ok(void) { return 1; }
int fpga_bus_acquire(void) { return 0; }
int fpga_r16(u16 addr, u8 *d, u32 n)
{
	if (addr != 1 || n != 8) return -1;
	memcpy(d, fid[++fid_n >= fid_at], 8);
	return 0;
}

/* DRAM at 0x40000000: a file in memory, so that one page can be shown at two addresses (a broken address line). */
static int dfd = -1;
int t_dram(u32 first, u32 alias_to, u32 alias_from)   /* first: nothing of this process may lie there yet */
{
	void *want = (void *)0x40000000ul;

	if (dfd < 0) {
		dfd = memfd_create("dram", 0);
		if (dfd < 0 || ftruncate(dfd, 0x4000000)) return -1;
	}
	if (mmap(want, 0x4000000, PROT_READ | PROT_WRITE, MAP_SHARED | (first ? MAP_FIXED_NOREPLACE : MAP_FIXED), dfd, 0) != want) return -1;
	if (alias_to)
		mmap((void *)(uintptr_t)alias_to, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, dfd, alias_from - 0x40000000u);
	return 0;
}
void t_dram_close(void) { close(dfd); dfd = -1; free(img); img = 0; }
