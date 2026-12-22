/* L0-B: model of the device disk on the PC (per the loader spec and the disk spec, "power cut").
 *
 * What is here:
 *  1. A RAM disk (512 B sectors) behind the FatFs diskio interface; every sector write is put into a journal
 *     (sector number, content before and after). A multi-sector write is split into sectors in order.
 *     l0_goto(k) brings the image to the state "after the first k journal records" — this is the "power-cut snapshot".
 *  2. FatFs R0.13c (third_party/fatfs-r0.13c, unmodified) with the configuration fatfs_conf/ffconf.h — as in the stock firmware
 *     according to the analysis.
 *  3. The loader source patch/plugin/files.c — included AS IS (#include, unmodified); its ff_* call FatFs
 *     through the adapters below instead of the stock firmware addresses.
 * Built only for the PC (gcc -shared), called from Python through ctypes (fsmodel.py). */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "ff.h"
#include "diskio.h"

/* ------------------------------------------------------------------ RAM disk with a journal */
typedef struct {
	uint32_t sec;
	uint8_t old[512], neu[512];
} jent;

static uint8_t *img;
static uint32_t nsec;
static jent *jr;
static uint32_t jn, jcap, jpos;   /* journal: jn records; image now = "after the first jpos records" */
static int jon;
static int32_t torn_sec = -1;     /* sector substituted by l0_torn (restore before the next l0_goto) */
static uint8_t torn_keep[512];
static uint32_t n_reads, n_writes;
/* scratch layer (l0_scratch_*) */
static uint32_t *scr_sec;
static uint8_t *scr_old;
static uint32_t scr_n, scr_cap;
static int scr_on;

int l0_img_new(uint32_t sectors)
{
	free(img);
	img = calloc(sectors, 512);
	nsec = img ? sectors : 0;
	jn = jpos = 0;
	jon = 0;
	torn_sec = -1;
	return img ? 0 : -1;
}

uint8_t *l0_img_ptr(void) { return img; }
uint32_t l0_img_sectors(void) { return nsec; }
uint32_t l0_reads(void) { return n_reads; }
uint32_t l0_writes(void) { return n_writes; }

void l0_journal_start(void) { jn = jpos = 0; jon = 1; torn_sec = -1; }
void l0_journal_stop(void) { jon = 0; }
void l0_journal_resume(void) { if (jpos == jn) jon = 1; }   /* continue the journal (the image is in the last state) */
uint32_t l0_journal_len(void) { return jn; }
uint32_t l0_journal_sec(uint32_t i) { return i < jn ? jr[i].sec : 0xffffffffu; }
const uint8_t *l0_journal_new(uint32_t i) { return i < jn ? jr[i].neu : 0; }
const uint8_t *l0_journal_old(uint32_t i) { return i < jn ? jr[i].old : 0; }

static void untorn(void)
{
	if (torn_sec >= 0) {
		memcpy(img + (size_t)torn_sec * 512, torn_keep, 512);
		torn_sec = -1;
	}
}

/* image -> state after the first k journal records */
int l0_goto(uint32_t k)
{
	if (k > jn || scr_on)
		return -1;
	untorn();
	while (jpos > k) {
		jpos--;
		memcpy(img + (size_t)jr[jpos].sec * 512, jr[jpos].old, 512);
	}
	while (jpos < k) {
		memcpy(img + (size_t)jr[jpos].sec * 512, jr[jpos].neu, 512);
		jpos++;
	}
	return 0;
}

/* "Torn" write of the k-th journal sector (k ≥ 1): records 1..k-1 are intact, the sector of record k = data (512 B). */
int l0_torn(uint32_t k, const uint8_t *data)
{
	if (k < 1 || k > jn || l0_goto(k - 1))
		return -1;
	torn_sec = (int32_t)jr[k - 1].sec;
	memcpy(torn_keep, img + (size_t)torn_sec * 512, 512);
	memcpy(img + (size_t)torn_sec * 512, data, 512);
	return 0;
}

/* Scratch layer over a snapshot: recovery checks write to the disk, then everything is rolled back to the snapshot.
 * While the layer is open, the journal is not extended. */

void l0_scratch_begin(void) { scr_n = 0; scr_on = 1; }
uint32_t l0_scratch_count(void) { return scr_n; }
uint32_t l0_scratch_sec(uint32_t i) { return i < scr_n ? scr_sec[i] : 0xffffffffu; }

void l0_scratch_rollback(void)
{
	while (scr_n) {
		scr_n--;
		memcpy(img + (size_t)scr_sec[scr_n] * 512, scr_old + (size_t)scr_n * 512, 512);
	}
	scr_on = 0;
}

DSTATUS disk_initialize(BYTE pdrv) { return pdrv || !img ? STA_NOINIT : 0; }
DSTATUS disk_status(BYTE pdrv) { return pdrv || !img ? STA_NOINIT : 0; }

DRESULT disk_read(BYTE pdrv, BYTE *buff, DWORD sector, UINT count)
{
	if (pdrv || !img || sector + count > nsec || sector + count < sector)
		return RES_PARERR;
	memcpy(buff, img + (size_t)sector * 512, (size_t)count * 512);
	n_reads += count;
	return RES_OK;
}

DRESULT disk_write(BYTE pdrv, const BYTE *buff, DWORD sector, UINT count)
{
	UINT i;

	if (pdrv || !img || sector + count > nsec || sector + count < sector)
		return RES_PARERR;
	for (i = 0; i < count; i++) {
		uint8_t *s = img + (size_t)(sector + i) * 512;
		if (scr_on) {
			if (scr_n == scr_cap) {
				scr_cap = scr_cap ? scr_cap * 2 : 1024;
				scr_sec = realloc(scr_sec, (size_t)scr_cap * sizeof *scr_sec);
				scr_old = realloc(scr_old, (size_t)scr_cap * 512);
				if (!scr_sec || !scr_old)
					abort();
			}
			scr_sec[scr_n] = sector + i;
			memcpy(scr_old + (size_t)scr_n * 512, s, 512);
			scr_n++;
		} else if (jon) {
			if (jn == jcap) {
				jcap = jcap ? jcap * 2 : 1024;
				jr = realloc(jr, (size_t)jcap * sizeof *jr);
				if (!jr)
					abort();
			}
			jr[jn].sec = sector + i;
			memcpy(jr[jn].old, s, 512);
			memcpy(jr[jn].neu, buff + (size_t)i * 512, 512);
			jn++;
			jpos = jn;
		}
		memcpy(s, buff + (size_t)i * 512, 512);
		n_writes++;
	}
	return RES_OK;
}

/* Like disk_ioctl of the stock firmware (FUN_40049d68, dpos350p/dpos_named.c:32736): CTRL_SYNC does nothing,
 * GET_SECTOR_COUNT — number of sectors, GET_SECTOR_SIZE 512, GET_BLOCK_SIZE 1, anything else — parameter error. */
DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff)
{
	if (pdrv)
		return RES_PARERR;
	switch (cmd) {
	case CTRL_SYNC:        return RES_OK;
	case GET_SECTOR_COUNT: *(DWORD *)buff = nsec; return RES_OK;
	case GET_SECTOR_SIZE:  *(WORD *)buff = 512; return RES_OK;
	case GET_BLOCK_SIZE:   *(DWORD *)buff = 1; return RES_OK;
	}
	return RES_PARERR;
}

/* Stock firmware: get_fattime = constant 0x53756000 (FUN_40049dd8, dpos_named.c:32767). */
DWORD get_fattime(void) { return 0x53756000u; }

/* ------------------------------------------------------------------ FatFs: mounting and simple actions */
static FATFS fs;
static BYTE mkfs_work[1000000];           /* as on the device: disk_format, dpos_named.c:32633 */

int l0_mount(void)
{
	f_mount(0, "", 0);
	memset(&fs, 0, sizeof fs);
	return f_mount(&fs, "", 1);
}

/* f_mkfs as on the device: f_mkfs(path, 1 = FM_FAT, au 0x4000, work, 1000000) — dpos_named.c:32633 */
int l0_mkfs(void) { return f_mkfs("", FM_FAT, 0x4000, mkfs_work, sizeof mkfs_work); }

int l0_fs_info(uint32_t *out)              /* fs_type, csize, n_fats, fsize, fatbase, dirbase, database, n_fatent, volbase */
{
	out[0] = fs.fs_type; out[1] = fs.csize; out[2] = fs.n_fats; out[3] = fs.fsize; out[4] = fs.fatbase;
	out[5] = fs.dirbase; out[6] = fs.database; out[7] = fs.n_fatent; out[8] = fs.volbase; out[9] = fs.n_rootdir;
	return 0;
}

int l0_put_file(const char *path, const uint8_t *data, uint32_t n)
{
	FIL f;
	UINT bw = 0;
	int r = f_open(&f, path, FA_WRITE | FA_CREATE_ALWAYS);

	if (r)
		return r;
	r = n ? f_write(&f, data, n, &bw) : 0;
	if (!r && bw != n)
		r = 100;
	return f_close(&f) ? 101 : r;
}

int l0_mkdir(const char *path) { return f_mkdir(path); }
int l0_unlink(const char *path) { return f_unlink(path); }

/* Read a whole file: result of f_open/f_read; *len — how much was read; *size — length from the directory entry. */
int l0_get_file(const char *path, uint8_t *buf, uint32_t cap, uint32_t *len, uint32_t *size)
{
	FIL f;
	UINT br = 0;
	int r = f_open(&f, path, FA_READ);

	*len = 0;
	*size = 0;
	if (r)
		return r;
	*size = (uint32_t)f_size(&f);
	r = f_read(&f, buf, cap, &br);
	*len = br;
	f_close(&f);
	return r;
}

/* Directory listing: names separated by '\n' in out (without "."/".."), -> number of entries or −FRESULT. */
int l0_list(const char *path, char *out, uint32_t cap)
{
	DIR d;
	FILINFO fi;
	uint32_t used = 0;
	int n = 0, r = f_opendir(&d, path);

	if (r)
		return -r;
	while ((r = f_readdir(&d, &fi)) == 0 && fi.fname[0]) {
		size_t l = strlen(fi.fname);
		if (used + l + 3 >= cap)
			break;
		out[used++] = (fi.fattrib & AM_DIR) ? 'D' : 'F';
		memcpy(out + used, fi.fname, l);
		used += (uint32_t)l;
		out[used++] = '\n';
		n++;
	}
	out[used] = 0;
	f_closedir(&d);
	return r ? -r : n;
}

/* The initial stage (emulator plugin_emu.Stage0Emu) reads through these three functions — one open file. */
static FIL s0f;
int l0_s0_open(const char *path, int mode) { return f_open(&s0f, path, (BYTE)mode); }
int l0_s0_read(uint8_t *buf, uint32_t n, uint32_t *br) { UINT b = 0; int r = f_read(&s0f, buf, n, &b); *br = b; return r; }
int l0_s0_close(void) { return f_close(&s0f); }

/* Writing a file in the same way as file_write in files.c (open, seek, write, close), but without the path check —
 * MODEL of step 3 of the "two copies" variant (/LOADER/NEW.BIN): there is no code of the new loader (stage L1). */
int l0_model_write_chunk(const char *path, uint32_t off, int fresh, const uint8_t *data, uint32_t n)
{
	FIL f;
	UINT bw = 0;
	int r = f_open(&f, path, FA_WRITE | (fresh ? FA_CREATE_ALWAYS : FA_OPEN_ALWAYS));

	if (r)
		return r;
	if ((r = f_lseek(&f, off)) == 0 && (r = f_write(&f, data, n, &bw)) == 0 && bw != n)
		r = 100;
	if (r) {
		f_close(&f);
		return r;
	}
	return f_close(&f);
}

/* ------------------------------------------------------------------ patch/plugin/files.c as is */
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
#include "proto.h"

static uint32_t crc32_table[256];
static volatile u32 l0_tick;
static volatile u8 l0_usb_type;
static const uint8_t *out_frame;
static int l0_reboots;

#define REG32(a) (*(volatile u32 *)(uintptr_t)(a))
#define REG8(a)  (*(volatile u8 *)(uintptr_t)(a))
#define FW_TICK_MS  ((uintptr_t)&l0_tick)
#define FW_USB_TYPE ((uintptr_t)&l0_usb_type)
static void usb_mode(int on) { (void)on; }

static int sh_open(void *f, const char *p, u8 m) { return f_open((FIL *)f, p, m); }
static int sh_read(void *f, void *b, u32 n, u32 *br) { UINT x = 0; int r = f_read((FIL *)f, b, n, &x); *br = x; return r; }
static int sh_write(void *f, const void *b, u32 n, u32 *bw) { UINT x = 0; int r = f_write((FIL *)f, b, n, &x); *bw = x; return r; }
static int sh_lseek(void *f, u64 o) { return f_lseek((FIL *)f, o); }
static int sh_close(void *f) { return f_close((FIL *)f); }
static int sh_unlink(const char *p) { return f_unlink(p); }
static int sh_mkdir(const char *p) { return f_mkdir(p); }
static int sh_opendir(void *d, const char *p) { return f_opendir((DIR *)d, p); }
static int sh_readdir(void *d, void *fi) { return f_readdir((DIR *)d, (FILINFO *)fi); }
static int sh_closedir(void *d) { return f_closedir((DIR *)d); }
static void sh_reboot(void) { l0_reboots++; }

#define FW_F_OPEN     ((uintptr_t)sh_open)
#define FW_F_READ     ((uintptr_t)sh_read)
#define FW_F_WRITE    ((uintptr_t)sh_write)
#define FW_F_LSEEK    ((uintptr_t)sh_lseek)
#define FW_F_CLOSE    ((uintptr_t)sh_close)
#define FW_F_UNLINK   ((uintptr_t)sh_unlink)
#define FW_F_MKDIR    ((uintptr_t)sh_mkdir)
#define FW_F_OPENDIR  ((uintptr_t)sh_opendir)
#define FW_F_READDIR  ((uintptr_t)sh_readdir)
#define FW_F_CLOSEDIR ((uintptr_t)sh_closedir)
#define FW_REBOOT     ((uintptr_t)sh_reboot)
#define FIL_SIZE        sizeof(FIL)
#define FIL_OBJSIZE     offsetof(FIL, obj.objsize)
#define FATFS_DIR_SIZE  sizeof(DIR)
#define FILINFO_SIZE    sizeof(FILINFO)
#define FILINFO_FNAME   offsetof(FILINFO, fname)
#define FILINFO_FSIZE   offsetof(FILINFO, fsize)
#define FILINFO_FATTRIB offsetof(FILINFO, fattrib)

#include "files.c"

static void crc_init(void)
{
	for (u32 i = 0; i < 256; i++) {
		u32 c = i;
		for (int k = 0; k < 8; k++)
			c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
		crc32_table[i] = c;
	}
}

static u8 l0_out[MAX_RESP];

/* One files.c command (FILE_*, MKDIR, REBOOT) — as the loader executes it; -> protocol status. */
int l0_files_cmd(uint16_t cmd, const uint8_t *p, uint32_t n, uint8_t **out, uint32_t *out_len, const char **text)
{
	struct cmd_result r = { l0_out, 0, 0, 0 };
	int e;

	if (!crc32_table[1])
		crc_init();
	e = files_cmd(cmd, p, n, &r);
	*out = l0_out;
	*out_len = r.out_len;
	*text = r.text;
	return e;
}

/* copy_checked and valid_program from files.c — for the MODEL of step 6 of the "two copies" variant (copy into the non-running copy,
 * close, re-read) and for checks. */
int l0_copy_checked(const char *src, const char *dst)
{
	if (!crc32_table[1])
		crc_init();
	return copy_checked(src, dst);
}

int l0_valid_program(const char *path, int app) { return valid_program(path, app); }
int l0_reboot_pending(void) { int r = reboot_pending; (void)files_tick; return r; }
