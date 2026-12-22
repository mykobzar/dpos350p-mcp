/* App and calibration deletion - on-screen question (APP_DELETE / APP_DELETE_STAT) - mcpscope loader, stage L2
 * (task L2-B, new file). Per the loader spec (app deletion; admission; detail; targets, commands,
 * STAT; texts); view and touch protection - as in ldr_ask.c. Built both for the device and for the PC (disk model L0-B).
 * The request itself deletes nothing; after confirmation the deletion is done by the same function as FILE_DELETE (ldr_files.c del_exec).
 *
 * What is not in the specification and how it is done (L2-B, for approval):
 *  - request flags with extra bits and extra bytes after the flags - E_BAD_ARG / E_BAD_LEN, detail 17 (detail 17 -
 *    "request of the wrong length / field out of range");
 *  - STAT +20 bit 0 "APP.INF read" - the file was read and contains the key name=;
 *  - the result of target 3 above the menu - "Deleted: /apps/<NAME>/CAL" (the spec names only targets 1 and 2);
 *  - the number of files in CAL/ is unknown (0xFFFFFFFF) - "?" on the screen;
 *  - folder traversal - one entry at a time with the directory reopened (like rm_tree), no more than RM_MAX_STEPS steps. */
#define C_APP_DELETE      0x0522
#define C_APP_DELETE_STAT 0x0523
#define DEL_STAT_LEN      136u
#define CAPS_APP_DELETE   (1u << 20)             /* per the loader spec: GET_INFO +8 bit 20 */

enum { DQ_NONE = 0, DQ_WAIT = 1, DQ_DECLINED = 2, DQ_TIMEOUT = 3, DQ_DELETING = 4, DQ_DONE = 5, DQ_FAILED = 6, DQ_COND = 7 };
/* detail (§5.3.4) */
enum { DD_NOT_MENU = 1, DD_BUSY = 2, DD_COOLDOWN = 3, DD_BATT_LOW = 4, DD_BATT_UNKNOWN = 5, DD_NO_TARGET = 6,
       DD_NOT_GUARDED = 7, DD_IO = 8, DD_BAD_LEN = 17 };
#define DQF_INF 1u                                /* STAT +20: APP.INF read */
#define WALK_DEPTH 64

static struct {
	u32 state, channel, target, reason, batt_req;
	struct ask q;
	u32 files, bytes, cal_files, flags;
	char name[32], version[16], dir[16], calname[48];
	char path[FILE_PATH];
	int pl, tree;
	u32 t_end, ended;
} dq;

static int delq_busy(void)
{
	return dq.state == DQ_WAIT || dq.state == DQ_DELETING;
}

/* Traversal of folder top[0..tn) without changes: number of files and bytes (saturating). The directory is reopened at every step
 * (one DIR structure, like rm_tree), the position at each level - an entry counter. -> 0, -1 error (corrupted directory,
 * deeper than WALK_DEPTH, path longer than FILE_PATH - 1, step limit). */
static int walk_count(const char *top, int tn, u32 *files, u32 *bytes)
{
	u32 idx[WALK_DEPTH], steps = 0, len, i, skip;
	int n = tn, depth = 0, found, isdir;
	u64 sz;

	*files = 0;
	*bytes = 0;
	for (i = 0; i < (u32)tn; i++)
		rpath[i] = top[i];
	rpath[n] = 0;
	idx[0] = 0;
	for (;;) {
		if (++steps > RM_MAX_STEPS)
			return -1;
		if (ff_opendir(fdir, rpath) != 0)
			return -1;
		if (*(volatile u32 *)(fdir + FATFS_DIR_SCLUST) == 0) {
			ff_closedir(fdir);                  /* cluster 0 - FatFs reads the root (like rm_tree) */
			return -1;
		}
		found = isdir = 0;
		len = 0;
		skip = idx[depth];
		sz = 0;
		while (ff_readdir(fdir, finf) == 0 && finf[FILINFO_FNAME]) {
			const char *nm = (const char *)finf + FILINFO_FNAME;
			if (nm[0] == '.' && (!nm[1] || (nm[1] == '.' && !nm[2])))
				continue;
			if (skip) {
				skip--;
				continue;
			}
			for (len = 0; nm[len] && len < 255; len++)
				;
			found = 1;
			isdir = (finf[FILINFO_FATTRIB] & AM_DIR_) != 0;
			sz = *(u64 *)(finf + FILINFO_FSIZE);
			break;
		}
		ff_closedir(fdir);
		if (!found) {
			if (!depth)
				return 0;
			while (rpath[n - 1] != '/')     /* step up */
				n--;
			n--;
			rpath[n] = 0;
			depth--;
			idx[depth]++;
			continue;
		}
		if (!isdir) {
			(*files)++;
			*bytes = sz > 0xFFFFFFFFu - *bytes ? 0xFFFFFFFFu : *bytes + (u32)sz;
			idx[depth]++;
			continue;
		}
		if (!child_name_ok((const char *)finf + FILINFO_FNAME, len) || n + 1 + (int)len >= FILE_PATH ||
		    depth + 1 >= WALK_DEPTH)
			return -1;
		rpath[n] = '/';
		for (i = 0; i < len; i++)
			rpath[n + 1 + i] = ((const char *)finf + FILINFO_FNAME)[i];
		n += 1 + (int)len;
		rpath[n] = 0;
		depth++;
		idx[depth] = 0;
	}
}

/* Value of key key ("name=") from the APP.INF text b[0..n) - into out (up to cap bytes, without NUL if exactly cap). -> 1 found. */
static int inf_value(const char *b, u32 n, const char *key, char *out, u32 cap)
{
	u32 i = 0, kl = 0, j;

	while (key[kl])
		kl++;
	while (i < n) {
		u32 e = i;
		while (e < n && b[e] != '\n')
			e++;
		if (e - i >= kl) {
			for (j = 0; j < kl && b[i + j] == key[j]; j++)
				;
			if (j == kl) {
				u32 v = i + kl, k;
				if (e > v && b[e - 1] == '\r')
					e--;
				for (k = 0; k < cap; k++)
					out[k] = v + k < e ? b[v + k] : 0;
				return 1;
			}
		}
		i = e + 1;
	}
	return 0;
}

/* APP.INF of folder dir (<= 2048 bytes, per the disk spec): name, version. The buffer is at file level (return 1 L4-S, S-1: exchange buffers
 * have names so that MEM_READ over USB does not return them, ldr_wifi_dev.c mr_deny). */
static char dq_inf_buf[2048];
static u8 dq_out[8];                           /* deletion reply (delq_do_delete) - same place */

static void delq_read_inf(const char *app, int al)
{
	char *ib = dq_inf_buf;
	u32 br = 0, i;
	int k;

	for (k = 0; k < al; k++)
		rpath[k] = app[k];
	for (i = 0; i < 9; i++)
		rpath[al + i] = "/APP.INF"[i];
	if (ff_open(ffil, rpath, FA_READ) != 0)
		return;
	if (ff_read(ffil, ib, sizeof dq_inf_buf, &br) == 0 && inf_value(ib, br, "name=", dq.name, sizeof dq.name)) {
		dq.flags |= DQF_INF;
		inf_value(ib, br, "version=", dq.version, sizeof dq.version);
	}
	ff_close(ffil);
}

static u32 delq_stat(u8 *o, u32 now)
{
	u32 i;

	for (i = 0; i < DEL_STAT_LEN; i++)
		o[i] = 0;
	o[0] = (u8)dq.state;
	o[1] = (u8)(dq.state == DQ_WAIT ? ask_left_s(&dq.q, now) : 0);
	o[2] = (u8)dq.channel;
	o[3] = (u8)dq.target;
	o[4] = (u8)dq.reason;
	o[5] = (u8)(dq.state == DQ_WAIT ? dq.q.phase : 0);
	o[6] = (u8)dq.batt_req;
	p32(o + 8, dq.files);
	p32(o + 12, dq.bytes);
	p32(o + 16, dq.cal_files);
	p32(o + 20, dq.flags);
	for (i = 0; i < 32; i++)
		o[24 + i] = (u8)dq.name[i];
	for (i = 0; i < 16; i++)
		o[56 + i] = (u8)dq.version[i];
	for (i = 0; i < 16; i++)
		o[72 + i] = (u8)dq.dir[i];
	for (i = 0; i < 48; i++)
		o[88 + i] = (u8)dq.calname[i];
	return DEL_STAT_LEN;
}

static const char *const delq_why[] = {
	"", "not in the loader menu", "busy (app start, FPGA load or a question on the screen)",
	"refused or unanswered less than 60 s ago", "battery below 40%", "battery not measured", "no such target",
	"target is not guarded: use FILE_DELETE (or the path is not valid)", "disk read error",
};

static int delq_fail(struct cmd_result *r, u32 detail, int st)
{
	r->detail = (uint16_t)detail;
	r->text = detail < sizeof delq_why / sizeof delq_why[0] ? delq_why[detail] : "bad request";
	return st;
}

/* APP_DELETE (per the loader spec): path, 0 [, u8 flags]. Sets up the question; deletes nothing. -> status; OK - like APP_DELETE_STAT. */
static int delq_request(const u8 *p, u32 n, u32 channel, struct cmd_result *r, u32 now)
{
	const char *s = (const char *)p;
	int e = take_path(p, n), tree, st[4], ln[4], k, i, al;
	u32 lv, files = 0, bytes = 0, cf = 0, cb = 0;

	if (e < 0)
		return delq_fail(r, DD_NOT_GUARDED, E_BAD_ARG);
	if ((u32)e + 2 < n)
		return delq_fail(r, DD_BAD_LEN, E_BAD_LEN);
	if ((u32)e + 1 < n && (p[e + 1] & ~1u))
		return delq_fail(r, DD_BAD_LEN, E_BAD_ARG);
	tree = (u32)e + 1 < n && (p[e + 1] & 1);
	if (ldr_mode != LDR_MENU)
		return delq_fail(r, DD_NOT_MENU, E_STATE);
	if (ldr_other_busy || ldr_q_busy())
		return delq_fail(r, DD_BUSY, E_BUSY);
	lv = ldr_batt_level();
	if (lv == LDR_BATT_UNKNOWN)
		return delq_fail(r, DD_BATT_UNKNOWN, E_STATE);
	if (lv < LDR_BATT_MIN)
		return delq_fail(r, DD_BATT_LOW, E_STATE);
	if (dq.ended && now - dq.t_end < UPD_COOLDOWN_MS)
		return delq_fail(r, DD_COOLDOWN, E_STATE);
	if (!path_ok(tree ? PO_RMTREE : PO_DELETE, s, e, channel) || !guard_target(s, e, tree))
		return delq_fail(r, DD_NOT_GUARDED, E_BAD_ARG);
	k = guard_target(s, e, tree);
	path_split(s, e, st, ln);
	al = st[1] + ln[1];                             /* /apps/<NAME> */
	/* does the target exist? */
	if (ff_opendir(fdir, s) == 0) {
		ff_closedir(fdir);
		if (walk_count(s, e, &files, &bytes))
			return delq_fail(r, DD_IO, E_STATE);
	} else if (k == GT_CALFILE && ff_open(ffil, s, FA_READ) == 0) {
		files = 1;
		bytes = fsize(ffil);
		ff_close(ffil);
	} else
		return delq_fail(r, DD_NO_TARGET, E_BAD_ARG);
	/* everything checked - request accepted: info for the screen and STAT */
	for (i = 0; i < (int)sizeof dq.name; i++)
		dq.name[i] = 0;
	for (i = 0; i < (int)sizeof dq.version; i++)
		dq.version[i] = 0;
	for (i = 0; i < (int)sizeof dq.dir; i++)
		dq.dir[i] = i < ln[1] ? s[st[1] + i] : 0;
	for (i = 0; i < (int)sizeof dq.calname; i++)
		dq.calname[i] = k == GT_CALFILE && i < e - (st[2] + ln[2] + 1) ? s[st[2] + ln[2] + 1 + i] : 0;
	dq.flags = 0;
	delq_read_inf(s, al);
	for (i = 0; i < al; i++)
		rpath[i] = s[i];
	for (i = 0; i < 5; i++)
		rpath[al + i] = "/CAL"[i];
	if (ff_opendir(fdir, rpath) != 0)
		dq.cal_files = 0;                           /* no CAL/ */
	else {
		ff_closedir(fdir);
		dq.cal_files = walk_count(rpath, al + 4, &cf, &cb) ? 0xFFFFFFFFu : cf;   /* top = rpath: copy onto itself */
	}
	for (i = 0; i < e; i++)
		dq.path[i] = s[i];
	dq.path[e] = 0;
	dq.pl = e;
	dq.tree = k == GT_CALFILE ? tree : 1;
	dq.target = (u32)k;
	dq.files = files;
	dq.bytes = bytes;
	dq.channel = channel;
	dq.batt_req = lv;
	dq.reason = 0;
	dq.state = DQ_WAIT;
	ask_begin(&dq.q, now);
	r->out_len = delq_stat(r->out, now);
	return OK;
}

static int delq_cmd(uint16_t cmd, const u8 *p, u32 n, u32 channel, struct cmd_result *r, u32 now)
{
	if (cmd == C_APP_DELETE_STAT) {
		r->out_len = delq_stat(r->out, now);
		return OK;
	}
	return delq_request(p, n, channel, r, now);
}

/* After confirmation (next tick, state 4): conditions again, then deletion and a check that the target is gone. */
static void delq_do_delete(void)
{
	struct cmd_result r = { dq_out, 0, 0, 0 };
	u32 lv = ldr_batt_level();
	int st;

	if (ldr_mode != LDR_MENU || ldr_other_busy || lv == LDR_BATT_UNKNOWN || lv < LDR_BATT_MIN) {
		dq.reason = ldr_mode != LDR_MENU ? DD_NOT_MENU : ldr_other_busy ? DD_BUSY
		          : lv == LDR_BATT_UNKNOWN ? DD_BATT_UNKNOWN : DD_BATT_LOW;
		dq.state = DQ_COND;
		return;
	}
	st = del_exec(dq.path, dq.pl, dq.tree, &r);
	if (st == OK && path_gone(dq.path))
		dq.state = DQ_DONE;
	else {
		dq.state = DQ_FAILED;
		dq.reason = st == OK ? E_INTERNAL : (u32)st;
	}
}

static int delq_tick(u32 now, u32 down, u32 press, u32 release, u32 x, u32 y)
{
	int ev;

	if (dq.state == DQ_DELETING) {
		delq_do_delete();
		return 0;
	}
	if (dq.state != DQ_WAIT)
		return 0;
	ev = ask_step(&dq.q, now, down, press, release, x, y);
	if (ev == ASK_TIMEOUT || ev == ASK_DECLINED) {
		dq.state = ev == ASK_TIMEOUT ? DQ_TIMEOUT : DQ_DECLINED;
		dq.ended = 1;
		dq.t_end = now;
	} else if (ev == ASK_CONFIRMED) {
		dq.state = DQ_DELETING;
		return 1;
	}
	return 0;
}

/* ---- screen (per the loader spec, texts) ---- */
static char *delq_folder(char *d, char *e)
{
	d = t_cat(d, "/apps/", e);
	return t_field(d, dq.dir, sizeof dq.dir, e);
}

static void delq_view(struct ask_view *v, u32 batt, u32 now)
{
	char *d, *e;

	av_start(v, &dq.q, now);
	v->ok_label = "DELETE";
	if (dq.state == DQ_DELETING) {
		v->work = 1;
		t_cat(v->line[0], "DELETE: removing files...", v->line[0] + AV_LEN);
		t_cat(v->line[1], "Do not power off the instrument.", v->line[1] + AV_LEN);
		v->n = 2;
		return;
	}
	if (dq.q.phase == UPH_FREE) {
		t_cat(v->line[0], "DELETE requested: lift your finger from the screen", v->line[0] + AV_LEN);
		v->n = 1;
		return;
	}
	av_add(v, dq.target == GT_APP ? "DELETE APPLICATION" : dq.target == GT_CALFILE ? "DELETE CALIBRATION FILE"
	                                                                                    : "DELETE ALL CALIBRATION");
	e = v->line[v->n] + AV_LEN;
	if (dq.flags & DQF_INF) {
		d = t_cat(v->line[v->n], "App:    ", e);
		d = t_field(d, dq.name, sizeof dq.name, e);
		d = t_cat(d, "  v", e);
		t_field(d, dq.version, sizeof dq.version, e);
	} else
		t_cat(v->line[v->n], "App:    (APP.INF not readable)", e);
	v->n++;
	e = v->line[v->n] + AV_LEN;
	d = t_cat(v->line[v->n], "Folder: ", e);
	delq_folder(d, e);
	v->n++;
	if (dq.target == GT_CALFILE) {
		e = v->line[v->n] + AV_LEN;
		d = t_cat(v->line[v->n], "File:   CAL/", e);
		t_field(d, dq.calname, sizeof dq.calname, e);
		v->n++;
		e = v->line[v->n] + AV_LEN;
		d = t_cat(v->line[v->n], "Size:   ", e);
		d = t_dec(d, dq.bytes, e);
		t_cat(d, " bytes", e);
		v->n++;
	} else {
		e = v->line[v->n] + AV_LEN;
		d = t_cat(v->line[v->n], "Files:  ", e);
		d = t_dec(d, dq.files, e);
		d = t_cat(d, ", ", e);
		d = t_dec(d, dq.bytes, e);
		t_cat(d, " bytes", e);
		v->n++;
	}
	e = v->line[v->n] + AV_LEN;
	if (dq.target != GT_APP)
		t_cat(v->line[v->n], "This calibration exists only on this instrument.", e);
	else if (dq.cal_files == 0)
		t_cat(v->line[v->n], "Calibration (CAL/): none", e);
	else {
		d = t_cat(v->line[v->n], "Calibration (CAL/): ", e);
		d = dq.cal_files == 0xFFFFFFFFu ? t_cat(d, "?", e) : t_dec(d, dq.cal_files, e);
		t_cat(d, " files - they exist only on this instrument", e);
	}
	v->n++;
	av_common(v, dq.channel, batt);
	v->warn = v->n;
	av_add(v, "Deleted files cannot be restored on the instrument.");
	av_answer(v, &dq.q, now);
}

static int delq_note(char *m, u32 size)
{
	char *d = m, *e = m + size;

	m[0] = 0;
	switch (dq.state) {
	case DQ_DECLINED:
		t_cat(d, "Delete cancelled: nothing deleted", e);
		return 1;
	case DQ_TIMEOUT:
		t_cat(d, "Delete: no answer in 60 s, nothing deleted", e);
		return 1;
	case DQ_COND:
		t_cat(d, "Delete refused: battery or state changed, nothing deleted", e);
		return 1;
	case DQ_FAILED:
		t_cat(d, "Delete FAILED: part of the files may remain", e);
		return 1;
	case DQ_DONE:
		d = t_cat(d, "Deleted: ", e);
		d = delq_folder(d, e);
		if (dq.target == GT_CALFILE) {
			d = t_cat(d, "/CAL/", e);
			t_field(d, dq.calname, sizeof dq.calname, e);
		} else if (dq.target == GT_CALDIR)
			t_cat(d, "/CAL", e);
		return 0;
	}
	return 0;
}
