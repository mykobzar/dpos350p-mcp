/* Backup files and the disk check (bkdisk.h). */
#include "bkdisk.h"
#include "sv_sd.h"
#include "ff.h"
#include "diskio.h"

#define SLICE_US 25000u
#define DIR_PATH "/BACKUP"

/* a save: J_FAT, J_FOLDERS only read; J_OPEN is the first that writes */
enum { J_NONE, J_SAME, J_FAT, J_FOLDERS, J_OPEN, J_WRITE, J_VERIFY, J_NOTE, J_SCAN, J_TREE };

static FATFS fs;
static FIL fil;
static u8 sec[512] ALIGNED(4), src[512] ALIGNED(4), bounce[512] ALIGNED(4);
static u32 job, writing;                        /* writing: disk_write() is allowed; set only after the file system was found whole */
static const char *why = "";

static struct {
	struct bk_part part[BK_PARTS];
	u32 parts, total, off, kind, num, have_tmp, cleaned;
	const char *note;
	char name[13], bin[24], tmp[24], txt[24];
} s;

const char *bk_why(void) { return why; }
const char *bk_name(void) { return s.name; }
int bk_busy(void) { return job != J_NONE; }

static int fail(int e, const char *text)
{
	why = text;
	return e;
}

/* ---------------------------------------------------------------- names and the guard */
enum { X_BIN, X_TXT, X_TMP, X_N };
static const char ext[X_N][4] = { "BIN", "TXT", "TMP" };

static char up1(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }

/* {FLASH,CAL}nnn.{BIN,TXT,TMP}, nnn = 001..999. Case is ignored, as FatFs does. 1 ok */
static int parse(const char *p, u32 *kind, u32 *num, u32 *x)
{
	static const char *const pre[2] = { "FLASH", "CAL" };
	u32 k, i, n = 0;

	for (k = 0; k < 2; k++) {
		for (i = 0; pre[k][i] && up1(p[i]) == pre[k][i]; i++)
			;
		if (!pre[k][i])
			break;
	}
	if (k == 2)
		return 0;
	p += i;
	for (i = 0; i < 3; i++) {
		if (p[i] < '0' || p[i] > '9')
			return 0;
		n = n * 10 + (u32)(p[i] - '0');
	}
	if (!n || p[3] != '.')
		return 0;
	p += 4;
	for (i = 0; i < X_N; i++)
		if (up1(p[0]) == ext[i][0] && up1(p[1]) == ext[i][1] && up1(p[2]) == ext[i][2] && !p[3])
			break;
	if (i == X_N)
		return 0;
	*kind = k, *num = n, *x = i;
	return 1;
}

u32 bk_file_num(const char *p, int kind)
{
	u32 k, n, x;

	return parse(p, &k, &n, &x) && k == (u32)kind && x == X_BIN ? n : 0;
}

static int in_dir(const char *path, u32 *kind, u32 *num, u32 *x)
{
	static const char d[] = DIR_PATH "/";
	u32 i;

	for (i = 0; d[i]; i++)
		if (path[i] != d[i])
			return 0;
	return parse(path + i, kind, num, x);
}

int bkg_permit(u32 op, const char *path, const char *to)
{
	static const char d[] = DIR_PATH;
	u32 k, n, x, k2, n2, x2, i;

	if (!path)
		return 0;
	if (op == BKO_LIST || op == BKO_MKDIR) {
		for (i = 0; d[i] && path[i] == d[i]; i++)
			;
		return !d[i] && !path[i];
	}
	if (!in_dir(path, &k, &n, &x))
		return 0;
	switch (op) {
	case BKO_READ:   return 1;
	case BKO_CREATE:
	case BKO_DELETE: return x == X_TMP;
	case BKO_FINAL:  return x == X_TMP && to && in_dir(to, &k2, &n2, &x2) && k2 == k && n2 == n && x2 != X_TMP;
	default:         return 0;
	}
}

static FRESULT refuse(void)
{
	why = "path refused by the guard";
	return FR_DENIED;
}

static FRESULT g_open(FIL *f, const char *path, u32 op)
{
	if ((op != BKO_READ && op != BKO_CREATE) || !bkg_permit(op, path, 0))
		return refuse();
	return f_open(f, path, op == BKO_READ ? FA_READ : FA_WRITE | FA_CREATE_NEW);
}

static FRESULT g_delete(const char *path) { return bkg_permit(BKO_DELETE, path, 0) ? f_unlink(path) : refuse(); }
static FRESULT g_mkdir(const char *path) { return bkg_permit(BKO_MKDIR, path, 0) ? f_mkdir(path) : refuse(); }
static FRESULT g_list(DIR *d, const char *path) { return bkg_permit(BKO_LIST, path, 0) ? f_opendir(d, path) : refuse(); }

/* The path (with the folder) or, from +8, the bare name. */
static void name(char out[24], u32 kind, u32 num, u32 x)
{
	ksnprintf(out, 24, DIR_PATH "/%s%03u.%s", kind == BKK_FLASH ? "FLASH" : "CAL", num, ext[x]);
}
#define BARE(p) ((p) + sizeof DIR_PATH)

/* ---------------------------------------------------------------- card and volume */
static void vol_close(void)
{
	writing = 0;
	f_mount(0, "", 0);
	sv_sd_down();
	job = J_NONE;
}

static int vol_open(void)
{
	why = "";
	if (sv_sd_up() != SDE_OK) {
		sv_sd_down();
		return fail(BKE_DISK, "the disk does not start");
	}
	if (f_mount(&fs, "", 1) != FR_OK) {
		vol_close();
		return fail(BKE_FS, "no FAT volume");
	}
	return BKE_OK;
}

struct listing { u32 last[2], high[2]; u32 left_kind, left_num, left; int dir; };   /* last: newest .BIN; high: highest number in use */

static int list(struct listing *l)
{
	static DIR d;
	static FILINFO fi;
	FRESULT r;
	u32 k, n, x;

	memset(l, 0, sizeof *l);
	r = g_list(&d, DIR_PATH);
	if (r == FR_NO_PATH || r == FR_NO_FILE)
		return BKE_OK;
	if (r != FR_OK)
		return fail(BKE_FS, "the folder BACKUP cannot be read");
	l->dir = 1;
	while ((r = f_readdir(&d, &fi)) == FR_OK && fi.fname[0]) {
		/* a long name can hide a short one of ours: its number is in use too */
		if (parse(fi.altname, &k, &n, &x) && n > l->high[k])
			l->high[k] = n;
		if (!parse(fi.fname, &k, &n, &x))
			continue;
		if (x == X_TMP) {
			if (!(fi.fattrib & AM_DIR))
				l->left_kind = k, l->left_num = n, l->left = 1;
			continue;
		}
		if (n > l->high[k])
			l->high[k] = n;
		if (x == X_BIN && n > l->last[k] && !(fi.fattrib & AM_DIR))
			l->last[k] = n;
	}
	f_closedir(&d);
	return r == FR_OK ? BKE_OK : fail(BKE_FS, "the folder BACKUP cannot be read");
}

static int free_clusters(DWORD *n)
{
	FATFS *f;

	return f_getfree("", n, &f) == FR_OK ? BKE_OK : fail(BKE_FS, "free space cannot be read");
}

static void bare(char out[13], u32 kind, u32 num)
{
	char p[24];

	out[0] = 0;
	if (num) {
		name(p, kind, num, X_BIN);
		memcpy(out, BARE(p), strlen(BARE(p)) + 1);
	}
}

int bk_scan(char last_flash[13], char last_cal[13], u32 *free_kb)
{
	struct listing l;
	DWORD n = 0;
	int r;

	last_flash[0] = last_cal[0] = 0;
	*free_kb = 0;
	if (job)
		return fail(BKE_DISK, "the disk is in use");
	if ((r = vol_open()))
		return r;
	if (!(r = list(&l)) && !(r = free_clusters(&n))) {
		bare(last_flash, BKK_FLASH, l.last[BKK_FLASH]);
		bare(last_cal, BKK_CAL, l.last[BKK_CAL]);
		*free_kb = n * fs.csize / 2u;
	}
	vol_close();
	return r;
}

/* ---------------------------------------------------------------- source data */
static int take_parts(int kind, const struct bk_part *part, u32 parts)
{
	memset(&s, 0, sizeof s);
	if ((kind != BKK_FLASH && kind != BKK_CAL) || !part || !parts || parts > BK_PARTS)
		return -1;
	for (u32 i = 0; i < parts; i++) {
		if (!part[i].p || part[i].n > 0x2000000u)
			return -1;
		s.part[i] = part[i];
		s.total += part[i].n;
	}
	s.parts = parts;
	s.kind = (u32)kind;
	return s.total ? 0 : -1;
}

/* n <= 512 bytes of the source from off, into src. */
static void gather(u32 off, u32 n)
{
	u8 *d = src;

	for (u32 i = 0; i < s.parts && n; i++) {
		u32 k;

		if (off >= s.part[i].n) {
			off -= s.part[i].n;
			continue;
		}
		k = s.part[i].n - off;
		if (k > n)
			k = n;
		memcpy(d, s.part[i].p + off, k);
		d += k, n -= k, off = 0;
	}
}

static u32 piece(void) { return s.total - s.off < 512u ? s.total - s.off : 512u; }

/* Compare the open file with the source for one slice: 2 more, 1 equal to the end, 0 different, <0 read error. */
static int compare_slice(void)
{
	u32 t0 = time_us(), n;
	UINT br;

	do {
		if (!(n = piece()))
			return 1;
		if (f_read(&fil, sec, n, &br) != FR_OK)
			return -1;
		gather(s.off, n);
		if (br != n || memcmp(sec, src, n))
			return 0;
		s.off += n;
	} while ((u32)(time_us() - t0) < SLICE_US);
	return 2;
}

/* ---------------------------------------------------------------- equal to the newest file? */
int bk_same_step(int kind, const struct bk_part *part, u32 parts, u32 *done, u32 *total)
{
	struct listing l;
	int r = 0;

	*done = *total = 0;
	if (job && job != J_SAME)
		return 0;
	if (!job) {
		if (take_parts(kind, part, parts) || vol_open())
			return 0;
		job = J_SAME;
		if (list(&l) || !l.last[s.kind])
			goto end;
		name(s.bin, s.kind, l.last[s.kind], X_BIN);
		if (g_open(&fil, s.bin, BKO_READ) != FR_OK || f_size(&fil) != s.total)
			goto end;
	}
	r = compare_slice();
	*done = s.off, *total = s.total;
	if (r == 2)
		return 2;
end:
	vol_close();
	return r == 1;
}

int bk_same(int kind, const struct bk_part *part, u32 parts)
{
	u32 d, t;
	int r;

	do {
		wdog_feed();
		r = bk_same_step(kind, part, parts, &d, &t);
	} while (r == 2);
	return r;
}

/* ---------------------------------------------------------------- is the file system whole?  Reading only, without FatFs.
 * Used by the disk check and before the first write of every save: in a damaged FAT, clusters of another file can belong to our .TMP as
 * well or look free, and deleting or writing would then destroy that file.  Clusters in use without an owner are harmless: a power
 * loss leaves them.  Every loop is bounded: a cluster is followed once, folder sectors, folders and their depth are counted. */
#define MAX_BAD   32u                           /* a dying disk: every bad sector costs seconds */
#define MAX_DIRS  2048u
#define MAX_DEPTH 64u
#define MAX_DSEC  16384u                        /* sectors of all folders together: 262144 entries */
static u16 fat[65536];
static u8 seen[65536 / 8];
static u16 dirq[MAX_DIRS];
static struct {
	u32 lba, nsec, bad, fat0, fsize, nfat, root, rootn, data, csize, nclst, end;
	u32 qr, qw, cl, idx;                        /* folder being read: cl = 0 the root, idx = sector in it / in the cluster */
	u32 need, media;                            /* need: sectors of the FAT with entries of clusters */
	u32 depth, level, dsec;                     /* level: end of this depth in dirq */
} c;

static u32 le16(const u8 *p) { return p[0] | (u32)p[1] << 8; }
static u32 le32(const u8 *p) { return le16(p) | le16(p + 2) << 16; }

static int boot_sector(const u8 *b, u32 base)
{
	u32 res, tot;

	if (le16(b + 510) != 0xAA55u || (b[0] != 0xEB && b[0] != 0xE9) || le16(b + 11) != 512)
		return -1;
	c.csize = b[13];
	res = le16(b + 14);
	c.nfat = b[16];
	c.rootn = le16(b + 17) / 16u;
	tot = le16(b + 19) ? le16(b + 19) : le32(b + 32);
	c.media = b[21];
	c.fsize = le16(b + 22);
	if (!c.csize || (c.csize & (c.csize - 1)) || !res || !c.nfat || c.nfat > 2 || !c.rootn || !c.fsize)
		return -1;
	if (base >= c.nsec || tot > c.nsec - base)
		return -1;
	c.fat0 = base + res;
	c.root = c.fat0 + c.nfat * c.fsize;
	c.data = c.root + c.rootn;
	c.end = base + tot;
	if (c.data >= c.end)
		return -1;
	c.nclst = (c.end - c.data) / c.csize;
	c.need = ((c.nclst + 2) * 2 + 511) / 512;
	return c.nclst >= 4085u && c.nclst < 65525u && c.need <= c.fsize ? 0 : -1;      /* so need <= 256 = size of fat[] */
}

/* Follow a chain and mark it. Number of clusters, or -1: it leaves the volume, meets a free or bad cluster, or one already used. */
static int chain(u32 cl)
{
	int n = 0;

	for (;;) {
		if (cl < 2 || cl >= c.nclst + 2 || (seen[cl >> 3] & (1u << (cl & 7u))))
			return -1;
		seen[cl >> 3] |= (u8)(1u << (cl & 7u));
		n++;
		cl = fat[cl];
		if (cl >= 0xfff8u)
			return n;
	}
}

/* Our own unfinished file, by its folder entry: after a power loss its length may be behind its chain. */
static int own_tmp(const u8 *e)
{
	char n[13];
	u32 i, k = 0, kind, num, x;

	for (i = 0; i < 11; i++) {
		if (i == 8)
			n[k++] = '.';
		if (e[i] != ' ')
			n[k++] = (char)e[i];
	}
	n[k] = 0;
	return parse(n, &kind, &num, &x) && x == X_TMP;
}

/* One folder sector.  What FatFs would show or skip is told apart as FatFs does it. 1 go on, 0 the folder ends here, <0 BKE_* */
static int dir_sector(const u8 *b)
{
	static const char bad[] = "a file or folder is damaged";

	for (u32 i = 0; i < 512; i += 32) {
		const u8 *e = b + i;
		u32 cl = le16(e + 26), size = le32(e + 28), want;
		int n;

		if (!e[0])
			return 0;
		if (e[0] == 0xE5)
			continue;
		if (e[0] == '.') {                      /* only "." and ".." may start so */
			if (e[1] != ' ' && (e[1] != '.' || e[2] != ' '))
				return fail(BKE_FS, bad);
			continue;
		}
		if (e[11] & 0x08) {                     /* volume name or a part of a long name: owns no clusters */
			if (cl)
				return fail(BKE_FS, bad);
			continue;
		}
		if (e[11] & 0x10) {
			if (chain(cl) < 0)
				return fail(BKE_FS, bad);
			if (c.qw == MAX_DIRS)
				return fail(BKE_FS, "too many folders");
			dirq[c.qw++] = (u16)cl;
			continue;
		}
		if (!cl && !size)
			continue;
		want = size / 512u / c.csize + (size % (c.csize * 512u) != 0);
		n = chain(cl);
		if (n < 0 || (u32)n < want || ((u32)n > want && !own_tmp(e)))
			return fail(BKE_FS, bad);
	}
	return 1;
}

/* Sector k of the FAT area is in sec: keep the first copy, compare the second one with it. */
static int fat_sector(u32 k)
{
	u32 j = k % c.fsize;

	if (j >= c.need)
		return BKE_OK;                          /* behind the last cluster: no meaning */
	if (k < c.fsize)
		memcpy((u8 *)fat + j * 512u, sec, 512);
	else if (memcmp((u8 *)fat + j * 512u, sec, 512))
		return fail(BKE_FS, "the two copies of the FAT differ");
	return BKE_OK;
}

static int fat_end(void) { return (fat[0] & 0xffu) == c.media ? BKE_OK : fail(BKE_FS, "the FAT has a wrong start"); }

/* The FAT alone, for a save; c.lba counts the needed sectors of all copies. 1 more, 0 done, <0 error */
static int fat_next(void)
{
	u32 k = c.lba / c.need * c.fsize + c.lba % c.need;
	int r;

	if (sv_sd_read(c.fat0 + k, sec, 1))
		return fail(BKE_FS, "a sector of the FAT cannot be read");
	if ((r = fat_sector(k)))
		return r;
	return ++c.lba < c.nfat * c.need ? 1 : fat_end();
}

/* Find the FAT16 volume; the card is up. */
static int volume_open(void)
{
	static const u8 types[] = { 0x04, 0x06, 0x0E };
	u32 i;

	memset(&c, 0, sizeof c);
	memset(seen, 0, sizeof seen);
	c.nsec = sdmmc_sectors();
	if (sv_sd_read(0, sec, 1) != SDE_OK)
		return fail(BKE_DISK, "the first sector cannot be read");
	if (!boot_sector(sec, 0))                   /* a volume without a partition table */
		return BKE_OK;
	for (i = 0; i < sizeof types; i++)
		if (sec[446 + 4] == types[i])
			break;
	if (le16(sec + 510) != 0xAA55u || i == sizeof types)
		return fail(BKE_FS, "no FAT16 partition");
	i = le32(sec + 446 + 8);
	if (i >= c.nsec || sv_sd_read(i, sec, 1) != SDE_OK || boot_sector(sec, i))
		return fail(BKE_FS, "the FAT16 boot sector is damaged");
	return BKE_OK;
}

/* What was looked at here is what FatFs has mounted. */
static int same_volume(void)
{
	return fs.fs_type == FS_FAT16 && fs.fatbase == c.fat0 && fs.fsize == c.fsize && fs.n_fats == c.nfat && fs.dirbase == c.root &&
	       fs.n_rootdir == c.rootn * 16u && fs.database == c.data && fs.csize == c.csize && fs.n_fatent == c.nclst + 2;
}

/* 1 more, 0 all folders done, <0 error */
static int tree_sector(void)
{
	int r;

	if (sv_sd_read(c.cl ? c.data + (c.cl - 2) * c.csize + c.idx : c.root + c.idx, sec, 1))
		return fail(BKE_FS, "a folder cannot be read");
	if (++c.dsec > MAX_DSEC)
		return fail(BKE_FS, "too many folders");
	r = dir_sector(sec);
	if (r < 0)
		return r;
	if (r) {
		c.idx++;
		if (!c.cl && c.idx < c.rootn)
			return 1;
		if (c.cl) {
			if (c.idx < c.csize)
				return 1;
			c.cl = fat[c.cl], c.idx = 0;        /* checked by chain() */
			if (c.cl < 0xfff8u)
				return 1;
		}
	}
	if (c.qr == c.qw)
		return 0;
	if (c.qr == c.level) {
		if (++c.depth > MAX_DEPTH)
			return fail(BKE_FS, "too many folders");
		c.level = c.qw;
	}
	c.cl = dirq[c.qr++], c.idx = 0;
	return 1;
}

/* ---------------------------------------------------------------- save */
static int save_end(int e)
{
	if (s.have_tmp) {
		f_close(&fil);
		g_delete(s.tmp);
		s.have_tmp = 0;
	}
	vol_close();
	return e;
}

static int create_tmp(void)
{
	if (g_open(&fil, s.tmp, BKO_CREATE) != FR_OK)
		return fail(BKE_IO, "the file cannot be created");
	s.have_tmp = 1;
	return BKE_OK;
}

static int look_begin(void)
{
	int r = volume_open();

	job = J_FAT;
	return r ? r : same_volume() ? BKE_OK : fail(BKE_FS, "the FAT16 boot sector is damaged");
}

int bk_save_begin(int kind, const struct bk_part *part, u32 parts, const char *note)
{
	int r;

	if (job)
		return fail(BKE_DISK, "the disk is in use");
	if (take_parts(kind, part, parts))
		return fail(BKE_IO, "nothing to save");
	s.note = note && note[0] ? note : 0;
	if ((r = vol_open()))
		return r;
	return (r = look_begin()) ? save_end(r) : BKE_OK;
}

/* The file system is whole.  One change of it, then the check again (1), or the new file is open (0). */
static int save_open(void)
{
	struct listing l;
	u32 cb, need, n, i;
	int r;

	if ((r = list(&l)))
		return r;
	if (l.high[s.kind] >= 999u)
		return fail(BKE_FULL, "all numbers up to 999 are used");
	writing = 1;
	if (l.left && s.cleaned < 16u) {            /* our own unfinished file after a power loss */
		s.cleaned++;
		name(s.tmp, l.left_kind, l.left_num, X_TMP);
		if (g_delete(s.tmp) != FR_OK)
			return fail(BKE_IO, "an unfinished file cannot be deleted");
		return (r = look_begin()) ? r : 1;
	}
	for (i = 2, n = 0; i < c.nclst + 2; i++)
		n += !fat[i];
	cb = fs.csize * 512u;
	need = (s.total + cb - 1) / cb + (s.note ? (strlen(s.note) + cb - 1) / cb : 0) + 1;   /* 1: the folder may need a cluster */
	if (n < need)
		return fail(BKE_SPACE, "not enough free space");
	if (!l.dir) {
		FRESULT fr = g_mkdir(DIR_PATH);

		if (fr != FR_OK)
			return fr == FR_DENIED ? fail(BKE_SPACE, "no room for the folder BACKUP")
			                       : fail(BKE_FS, "the folder BACKUP cannot be created");
		return (r = look_begin()) ? r : 1;
	}
	s.num = l.high[s.kind] + 1;
	name(s.bin, s.kind, s.num, X_BIN);
	name(s.tmp, s.kind, s.num, X_TMP);
	name(s.txt, s.kind, s.num, X_TXT);
	bare(s.name, s.kind, s.num);
	return create_tmp();
}

/* The .TMP open for reading in fil gets the extension of `to` (bkdisk.h, "Final name"): one sector is written. */
static int finalize(const char *to)
{
	FILINFO fi;
	LBA_t at = fil.dir_sect;
	u32 o = (u32)(fil.dir_ptr - fs.win), i;
	const char *n = BARE(s.tmp), *x = to + strlen(to) - 3;
	u32 stem = strlen(n) - 4;                   /* "FLASH003" or "CAL003" */

	f_close(&fil);
	if (!bkg_permit(BKO_FINAL, s.tmp, to))
		return refuse(), BKE_IO;
	if (f_stat(to, &fi) != FR_NO_FILE)
		return fail(BKE_IO, "the final name is taken");
	if (at < fs.fatbase || o > 480u || (o & 31u) || disk_read(0, sec, at, 1) != RES_OK)
		return fail(BKE_IO, "the folder cannot be read");
	for (i = 0; i < 8; i++)
		if (sec[o + i] != (i < stem ? (u8)n[i] : ' '))
			return fail(BKE_IO, "the folder entry was not found");
	if (memcmp(sec + o + 8, ext[X_TMP], 3))
		return fail(BKE_IO, "the folder entry was not found");
	memcpy(sec + o + 8, x, 3);
	if (disk_write(0, sec, at, 1) != RES_OK)
		return fail(BKE_IO, "the final name was not written");
	s.have_tmp = 0;                             /* from here on nothing may be deleted */
	if (disk_read(0, src, at, 1) != RES_OK || memcmp(sec, src, 512))
		return fail(BKE_VERIFY, "the final name reads back wrong");
	f_mount(0, "", 0);                          /* FatFs still holds the old sector */
	if (f_mount(&fs, "", 1) != FR_OK || f_stat(to, &fi) != FR_OK)
		return fail(BKE_VERIFY, "the finished file is not found");
	return BKE_OK;
}

/* FLASHnnn.TXT, the same way: .TMP, read back, final name.  Short, so in one step. */
static int write_note(void)
{
	UINT k;

	s.part[0].p = (const u8 *)s.note;
	s.part[0].n = s.total = strlen(s.note);
	s.parts = 1;
	s.off = 0;
	if (create_tmp())
		return -1;
	if (f_write(&fil, s.note, s.total, &k) != FR_OK || k != s.total || f_close(&fil) != FR_OK ||
	    g_open(&fil, s.tmp, BKO_READ) != FR_OK || f_size(&fil) != s.total)
		return -1;
	while ((k = (UINT)compare_slice()) == 2)
		;
	return k == 1 ? finalize(s.txt) : -1;
}

int bk_save_step(u32 *done, u32 *total, int *verifying)
{
	u32 t0 = time_us(), n;
	UINT bw;
	FRESULT fr;
	int r;

	*done = s.off, *total = s.total, *verifying = job == J_VERIFY || job == J_NOTE;
	switch (job) {
	case J_FAT:                                 /* from here to J_OPEN nothing is written */
		while ((r = fat_next()) == 1 && (u32)(time_us() - t0) < SLICE_US)
			;
		if (!r)
			job = J_FOLDERS;
		return r < 0 ? save_end(r) : 1;
	case J_FOLDERS:
		while ((r = tree_sector()) == 1 && (u32)(time_us() - t0) < SLICE_US)
			;
		if (!r)
			job = J_OPEN;
		return r < 0 ? save_end(r) : 1;
	case J_OPEN:
		r = save_open();                    /* 1: back at J_FAT */
		if (!r)
			job = J_WRITE;
		return r < 0 ? save_end(r) : 1;
	case J_WRITE:
		do {
			if (!(n = piece()))
				break;
			gather(s.off, n);
			fr = f_write(&fil, src, n, &bw);
			if (fr != FR_OK || bw != n)
				return save_end(fr == FR_OK ? fail(BKE_SPACE, "not enough free space") : fail(BKE_IO, "write error"));
			/* The entry gets its first cluster now: after a power loss the whole chain can be freed through the .TMP. */
			if (!s.off && f_sync(&fil) != FR_OK)
				return save_end(fail(BKE_IO, "write error"));
			s.off += n;
		} while ((u32)(time_us() - t0) < SLICE_US);
		*done = s.off;
		if (s.off < s.total)
			return 1;
		if (f_close(&fil) != FR_OK)
			return save_end(fail(BKE_IO, "write error"));
		if (g_open(&fil, s.tmp, BKO_READ) != FR_OK || f_size(&fil) != s.total)
			return save_end(fail(BKE_VERIFY, "the file reads back wrong"));
		s.off = 0;
		job = J_VERIFY;
		return 1;
	case J_VERIFY:
		r = compare_slice();
		*done = s.off;
		if (r == 2)
			return 1;
		if (r != 1)
			return save_end(r < 0 ? fail(BKE_IO, "read error") : fail(BKE_VERIFY, "the file reads back wrong"));
		if ((r = finalize(s.bin)))
			return save_end(r);
		if (s.note) {
			job = J_NOTE;
			return 1;
		}
		return save_end(BKE_OK);
	case J_NOTE:                                /* the backup itself is complete; a lost note does not make it bad */
		n = s.total;
		r = write_note();
		save_end(BKE_OK);
		if (r)
			why = "saved, but its text file was not written";
		*done = *total = n;
		return 0;
	default:
		return fail(BKE_IO, "no save is running");
	}
}

/* ---------------------------------------------------------------- the check of the whole disk */
static int check_end(int r)
{
	sv_sd_down();
	job = J_NONE;
	return r;
}

static int check_begin(void)
{
	why = "";
	return sv_sd_up() == SDE_OK ? volume_open() : fail(BKE_DISK, "the disk does not start");
}

static int scan_sector(void)
{
	int r;

	if (sv_sd_read_once(c.lba, sec, 1) && sv_sd_read_once(c.lba, sec, 1) && sv_sd_read_slow(c.lba, sec, 1)) {
		if (!sv_sd_hz())
			return fail(BKE_DISK, "the disk stopped answering");
		c.bad++;
		if (c.lba >= c.fat0 && c.lba < c.root)
			return fail(BKE_FS, "a sector of the FAT cannot be read");
	} else if (c.lba >= c.fat0 && c.lba < c.root && (r = fat_sector(c.lba - c.fat0))) {
		return r;
	}
	c.lba++;
	return BKE_OK;
}

int bk_check_step(u32 *done, u32 *total, u32 *bad)
{
	u32 t0 = time_us();
	int r = BKE_OK;

	*done = *total = *bad = 0;
	if (job && job != J_SCAN && job != J_TREE)
		return fail(BKE_DISK, "the disk is in use");
	if (!job) {
		job = J_SCAN;
		if ((r = check_begin()))
			return check_end(r);
	} else if (job == J_SCAN) {
		while (c.lba < c.nsec && c.bad < MAX_BAD && !(r = scan_sector()) && (u32)(time_us() - t0) < SLICE_US)
			;
		if (!r && c.bad >= MAX_BAD)
			why = "many sectors cannot be read, the check was stopped";
		else if (!r && c.lba == c.nsec) {
			r = fat_end();
			job = J_TREE;
		}
	} else {
		while ((r = tree_sector()) == 1 && (u32)(time_us() - t0) < SLICE_US)
			;
		if (!r) {
			*done = *total = c.nsec, *bad = c.bad;
			return check_end(0);
		}
		if (r == 1)
			r = BKE_OK;
	}
	*done = c.lba, *total = c.nsec, *bad = c.bad;
	if (r || c.bad >= MAX_BAD)
		return check_end(r);
	return 1;
}

void bk_abort(void)
{
	if (job == J_SCAN || job == J_TREE)
		check_end(0);
	else if (job)
		save_end(0);
}

/* ---------------------------------------------------------------- the disk functions of FatFs, one disk */
DSTATUS disk_status(BYTE pdrv) { return pdrv == 0 && sdmmc_sectors() ? 0 : STA_NOINIT; }
DSTATUS disk_initialize(BYTE pdrv) { return disk_status(pdrv); }       /* the card was started by vol_open() */

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count)
{
	if (pdrv != 0)
		return RES_NOTRDY;
	if (!((u32)(unsigned long)buff & 3u))
		return sv_sd_read(sector, buff, count) ? RES_ERROR : RES_OK;
	for (UINT k = 0; k < count; k++) {
		if (sv_sd_read(sector + k, bounce, 1))
			return RES_ERROR;
		memcpy(buff + 512u * k, bounce, 512);
	}
	return RES_OK;
}

/* Second barrier: only during a save, and never below the FAT (partition table, boot sector). */
DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count)
{
	if (pdrv != 0)
		return RES_NOTRDY;
	if (!writing || !fs.fs_type || sector < fs.fatbase) {
		why = "a disk write outside a save was refused";
		return RES_WRPRT;
	}
	if (!((u32)(unsigned long)buff & 3u))
		return sv_sd_write(sector, buff, count) ? RES_ERROR : RES_OK;
	for (UINT k = 0; k < count; k++) {
		memcpy(bounce, buff + 512u * k, 512);
		if (sv_sd_write(sector + k, bounce, 1))
			return RES_ERROR;
	}
	return RES_OK;
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff)
{
	(void)buff;
	return pdrv != 0 ? RES_NOTRDY : cmd == CTRL_SYNC ? RES_OK : RES_PARERR;       /* writes are finished when they return */
}

DWORD get_fattime(void) { return 0x53756000u; }        /* the fixed time of the stock firmware, as core/caldisk.c */
