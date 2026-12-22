/* F1.4-Z: PC model of the CPU's SD/MMC 0 controller and of the card (SD-NAND) for checking the calibration write.
 *
 * What is here:
 *  1. The registers the driver touches (core/sdmmc.c, build -DSDMMC_HOST: RD/WR → sdemu_rd/sdemu_wr): SDC0 0x01C0F000,
 *     CCU (bus clock, reset, module clock), PIO of port F. Values and behaviour — per the V3s datasheet (v3s_ds.txt
 *     12562-12960, 3631, 3799, 4880, 11832-11960) to the extent the driver uses them. The model is STRICTER than the
 *     controller where the driver checks it: the card is silent until PF0…PF5 are in function 2, the bus clock and module
 *     reset are released, and the card clock is enabled by the PRG_CLK command; any write to PIO other than PF_CFG0/PF_PULL0
 *     and any card command outside the needed set is a violation (counters).
 *  2. The card per SD Physical Layer 2.0: states idle/ready/ident/stby/tran, CMD0, CMD8, CMD55+ACMD41 (busy the first 2
 *     times), CMD2, CMD3, CMD9 (CSD 1.0 for SDSC or 2.0 for SDHC), CMD7, CMD16, CMD13, CMD17, CMD24; busy after a write —
 *     several STAR reads. Write failure of the k-th sector (data CRC error, the sector is not written) — to check the
 *     failure paths.
 *  3. Disk image: the file is read into memory, after the actions it is written to another file (the real file is not changed).
 *  4. Stubs of what the core provides on the device: time (virtual: each register read = 1 µs), the loader info block
 *     (SID, app folder), FPGA design USERCODE, battery charge.
 * Built only for the PC (gcc -shared), called from tests/test_caldisk.py via ctypes. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hw.h"
#include "bootinfo.h"
#include "rxcal.h"

/* ------------------------------------------------------------ time and core stubs */
static u32 vt;
u32 time_us(void) { return vt; }
u32 time_ms(void) { return vt / 1000; }
void delay_us(u32 us) { vt += us; }
void wdog_feed(void) {}

static u8 bi_buf[BOOTINFO_SIZE] __attribute__((aligned(4)));
static int bi_ok;
static u32 usercode, batt;
const struct bootinfo *bootinfo(void) { return bi_ok ? (const struct bootinfo *)bi_buf : 0; }
const u8 *bootinfo_cal(u32 *len) { *len = 0; return 0; }
u32 fpga_armed_usercode(void) { return usercode; }
u32 batt_level_guard(void) { return batt; }

void emu_bootinfo(int ok, const u32 sid[4], const char *dir, u32 uc, u32 batt_step)
{
	struct bootinfo *b = (struct bootinfo *)bi_buf;
	memset(bi_buf, 0, sizeof bi_buf);
	bi_ok = ok;
	if (sid) {
		memcpy(b->sid, sid, 16);
		b->flags |= BI_F_SID;
	}
	if (dir)
		strncpy((char *)bi_buf + 272, dir, 16);
	b->fpga_usercode = uc;                        /* 32-bit build number (loader block) */
	usercode = uc & 0xFFFFu;                      /* admitted FPGA design — low 16 bits (fpga_armed_usercode) */
	batt = batt_step;
}

/* ------------------------------------------------------------ image */
static u8 *img;
static u32 nsec;

int emu_load(const char *path)
{
	FILE *f = fopen(path, "rb");
	long n;
	if (!f)
		return -1;
	fseek(f, 0, SEEK_END);
	n = ftell(f);
	fseek(f, 0, SEEK_SET);
	free(img);
	img = malloc(n);
	nsec = (u32)(n / 512);
	if (fread(img, 1, n, f) != (size_t)n) {
		fclose(f);
		return -1;
	}
	fclose(f);
	return 0;
}

int emu_save(const char *path)
{
	FILE *f = fopen(path, "wb");
	if (!f)
		return -1;
	fwrite(img, 512, nsec, f);
	fclose(f);
	return 0;
}

/* ------------------------------------------------------------ controller and card */
enum { IDLE, READY, IDENT, STBY, TRAN, DATA, RCV, PRG };
static u32 sd[0x140 / 4];                     /* SDC0 registers up to 0x13C */
static u32 gate0, rst0, sd0clk, clk_applied, pf_cfg, pf_pull;
static u32 st, rca = 0x4567, app_next, acmd41_n, ocr, sel_card;
static int typ;                               /* 0 SDSC (SD 2.0, CCS 0), 1 SDHC, 2 SD 1.x (CMD8 without a response) */
static u32 fifo[128], fpos, fdir, flba, busy_reads;
static long fail_at = -1;                     /* write failure of the sector with this number (from 0) */
static u32 n_wr, n_rd, n_cmd, viol, bad_cmd, pio_other, cmd_log[4096], n_log, wr_log[65536], n_wlog;

void emu_reset(int type, int pins_left_by_stock)
{
	memset(sd, 0, sizeof sd);
	sd[0x00 / 4] = 0x300;
	sd[0x08 / 4] = 0xFFFFFF40u;
	sd[0x10 / 4] = 0x200;
	sd[0x14 / 4] = 0x200;
	sd[0x3C / 4] = 0x6;
	typ = type;
	gate0 = rst0 = sd0clk = clk_applied = 0;
	pf_cfg = pins_left_by_stock ? 0x07222222u : 0x07373733u;   /* after the stock firmware / reset values (DS 11832) */
	pf_pull = pins_left_by_stock ? 0x5555u & 0x3FFFu : 0x5140u;  /* PF6 in the DS "0x5140" — reset value */
	if (pins_left_by_stock) {
		gate0 = 1u << 8, rst0 = 1u << 8, sd0clk = 0x80000000u;
	}
	st = IDLE;
	app_next = acmd41_n = ocr = sel_card = 0;
	fpos = fdir = busy_reads = 0;
	fail_at = -1;
	n_wr = n_rd = n_cmd = viol = bad_cmd = pio_other = n_log = n_wlog = 0;
	vt = 1000;
}

void emu_fail_write(long k) { fail_at = k; }

void emu_stats(u32 *o)
{
	o[0] = n_wr, o[1] = n_rd, o[2] = n_cmd, o[3] = viol, o[4] = bad_cmd, o[5] = pio_other, o[6] = pf_cfg, o[7] = pf_pull;
	o[8] = gate0, o[9] = rst0, o[10] = sd0clk, o[11] = st, o[12] = n_log, o[13] = n_wlog, o[14] = sd[0x0C / 4], o[15] = sd[0x04 / 4];
}
u32 emu_cmd_log(u32 i) { return i < n_log ? cmd_log[i] : 0xFFFFFFFFu; }
u32 emu_wr_log(u32 i) { return i < n_wlog ? wr_log[i] : 0xFFFFFFFFu; }

static int card_alive(void)
{
	return (gate0 & (1u << 8)) && (rst0 & (1u << 8)) && (sd0clk & 0x80000000u) && (clk_applied & (1u << 16)) &&
	       (pf_cfg & 0x00FFFFFFu) == 0x00222222u && !(sd[0] & (1u << 5)) /* DMA not enabled */;
}

static void csd(u32 r[4])
{
	memset(r, 0, 16);
	if (typ == 1) {                           /* CSD 2.0: C_SIZE = sectors / 1024 − 1, bits [69:48] */
		u32 c = nsec / 1024 - 1;
		r[3] = 1u << 30;
		r[2] = (9u << 16) | ((c >> 16) & 0x3F);
		r[1] = (c & 0xFFFF) << 16;
	} else {                                  /* CSD 1.0: READ_BL_LEN 9, C_SIZE_MULT 7 (×512), C_SIZE = sectors/512 − 1 */
		u32 c = nsec / 512 - 1;
		r[2] = (9u << 16) | ((c >> 2) & 0x3FF);
		r[1] = ((c & 3) << 30) | (7u << 15);
	}
}

static u32 r1(void) { return st << 9 | 0x100 /* READY_FOR_DATA */; }

static void command(u32 v)
{
	u32 idx = v & 63, arg = sd[0x1C / 4], app = app_next, R = 0;
	u32 *ris = &sd[0x38 / 4], *resp = &sd[0x20 / 4];
	int no_resp = 0;

	if (v & (1u << 21)) {                     /* PRG_CLK */
		clk_applied = sd[0x04 / 4];
		sd[0x18 / 4] = v & ~(1u << 31);
		return;
	}
	n_cmd++;
	if (n_log < 4096)
		cmd_log[n_log++] = (app ? 0x100 : 0) | idx;
	app_next = 0;
	sd[0x18 / 4] = v & ~(1u << 31);
	if (!card_alive()) {
		*ris |= (1u << 8) | (1u << 2);       /* response timeout */
		return;
	}
	switch (app ? 0x100 | idx : idx) {
	case 0: st = IDLE; acmd41_n = 0; no_resp = 1; break;
	case 8: if (typ == 2 || st != IDLE) no_resp = 1; else R = arg & 0xFFF; break;
	case 55: app_next = 1; R = r1() | 0x20; break;
	case 0x100 | 41:
		if (st != IDLE && st != READY) { no_resp = 1; break; }
		if (++acmd41_n >= 3) {
			ocr = 0x80FF8000u | (typ == 1 && (arg & 0x40000000u) ? 0x40000000u : 0);
			st = READY;
		} else
			ocr = 0x00FF8000u;
		R = ocr;
		break;
	case 2: if (st != READY) { no_resp = 1; break; } st = IDENT; resp[0] = 0x11, resp[1] = 0x22, resp[2] = 0x33, resp[3] = 0x44; break;
	case 3: if (st != IDENT && st != STBY) { no_resp = 1; break; } st = STBY; R = rca << 16 | 0x0500; break;
	case 9: if (st != STBY || arg >> 16 != rca) { no_resp = 1; break; } csd(resp); break;
	case 7:
		if (arg >> 16 == rca && st == STBY) { st = TRAN; sel_card = 1; R = r1(); }
		else if (arg == 0) { if (st == TRAN) st = STBY; sel_card = 0; no_resp = 1; }
		else no_resp = 1;
		break;
	case 16: R = st == TRAN && arg == 512 ? r1() : r1() | (1u << 29); break;
	case 13: R = arg >> 16 == rca ? r1() : 0; if (arg >> 16 != rca) no_resp = 1; break;
	case 17: case 24: {
		u32 lba = typ == 1 ? arg : arg / 512;
		int bad = st != TRAN || (typ != 1 && arg % 512) || lba >= nsec || sd[0x10 / 4] != 512 || sd[0x14 / 4] != 512 ||
		          !(v & (1u << 9)) || !!(v & (1u << 10)) != (idx == 24);
		if (bad) {
			viol++;
			R = r1() | (1u << 31);
			*ris |= (1u << 9);               /* no data: data timeout */
			break;
		}
		R = r1();
		flba = lba, fpos = 0, fdir = idx == 17 ? 1 : 2;
		if (fdir == 1) {
			memcpy(fifo, img + (size_t)lba * 512, 512);
			n_rd++;
		}
		break;
	}
	default: bad_cmd++; no_resp = 1; break;
	}
	if (no_resp && (v & (1u << 6)))
		*ris |= (1u << 8);                   /* a response was expected — timeout */
	if (!no_resp && idx != 2 && idx != 9)
		resp[0] = R;
	*ris |= 1u << 2;
}

u32 sdemu_rd(u32 a)
{
	vt++;
	if (a == 0x01C20060u) return gate0;
	if (a == 0x01C202C0u) return rst0;
	if (a == 0x01C20088u) return sd0clk;
	if (a == 0x01C208B4u) return pf_cfg;
	if (a == 0x01C208D0u) return pf_pull;
	if (a == 0x01C0F200u) {                   /* FIFO */
		if (fdir != 1 || fpos >= 128) { viol++; return 0; }
		u32 w = fifo[fpos++];
		if (fpos == 128) { sd[0x38 / 4] |= 1u << 3; fdir = 0; }
		return w;
	}
	if (a >= 0x01C0F000u && a < 0x01C0F140u) {
		u32 o = a - 0x01C0F000u, v = sd[o / 4];
		if (o == 0x3C) {
			v = 0;
			if (!(fdir == 1 && fpos < 128))
				v |= 1u << 2;                 /* FIFO empty */
			if (busy_reads) { busy_reads--; v |= 1u << 9; }
		}
		return v;
	}
	viol++;
	return 0;
}

void sdemu_wr(u32 a, u32 v)
{
	vt++;
	if (a == 0x01C20060u) { gate0 = v; return; }
	if (a == 0x01C202C0u) { rst0 = v; return; }
	if (a == 0x01C20088u) { sd0clk = v; return; }
	if (a == 0x01C208B4u) { if ((v ^ pf_cfg) & 0xFF000000u) viol++; pf_cfg = v; return; }   /* PF6 and above — do not change */
	if (a == 0x01C208D0u) { if ((v ^ pf_pull) & 0xFFFFF000u) viol++; pf_pull = v; return; }
	if (a >= 0x01C20800u && a < 0x01C20C00u) { pio_other++; return; }
	if (a == 0x01C0F200u) {
		if (fdir != 2 || fpos >= 128) { viol++; return; }
		fifo[fpos++] = v;
		if (fpos == 128) {
			if (fail_at >= 0 && (long)n_wr == fail_at) {
				sd[0x38 / 4] |= 1u << 7;      /* data CRC: the card did not accept the sector */
			} else {
				memcpy(img + (size_t)flba * 512, fifo, 512);
				if (n_wlog < 65536)
					wr_log[n_wlog++] = flba;
				busy_reads = 3;
				sd[0x38 / 4] |= 1u << 3;
			}
			n_wr++;
			fdir = 0;
		}
		return;
	}
	if (a >= 0x01C0F000u && a < 0x01C0F140u) {
		u32 o = a - 0x01C0F000u;
		if (o == 0x38) { sd[o / 4] &= ~v; return; }          /* writing 1 — clear */
		if (o == 0x00) {
			if (v & 7u) { fpos = 0; fdir = 0; sd[0x38 / 4] = 0; }
			sd[0] = v & ~7u;
			return;
		}
		if (o == 0x18) { sd[o / 4] = v; if (v & (1u << 31)) command(v); return; }
		if (o >= 0x20 && o <= 0x2C) { viol++; return; }       /* responses — read only */
		sd[o / 4] = v;
		return;
	}
	viol++;
}
