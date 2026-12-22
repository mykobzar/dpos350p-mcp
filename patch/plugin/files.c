/* Files on the instrument's USB disk over the protocol, and REBOOT (dpos350p/docs/23_launcher_plan.md L8), shared by the launcher
 * and the MCP plugin (included after proto.c and usblink.c). The firmware's FatFs does the work (main loop only, so nothing else
 * touches the disk meanwhile); the SPI NOR is never written.
 *   FILE_LIST   path                              → u16 n, n × { u32 size, u8 attr, u8 len, name[len] }
 *   FILE_READ   u32 off, u32 len, path            → data (≤ len)
 *   FILE_WRITE  u32 off, u8 flags, path, 0, data  → u32 size after the write   (flags bit 0: start a new file)
 *   FILE_DELETE path                              → —
 *   MKDIR       path                              → —   (an existing directory is fine)
 *   FILE_CRC    path                              → u32 size, u32 crc32 (as proto_crc32)
 *   FILE_RENAME src, 0, dst                       → —   copy, check, delete (FatFs of the firmware has no f_rename);
 *                                                       to a .BIN in /apps only if src is a valid app (header v2) with a
 *                                                       correct sum; to /DPOSMCP.BIN only from /DPOSMCP.BIN.new and only if it
 *                                                       is a valid plugin (header v1, the same checks as stage 0)
 *   REBOOT                                        → —   the watchdog resets ~0.5 s after the response has gone out
 * Writing (FILE_WRITE, both names of FILE_RENAME) only where installation from the PC puts things (C7, docs/48, docs/57):
 * /apps/…, /fpga/…, /cal/… (docs/48; /decoders is NOT allowed); never a name with ".iso"
 * (the stock updater image), ':' or '\\', or a "." / ".." component. FILE_DELETE: the same places; MKDIR: those folders
 * and folders inside them. /apps/<name>.BIN is not written directly: only <name>.new + FILE_RENAME, which
 * checks the program (valid_program). The launcher itself (2026-11-15, a partial reversal of T-013 for
 * /DPOSMCP.BIN only): FILE_WRITE and FILE_DELETE of /DPOSMCP.BIN.new, FILE_RENAME /DPOSMCP.BIN.new → /DPOSMCP.BIN with
 * valid_program(src, 0); /DPOSMCP.BIN itself is never written directly nor deleted. Every rename checks the copy (size
 * and CRC-32 read back from the disk, and valid_program for a program) before the source is deleted. Reading, listing
 * and CRC are unchanged. */
#define C_FILE_LIST   0x0500
#define C_FILE_READ   0x0501
#define C_FILE_WRITE  0x0502
#define C_FILE_DELETE 0x0503
#define C_MKDIR       0x0504
#define C_FILE_CRC    0x0505
#define C_FILE_RENAME 0x0506
#define C_REBOOT      0x0512
#define C_USB_MODE    0x0513           /* u8 1 = USB on now, 0 = off now (usblink.c); answers usb_type */
#define CAPS_FILES    (1u << 16)

#define ff_open     ((int (*)(void *, const char *, u8))FW_F_OPEN)
#define ff_read     ((int (*)(void *, void *, u32, u32 *))FW_F_READ)
#define ff_write    ((int (*)(void *, const void *, u32, u32 *))FW_F_WRITE)
#define ff_lseek    ((int (*)(void *, u64))FW_F_LSEEK)
#define ff_close    ((int (*)(void *))FW_F_CLOSE)
#define ff_unlink   ((int (*)(const char *))FW_F_UNLINK)
#define ff_mkdir    ((int (*)(const char *))FW_F_MKDIR)
#define ff_opendir  ((int (*)(void *, const char *))FW_F_OPENDIR)
#define ff_readdir  ((int (*)(void *, void *))FW_F_READDIR)
#define ff_closedir ((int (*)(void *))FW_F_CLOSEDIR)
#define fw_reboot   ((void (*)(void))FW_REBOOT)
#define FR_EXIST    8
#define FILE_PATH   128

static u8 ffil[FIL_SIZE + 16] __attribute__((aligned(8)));
#ifndef FILES_READONLY
static u8 ffil2[FIL_SIZE + 16] __attribute__((aligned(8)));
#endif
static u8 fdir[FATFS_DIR_SIZE + 48] __attribute__((aligned(8)));
static u8 finf[FILINFO_SIZE + 38] __attribute__((aligned(8)));
static u8 fbuf[4096] __attribute__((aligned(8)));
static u8 reboot_pending;

static u32 g32(const u8 *p) { return p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24; }
static void p32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }

/* A NUL-terminated path inside p[0..n); returns its length or -1. */
static int take_path(const u8 *p, u32 n)
{
	u32 i;

	for (i = 0; i < n && i < FILE_PATH; i++)
		if (!p[i])
			return i ? (int)i : -1;
	return -1;
}

static u32 fsize(void *f) { return (u32) * (volatile u64 *)((u8 *)f + FIL_OBJSIZE); }

static u32 crc_update(u32 c, const u8 *p, u32 n)
{
	while (n--)
		c = crc32_table[(c ^ *p++) & 0xff] ^ (c >> 8);
	return c;
}

#ifndef FILES_READONLY
static int ends_with(const char *s, int n, const char *tail)
{
	int t = 0;

	while (tail[t])
		t++;
	if (n < t)
		return 0;
	for (int i = 0; i < t; i++)
		if ((s[n - t + i] | 0x20) != (tail[i] | 0x20))
			return 0;
	return 1;
}

static int str_len_f(const char *s)
{
	int n = 0;
	while (s[n])
		n++;
	return n;
}

static int lower_c(int c)
{
	return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

static int starts_with(const char *s, const char *head)
{
	while (*head)
		if (lower_c(*s++) != lower_c(*head++))     /* letters only: 0x0F must not match '/' */
			return 0;
	return 1;
}

#define LAUNCHER_FILE "/DPOSMCP.BIN"       /* what stage 0 loads (patch/loader/loader.c PLUGIN_PATH) */
#define LAUNCHER_NEW  "/DPOSMCP.BIN.new"   /* the only way to it: written here, checked and copied by FILE_RENAME */

/* s[0..n) is exactly name (letters in any case: FatFs ignores it). */
static int is_path(const char *s, int n, const char *name)
{
	return n == str_len_f(name) && starts_with(s, name);
}

/* Paths writing commands may touch (see the header). n = strlen(s). */
static int write_ok(const char *s, int n)
{
	static const char *const dirs[] = { "/apps/", "/fpga/", "/cal/" };
	int i;

	if (n < 2 || s[0] != '/' || s[n - 1] == '.' || s[n - 1] == ' ')
		return 0;                                   /* FatFs drops trailing '.' / ' ': would dodge the ".BIN" check */
	for (i = 0; i < n; i++) {
		if ((unsigned char)s[i] < 0x20)
			return 0;                           /* control bytes cut the path inside FatFs */
		if (s[i] == ':' || s[i] == '\\')
			return 0;
		if (s[i] == '~' || (unsigned char)s[i] >= 0x80)
			return 0;                           /* '~': FatFs finds a long name also by its 8.3 alias ("/cal/112233~1.CAL"), and every
			                                       alias contains '~'; with no file locking rename_ok would not see that two paths are one
			                                       file. >= 0x80: FatFs folds the case of non-ASCII letters (e/E with accent), starts_with
			                                       only of ASCII: the same file under two spellings */
		if (s[i] == '/' && i > 0 && (s[i - 1] == '/' || s[i - 1] == '.' || s[i - 1] == ' '))
			return 0;                           /* "//" and a component ending in '.' / ' ': FatFs folds them away, so every
			                                       allowed path has exactly one spelling (up to case): rename_ok relies on it */
		if (s[i] == '.' && s[i - 1] == '/' && (i + 1 == n || s[i + 1] == '/' || (s[i + 1] == '.' && (i + 2 == n || s[i + 2] == '/'))))
			return 0;                           /* "." or ".." component */
		if (i + 4 <= n && s[i] == '.' && (s[i + 1] | 0x20) == 'i' && (s[i + 2] | 0x20) == 's' && (s[i + 3] | 0x20) == 'o')
			return 0;                           /* ".iso" anywhere: the stock updater image */
	}
	if (is_path(s, n, LAUNCHER_NEW))
		return 1;                                   /* 2026-11-15; /DPOSMCP.BIN itself only via rename_ok */
	for (i = 0; i < (int)(sizeof dirs / sizeof dirs[0]); i++)
		if (starts_with(s, dirs[i]) && s[str_len_f(dirs[i])])
			return 1;
	return 0;
}

/* MKDIR: one of the folders of write_ok, or a folder inside one (write_ok of the path; not the launcher's .new name). */
static int dir_ok(const char *s, int n)
{
	static const char *const dirs[] = { "/apps", "/fpga", "/cal" };
	int i;

	for (i = 0; i < (int)(sizeof dirs / sizeof dirs[0]); i++)
		if (n == str_len_f(dirs[i]) && starts_with(s, dirs[i]))
			return 1;
	return write_ok(s, n) && !is_path(s, n, LAUNCHER_NEW);
}

/* FILE_RENAME src → dst: 0 refused, 1 plain copy, 2 only if src is a valid app (v2), 3 only if src is a valid plugin (v1). */
static int rename_ok(const char *src, int sl, const char *dst, int dl)
{
	if (is_path(src, sl, LAUNCHER_NEW) || is_path(dst, dl, LAUNCHER_FILE))
		return is_path(src, sl, LAUNCHER_NEW) && is_path(dst, dl, LAUNCHER_FILE) ? 3 : 0;
	if (!write_ok(src, sl) || !write_ok(dst, dl) || is_path(dst, dl, LAUNCHER_NEW))
		return 0;
	if (sl == dl && starts_with(src, dst))
		return 0;                                   /* the same file (write_ok leaves one spelling up to case): opening dst anew would empty the source */
	return starts_with(dst, "/apps/") && ends_with(dst, dl, ".BIN") ? 2 : 1;
}

/* The same checks as stage 0 (v1, /DPOSMCP.BIN) and the launcher (v2, /apps): magic, version, address range, size, entry, sum. */
static int valid_program(const char *path, int app)
{
	u32 h[8], br = 0, size, sum = 0, left, k, i;
	int ok = 0;

	if (ff_open(ffil, path, FA_READ) != 0)
		return 0;
	if (ff_read(ffil, h, sizeof h, &br) == 0 && br == sizeof h && h[0] == 0x50434d44u && h[1] == (app ? 2u : 1u)) {
		size = h[3];
		ok = size && !(size & 3) && h[4] < size &&
		     (app ? h[2] >= 0x43800000u && h[2] + size <= 0x43ff0000u : h[2] == 0x43100000u && size <= 0x00800000u);
		if (ok && app)
			ok = ff_read(ffil, fbuf, 32, &br) == 0 && br == 32 && fbuf[0];      /* name */
		for (left = size; ok && left; left -= k) {
			k = left < sizeof fbuf ? left : sizeof fbuf;
			if (ff_read(ffil, fbuf, k, &br) != 0 || br != k)
				ok = 0;
			for (i = 0; ok && i < k; i += 4)
				sum += g32(fbuf + i);
		}
		ok = ok && sum == h[5] && ff_read(ffil, fbuf, 1, &br) == 0 && br == 0;   /* nothing after the payload */
	}
	ff_close(ffil);
	return ok;
}
#endif

static int file_list(const u8 *p, u32 n, struct cmd_result *r)
{
	u8 *o = r->out;
	u32 used = 2, cnt = 0, len;

	if (take_path(p, n) < 0)
		return E_BAD_ARG;
	if (ff_opendir(fdir, (const char *)p) != 0) {
		r->text = "no such directory";
		return E_STATE;
	}
	while (ff_readdir(fdir, finf) == 0 && finf[FILINFO_FNAME]) {
		const char *name = (const char *)finf + FILINFO_FNAME;
		for (len = 0; name[len] && len < 255; len++)
			;
		if (used + 6 + len > MAX_RESP)
			break;
		p32(o + used, (u32) * (u64 *)(finf + FILINFO_FSIZE));
		o[used + 4] = finf[FILINFO_FATTRIB];
		o[used + 5] = (u8)len;
		for (u32 i = 0; i < len; i++)
			o[used + 6 + i] = (u8)name[i];
		used += 6 + len;
		cnt++;
	}
	ff_closedir(fdir);
	o[0] = (u8)cnt;
	o[1] = (u8)(cnt >> 8);
	r->out_len = used;
	return OK;
}

static int file_read(const u8 *p, u32 n, struct cmd_result *r)
{
	u32 off, len, br = 0;

	if (n < 9 || take_path(p + 8, n - 8) < 0)
		return E_BAD_LEN;
	off = g32(p);
	len = g32(p + 4);
	if (len > MAX_RESP)
		len = MAX_RESP;
	if (ff_open(ffil, (const char *)p + 8, FA_READ) != 0) {
		r->text = "no such file";
		return E_STATE;
	}
	if (ff_lseek(ffil, off) != 0 || ff_read(ffil, r->out, len, &br) != 0) {
		ff_close(ffil);
		return E_INTERNAL;
	}
	ff_close(ffil);
	r->out_len = br;
	return OK;
}

#ifndef FILES_READONLY
static int file_write(const u8 *p, u32 n, struct cmd_result *r)
{
	u32 off, bw = 0, size;
	int pl;
	u8 fresh;

	if (n < 7)
		return E_BAD_LEN;
	off = g32(p);
	fresh = p[4] & 1;
	pl = take_path(p + 5, n - 5);
	if (pl < 0)
		return E_BAD_ARG;
	if (!write_ok((const char *)p + 5, pl)) {
		r->text = "writing only to /apps, /fpga, /cal, /DPOSMCP.BIN.new (no .iso)";
		return E_RANGE;
	}
	if (starts_with((const char *)p + 5, "/apps/") && ends_with((const char *)p + 5, pl, ".BIN")) {
		r->text = "programs only via NAME.new + FILE_RENAME (checked there)";
		return E_RANGE;
	}
	if (ff_open(ffil, (const char *)p + 5, FA_WRITE | (fresh ? FA_CREATE_ALWAYS : FA_OPEN_ALWAYS)) != 0) {
		r->text = "cannot open for writing";
		return E_STATE;
	}
	if (ff_lseek(ffil, off) != 0 || ff_write(ffil, p + 6 + pl, n - 6 - (u32)pl, &bw) != 0 || bw != n - 6 - (u32)pl) {
		ff_close(ffil);
		r->text = "write failed (disk full?)";
		return E_INTERNAL;
	}
	size = fsize(ffil);
	ff_close(ffil);
	p32(r->out, size);
	r->out_len = 4;
	return OK;
}
#endif

static int file_crc(const u8 *p, u32 n, struct cmd_result *r)
{
	u32 br = 0, c = 0xffffffffu, size;

	if (take_path(p, n) < 0)
		return E_BAD_ARG;
	if (ff_open(ffil, (const char *)p, FA_READ) != 0) {
		r->text = "no such file";
		return E_STATE;
	}
	size = fsize(ffil);
	while (ff_read(ffil, fbuf, sizeof fbuf, &br) == 0 && br)
		c = crc_update(c, fbuf, br);
	ff_close(ffil);
	p32(r->out, size);
	p32(r->out + 4, ~c);
	r->out_len = 8;
	return OK;
}

#ifndef FILES_READONLY
/* Copy src → dst (dst is emptied first) and read dst back: 1 if dst has the size and CRC-32 of what was read from src. */
static int copy_checked(const char *src, const char *dst)
{
	u32 br = 0, bw = 0, size = 0, c = 0xffffffffu, c2 = 0xffffffffu, size2 = 0;
	int ok = 1;

	if (ff_open(ffil, src, FA_READ) != 0)
		return 0;
	if (ff_open(ffil2, dst, FA_WRITE | FA_CREATE_ALWAYS) != 0) {
		ff_close(ffil);
		return 0;
	}
	while (ok && ff_read(ffil, fbuf, sizeof fbuf, &br) == 0 && br) {
		c = crc_update(c, fbuf, br);
		size += br;
		ok = ff_write(ffil2, fbuf, br, &bw) == 0 && bw == br;
	}
	ok = ok && size == fsize(ffil);                     /* the loop ended at the end, not on a read error */
	if (ff_close(ffil2) != 0)                           /* f_close flushes the last sector and the directory entry */
		ok = 0;
	ff_close(ffil);
	if (!ok || ff_open(ffil2, dst, FA_READ) != 0)
		return 0;
	while (ff_read(ffil2, fbuf, sizeof fbuf, &br) == 0 && br) {
		c2 = crc_update(c2, fbuf, br);
		size2 += br;
	}
	ok = size2 == size && size2 == fsize(ffil2) && c2 == c;
	ff_close(ffil2);
	return ok;
}

/* No f_rename in the firmware: copy, read the copy back (size, CRC-32; for a program also valid_program of the copy), and
 * only then delete the source. If anything fails the source stays; dst may be left damaged (it is emptied before the copy) —
 * a damaged /DPOSMCP.BIN is refused by stage 0 at the next boot (the stock firmware starts, docs/57 §8a), the running
 * launcher is in RAM and keeps working, so the PC repeats the rename from the intact .new or puts the old file back. */
static int file_rename(const u8 *p, u32 n, struct cmd_result *r)
{
	int sl = take_path(p, n), dl, how, k;
	const char *src = (const char *)p, *dst;

	if (sl < 0)
		return E_BAD_ARG;
	dst = src + sl + 1;
	dl = take_path((const u8 *)dst, n - (u32)sl - 1);
	if (dl < 0)
		return E_BAD_ARG;
	how = rename_ok(src, sl, dst, dl);
	if (!how) {
		r->text = "rename only within /apps, /fpga, /cal, or /DPOSMCP.BIN.new to /DPOSMCP.BIN (no .iso)";
		return E_RANGE;
	}
	if (how >= 2 && !valid_program(src, how == 2)) {
		r->text = "source is not a valid plugin / app for this name";
		return E_BAD_ARG;
	}
	for (k = 0; k < 2; k++)                             /* one more try if the read-back does not match */
		if (copy_checked(src, dst) && (how < 2 || valid_program(dst, how == 2)))
			break;
	if (k == 2) {
		r->text = "copy failed or read back wrong; source kept";
		return E_INTERNAL;
	}
	if (ff_unlink(src) != 0) {
		r->text = "copied and checked, source not deleted";
		return E_STATE;
	}
	r->out_len = 0;
	return OK;
}
#endif

/* E_UNKNOWN_CMD if cmd is not a file command. */
static u32 files_last_ms, files_seen;      /* last file command (the launcher keeps the power on while the PC installs) */

static int files_cmd(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r)
{
#ifndef FILES_READONLY
	int e;
#endif

	if (cmd >= C_FILE_LIST && cmd <= C_FILE_RENAME) {
		files_last_ms = REG32(FW_TICK_MS);
		files_seen = 1;
	}

	switch (cmd) {
	case C_FILE_LIST:   return file_list(p, n, r);
	case C_FILE_READ:   return file_read(p, n, r);
	case C_FILE_CRC:    return file_crc(p, n, r);
#ifdef FILES_READONLY
	case C_FILE_WRITE:
	case C_FILE_RENAME:
	case C_FILE_DELETE:
	case C_MKDIR:
		r->text = "the disk is read-only in this variant (reading and listing work)";
		return E_STATE;
#else
	case C_FILE_WRITE:  return file_write(p, n, r);
	case C_FILE_RENAME: return file_rename(p, n, r);
	case C_FILE_DELETE:
		if ((e = take_path(p, n)) < 0)
			return E_BAD_ARG;
		if (!write_ok((const char *)p, e)) {
			r->text = "deleting only in /apps, /fpga, /cal and /DPOSMCP.BIN.new";
			return E_RANGE;
		}
		if (ff_unlink((const char *)p) != 0) {
			r->text = "no such file";
			return E_STATE;
		}
		r->out_len = 0;
		return OK;
	case C_MKDIR:
		if ((e = take_path(p, n)) < 0)
			return E_BAD_ARG;
		if (!dir_ok((const char *)p, e)) {
			r->text = "folders only /apps, /fpga, /cal and inside them";
			return E_RANGE;
		}
		e = ff_mkdir((const char *)p);
		if (e != 0 && e != FR_EXIST)
			return E_STATE;
		r->out_len = 0;
		return OK;
#endif
	case C_REBOOT:
		reboot_pending = 1;
		r->out_len = 0;
		return OK;
	case C_USB_MODE:
		if (n < 1 || p[0] > 1)
			return E_BAD_ARG;
		usb_mode(p[0]);
		r->out[0] = REG8(FW_USB_TYPE);
		r->out_len = 1;
		return OK;
	}
	return E_UNKNOWN_CMD;
}

/* Once per frame: reboot once the REBOOT response has gone out (the PC sees the OK first). */
static void files_tick(void)
{
	if (reboot_pending && !out_frame) {
		fw_reboot();
		for (;;)
			;
	}
}
