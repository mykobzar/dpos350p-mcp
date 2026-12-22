/* Writing the calibration file — the executor of Ch-013 §9 per F1.4-Z (2026-12-03); description — caldisk.h.
 * Layers: rxcal_dev.c (file name = chip SID + build number, charge, RXCAL only) → this file: the limiter cdg_permit before
 * every f_open / f_unlink, then FatFs (ff/ff.c) → diskio right here (no writes below the FAT of the volume) → sdmmc.c (SDC0).
 * Replacement — as the installer does it (mcpscope/loader/src/ldr_files.c copy_checked + file_rename): the file is opened truncated,
 * copy .new, close, read back and compare length and CRC-32; on mismatch — one more attempt; then delete .new.
 * The window during replacement (file truncated and not yet fully written) is acceptable: the app sees a corrupted file by its CRC (rxcal.c,
 * "not calibrated"), and the calibration is done again. File times — as the stock firmware's (get_fattime = 0x53756000). */
#include "caldisk.h"
#include "sdmmc.h"
#include "ff.h"
#include "diskio.h"

#define PATH_MAX_CD 72

static FATFS cd_fs;
static FIL f_src, f_dst;
static u8 cbuf[2048] ALIGNED(4);
static u8 bounce[512] ALIGNED(4);
static char p_main[PATH_MAX_CD], p_new[PATH_MAX_CD + 4];
static u32 bound, act, refusals, mounted, refused_now;
static const char *why = "";

u32 caldisk_refusals(void) { return refusals; }
const char *caldisk_why(void) { return why; }

/* ---------------------------------------------------------------- limiter */
static int s_eq(const char *a, const char *b)
{
	while (*a && *a == *b)
		a++, b++;
	return *a == *b;
}

static int up_hex(char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'); }

int cdg_permit(u32 a, u32 op, const char *path)
{
	int is_new, is_main;

	if (!bound || !path)
		return 0;
	is_new = s_eq(path, p_new);
	is_main = s_eq(path, p_main);
	switch (a) {
	case CDA_WRITE_NEW:  return is_new && op == CDO_OPEN_CREATE;
	case CDA_READ_NEW:   return is_new && op == CDO_OPEN_READ;
	case CDA_REPLACE:    return (is_new && (op == CDO_OPEN_READ || op == CDO_UNLINK)) ||
	                            (is_main && (op == CDO_OPEN_CREATE || op == CDO_OPEN_READ));
	case CDA_REMOVE_NEW: return is_new && op == CDO_UNLINK;
	default:             return 0;
	}
}

static FRESULT g_open(FIL *f, const char *path, u32 op)
{
	refused_now = 0;
	if (!cdg_permit(act, op, path)) {
		refused_now = 1;
		refusals++;
		why = "refused by the guard (path or action)";
		return FR_DENIED;
	}
	return f_open(f, path, op == CDO_OPEN_READ ? FA_READ : FA_WRITE | FA_CREATE_ALWAYS);
}

static FRESULT g_unlink(const char *path)
{
	refused_now = 0;
	if (!cdg_permit(act, CDO_UNLINK, path)) {
		refused_now = 1;
		refusals++;
		why = "refused by the guard (path or action)";
		return FR_DENIED;
	}
	return f_unlink(path);
}

static char *cat(char *d, const char *s, const char *end)
{
	while (*s && d < end)
		*d++ = *s++;
	*d = 0;
	return d;
}

void caldisk_unbind(void)
{
	bound = 0;
	p_main[0] = p_new[0] = 0;
}

int caldisk_bind(const char *dir, const char *rel)
{
	static const char pre[] = "CAL/", suf[] = ".cal";
	u32 i, n;
	char *d;

	caldisk_unbind();
	for (n = 0; dir && dir[n]; n++)
		if (n >= 8 || !((dir[n] >= 'A' && dir[n] <= 'Z') || (dir[n] >= '0' && dir[n] <= '9') || dir[n] == '_'))
			goto bad;
	if (n == 0 || !rel)
		goto bad;
	for (i = 0; i < 4; i++)
		if (rel[i] != pre[i])
			goto bad;
	for (i = 4; i < 36; i++)
		if (!up_hex(rel[i]))
			goto bad;
	if (rel[36] != '_')
		goto bad;
	for (i = 37; i < 45; i++)
		if (!up_hex(rel[i]))
			goto bad;
	for (i = 0; i < 5; i++)                       /* ".cal" and the string end: the name is 49 characters with "CAL/" (45 without) */
		if (rel[45 + i] != suf[i])
			goto bad;
	d = cat(p_main, "/apps/", p_main + PATH_MAX_CD - 1);
	d = cat(d, dir, p_main + PATH_MAX_CD - 1);
	d = cat(d, "/", p_main + PATH_MAX_CD - 1);
	cat(d, rel, p_main + PATH_MAX_CD - 1);
	d = cat(p_new, p_main, p_new + PATH_MAX_CD + 3);
	cat(d, ".new", p_new + PATH_MAX_CD + 3);
	bound = 1;
	return CD_OK;
bad:
	refusals++;
	why = "not the calibration file of this app (name refused)";
	return CD_PATH;
}

/* ---------------------------------------------------------------- session: card, volume */
static int begin(u32 a)
{
	if (!bound) {
		why = "no file bound";
		return CD_PATH;
	}
	act = a;
	if (sdmmc_init() != SDE_OK) {
		why = "disk (SDC0) did not start";
		sdmmc_end();
		act = CDA_NONE;
		return CD_DISK;
	}
	if (f_mount(&cd_fs, "", 1) != FR_OK) {
		why = "FAT volume not mounted";
		sdmmc_end();
		act = CDA_NONE;
		return CD_FS;
	}
	mounted = 1;
	return CD_OK;
}

static void end(void)
{
	if (mounted)
		f_mount(0, "", 0);
	mounted = 0;
	sdmmc_end();
	act = CDA_NONE;
}

static u32 crc_upd(u32 c, const u8 *p, u32 n)
{
	while (n--) {
		c ^= *p++;
		for (int k = 0; k < 8; k++)
			c = c & 1 ? (c >> 1) ^ 0xEDB88320u : c >> 1;
	}
	return c;
}

/* ---------------------------------------------------------------- four actions */
int caldisk_write_new(const u8 *p, u32 n)
{
	UINT bw = 0;
	int r = begin(CDA_WRITE_NEW), ok;

	if (r)
		return r;
	if (g_open(&f_dst, p_new, CDO_OPEN_CREATE) != FR_OK) {
		r = refused_now ? CD_REFUSED : CD_IO;
		if (!refused_now)
			why = "cannot create NAME.new (no CAL/ folder?)";
		end();
		return r;
	}
	ok = f_write(&f_dst, p, n, &bw) == FR_OK && bw == n;
	ok = f_close(&f_dst) == FR_OK && ok;
	end();
	if (!ok) {
		why = "NAME.new not written whole";
		return CD_IO;
	}
	return CD_OK;
}

int caldisk_read_new(u8 *p, u32 cap, u32 *n)
{
	UINT br = 0;
	int r = begin(CDA_READ_NEW), ok;

	*n = 0;
	if (r)
		return r;
	if (g_open(&f_src, p_new, CDO_OPEN_READ) != FR_OK) {
		why = "NAME.new not readable";
		end();
		return CD_IO;
	}
	if (f_size(&f_src) > cap) {
		f_close(&f_src);
		end();
		why = "NAME.new larger than expected";
		return CD_SIZE;
	}
	ok = f_read(&f_src, p, cap, &br) == FR_OK && br == f_size(&f_src);
	f_close(&f_src);
	end();
	if (!ok) {
		why = "NAME.new read error";
		return CD_IO;
	}
	*n = br;
	return CD_OK;
}

/* Copy .new → file, like the loader's copy_checked: 1 — length and CRC-32 of the read-back match the source. */
static int copy_checked(void)
{
	UINT br, bw;
	u32 size = 0, c = 0xFFFFFFFFu, c2 = 0xFFFFFFFFu, size2 = 0;
	int ok = 1;

	if (g_open(&f_src, p_new, CDO_OPEN_READ) != FR_OK)
		return 0;
	if (g_open(&f_dst, p_main, CDO_OPEN_CREATE) != FR_OK) {
		f_close(&f_src);
		return 0;
	}
	while (ok && f_read(&f_src, cbuf, sizeof cbuf, &br) == FR_OK && br) {
		c = crc_upd(c, cbuf, br);
		size += br;
		ok = f_write(&f_dst, cbuf, br, &bw) == FR_OK && bw == br;
	}
	ok = ok && size == f_size(&f_src);
	if (f_close(&f_dst) != FR_OK)
		ok = 0;
	f_close(&f_src);
	if (!ok || g_open(&f_dst, p_main, CDO_OPEN_READ) != FR_OK)
		return 0;
	while (f_read(&f_dst, cbuf, sizeof cbuf, &br) == FR_OK && br) {
		c2 = crc_upd(c2, cbuf, br);
		size2 += br;
	}
	ok = size2 == size && size2 == f_size(&f_dst) && c2 == c;
	f_close(&f_dst);
	return ok;
}

int caldisk_replace(void)
{
	int r = begin(CDA_REPLACE), k;

	if (r)
		return r;
	for (k = 0; k < 2; k++)                         /* one retry, like the loader's file_rename */
		if (copy_checked())
			break;
	if (k == 2) {
		end();
		why = "copy over the file failed or read back wrong";
		return CD_CHECK;
	}
	if (g_unlink(p_new) != FR_OK) {
		end();
		why = "copied and checked, NAME.new not deleted";
		return CD_IO;
	}
	end();
	return CD_OK;
}

int caldisk_remove_new(void)
{
	int r = begin(CDA_REMOVE_NEW);
	FRESULT fr;

	if (r)
		return r;
	fr = g_unlink(p_new);
	end();
	if (fr != FR_OK && fr != FR_NO_FILE && fr != FR_NO_PATH) {        /* no .new or no folder — nothing to delete */
		why = "NAME.new not deleted";
		return CD_IO;
	}
	return CD_OK;
}

/* ---------------------------------------------------------------- diskio (FatFs ↔ sdmmc), one disk pdrv 0 */
static u32 disk_up;

DSTATUS disk_status(BYTE pdrv) { return pdrv == 0 && disk_up ? 0 : STA_NOINIT; }

DSTATUS disk_initialize(BYTE pdrv)
{
	if (pdrv != 0)
		return STA_NOINIT;
	disk_up = sdmmc_sectors() != 0;                 /* the card is brought up by begin() before f_mount */
	return disk_up ? 0 : STA_NOINIT;
}

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count)
{
	if (pdrv != 0 || !disk_up)
		return RES_NOTRDY;
	if (!((u32)(unsigned long)buff & 3u))
		return sdmmc_read(sector, buff, count) ? RES_ERROR : RES_OK;
	for (UINT k = 0; k < count; k++) {
		if (sdmmc_read(sector + k, bounce, 1))
			return RES_ERROR;
		memcpy(buff + 512u * k, bounce, 512);
	}
	return RES_OK;
}

/* Write: only with the volume mounted, only in an action that writes, and not below the start of the FAT (the MBR, the volume boot
 * sector and the reserved sectors are never written by FatFs on FAT16; this is a second barrier in case of an error above). */
DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count)
{
	if (pdrv != 0 || !disk_up)
		return RES_NOTRDY;
	if (!cd_fs.fs_type || act == CDA_READ_NEW || act == CDA_NONE || sector < cd_fs.fatbase) {
		refusals++;
		why = "disk write outside the volume data refused";
		return RES_WRPRT;
	}
	if (!((u32)(unsigned long)buff & 3u))
		return sdmmc_write(sector, buff, count) ? RES_ERROR : RES_OK;
	for (UINT k = 0; k < count; k++) {
		memcpy(bounce, buff + 512u * k, 512);
		if (sdmmc_write(sector + k, bounce, 1))
			return RES_ERROR;
	}
	return RES_OK;
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff)
{
	(void)buff;
	if (pdrv != 0 || !disk_up)
		return RES_NOTRDY;
	return cmd == CTRL_SYNC ? RES_OK : RES_PARERR;  /* writing is synchronous: sdmmc waits for "not busy" after each sector */
}

DWORD get_fattime(void) { return 0x53756000u; }    /* as the stock firmware (dpos_named.c:32767): 2021-11-21 12:00 */
