/* Calibration: Restore (calrestore.h).  No registers here. */
#include "calrestore.h"
#include "nor_wr.h"
#include "bkdisk.h"
#include "sv_sd.h"
#include "ff.h"

#define SLICE_US     20000u
#define BUS_WAIT_MS  10000u                     /* the flash bus stays taken longer than this: give up */
#define IDLE_MS      1000u                      /* W25Q16JV: sector erase at most 400 ms */
#define TRIES        2u
#define CHUNK        32768u                     /* flash bytes per step: 10.5 ms */

enum { S_IDLE,
	L_FLASH, L_DIR, L_HEAD, L_FILE,             /* the list */
	R_FILE, R_READ1, R_READ2, R_DIR, R_FIND, R_COPY, R_SAVE,       /* before the first erase */
	W_NEXT, W_READY, W_ERASE, W_BLANK, W_PAGES, W_CHECK, W_FINAL };

static struct cr_env env;
static u32 ready;                               /* cr_init() succeeded */
static u32 st;
static const char *why = "";

static u8 *file, *cur;                          /* both: header and data, as in a CALnnn.BIN */
static u8 buf[NOR_WR_SECTOR] ALIGNED(4), head[CAL_HDR_BYTES] ALIGNED(4);

static FATFS fs;
static FIL fil;
static u32 vol, fil_open;                       /* the volume is mounted here; fil is open */
static u32 pos, bus_t, bus_wait;

static struct cr_file lst[CR_FILES];
static u16 lnum[CR_FILES];
static u32 nlst, li, autos, second;
static u8 have[1000 / 8];                       /* numbers of the CALnnn.BIN in the folder */
static u32 num;                                 /* the number looked at, going down */
static u32 cmp_num;                             /* R_FIND: the file being compared, 0 = none */

static struct { u32 sector, tries, hit, page, t0, changed, todo, done; } w;
static int fstate, save_err;
static char copy[13];

/* ---------------------------------------------------------------- small things */
int cr_busy(void) { return st != S_IDLE; }
int cr_changed(void) { return (int)w.changed; }
int cr_file_state(void) { return fstate; }
int cr_save_error(void) { return save_err; }
const char *cr_copy_name(void) { return copy; }
const char *cr_why(void) { return why; }
u32 cr_files(const struct cr_file **f) { *f = lst; return st >= L_FLASH && st <= L_FILE ? 0 : nlst; }

int cr_phase(void)
{
	return st >= W_NEXT ? CRP_WRITE : st == R_COPY || st == R_SAVE ? CRP_SAVE : st >= R_FILE ? CRP_CHECK : CRP_NONE;
}

static u32 le32(const u8 *p) { return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }
static void put32(u8 *p, u32 v) { p[0] = (u8)v, p[1] = (u8)(v >> 8), p[2] = (u8)(v >> 16), p[3] = (u8)(v >> 24); }

static u32 crc32(const u8 *p, u32 n)
{
	u32 c = ~0u, k;

	while (n--)
		for (c ^= *p++, k = 0; k < 8; k++)
			c = c & 1 ? c >> 1 ^ 0xEDB88320u : c >> 1;
	return ~c;
}

static void vol_close(void)
{
	if (fil_open)
		f_close(&fil);
	if (vol) {
		f_mount(0, "", 0);
		sv_sd_down();
	}
	fil_open = vol = 0;
}

static int end(int e, const char *text)
{
	vol_close();
	st = S_IDLE;
	why = text;
	return e;
}

static int vol_open(void)
{
	if (vol)
		return 0;
	vol = 1;
	if (sv_sd_up() == SDE_OK && f_mount(&fs, "", 1) == FR_OK)
		return 0;
	vol_close();
	return -1;
}

/* ---------------------------------------------------------------- the file */
static u8 *data(u8 *f) { return f + CAL_HDR_BYTES; }
static u32 off(u32 sector) { return nor_wr_addr(sector) - CAL_ADDR; }

/* The header alone.  The serial number decides whose file it is, so it is looked at only after the checksum. */
static int check_head(const u8 *h)
{
	u32 i;

	if (memcmp(h, "DPOSCAL1", 8) || crc32(h, 508) != le32(h + 508) || le32(h + 8) != 1 || le32(h + 12) != CAL_HDR_BYTES ||
	    le32(h + 36) != CAL_ADDR || le32(h + 40) != CAL_BYTES)
		return CRF_DAMAGED;
	for (i = 0; i < 4; i++)
		if (le32(h + 16 + 4 * i) != env.sid[i])
			return CRF_OTHER_DEVICE;
	return memcmp(h + 32, env.nor->jedec, 3) ? CRF_OTHER_CHIP : CRF_OK;
}

static int empty(const u8 *d, u32 n)
{
	u32 i;

	if (d[0] != 0xff && d[0] != 0)
		return 0;
	for (i = 1; i < n && d[i] == d[0]; i++)
		;
	return i == n;
}

static int sum_ok(u8 *f)
{
	u8 s[32];

	sv_sha256(data(f), CAL_BYTES, s);
	return !memcmp(s, f + 80, 32);
}

static int check_file(u8 *f)
{
	static const struct { u32 a, n; } blk[5] = {
		{ 0x1EB000u, 0x1000u }, { 0x1EC000u, 0x4000u }, { 0x1F0000u, 0x2000u }, { 0x1F2000u, 0x1000u }, { 0x1FB000u, 0x5000u } };
	int r = check_head(f);
	u32 i;

	if (r)
		return r;
	if (!sum_ok(f))
		return CRF_DAMAGED;
	for (i = 0; i < 5; i++)
		if (empty(data(f) + (blk[i].a - CAL_ADDR), blk[i].n))
			return CRF_EMPTY;
	return CRF_OK;
}

static int same_cal(u8 *f, u8 *g)
{
	u32 i;

	for (i = 0; i < NOR_WR_SECTORS; i++)
		if (memcmp(data(f) + off(i), data(g) + off(i), NOR_WR_SECTOR))
			return 0;
	return 1;
}

static int other_fw(const u8 *h)
{
	u32 i, any = 0;

	for (i = 0; env.fw_sum && i < 9; i++) {
		if (le32(h + 44 + 4 * i) != env.fw_sum[i])
			return 1;
		any |= env.fw_sum[i];
	}
	return !any;
}

/* 0 open, with the right length; 1 the file is not usable */
static int file_open(const char *name)
{
	char path[24];

	ksnprintf(path, sizeof path, "/BACKUP/%s", name);
	if (!bkg_permit(BKO_READ, path, 0) || f_open(&fil, path, FA_READ) != FR_OK)
		return 1;
	fil_open = 1;
	pos = 0;
	if (f_size(&fil) == CR_FILE_BYTES)
		return 0;
	f_close(&fil);
	fil_open = 0;
	return 1;
}

static int file_read(u8 *to, u32 n)
{
	UINT br;

	return f_read(&fil, to, n, &br) != FR_OK || br != n;
}

static void file_done(void)
{
	f_close(&fil);
	fil_open = 0;
}

/* One slice of the open file: to `file`, or compared with `ref`.  1 more, 0 the end, -1 read error, -2 different */
static int file_slice(u8 *ref)
{
	u32 t0 = time_us();

	while (pos < CR_FILE_BYTES) {
		if ((u32)(time_us() - t0) >= SLICE_US)
			return 1;
		if (file_read(ref ? buf : file + pos, 512))
			return -1;
		if (ref && pos >= CAL_HDR_BYTES && memcmp(buf, ref + pos, 512))
			return -2;
		pos += 512;
	}
	return 0;
}

static void num_name(char out[13], u32 n) { ksnprintf(out, 13, "CAL%03u.BIN", n); }

/* The numbers in use.  FatFs gives names as they were written, also in small letters, and finds them in any case. */
static int folder(void)
{
	static DIR d;
	static FILINFO fi;
	const char *n = fi.fname;
	FRESULT r;

	memset(have, 0, sizeof have);
	num = 1000;
	if (vol_open() || !bkg_permit(BKO_LIST, "/BACKUP", 0))
		return -1;
	r = f_opendir(&d, "/BACKUP");
	if (r == FR_NO_PATH || r == FR_NO_FILE)
		return 0;
	if (r != FR_OK)
		return -1;
	while ((r = f_readdir(&d, &fi)) == FR_OK && n[0]) {
		u32 k = fi.fattrib & AM_DIR ? 0 : bk_file_num(n, BKK_CAL);

		if (k)
			have[k >> 3] |= (u8)(1u << (k & 7u));
	}
	f_closedir(&d);
	return r == FR_OK ? 0 : -1;
}

/* the next lower number in use, 0 = no more */
static u32 next_num(void)
{
	while (num > 1) {
		num--;
		if (have[num >> 3] & (1u << (num & 7u)))
			return num;
	}
	return num = 0;
}

/* ---------------------------------------------------------------- the flash */
/* A call that needs the bus answered "taken".  1 try again later, 0 waited too long. */
static int bus_later(void)
{
	if (!bus_wait) {
		bus_wait = 1;
		bus_t = time_ms();
	}
	if ((u32)(time_ms() - bus_t) <= BUS_WAIT_MS)
		return 1;
	bus_wait = 0;
	return 0;
}

/* One chunk of the calibration area from pos, to `to` or compared with ref.
 * 1 more, 0 the end, 2 the bus is taken, -1 error, -2 different */
static int flash_slice(u8 *to, const u8 *ref)
{
	u32 n = CAL_BYTES - pos, k;
	int r;

	if (n > CHUNK)
		n = CHUNK;
	if (nor_open())
		return bus_later() ? 2 : -1;
	bus_wait = 0;
	if (to) {
		r = nor_read(CAL_ADDR + pos, to + pos, n);
	} else {
		for (r = 0, k = 0; k < n && !r; k += sizeof buf) {
			r = nor_read(CAL_ADDR + pos + k, buf, sizeof buf);
			if (!r && memcmp(buf, ref + pos + k, sizeof buf))
				r = -2;
		}
	}
	nor_close();
	if (r)
		return r == -2 ? -2 : -1;
	pos += n;
	return pos < CAL_BYTES;
}

/* The chip on which writing is allowed, with no doubt about its size: on a smaller chip the addresses would wrap round to the
 * firmware. */
static int chip_ok(const struct nor_info *i)
{
	return nor_wr_chip(i->jedec) && i->jedec_bytes == 0x200000u && i->bytes == 0x200000u &&
	       (!i->sfdp_bytes || i->sfdp_bytes == 0x200000u) && (!i->wrap_bytes || i->wrap_bytes == 0x200000u) &&
	       !i->undetermined && !i->incomplete && !i->silent;
}

/* ---------------------------------------------------------------- start */
int cr_init(const struct cr_env *e)
{
	if (st != S_IDLE)
		return CRE_BUSY;
	ready = 0;
	nlst = 0;
	if (!e || !e->sid || !e->nor || !e->work || ((u32)(unsigned long)e->work & 3u) || e->work_cap < CR_WORK_BYTES)
		return CRE_BUSY;
	if (!chip_ok(e->nor) || !(e->sid[0] | e->sid[1] | e->sid[2] | e->sid[3]))  /* without a number no file is provably ours */
		return CRE_CHIP;
	env = *e;
	file = e->work;
	cur = e->work + CR_FILE_BYTES;
	ready = 1;
	return CRE_OK;
}

/* ---------------------------------------------------------------- the list */
int cr_list_begin(void)
{
	if (!ready || st != S_IDLE || bk_busy())
		return CRE_BUSY;
	why = "";
	memset(lst, 0, sizeof lst);
	nlst = li = autos = second = pos = bus_wait = 0;
	st = L_FLASH;
	return CRE_OK;
}

/* Choose the files by their headers.  First round: all but the older automatic copies; second round: these, if places are left. */
static int list_head(void)
{
	u32 t0 = time_us(), n, i, automatic;
	int s;

	do {
		if (nlst == CR_FILES || !(n = next_num())) {
			if (nlst < CR_FILES && !second) {
				second = 1;
				num = 1000;
				continue;
			}
			return 0;
		}
		for (i = 0; i < nlst && lnum[i] != n; i++)
			;
		if (i < nlst)
			continue;
		num_name(lst[nlst].name, n);
		s = CRF_DAMAGED;
		automatic = 0;
		if (!file_open(lst[nlst].name)) {
			if (!file_read(head, sizeof head)) {
				s = check_head(head);
				automatic = s == CRF_OK && le32(head + CR_MARK_AT) == CR_MARK_AUTO;
			}
			file_done();
		}
		if (automatic && autos && !second)
			continue;
		autos += automatic;
		for (i = nlst++; i && lnum[i - 1] < n; i--) {       /* newest first */
			struct cr_file t = lst[i];

			lst[i] = lst[i - 1];
			lst[i - 1] = t;
			lnum[i] = lnum[i - 1];
		}
		lnum[i] = (u16)n;
		lst[i].state = (u8)s;
		lst[i].automatic = (u8)automatic;
	} while ((u32)(time_us() - t0) < SLICE_US);
	return 1;
}

int cr_list_step(u32 *done, u32 *total)
{
	int r;

	*done = *total = 0;
	switch (st) {
	case L_FLASH:                               /* the current calibration, for "Same as current" */
		r = flash_slice(data(cur), 0);
		if (r < 0)
			return end(CRE_READ, "the calibration cannot be read");
		if (!r)
			st = L_DIR;
		break;
	case L_DIR:
		if (folder())
			return end(CRE_DISK, "the folder BACKUP cannot be read");
		st = L_HEAD;
		break;
	case L_HEAD:
		if (!list_head())
			st = L_FILE;
		break;
	case L_FILE:
		if (!fil_open) {
			while (li < nlst && lst[li].state != CRF_OK)
				li++;
			if (li == nlst)
				return end(CRE_OK, "");
			if (file_open(lst[li].name)) {
				lst[li].state = CRF_DAMAGED;
				break;
			}
		}
		r = file_slice(0);
		if (r > 0)
			break;
		file_done();
		lst[li].state = (u8)(r ? CRF_DAMAGED : check_file(file));
		if (lst[li].state == CRF_OK) {
			lst[li].same = (u8)same_cal(file, cur);
			lst[li].other_fw = (u8)other_fw(file);
		}
		li++;
		break;
	default:
		return CRE_BUSY;
	}
	*done = li, *total = nlst;
	return 1;
}

/* ---------------------------------------------------------------- the restore */
int cr_start(const char *name)
{
	u32 i;

	if (!ready || st != S_IDLE || bk_busy() || !name)
		return CRE_BUSY;
	why = "";
	memset(&w, 0, sizeof w);
	copy[0] = 0;
	save_err = BKE_OK;
	bus_wait = 0;
	cmp_num = 0;
	fstate = CRF_DAMAGED;
	for (i = 0; i < 3 && name[i] == "CAL"[i]; i++)
		;
	if (i < 3)
		return end(CRE_FILE, "not a calibration file");
	if (vol_open())
		return end(CRE_DISK, "the disk does not start");
	if (file_open(name))
		return end(CRE_FILE, "the file is missing or has a wrong length");
	st = R_FILE;
	return CRE_OK;
}

int cr_abort(void)
{
	if (st >= W_NEXT)
		return CRE_BUSY;
	if (st == R_SAVE)
		bk_abort();
	if (st != S_IDLE)
		end(0, "stopped");
	return CRE_OK;
}

static int batt_bad(u32 pct) { return pct < CR_BATT_MIN || pct > 100; }         /* above 100: not measured */

static void make_copy(void)
{
	struct cal_meta m;
	u32 i;

	memset(&m, 0, sizeof m);
	for (i = 0; i < 4; i++)
		m.sid[i] = env.sid[i];
	memcpy(m.jedec, env.nor->jedec, 3);
	for (i = 0; env.fw_sum && i < 9; i++)
		m.fw_sum[i] = env.fw_sum[i];
	cal_header_build(cur, &m, data(cur));
	put32(cur + CR_MARK_AT, CR_MARK_AUTO);
	put32(cur + 508, crc32(cur, 508));
}

/* Is there a file of this device with the data of `cur`?  2 more, 1 found, 0 no */
static int find_copy(void)
{
	u32 t0 = time_us(), n;
	int r;

	if (cmp_num) {
		r = file_slice(cur);
		if (r > 0)
			return 2;
		file_done();
		if (!r) {
			num_name(copy, cmp_num);
			return 1;
		}
		cmp_num = 0;
	}
	while ((n = next_num())) {
		char name[13];

		num_name(name, n);
		if (!file_open(name)) {
			if (!file_read(head, sizeof head) && check_head(head) == CRF_OK && !memcmp(head + 80, cur + 80, 32)) {
				pos = sizeof head;
				cmp_num = n;
				return 2;
			}
			file_done();
		}
		if ((u32)(time_us() - t0) >= SLICE_US)
			return 2;
	}
	return 0;
}

/* An attempt on the current sector failed.  Another one, or the end. */
static int again(const char *text)
{
	if (++w.tries >= TRIES)
		return end(CRE_WRITE, text);
	w.t0 = time_ms();
	st = W_READY;
	return 1;
}

/* Answer of nor_wr_*: 0 go on, 1 the bus is taken, come back, -1 the attempt failed */
static int took(int r)
{
	if (r == NWE_BUS && bus_later())
		return 1;
	bus_wait = 0;
	return r < 0 ? -1 : 0;
}

/* The chip is not working any more.  1 idle, 0 not yet, -1 too long or no answer */
static int idle(void)
{
	u32 t0 = time_us();
	int r, t;

	do {
		r = nor_wr_busy();
		if ((t = took(r)))
			return t < 0 ? -1 : 0;
		if (!r)
			return 1;
		if ((u32)(time_ms() - w.t0) > IDLE_MS)
			return -1;
		delay_us(200);
	} while ((u32)(time_us() - t0) < SLICE_US);
	return 0;
}

/* The sector in the flash, into buf.  0, 1 the bus is taken, -1 */
static int sector_read(void)
{
	int r;

	if (nor_open())
		return bus_later() ? 1 : -1;
	bus_wait = 0;
	r = nor_read(nor_wr_addr(w.sector), buf, sizeof buf);
	nor_close();
	return r ? -1 : 0;
}

static int write_step(void)
{
	const u8 *want = data(file) + (w.sector < NOR_WR_SECTORS ? off(w.sector) : 0);
	u32 t0 = time_us(), i;
	int r;

	switch (st) {
	case W_NEXT:
		while (w.sector < NOR_WR_SECTORS && !memcmp(data(file) + off(w.sector), data(cur) + off(w.sector), NOR_WR_SECTOR))
			w.sector++;
		w.tries = w.hit = 0;
		w.t0 = time_ms();
		pos = 0;
		st = w.sector < NOR_WR_SECTORS ? W_READY : W_FINAL;
		return 1;
	case W_READY:                               /* also after a failed attempt: let the chip finish first */
		r = idle();
		if (r < 0)
			return end(CRE_WRITE, "the flash does not become idle");
		if (!r)
			return 1;
		r = nor_wr_erase(w.sector);
		if (!w.hit && (r == NWE_OK || r == NWE_XFER))       /* after a broken transfer the chip may have obeyed */
			w.hit = 1, w.changed++;
		if ((r = took(r)) > 0)
			return 1;
		if (r < 0)
			return again("the flash refused an erase");
		w.t0 = time_ms();
		st = W_ERASE;
		return 1;
	case W_ERASE:
		r = idle();
		if (r < 0)
			return again("an erase did not finish");
		if (r)
			st = W_BLANK;
		return 1;
	case W_BLANK:
		if ((r = sector_read()) > 0)
			return 1;
		if (r < 0 || buf[0] != 0xff || !empty(buf, sizeof buf))
			return again("a sector is not blank after the erase");
		w.page = 0;
		st = W_PAGES;
		return 1;
	case W_PAGES:
		while (w.page < NOR_WR_PAGES && (u32)(time_us() - t0) < SLICE_US) {
			const u8 *p = want + w.page * NOR_WR_PAGE;

			if (p[0] != 0xff || !empty(p, NOR_WR_PAGE)) {
				if ((r = took(nor_wr_page(w.sector, w.page, p))) > 0)
					return 1;
				if (r < 0)
					return again("a page was not written");
			}
			w.page++;
		}
		if (w.page == NOR_WR_PAGES)
			st = W_CHECK;
		return 1;
	case W_CHECK:
		if ((r = sector_read()) > 0)
			return 1;
		if (r < 0 || memcmp(buf, want, sizeof buf))
			return again("a sector reads back wrong");
		w.done++;
		w.sector++;
		st = W_NEXT;
		return 1;
	default:                                    /* W_FINAL: the whole area; cur now holds what must be there */
		if (!pos)
			for (i = 0; i < NOR_WR_SECTORS; i++)
				memcpy(data(cur) + off(i), data(file) + off(i), NOR_WR_SECTOR);
		r = flash_slice(0, data(cur));
		if (r < 0)
			return end(CRE_WRITE, r == -2 ? "the calibration area reads back wrong" : "the calibration cannot be read back");
		if (r)
			return 1;
		return sum_ok(file) ? end(CRE_OK, "") : end(CRE_WRITE, "the work memory was changed");  /* else the flash was compared with wrong data */
	}
}

int cr_step(u32 batt_pct, u32 *done_kb, u32 *total_kb)
{
	u32 d, t, i;
	int r = 0, ver;

	switch (st) {
	case R_FILE:
		if (batt_bad(batt_pct)) {
			r = end(CRE_BATT, "battery too low");
			break;
		}
		if ((r = file_slice(0)) > 0)
			break;
		file_done();
		fstate = r ? CRF_DAMAGED : check_file(file);
		if (fstate != CRF_OK) {
			r = end(CRE_FILE, "the file cannot be used");
			break;
		}
		vol_close();
		pos = 0;
		st = R_READ1;
		r = 1;
		break;
	case R_READ1:
	case R_READ2:
		r = st == R_READ1 ? flash_slice(data(cur), 0) : flash_slice(0, data(cur));
		if (r < 0) {
			r = end(CRE_READ, r == -2 ? "two reads of the calibration differ" : "the calibration cannot be read");
			break;
		}
		if (!r) {
			pos = 0;
			if (st == R_READ1) {
				st = R_READ2;
			} else {
				for (i = 0; i < NOR_WR_SECTORS; i++)
					w.todo += memcmp(data(file) + off(i), data(cur) + off(i), NOR_WR_SECTOR) != 0;
				if (!w.todo) {
					r = end(CRE_OK, "nothing to write");
					break;
				}
				make_copy();
				st = R_DIR;
			}
		}
		r = 1;
		break;
	case R_DIR:
		if (folder()) {
			r = end(CRE_DISK, "the folder BACKUP cannot be read");
			break;
		}
		st = R_FIND;
		r = 1;
		break;
	case R_FIND:
		r = find_copy();
		if (r != 2) {
			vol_close();
			st = r ? W_NEXT : R_COPY;
		}
		r = 1;
		break;
	case R_COPY: {
		struct bk_part p = { cur, CR_FILE_BYTES };

		if ((save_err = bk_save_begin(BKK_CAL, &p, 1, 0))) {
			r = end(CRE_SAVE, bk_why());
			break;
		}
		st = R_SAVE;
		r = 1;
		break;
	}
	case R_SAVE:
		r = bk_save_step(&d, &t, &ver);
		if (r < 0) {
			save_err = r;
			r = end(CRE_SAVE, bk_why());
		} else if (!r) {
			memcpy(copy, bk_name(), sizeof copy);
			st = W_NEXT;
			r = 1;
		}
		break;
	case S_IDLE:
	case L_FLASH:
	case L_DIR:
	case L_HEAD:
	case L_FILE:
		r = CRE_BUSY;
		break;
	default:
		/* the last look before the first erase: the battery, and that nobody touched the two buffers meanwhile */
		if (st == W_NEXT && !w.sector && !w.changed) {
			if (batt_bad(batt_pct)) {
				r = end(CRE_BATT, "battery too low");
				break;
			}
			if (!sum_ok(file) || !sum_ok(cur)) {
				r = end(CRE_READ, "the work memory was changed");
				break;
			}
		}
		r = write_step();
		break;
	}
	*done_kb = w.done * (NOR_WR_SECTOR / 1024u);
	*total_kb = w.todo * (NOR_WR_SECTOR / 1024u);
	return r;
}
