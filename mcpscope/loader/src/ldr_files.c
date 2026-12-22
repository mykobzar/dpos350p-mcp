/* Files on the device disk over the protocol, REBOOT, and the file part of the loader update — mcpscope loader, stage L1.
 * BASIS: patch/plugin/files.c of the launcher8 r7j loader (commit 6270317, sha256 of the start fceefdab381bd0db), copied and
 * changed; the names files_cmd, copy_checked, valid_program, reboot_pending, files_tick are kept — so the file runs
 * on the disk model L0-B (mcpscope/tools/l0/l0fs.c, as files.c r7j; adapter — mcpscope/loader/host/files.c).
 * Commands and formats — as in r7j (r7j header, below unchanged):
 *   FILE_LIST   path                              → u16 n, n × { u32 size, u8 attr, u8 len, name[len] }
 *   FILE_READ   u32 off, u32 len, path            → data (≤ len)
 *   FILE_WRITE  u32 off, u8 flags, path, 0, data  → u32 size after the write   (flags bit 0: start a new file)
 *   FILE_DELETE path [, 0, u8 flags]              → —   (L3: flags bit 0 — the whole folder; without it a file or an empty folder)
 *   MKDIR       path                              → —   (an existing directory is fine)
 *   FILE_CRC    path                              → u32 size, u32 crc32 (as proto_crc32)
 *   FILE_RENAME src, 0, dst                       → —   copy, check, delete
 *   REBOOT                                        → —   the watchdog resets ~0.5 s after the response has gone out
 * What was changed per the loader spec:
 *  M-1: the loader replacement path is one — LOADER_UPDATE. FILE_WRITE, FILE_DELETE, FILE_RENAME, FILE_MKDIR refuse
 *      for /DPOSMCP.BIN (as in r7j for write and delete) and now also FILE_RENAME into /DPOSMCP.BIN and from/into
 *      /DPOSMCP.BIN.new (in r7j FILE_RENAME .new → /DPOSMCP.BIN was allowed: files.c:170-173). The temporary file
 *      /DPOSMCP.BIN.new is still written and deleted (loader update step 3).
 *  M-2: outside the menu (factory mode) — all write commands and USB_MODE are refused; read and REBOOT — as they were.
 *  Battery >= 4/10 by the loader's measurement before each command that changes the disk; not measured — refusal.
 *  Loader update step 5: while the update procedure runs (question on the screen, replacement) — write commands get "busy".
 *  Loader update steps 4, 6, 7: check of the temporary file (img_check_file — the checks of the initial stage and valid_program r7j,
 *      the descriptor), replacement with a retry and a match against what was shown (upd_fs_replace).
 * Stage L3:
 *  path admission — one function path_ok (operation, path, channel) instead of write_ok / dir_ok r7j: Wr-1 (app files in
 *      /apps/<NAME>/, the folder and the nested FPGA/, CAL/, TMP/), Wr-2 (CAL/), Wr-3 (deletion inside /apps/<NAME>/ and of the
 *      folder itself; /doom, /decoders — only deletion, nested too, only USB), Wr-4 (/DPOSMCP.BIN.new); /fpga, /cal,
 *      /apps/NAME.BIN of the former layout are no longer admitted; over Wi-Fi — everything is refused (no link until L4);
 *  FILE_DELETE with flag 1 deletes the whole folder (rm_tree; Wr-3 "deleting a whole folder — new");
 *  "busy" also for the time of an app start and an FPGA design load (ldr_other_busy). */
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
static u8 ffil2[FIL_SIZE + 16] __attribute__((aligned(8)));
static u8 fdir[FATFS_DIR_SIZE + 48] __attribute__((aligned(8)));
static u8 finf[FILINFO_SIZE + 38] __attribute__((aligned(8)));
static u8 fbuf[4096] __attribute__((aligned(8)));
static u8 reboot_pending;
static u32 ldr_cur_ch;                     /* L4-A: channel of the command being executed (CH_USB / CH_WIFI; set by ldr_wifi.c
                                              wl_proto_cmd for the time of a Wi-Fi command) — path admission, the channel in STAT and in the question */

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

#define LAUNCHER_FILE LDR_FILE           /* what stage 0 loads (patch/loader/loader.c PLUGIN_PATH) */
#define LAUNCHER_NEW  LDR_NEW            /* the temporary file of LOADER_UPDATE (loader update step 3); never renamed */

/* s[0..n) is exactly name (letters in any case: FatFs ignores it). */
static int is_path(const char *s, int n, const char *name)
{
	return n == str_len_f(name) && starts_with(s, name);
}

/* ---- path admission (disk layout spec: admission rules, name rules, write functions) — stage L3 ----
 * The only place where it is decided whether a write command may touch a path. Channels: in the L3 loader there is only USB
 * (Wi-Fi — stage L4), so everything that did not come over USB gets a refusal. What is allowed over USB:
 *   PO_WRITE  (FILE_WRITE, target and source of FILE_RENAME): /DPOSMCP.BIN.new (Wr-4); a file directly in /apps/<NAME>/ (Wr-1:
 *             description, firmware, icon, temporary .new); a file in /apps/<NAME>/FPGA/ (Wr-1: FPGA designs) and in /apps/<NAME>/CAL/
 *             (Wr-2). NOT in TMP/ (Wr-5 — only the app itself), not deeper, not directly in /apps/.
 *   PO_MKDIR  (MKDIR): /apps/<NAME>, /apps/<NAME>/FPGA, /apps/<NAME>/CAL, /apps/<NAME>/TMP (Wr-1).
 *   PO_DELETE (FILE_DELETE of a file or an empty folder) and PO_RMTREE (FILE_DELETE of a whole folder): everything inside /apps/<NAME>/ and
 *             the folder itself (Wr-3); /doom, /decoders and everything inside them — only deletion (Wr-3, one-time);
 *             /DPOSMCP.BIN.new — only PO_DELETE (Wr-4: deleting its own temporary file).
 * Never: /DPOSMCP.BIN (M-1: only LOADER_UPDATE), the disk root, /apps itself, stock firmware folders, everything
 * else; any spelling outside the name rules: ".iso" in any case, ":", "\", "~", "//", components "." and "..", a component with
 * a dot at the end, a space, a byte < 0x20 or >= 0x80 (name characters — only A–Z a–z 0–9 _ . -), a component longer than 48 characters,
 * a path from 128 bytes (take_path). The app folder name — 1–8 characters A–Z 0–9 _ (upper case), the names FPGA, CAL, TMP — as in
 * the layout (upper case); "tmp", "Tmp" — forbidden (FatFs does not distinguish case: it is the same TMP folder). */
enum { PO_WRITE = 1, PO_MKDIR = 2, PO_DELETE = 3, PO_RMTREE = 4 };
#define NAME_MAX_LEN 48                  /* name length up to 48 characters */

static int name_char_ok(int c)
{
	return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-';
}

/* Path spelling per the name rules; along the way — starts and lengths of the first four components. -> number of components or 0 (forbidden). */
static int path_split(const char *s, int n, int st[4], int ln[4])
{
	int i, c0 = 1, k = 0;

	if (n < 2 || n >= FILE_PATH || s[0] != '/')
		return 0;
	for (i = 1; i <= n; i++) {
		if (i == n || s[i] == '/') {
			int len = i - c0;
			if (len < 1 || len > NAME_MAX_LEN)
				return 0;                   /* "//", "/" at the end, a long name */
			if (s[i - 1] == '.')
				return 0;                   /* ".", "..", a name with a dot at the end: FatFs drops the dots — two spellings */
			if (k < 4) {
				st[k] = c0;
				ln[k] = len;
			}
			k++;
			c0 = i + 1;
			continue;
		}
		if (!name_char_ok((unsigned char)s[i]))
			return 0;                           /* space, ":", "\", "~" (FatFs short name), < 0x20, >= 0x80 */
		if (i + 4 <= n && s[i] == '.' && (s[i + 1] | 0x20) == 'i' && (s[i + 2] | 0x20) == 's' &&
		    (s[i + 3] | 0x20) == 'o')
			return 0;                           /* ".iso" anywhere: the stock updater image */
	}
	return k;
}

/* Component s[0..len) is exactly name (case-sensitive). */
static int comp_is(const char *s, int len, const char *name)
{
	int i;

	for (i = 0; i < len; i++)
		if (!name[i] || s[i] != name[i])
			return 0;
	return !name[len];
}

/* Component s[0..len) is name, case-insensitive (as FatFs will find it). */
static int comp_ci(const char *s, int len, const char *name)
{
	int i;

	for (i = 0; i < len; i++)
		if (!name[i] || lower_c(s[i]) != lower_c(name[i]))
			return 0;
	return !name[len];
}

/* App folder name: 1–8 characters A–Z 0–9 _. */
static int app_name_ok(const char *s, int len)
{
	int i;

	if (len < 1 || len > 8)
		return 0;
	for (i = 0; i < len; i++)
		if (!((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '_'))
			return 0;
	return 1;
}

static int sub_is_reserved(const char *s, int len)    /* FPGA, CAL, TMP in any case */
{
	return comp_ci(s, len, "FPGA") || comp_ci(s, len, "CAL") || comp_ci(s, len, "TMP");
}

/* -> 1 if operation op on the path s[0..n) is allowed for channel ch. */
static int path_ok(int op, const char *s, int n, int ch)
{
	int st[4], ln[4], k;

	if (ch != CH_USB && ch != CH_WIFI)
		return 0;                                   /* L4-A: the admission columns are USB and Wi-Fi; there is no other channel */
	k = path_split(s, n, st, ln);
	if (!k)
		return 0;
	if (is_path(s, n, LAUNCHER_FILE))
		return 0;                                   /* M-1: the loader file — only LOADER_UPDATE */
	if (is_path(s, n, LAUNCHER_NEW))
		return op == PO_WRITE || op == PO_DELETE;   /* Wr-4: temporary file; neither folders nor renames */
	if (comp_is(s + st[0], ln[0], "apps")) {
		if (k < 2 || !app_name_ok(s + st[1], ln[1]))
			return 0;                           /* /apps itself and folders not by the folder name rule */
		switch (op) {
		case PO_DELETE:
		case PO_RMTREE:
			return 1;                           /* Wr-3: files and folders inside /apps/<NAME>/ and the folder itself */
		case PO_MKDIR:
			return k == 2 || (k == 3 && (comp_is(s + st[2], ln[2], "FPGA") || comp_is(s + st[2], ln[2], "CAL") ||
			                             comp_is(s + st[2], ln[2], "TMP")));
		case PO_WRITE:
			if (k == 3)
				return !sub_is_reserved(s + st[2], ln[2]);
			return k == 4 && (comp_is(s + st[2], ln[2], "FPGA") || comp_is(s + st[2], ln[2], "CAL"));
		}
		return 0;
	}
	if (comp_is(s + st[0], ln[0], "doom") || comp_is(s + st[0], ln[0], "decoders"))
		return ch == CH_USB && (op == PO_DELETE || op == PO_RMTREE);   /* Wr-3, one-time: only deletion, nested
		                                                                 too, only USB (over Wi-Fi — no) */
	return 0;
}

/* ---- guarding by a question — stage L2, task L2-B ----
 * One function for FILE_DELETE, FILE_RENAME, FILE_WRITE and APP_DELETE; called AFTER path_ok (the path already satisfies the name rules:
 * no "~", ".", "..", dots at the end, long names — FatFs will not find the same folder under another spelling, except for letter case;
 * so CAL is compared case-insensitively, comp_ci). Targets:
 *   GT_APP     1 — /apps/<NAME> with the "whole folder" flag;
 *   GT_CALFILE 2 — any file or folder inside /apps/<NAME>/CAL/ (with and without the flag), except a *.new file directly in CAL/
 *                  (an installation leftover, install step 6; it is deleted without the flag — see file_delete);
 *   GT_CALDIR  3 — /apps/<NAME>/CAL with the "whole folder" flag.
 * Not guarded: APP.INF and other app files, FPGA/, TMP/, an empty CAL folder (without the flag), *.new in CAL/. */
enum { GT_NONE = 0, GT_APP = 1, GT_CALFILE = 2, GT_CALDIR = 3 };
#define GD_GUARDED 22                            /* refusal detail: the target is guarded by a question */

/* The last component of s[0..n) ends with ".new" (case-insensitive) and is not ".new" as a whole. */
static int name_is_new(const char *s, int n, int last_len)
{
	return last_len > 4 && ends_with(s, n, ".new");
}

/* s[0..n) inside /apps/<NAME>/CAL/ (k >= 4, the third component is CAL in any case). -> number of components or 0. */
static int in_cal(const char *s, int n, int st[4], int ln[4])
{
	int k = path_split(s, n, st, ln);

	if (k < 4 || !comp_is(s + st[0], ln[0], "apps") || !app_name_ok(s + st[1], ln[1]) || !comp_ci(s + st[2], ln[2], "CAL"))
		return 0;
	return k;
}

/* A *.new file directly in CAL/ (/apps/<NAME>/CAL/<name>.new, exactly 4 components). */
static int is_cal_new(const char *s, int n)
{
	int st[4], ln[4], k = in_cal(s, n, st, ln);

	return k == 4 && name_is_new(s, n, ln[3]);
}

static int guard_target(const char *s, int n, int tree)
{
	int st[4], ln[4], k = path_split(s, n, st, ln);

	if (k < 2 || !comp_is(s + st[0], ln[0], "apps") || !app_name_ok(s + st[1], ln[1]))
		return GT_NONE;
	if (k == 2)
		return tree ? GT_APP : GT_NONE;
	if (!comp_ci(s + st[2], ln[2], "CAL"))
		return GT_NONE;
	if (k == 3)
		return tree ? GT_CALDIR : GT_NONE;
	if (k == 4 && name_is_new(s, n, ln[3]))
		return GT_NONE;
	return GT_CALFILE;
}

/* FILE_RENAME: source — an app folder, CAL/ or a file in CAL/ — refusal, except CAL/<name>.new → any name in the same
 * CAL/; a destination in CAL/ — only from *.new of the same CAL/. -> 1 allowed, 0 refusal (detail 22). */
static int cal_rename_ok(const char *src, int sl, const char *dst, int dl)
{
	int ss[4], sn[4], ds[4], dn[4], sk, dk, i;

	if (guard_target(src, sl, 1) == GT_APP || guard_target(src, sl, 1) == GT_CALDIR)
		return 0;                                   /* moving an app folder or CAL/ */
	sk = in_cal(src, sl, ss, sn);
	dk = in_cal(dst, dl, ds, dn);
	if (!sk && !dk)
		return 1;                                   /* CAL/ is not touched */
	if (sk != 4 || dk != 4 || !name_is_new(src, sl, sn[3]) || sn[1] != dn[1])
		return 0;
	for (i = 0; i < sn[1]; i++)
		if (src[ss[1] + i] != dst[ds[1] + i])
			return 0;                           /* CAL/ of another app */
	return 1;                                       /* calibration installation: <name>.new → name in the same CAL/ */
}

/* FILE_RENAME src → dst: 0 refused, 1 plain copy, 2 only if src is a valid app (v2).
 * M-1: neither the source nor the target may be the loader file or the temporary file (in r7j there was rule 3:
 * .new → /DPOSMCP.BIN). path_ok does not let them through anyway; the check here is explicit, in case path_ok is edited.
 * The source is deleted after the copy, but it must also pass write admission (PO_WRITE): from /doom, /decoders, TMP/ — no. */
static int rename_ok(const char *src, int sl, const char *dst, int dl, int ch)
{
	if (is_path(src, sl, LAUNCHER_NEW) || is_path(dst, dl, LAUNCHER_FILE) ||
	    is_path(src, sl, LAUNCHER_FILE) || is_path(dst, dl, LAUNCHER_NEW))
		return 0;
	if (!path_ok(PO_WRITE, src, sl, ch) || !path_ok(PO_WRITE, dst, dl, ch))
		return 0;
	if (sl == dl && starts_with(src, dst))
		return 0;                                   /* the same file (one spelling up to case): opening dst anew would empty the source */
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

static int file_write(const u8 *p, u32 n, struct cmd_result *r)
{
	u32 off, bw = 0, size;
	int pl, ost[4], oln[4];
	u8 fresh;

	if (n < 7)
		return E_BAD_LEN;
	off = g32(p);
	fresh = p[4] & 1;
	pl = take_path(p + 5, n - 5);
	if (pl < 0)
		return E_BAD_ARG;
	if (!path_ok(PO_WRITE, (const char *)p + 5, pl, (int)ldr_cur_ch)) {
		r->text = "writing only to /apps/NAME/, its FPGA/ and CAL/, /DPOSMCP.BIN.new (S4 4.1; not TMP/, no .iso)";
		return E_RANGE;
	}
	if (in_cal((const char *)p + 5, pl, ost, oln) && !is_cal_new((const char *)p + 5, pl)) {
		r->detail = GD_GUARDED;                     /* L2: in CAL/ — only *.new; a finished calibration may not be
		                                               overwritten or truncated (FA_CREATE_ALWAYS) without a question */
		r->text = "CAL/: writing only to NAME.new, then FILE_RENAME (S8 5.3.7)";
		return E_STATE;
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
 * only then delete the source. If anything fails the source stays; dst may be left damaged (it is emptied before the copy).
 * Neither name may be the loader or its temporary file (rename_ok, M-1). */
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
	how = rename_ok(src, sl, dst, dl, (int)ldr_cur_ch);
	if (!how) {
		r->text = "rename only within /apps/NAME/ (S4 4.1); the loader only via LOADER_UPDATE (no .iso)";
		return E_RANGE;
	}
	if (!cal_rename_ok(src, sl, dst, dl)) {
		r->detail = GD_GUARDED;                     /* L2 */
		r->text = "guarded: app folder, CAL/ or a CAL file is not moved; into CAL/ only NAME.new of the same CAL/ (S8 5.3.7)";
		return E_STATE;
	}
	if (how == 2 && !valid_program(src, 1)) {
		r->text = "source is not a valid app for this name";
		return E_BAD_ARG;
	}
	for (k = 0; k < 2; k++)                             /* one more try if the read-back does not match */
		if (copy_checked(src, dst) && (how < 2 || valid_program(dst, 1)))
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

/* ---- deletion (Wr-3, Wr-4) ---- */
#define AM_DIR_     0x10                 /* FILINFO fattrib: folder (fw2.h FILINFO_FATTRIB) */
#define RM_MAX_STEPS 65536u              /* limit of folder deletion steps: protection against looping on a damaged directory */

static char rpath[FILE_PATH];

/* Start cluster of the opened folder in DIR (L3-B review no. 1). Stock firmware: f_opendir puts ld_clust of the folder entry into
 * word 2 of DIR (`param_1[2] = FUN_40057cdc(…)`, dpos_named.c FUN_4005aa2c) — offset 8. The model sets its own (offsetof). */
#ifndef FATFS_DIR_SCLUST
#define FATFS_DIR_SCLUST 8
#endif

/* A name from the directory is fit for descending and deleting: not empty, without "/", "\", ":" (a damaged long entry could
 * lead the path elsewhere; L3-B review no. 1). */
static int child_name_ok(const char *nm, u32 len)
{
	u32 i;

	if (!len)
		return 0;
	for (i = 0; i < len; i++)
		if (nm[i] == '/' || nm[i] == '\\' || nm[i] == ':')
			return 0;
	return 1;
}

/* The path exists neither as a file nor as a folder (check after deletion: the command answers when the action is done and checked). */
static int path_gone(const char *path)
{
	int f = ff_open(ffil, path, FA_READ), dd;

	if (f == 0)
		ff_close(ffil);
	dd = ff_opendir(fdir, path);                    /* both checks in a row: without the compiler merging the call tails
	                                                   (an indirect call with two addresses cannot be analysed by pincheck) */
	if (dd == 0)
		ff_closedir(fdir);
	return f != 0 && dd != 0;
}

/* The whole folder top[0..tn): one at a time — the first directory entry (a file is deleted, into a folder — descend), an empty folder
 * is deleted and — a step up; so until top itself. The directory is opened anew at every step: deletion does not happen while
 * the directory is being read. The nested path is not longer than FILE_PATH − 1. A power cut in the middle — the folder is partly deleted; a repeat of the same
 * command finishes it (each entry is deleted by its own stock firmware f_unlink). -> 0 / −1 (r->text — the reason). */
static int rm_tree(const char *top, int tn, struct cmd_result *r)
{
	u32 steps = 0, len, i;
	int n = tn, found, isdir;

	for (i = 0; i < (u32)tn; i++)
		rpath[i] = top[i];
	rpath[n] = 0;
	for (;;) {
		if (++steps > RM_MAX_STEPS) {
			r->text = "folder delete: too many steps (damaged directory?)";
			return -1;
		}
		if (ff_opendir(fdir, rpath) != 0) {
			r->text = n == tn ? "no such folder" : "folder delete: cannot open a subfolder";
			return -1;
		}
		if (*(volatile u32 *)(fdir + FATFS_DIR_SCLUST) == 0) {
			/* A folder with start cluster 0 — FatFs reads it as the disk ROOT (a damaged directory entry).
			 * The review requirement "the first entry is '.'" cannot be done through f_readdir: f_readdir skips the entries "." and
			 * ".." (ff.c R0.13c:2372); the cluster check is the same condition directly. Refusal, nothing further is deleted. */
			ff_closedir(fdir);
			r->text = "folder delete: a folder with start cluster 0 (damaged directory) - nothing more deleted";
			return -1;
		}
		found = isdir = 0;
		len = 0;
		while (ff_readdir(fdir, finf) == 0 && finf[FILINFO_FNAME]) {
			const char *nm = (const char *)finf + FILINFO_FNAME;
			if (nm[0] == '.' && (!nm[1] || (nm[1] == '.' && !nm[2])))
				continue;
			for (len = 0; nm[len] && len < 255; len++)
				;
			found = 1;
			isdir = (finf[FILINFO_FATTRIB] & AM_DIR_) != 0;
			break;
		}
		if (found && n + 1 + (int)len < FILE_PATH) {
			const char *nm = (const char *)finf + FILINFO_FNAME;
			rpath[n] = '/';
			for (i = 0; i < len; i++)
				rpath[n + 1 + i] = nm[i];
			rpath[n + 1 + len] = 0;
		}
		ff_closedir(fdir);
		if (found && !child_name_ok((const char *)finf + FILINFO_FNAME, len)) {
			r->text = "folder delete: a name with / \\ : in the directory (damaged?) - nothing more deleted";
			return -1;
		}
		if (found) {
			if (n + 1 + (int)len >= FILE_PATH) {
				r->text = "folder delete: a nested path is longer than 127 bytes";
				return -1;
			}
			if (isdir) {
				n += 1 + (int)len;              /* descend */
				continue;
			}
			if (ff_unlink(rpath) != 0) {
				r->text = "folder delete: a file cannot be deleted (read-only?)";
				return -1;
			}
			rpath[n] = 0;
			continue;
		}
		if (ff_unlink(rpath) != 0) {            /* the folder is empty: the stock firmware f_unlink deletes an empty folder */
			r->text = "folder delete: an empty folder cannot be deleted";
			return -1;
		}
		if (n == tn)
			return 0;
		while (rpath[n - 1] != '/')             /* step up */
			n--;
		n--;
		rpath[n] = 0;
	}
}

#define FR_NO_FILE_ 4                    /* FatFs FRESULT (as in the stock firmware: f_unlink → 4 no file, 5 no path) */
#define FR_NO_PATH_ 5

/* s[0..n) is exactly /apps/<NAME> (the app folder, not something inside). */
static int is_app_folder(const char *s, int n)
{
	int st[4], ln[4];

	return path_split(s, n, st, ln) == 2 && comp_is(s + st[0], ln[0], "apps") && app_name_ok(s + st[1], ln[1]);
}

/* Deletion of the path s[0..e): tree — the whole folder (rm_tree; for an app folder APP.INF is removed first), otherwise a file or an empty
 * folder (f_unlink). Answers after checking that the path no longer exists. One function for FILE_DELETE and APP_DELETE
 * ("deleted by the same function as FILE_DELETE"). -> protocol status. */
static int del_exec(const char *s, int e, int tree, struct cmd_result *r)
{
	int k;

	if (tree && ff_opendir(fdir, s) == 0) {
		ff_closedir(fdir);
		if (is_app_folder(s, e)) {                  /* APP.INF is the sign of a whole app; it is removed first so that
			                                       the app at any step of the deletion is "not installed completely" */
			int i;
			for (i = 0; i < e; i++)
				rpath[i] = s[i];
			for (i = 0; i < 9; i++)
				rpath[e + i] = "/APP.INF"[i];
			k = ff_unlink(rpath);
			if (k != 0 && k != FR_NO_FILE_ && k != FR_NO_PATH_) {
				r->text = "folder delete: APP.INF cannot be deleted";
				return E_STATE;
			}
		}
		if (rm_tree(s, e, r))
			return E_STATE;
	} else if ((k = ff_unlink(s)) != 0) {
		r->text = k == 7 ? "folder not empty (flag 1: the whole folder) or read-only" : "no such file";
		return E_STATE;
	}
	if (!path_gone(s)) {
		r->text = "deleted but still there";
		return E_INTERNAL;
	}
	r->out_len = 0;
	return OK;
}

/* FILE_DELETE path, 0 [, u8 flags]: flags bit 0 — the whole folder (Wr-3, new); without it — a file or an empty folder
 * (FR_DENIED for a non-empty one). Admission — path_ok (PO_RMTREE / PO_DELETE), then guarding by a question (L2): the whole app
 * folder, the whole CAL/, everything inside CAL/ except *.new — refusal E_STATE, detail 22 (only APP_DELETE). */
static int file_delete(const u8 *p, u32 n, struct cmd_result *r)
{
	int e = take_path(p, n), tree;
	const char *s = (const char *)p;

	if (e < 0)
		return E_BAD_ARG;
	tree = (u32)e + 1 < n && (p[e + 1] & 1);
	if (!path_ok(tree ? PO_RMTREE : PO_DELETE, s, e, (int)ldr_cur_ch)) {
		r->text = "deleting only inside /apps/NAME/ (and the folder), /doom, /decoders, /DPOSMCP.BIN.new (S4 4.1)";
		return E_RANGE;
	}
	if (guard_target(s, e, tree)) {
		r->detail = GD_GUARDED;
		r->text = "guarded by a question on the screen: use APP_DELETE (S8 5.3.7)";
		return E_STATE;
	}
	if (is_cal_new(s, e))
		tree = 0;                                   /* *.new in CAL/ — only a file or an empty folder: the flag does not descend
		                                               inside (a folder "x.new" with calibrations is not deleted bypassing the question) */
	return del_exec(s, e, tree, r);
}

/* ---- loader update: file part (loader update steps 4, 6, 7) ---- */

/* Step 4 checks on the loader image file: the same as those of the initial stage (patch/loader/loader.c:45-56: magic,
 * load address, size != 0, <= 8 MB, multiple of 4, entry point < size, sum of the body words) and of valid_program r7j
 * (hdr_version = 1, nothing after the body); plus the length and CRC-32 of the whole file and the descriptor in the first 4096 bytes of the body.
 * Writes nothing. -> IMG_OK / IMG_NO_FILE / IMG_BAD / IMG_IO. */
static int img_check_file(const char *path, struct img_info *ii)
{
	u32 h[8], br = 0, size, sum = 0, left, k, i, c = 0xffffffffu, first = 1;
	int res = IMG_BAD;
	char *b = (char *)ii;

	for (i = 0; i < sizeof *ii; i++)
		b[i] = 0;
	if (ff_open(ffil, path, FA_READ) != 0)
		return IMG_NO_FILE;
	if (ff_read(ffil, h, sizeof h, &br) != 0) {
		res = IMG_IO;
		goto out;
	}
	if (br != sizeof h)
		goto out;
	c = crc_update(c, (const u8 *)h, sizeof h);
	size = h[3];
	if (h[0] != IMG_MAGIC || h[1] != 1u || h[2] != IMG_LOAD || !size || (size & 3) || size > IMG_MAX || h[4] >= size)
		goto out;
	if (h[4] & 3)
		goto out;      /* review N-5: the initial stage jumps to 0x43100000 + entry (loader.c:63-64) — an odd value
		                  switches the processor to Thumb mode, a multiple of 2 but not of 4 — an ARM instruction off the boundary: garbage
		                  is executed (FINDINGS no. 1). The stage does not check this; the loader does not install such a file */
	for (left = size; left; left -= k) {
		k = left < sizeof fbuf ? left : sizeof fbuf;
		if (ff_read(ffil, fbuf, k, &br) != 0 || br != k)
			goto out;
		c = crc_update(c, fbuf, k);
		for (i = 0; i < k; i += 4)
			sum += g32(fbuf + i);
		if (first) {                                /* descriptor: the first match of the magic, the length and the sum */
			first = 0;
			for (i = 0; i + LDR_DESC_WORDS * 4 <= k && i + LDR_DESC_WORDS * 4 <= LDR_DESC_SCAN; i += 4) {
				u32 w[LDR_DESC_WORDS], j, s = 0;
				for (j = 0; j < LDR_DESC_WORDS; j++)
					w[j] = g32(fbuf + i + 4 * j);
				if (w[0] != LDR_DESC_MAGIC || w[1] != LDR_DESC_WORDS * 4)
					continue;
				for (j = 0; j < LDR_DESC_WORDS - 1; j++)
					s += w[j];
				if (s + w[LDR_DESC_WORDS - 1] != LDR_DESC_CHECK_BASE)
					continue;
				ii->has_desc = 1;
				ii->version = w[2];
				for (j = 0; j < 16; j++)
					ii->build[j] = (char)fbuf[i + 12 + j];
				ii->build[16] = 0;
				break;
			}
		}
	}
	if (sum != h[5] || ff_read(ffil, fbuf, 1, &br) != 0 || br != 0)
		goto out;
	ii->len = sizeof h + size;
	ii->crc = ~c;
	ii->size = size;
	ii->sum = h[5];
	ii->entry = h[4];
	res = IMG_OK;
out:
	ff_close(ffil);
	if (res != IMG_OK)
		ii->has_desc = 0;
	return res;
}

/* Length and CRC-32 of a file (as FILE_CRC). -> 0, −1 no file / read error. */
static int file_len_crc(const char *path, u32 *len, u32 *crc)
{
	u32 br = 0, c = 0xffffffffu, n = 0;
	int r;

	if (ff_open(ffil, path, FA_READ) != 0)
		return -1;
	while ((r = ff_read(ffil, fbuf, sizeof fbuf, &br)) == 0 && br) {
		c = crc_update(c, fbuf, br);
		n += br;
	}
	ff_close(ffil);
	if (r)
		return -1;
	*len = n;
	*crc = ~c;
	return 0;
}

static int img_same(const struct img_info *a, const struct img_info *b)
{
	u32 i;

	if (a->len != b->len || a->crc != b->crc || a->size != b->size || a->sum != b->sum || a->entry != b->entry ||
	    a->has_desc != b->has_desc || a->version != b->version)
		return 0;
	for (i = 0; i < 16; i++)
		if (a->build[i] != b->build[i])
			return 0;
	return 1;
}

/* Steps 6–7: copy of the temporary file over /DPOSMCP.BIN (copy_checked: zero, copy, close, re-read),
 * then the loader file is checked again (img_check_file) and matched against what is shown on the screen (shown);
 * no match — a second attempt, then a refusal. The temporary file is deleted only after a successful check.
 * -> 0 replaced and checked (flags: UF_TMP_LEFT — the temporary one could not be deleted); −1 refusal (flags: UF_FILE_OLD / NEW, UF_TMP_OK). */
static int upd_fs_replace(const struct img_info *shown, int old_known, u32 old_len, u32 old_crc, u32 *flags)
{
	struct img_info got;
	u32 k, len = 0, crc = 0;

	*flags = old_known ? UF_OLD_KNOWN : 0;
	for (k = 0; k < 2; k++)
		if (copy_checked(LDR_NEW, LDR_FILE) && img_check_file(LDR_FILE, &got) == IMG_OK && img_same(&got, shown)) {
			if (ff_unlink(LDR_NEW) != 0)
				*flags |= UF_TMP_LEFT;
			return 0;
		}
	if (!file_len_crc(LDR_FILE, &len, &crc)) {
		if (len == shown->len && crc == shown->crc)
			*flags |= UF_FILE_NEW;
		else if (old_known && len == old_len && crc == old_crc)
			*flags |= UF_FILE_OLD;
	}
	if (img_check_file(LDR_NEW, &got) == IMG_OK && img_same(&got, shown))
		*flags |= UF_TMP_OK;
	return -1;
}

/* Is there enough disk space for the replacement (review N-4): copy_checked opens /DPOSMCP.BIN with FA_CREATE_ALWAYS — the clusters
 * of the former file are freed before the new one is written. Needed: clusters of the new one + 1 spare <= free + clusters of the former one
 * (the former one — only if its length was read). -> 1 enough, 0 not enough or unknown. */
static int ldr_disk_free(u32 *free_cl, u32 *cl_bytes);   /* loader: stock firmware f_getfree; model — FatFs */

static int upd_space_ok(u32 new_len, int old_known, u32 old_len)
{
	u32 fc = 0, cs = 0, need, have;

	if (ldr_disk_free(&fc, &cs) || !cs)
		return 0;
	need = (new_len + cs - 1) / cs + 1;
	have = fc + (old_known ? (old_len + cs - 1) / cs : 0);
	return have >= need;
}

/* ---- command admission (M-2) — the only place where file commands are let through to the disk ---- */
static u32 ldr_mode;                       /* LDR_MENU / LDR_FACTORY / LDR_APP (Cond-1) */
static int upd_busy(void);                 /* ldr_upd.c: the update procedure is running (question, replacement) */
static int ldr_q_busy(void);               /* ldr_q.c: a question of any kind on the screen or its action (L2) */
static u32 ldr_other_busy;                 /* tentative definition (C11 6.9.2); the variable itself — ldr_upd.c (Cond-5):
                                              app start, FPGA design load (set by the start code, L3-A) — "busy" */
static u32 ldr_batt_level(void);           /* loader: level 0…10 by own measurement; LDR_BATT_UNKNOWN — not measured */

static int files_is_write(uint16_t cmd)
{
	return cmd == C_FILE_WRITE || cmd == C_FILE_DELETE || cmd == C_MKDIR || cmd == C_FILE_RENAME;
}

static int files_gate(uint16_t cmd, struct cmd_result *r)
{
	u32 lv;

	if (ldr_mode != LDR_MENU && (files_is_write(cmd) || cmd == C_USB_MODE)) {
		r->text = "factory mode: only reading and REBOOT (S8 2.2)";
		return E_STATE;
	}
	if (!files_is_write(cmd))
		return OK;
	if (upd_busy()) {
		r->text = "busy: loader update in progress";
		return E_BUSY;
	}
	if (ldr_q_busy()) {                             /* L2: a question about the ESP module or about deletion on the screen */
		r->detail = 2;
		r->text = "busy: a question is on the screen";
		return E_BUSY;
	}
	if (ldr_other_busy) {
		r->text = "busy: app start or FPGA load in progress";
		return E_BUSY;
	}
	lv = ldr_batt_level();
	if (lv == LDR_BATT_UNKNOWN) {
		r->text = "battery not measured: no writing";
		return E_STATE;
	}
	if (lv < LDR_BATT_MIN) {
		r->detail = (uint16_t)lv;
		r->text = "battery below 4/10: no writing";
		return E_STATE;
	}
	return OK;
}

/* E_UNKNOWN_CMD if cmd is not a file command. */
static u32 files_last_ms, files_seen;      /* last file command (the launcher keeps the power on while the PC installs) */

static int files_cmd(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	int e;

	if (cmd >= C_FILE_LIST && cmd <= C_FILE_RENAME) {
		files_last_ms = REG32(FW_TICK_MS);
		files_seen = 1;
	}
	if ((cmd >= C_FILE_LIST && cmd <= C_FILE_RENAME) || cmd == C_REBOOT || cmd == C_USB_MODE) {
		e = files_gate(cmd, r);
		if (e != OK)
			return e;
	}

	switch (cmd) {
	case C_FILE_LIST:   return file_list(p, n, r);
	case C_FILE_READ:   return file_read(p, n, r);
	case C_FILE_WRITE:  return file_write(p, n, r);
	case C_FILE_CRC:    return file_crc(p, n, r);
	case C_FILE_RENAME: return file_rename(p, n, r);
	case C_FILE_DELETE:
		return file_delete(p, n, r);
	case C_MKDIR:
		if ((e = take_path(p, n)) < 0)
			return E_BAD_ARG;
		if (!path_ok(PO_MKDIR, (const char *)p, e, (int)ldr_cur_ch)) {
			r->text = "folders only /apps/NAME and its FPGA, CAL, TMP (S4 4.1)";
			return E_RANGE;
		}
		e = ff_mkdir((const char *)p);
		if (e != 0 && e != FR_EXIST)
			return E_STATE;
		r->out_len = 0;
		return OK;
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
