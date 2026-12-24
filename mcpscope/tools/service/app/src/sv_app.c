/* State of the screens of "Service" (sv_app.h). */
#include "sv_app.h"
#include "proto.h"

#if SV_LEVEL < 1 || SV_LEVEL > 4
#error "SV_LEVEL is 1, 2, 3 or 4"
#endif

enum { JOB_NONE, JOB_PROBE, JOB_BOOT, JOB_CHECKS, JOB_SAVE_FLASH, JOB_SAVE_CAL, JOB_LIST, JOB_RESTORE };
enum { ROW_BATTERY = 5 };                       /* row of "Check all" that this file does itself */
/* Plausible readings, not safe cell voltages.  The sensor has steps of 33 mV and is not compared with a multimeter; the full battery
 * of the test unit reads 4383 mV, so the upper limit leaves three steps. */
#define BATT_MIN_MV 3000u
#define BATT_MAX_MV 4500u
static const int ck_of_row[SV_ROWS] = { CK_FIRMWARE, CK_CAL, CK_DISK, CK_MEMORY, CK_FPGA, -1, CK_WIFI };
static const char *const row_name[SV_ROWS] = { "Firmware", "Calibration", "Internal disk", "Memory", "FPGA", "Battery", "Wi-Fi module" };
static const char *const info_name[SV_ROWS] = { "Firmware", "Firmware check", "Loader", "Flash chip", "Flash size", "Charging", "Wi-Fi module" };
static const u16 colours[] = { 0xF800, 0x07E0, 0x001F, 0xFFFF, 0x0000 };

/* Checksums of the known firmware builds (footer of the image): the factory file DPOS350P-FNIRSI-2025619.iso, and the same
 * with stage 0 of release/stage0 written by tools/mkpatch.py.  Both are the firmware of 2025-06-19. */
static const struct { const char *version; u32 sum[9]; } known_fw[] = {
	{ "2025-06-19", { 0x0401eb4e, 0x833e07aa, 0x89b78b49, 0xc5740709, 0xee4f8f22, 0xebf91ea7, 0xa681ef3d, 0x50675cf5, 0xb5d28624 } },
	{ "2025-06-19", { 0x0402a718, 0x8dadad9d, 0x94663b37, 0xd0b124e8, 0xf83ef422, 0xf3a90d99, 0xb08595bf, 0x59c15a71, 0xc259b954 } },
};
static const struct { const char *build, *version; } loaders[] = {
	{ "mcpscope-ldr70", "3.0.0" }, { "mcpscope-ldr60", "2.6.0" }, { "mcpscope-ldr50", "2.5.0" }, { "mcpscope-ldr41", "2.4.1" },
};

static int eq(const char *a, const char *b)
{
	while (*a && *a == *b)
		a++, b++;
	return *a == *b;
}

static void copy_str(char *d, u32 cap, const char *s)
{
	u32 i;

	for (i = 0; i + 1 < cap && s && s[i]; i++)
		d[i] = s[i];
	d[i] = 0;
}

static const char *fw_version(void)
{
	const struct ck_fw *f = ck_firmware();
	u32 i, k;

	for (i = 0; f && f->found && i < sizeof known_fw / sizeof known_fw[0]; i++) {
		for (k = 0; k < 9 && f->sum[k] == known_fw[i].sum[k]; k++)
			;
		if (k == 9)
			return known_fw[i].version;
	}
	return 0;
}

static const char *chip_name(const u8 j[3])
{
	return j[0] == 0xEF && j[1] == 0x40 && j[2] == 0x15 ? "Winbond W25Q16JV" : 0;
}

static void size_text(char *d, u32 cap, u32 bytes)
{
	if (bytes >= 0x100000u && !(bytes & 0xFFFFFu))
		ksnprintf(d, cap, "%u MB", bytes >> 20);
	else
		ksnprintf(d, cap, "%u KB", bytes >> 10);
}

/* three bytes of the JEDEC code; sep = 0: no separator */
static void hex_code(char *d, const u8 j[3], char sep, const char *digits)
{
	u32 i, n = 0;

	for (i = 0; i < 3; i++) {
		if (i && sep)
			d[n++] = sep;
		d[n++] = digits[j[i] >> 4];
		d[n++] = digits[j[i] & 15];
	}
	d[n] = 0;
}

static void refresh_info(sv_app *a)
{
	const char *v;
	u32 i;

	v = a->env.loader && a->env.loader[0] ? a->env.loader : "Not known";
	for (i = 0; i < sizeof loaders / sizeof loaders[0]; i++)
		if (eq(v, loaders[i].build))
			v = loaders[i].version;
	copy_str(a->t.loader, sizeof a->t.loader, v);

	if (a->nor_state == 0)
		copy_str(a->t.chip, sizeof a->t.chip, "Checking"), copy_str(a->t.size, sizeof a->t.size, "Checking");
	else if (a->nor_state == 2)
		copy_str(a->t.chip, sizeof a->t.chip, "Not readable"), copy_str(a->t.size, sizeof a->t.size, "Not readable");
	else if (a->nor.silent)
		copy_str(a->t.chip, sizeof a->t.chip, "No answer"), copy_str(a->t.size, sizeof a->t.size, "No answer");
	else {
		const char *n = chip_name(a->nor.jedec);
		char code[9];

		hex_code(code, a->nor.jedec, ' ', "0123456789ABCDEF");
		ksnprintf(a->t.chip, sizeof a->t.chip, "%s (%s)", n ? n : "Unknown", code);
		if (a->nor.incomplete)
			copy_str(a->t.size, sizeof a->t.size, "More than 16 MB");
		else if (a->nor.undetermined)
			copy_str(a->t.size, sizeof a->t.size, "Not determined");
		else
			size_text(a->t.size, sizeof a->t.size, a->nor.bytes);
	}
	if (!a->fw_tried) {
		copy_str(a->t.fw, sizeof a->t.fw, "Checking");
	} else {
		v = fw_version();
		copy_str(a->t.fw, sizeof a->t.fw, v ? v : "Unknown version");
	}
	if (!a->wifi_tried)
		copy_str(a->t.wifi, sizeof a->t.wifi, "Checking");
	else if (a->wifi_res == CKR_ABSENT)
		copy_str(a->t.wifi, sizeof a->t.wifi, "Not installed");
	else if (ck_wifi_version()[0])
		copy_str(a->t.wifi, sizeof a->t.wifi, ck_wifi_version());
	else
		copy_str(a->t.wifi, sizeof a->t.wifi, a->wifi_res == CKR_OK ? "Installed" : "Not answering");

	a->s.info[0].value = a->t.fw;
	a->s.info[1].value = !a->fw_tried ? "Checking" : a->fw_res == CKR_OK ? "OK" : "FAIL";
	a->s.info[2].value = a->t.loader;
	a->s.info[3].value = a->t.chip;
	a->s.info[4].value = a->t.size;
	a->s.info[5].value = a->charging == 1 ? "Yes" : a->charging == 0 ? "No" : "Not known";
	a->s.info[6].value = a->t.wifi;
	a->s.last_full = a->t.last_full[0] ? a->t.last_full : "None";
	a->s.last_cal = a->t.last_cal[0] ? a->t.last_cal : "None";
	a->s.free_space = a->t.free_space[0] ? a->t.free_space : "Not known";
}

void sv_app_init(sv_app *a, const struct sv_env *env, u32 now_ms)
{
	u32 i;

	memset(a, 0, sizeof *a);
	a->env = *env;
	a->now = now_ms;
	a->charging = 2;
	a->s.batt = 255;
	a->s.page = PG_INFO;
	for (i = 0; i < SV_ROWS; i++)
		a->s.info[i].label = info_name[i], a->s.check[i].label = row_name[i];
	if (ck_init(env->image, env->image_cap))
		a->fw_tried = a->wifi_tried = 1, a->fw_res = a->wifi_res = CKR_FAIL;
	refresh_info(a);
}

/* ---- background jobs ---- */

static void clear_checks(sv_app *a)
{
	u32 i;

	for (i = 0; i < SV_ROWS; i++)
		a->s.check[i].rs = RS_NONE, a->s.check[i].value = 0;
	a->s.checks_done = 0;
}

/* a running check or list is dropped; a finished "Check all" stays on its page */
static void stop_checks(sv_app *a)
{
	a->nor_waiting = 0;                             /* a dropped wait must not count for the next one */
	if (a->job == JOB_CHECKS) {
		ck_abort();
		clear_checks(a);
		a->job = JOB_NONE;
	} else if (a->job == JOB_BOOT || a->job == JOB_PROBE) {
		if (a->job == JOB_BOOT)
			ck_abort();
		a->job = JOB_NONE;
	}
#if SV_LEVEL >= 3
	else if (a->job == JOB_LIST) {
		cr_abort();
		a->job = JOB_NONE;
	}
#endif
}

/* one flash access: 1 done (result in *r), 0 the bus is taken, try later; the bus taken too long counts as a failure */
static int flash_open(sv_app *a, int *r)
{
	int o = nor_open();

	*r = 0;
	if (!o) {
		a->nor_waiting = 0;
		return 1;
	}
	if (!a->nor_waiting) {
		a->nor_waiting = 1;
		a->nor_wait = a->now;                   /* exactly now: a later start would make the difference below wrap */
	} else if (a->now - a->nor_wait > SV_NOR_WAIT_MS) {
		a->nor_waiting = 0;
		*r = -1;
		return 1;
	}
	return 0;
}

static void probe_step(sv_app *a)
{
	int r;

	if (!flash_open(a, &r))
		return;
	if (r) {
		a->nor_state = 2;
		return;
	}
	a->nor_state = nor_probe(&a->nor) ? 2 : 1;
	nor_close();
}

static void take_result(sv_app *a, int id)
{
	const struct ck_result *r = ck_result(id);

	if (id == CK_FIRMWARE)
		a->fw_tried = 1, a->fw_res = r->res;
	if (id == CK_WIFI)
		a->wifi_tried = 1, a->wifi_res = r->res;
}

static void boot_step(sv_app *a)
{
	u32 d, t;
	int id = a->row;

	if (ck_step(&d, &t))
		return;
	take_result(a, id);
	a->job = JOB_NONE;
}

static void battery_check(sv_app *a, sv_row *row)
{
	ksnprintf(a->t.volts, sizeof a->t.volts, "%u.%02u V", a->batt_mv / 1000, a->batt_mv % 1000 / 10);
	row->value = a->t.volts;
	row->rs = a->batt_mv >= BATT_MIN_MV && a->batt_mv <= BATT_MAX_MV ? RS_OK : RS_FAIL;
	ksnprintf(a->bat_why, sizeof a->bat_why, "%u mV, charging %s", a->batt_mv, a->charging == 1 ? "yes" : a->charging == 0 ? "no" : "?");
}

static void next_row(sv_app *a)
{
	a->s.checks_done++;
	a->row++;
	a->stage = 0;
	if (a->s.checks_done < SV_ROWS)
		a->s.check[a->row].rs = RS_RUN;
	else
		a->job = JOB_NONE;
}

static void checks_step(sv_app *a)
{
	u32 d, t;
	int id = ck_of_row[a->row];
	sv_row *row = &a->s.check[a->row];

	if (a->row == ROW_BATTERY) {
		if (!a->batt_mv)
			return;                                 /* the first average takes about a second */
		battery_check(a, row);
		next_row(a);
		return;
	}
	if (!a->stage) {
		if (ck_start(id)) {
			row->rs = RS_FAIL;
			next_row(a);
		} else {
			a->stage = 1;
		}
		return;
	}
	if (ck_step(&d, &t))
		return;
	row->rs = ck_result(id)->res;
	if (row->rs == RS_RUN || row->rs == RS_NONE)
		row->rs = RS_FAIL;
	take_result(a, id);
	next_row(a);
}

/* ---- saving to the internal disk ---- */

static void scan(sv_app *a)
{
	u32 kb = 0;

	a->need_scan = 0;
	if (bk_scan(a->t.last_full, a->t.last_cal, &kb)) {
		a->t.free_space[0] = 0;
		return;
	}
	ksnprintf(a->t.free_space, sizeof a->t.free_space, "%u MB", kb >> 10);
}

static void save_fail(sv_app *a, int err)
{
	bk_abort();
	a->job = JOB_NONE;
	a->s.err = (u8)err;
	if (a->s.page == PG_CAL)
		a->s.step = CL_ERROR;
	else
		a->s.step = err == SVE_SPACE ? BK_NOSPACE : BK_FAILED;
}

static int sve_of(int bke)
{
	return bke == BKE_SPACE ? SVE_SPACE : bke == BKE_FULL ? SVE_FULL : bke == BKE_IO || bke == BKE_VERIFY ? SVE_FILE : SVE_DISK;
}

static void add_note(sv_app *a, const char *fmt, const char *s1, u32 v1, u32 v2, u32 v3)
{
	u32 n = strlen(a->note);

	if (s1)
		ksnprintf(a->note + n, sizeof a->note - n, fmt, s1, v1, v2, v3);
	else
		ksnprintf(a->note + n, sizeof a->note - n, fmt, v1, v2, v3);
}

/* text of FLASHnnn.TXT: chip, size, how it was found, doubts */
static void flash_note(sv_app *a)
{
	const struct nor_info *i = &a->nor;
	const char *v = fw_version();

	a->note[0] = 0;
	add_note(a, "Flash chip: %s\r\n", a->t.chip, 0, 0, 0);
	add_note(a, "Bytes copied: %u\r\n", 0, a->part.n, 0, 0);
	add_note(a, "Size from SFDP: %u, from JEDEC code: %u, from repeat: %u (0 = not known)\r\n", 0, i->sfdp_bytes, i->jedec_bytes, i->wrap_bytes);
	add_note(a, "Firmware: %s\r\n", v ? v : "unknown version", 0, 0, 0);
	if (a->bad_bytes)
		add_note(a, "WARNING: the two reads differ in %u bytes; the copy is unreliable.\r\n", 0, a->bad_bytes, 0, 0);
	if (a->bad_blocks)
		add_note(a, "WARNING: %u blocks could not be read.\r\n", 0, a->bad_blocks, 0, 0);
	if (i->undetermined)
		add_note(a, "WARNING: the flash size is not determined.\r\n", 0, 0, 0, 0);
	if (i->incomplete || a->part.n < i->bytes)
		add_note(a, "WARNING: the copy is incomplete, the chip is larger.\r\n", 0, 0, 0, 0);
	if (i->bytes < CK_IMAGE_BYTES)
		add_note(a, "WARNING: the chip is smaller than the 2 MB the stock firmware expects.\r\n", 0, 0, 0, 0);
}

/* read [base, base + total) twice: into dst, then into the scratch and compare.  1 finished, 0 more, <0 the bus failed */
static int twice_step(sv_app *a, u32 base, u8 *dst)
{
	u32 n = a->total - a->pos, i;
	int r, pass2 = a->stage == 2;
	u8 *to = pass2 ? a->env.chunk : dst + a->pos;

	if (n > SV_CHUNK)
		n = SV_CHUNK;
	if (!flash_open(a, &r))
		return 0;
	if (r)
		return -1;
	r = nor_read(base + a->pos, to, n);
	if (r)
		r = nor_read(base + a->pos, to, n);             /* one more try */
	nor_close();
	if (r) {
		a->bad_blocks++;
		if (!pass2)
			memset(to, 0xFF, n);
	} else if (pass2) {
		for (i = 0; i < n; i++)
			a->bad_bytes += to[i] != dst[a->pos + i];
	}
	a->pos += n;
	if (a->pos < a->total)
		return 0;
	a->pos = 0;
	if (pass2)
		return 1;
	a->stage = 2;
	return 0;
}

/* a failed first read is not final: the next page or save tries again */
static void probe_again(sv_app *a)
{
	if (a->nor_state == 2)
		a->nor_state = 0;
}

static void start_save(sv_app *a, int job)
{
	probe_again(a);
	stop_checks(a);
	a->job = (u8)job;
	a->stage = 0;
	a->pos = a->total = a->bad_bytes = a->bad_blocks = 0;
	a->nor_waiting = 0;
	a->s.err = SVE_NONE;
	a->s.copied_kb = 0;
	a->s.pass = 1;
}

/* stages: 0 prepare, 1 first read, 2 second read, 3 equal to the last?, 4 open the file, 5 write and read back */
static void save_step(sv_app *a)
{
	int cal = a->job == JOB_SAVE_CAL, kind = cal ? BKK_CAL : BKK_FLASH, r, ver = 0;
	u32 d = 0, t = 0;
	u8 *data = a->env.image + (cal ? CAL_HDR_BYTES : 0);

	switch (a->stage) {
	case 0:
		if (!a->fw_tried) {                             /* the files record the firmware */
			if (!a->row) {
				if (ck_start(CK_FIRMWARE))
					a->fw_tried = 1, a->fw_res = CKR_FAIL;
				else
					a->row = 1;
			} else if (!ck_step(&d, &t)) {
				take_result(a, CK_FIRMWARE);
				a->row = 0;
			}
			return;
		}
		if (a->nor_state == 0) {
			probe_step(a);
			return;
		}
		if (a->nor_state != 1 || a->nor.silent || !a->nor.bytes) {
			save_fail(a, SVE_CHIP);
			return;
		}
		if (cal && a->nor.bytes < CAL_ADDR + CAL_BYTES) {
			save_fail(a, SVE_SMALL);
			return;
		}
		a->total = cal ? CAL_BYTES : a->nor.bytes < a->env.image_cap ? a->nor.bytes : a->env.image_cap;
		a->s.total_kb = (u16)(a->total >> 10);
		a->stage = 1;
		return;
	case 1:
	case 2:
		a->s.pass = a->stage;
		r = twice_step(a, cal ? CAL_ADDR : 0, data);
		a->s.copied_kb = (u16)((r == 1 ? a->total : a->pos) >> 10);
		if (r < 0) {
			save_fail(a, SVE_CHIP);
			return;
		}
		if (!r)
			return;
		a->part.p = a->env.image;
		if (cal) {
			struct cal_meta m;
			const struct ck_fw *f = ck_firmware();
			u32 i;

			if (a->bad_bytes || a->bad_blocks) {
				save_fail(a, SVE_UNSTABLE);     /* a doubtful calibration must not be restorable */
				return;
			}
			memset(&m, 0, sizeof m);
			for (i = 0; a->env.sid && i < 4; i++)
				m.sid[i] = a->env.sid[i];
			memcpy(m.jedec, a->nor.jedec, 3);
			for (i = 0; f && f->found && i < 9; i++)
				m.fw_sum[i] = f->sum[i];
			cal_header_build(a->env.image, &m, data);
			a->part.n = CAL_HDR_BYTES + CAL_BYTES;
		} else {
			a->part.n = a->total;
			flash_note(a);
		}
		a->stage = 3;
		return;
	case 3:
		r = bk_same_step(kind, &a->part, 1, &d, &t);
		if (r == 2)
			return;
		if (r == 1) {
			a->job = JOB_NONE;
			scan(a);
			a->s.step = cal ? CL_SAME : BK_SAME;
			return;
		}
		a->stage = 4;
		return;
	case 4:
		r = bk_save_begin(kind, &a->part, 1, cal ? 0 : a->note);
		if (r) {
			save_fail(a, sve_of(r));
			return;
		}
		a->stage = 5;
		return;
	default:
		r = bk_save_step(&d, &t, &ver);
		a->s.pass = ver ? 4 : 3;
		a->s.total_kb = (u16)(t >> 10);
		a->s.copied_kb = (u16)(d >> 10);
		if (r > 0)
			return;
		if (r < 0) {
			save_fail(a, sve_of(r));
			return;
		}
		copy_str(a->t.file, sizeof a->t.file, bk_name());
		a->job = JOB_NONE;
		scan(a);
		copy_str(cal ? a->t.last_cal : a->t.last_full, sizeof a->t.last_full, a->t.file);
		if (cal)
			a->s.step = CL_SAVED;
		else
			a->s.step = a->bad_bytes || a->bad_blocks ? BK_SAVED_BAD : BK_SAVED;
		return;
	}
}

/* ---- Restore: calrestore.c does the work, here is only what the screen shows ---- */
#if SV_LEVEL >= 3
static int batt_low(const sv_app *a) { return !a->batt_mv || a->batt_pct < SV_BATT_FLASH_MIN; }

static void restore_failed(sv_app *a, int rc)
{
	int save = cr_save_error();

	a->s.err = SVE_NONE;
	a->s.changed = a->cal_broken;
	a->s.step = rc == CRE_CHIP ? CL_NOCHIP : rc == CRE_BATT ? CL_LOWBATT : rc == CRE_WRITE ? CL_FAIL : CL_NOTDONE;
	if (a->s.step == CL_NOTDONE)
		a->s.err = (u8)(rc == CRE_SAVE ? sve_of(save) : rc == CRE_DISK ? SVE_DISK : rc == CRE_FILE ? SVE_BACKUP :
				a->nor_state != 1 || a->nor.silent ? SVE_CHIP : SVE_UNSTABLE);
	if (rc == CRE_CHIP && !(a->env.sid[0] | a->env.sid[1] | a->env.sid[2] | a->env.sid[3]))
		a->s.err = SVE_SERIAL;
}

static void list_end(sv_app *a, int rc)
{
	const struct cr_file *f;
	u32 i, n = rc ? 0 : cr_files(&f);

	a->job = JOB_NONE;
	a->need_list = 0;
	a->list_rc = rc;
	a->s.nfiles = 0;
	a->s.sel = SV_FILES;
	for (i = 0; i < n && i < SV_FILES; i++, a->s.nfiles++) {
		static const char *const state[] = { 0, "Damaged", "Other device", "Other flash chip", "Incomplete" };

		a->s.file[i].name = f[i].name;
		a->s.file[i].usable = f[i].state == CRF_OK;
		a->s.file[i].other_fw = f[i].other_fw;
		a->s.file[i].note = f[i].state != CRF_OK ? state[f[i].state] : f[i].same ? "Same as current" :
				    f[i].automatic ? "Before a restore" : 0;
		if (f[i].state == CRF_OK && a->s.sel == SV_FILES)
			a->s.sel = (u8)i;
	}
	a->s.can_restore = rc || n;                     /* with an error the button leads to its explanation */
}

/* The page Calibration was opened; the flash was probed and the firmware looked at. */
static void list_begin(sv_app *a)
{
	struct cr_env e = { a->env.sid, &a->nor, ck_firmware()->found ? ck_firmware()->sum : 0, a->env.image + CK_IMAGE_BYTES,
			    a->env.image_cap - CK_IMAGE_BYTES };
	int r;

	if (a->nor_state != 1 || a->nor.silent)
		r = CRE_READ;
	else if (!(r = cr_init(&e)))
		r = cr_list_begin();
	if (r)
		list_end(a, r);
	else
		a->job = JOB_LIST;
}

static void list_step(sv_app *a)
{
	u32 d, t;
	int r = cr_list_step(&d, &t);

	if (r <= 0)
		list_end(a, r);
}

/* only from the held button */
static void restore_begin(sv_app *a)
{
	int r = batt_low(a) ? CRE_BATT : CRE_FILE;

	stop_checks(a);
	if (r != CRE_BATT && a->s.sel < a->s.nfiles && a->s.file[a->s.sel].usable)
		r = cr_start(a->s.file[a->s.sel].name);
	if (r) {
		restore_failed(a, r);
		return;
	}
	a->job = JOB_RESTORE;
	a->s.step = CL_WRITE;
	a->s.phase = WR_CHECK;
	a->s.copied_kb = a->s.total_kb = 0;
}

static void restore_step(sv_app *a)
{
	u32 d = 0, t = 0;
	int r = cr_step(a->batt_mv ? a->batt_pct : 255, &d, &t), p = cr_phase();

	a->s.copied_kb = (u16)d;
	a->s.total_kb = (u16)t;
	if (r > 0) {
		a->s.phase = p == CRP_WRITE ? WR_WRITE : p == CRP_SAVE ? WR_SAVE : WR_CHECK;
		return;
	}
	a->job = JOB_NONE;
	a->need_scan = 1;                               /* a new CALnnn.BIN may be there */
	if (!r) {
		a->cal_broken = 0;
		a->s.step = CL_DONE;
		return;
	}
	if (cr_changed())
		a->cal_broken = 1;
	restore_failed(a, r);
}
#endif

int sv_app_may_switch_off(const sv_app *a)
{
#if SV_LEVEL >= 3
	return !(a->job == JOB_RESTORE && cr_phase() == CRP_WRITE);
#else
	(void)a;
	return 1;
#endif
}

void sv_app_stop(sv_app *a)
{
#if SV_LEVEL >= 3
	cr_abort();
#endif
	bk_abort();
	a->job = JOB_NONE;
}

void sv_app_recovery_failed(sv_app *a, const char *text, int must_switch_off)
{
	a->s.page = PG_RECOVERY;
	a->s.step = must_switch_off ? RC_UNPLUG : RC_FAILED;
	a->s.why = text;
	a->s.stuck = (u8)(must_switch_off != 0);        /* the flash may sleep: nothing that reads it, and no restart */
}

/* ---- screens ---- */

static int copying_page(const sv_app *a)
{
	return a->s.page == PG_BACKUP && (a->s.step == BK_WAIT || a->s.step == BK_COPY || a->s.step == BK_OK ||
					  a->s.step == BK_WARN || a->s.step == BK_LOST);
}

int sv_app_usb_wanted(const sv_app *a)
{
	return copying_page(a) && a->batt_pct >= SV_BATT_USB_MIN && a->batt_mv;
}

/* For the page Recovery.  After the start and after a failed read the chip is read only after the page has opened. */
static void chip_class(sv_app *a)
{
	const u8 *j = a->nor.jedec;

	/* maker code 5E: Zbit, on which xfel was reported to erase and not to write */
	a->s.chip_class = !a->nor_state ? CHIP_CHECKING : a->nor_state != 1 ? CHIP_UNKNOWN : chip_name(j) ? CHIP_VERIFIED :
			  j[0] == 0x5E ? CHIP_BAD_WRITE : CHIP_UNKNOWN;
}

static void open_page(sv_app *a, int page)
{
	if ((a->s.page == PG_CHECK && page != PG_CHECK) || a->job == JOB_LIST)
		stop_checks(a);
	probe_again(a);
	a->s.page = (u8)page;
	a->s.step = 0;                                  /* BK_HOME, CL_HOME, TS_INTRO */
	a->s.err = SVE_NONE;
	a->s.copied_kb = 0;
	if (page == PG_BACKUP || page == PG_CAL)
		a->need_scan = 1;
	a->need_list = SV_LEVEL >= 3 && page == PG_CAL;
	a->s.can_restore = 0;
	a->s.nfiles = 0;
	chip_class(a);
}

static void start_touch(sv_app *a)
{
	memset(a->s.touched, 0, sizeof a->s.touched);
	a->s.step = TS_TOUCH;
	a->touch_ms = a->now;
}

static int fire(sv_app *a, int id)
{
	if (id >= SVB_KEY0 && id < SVB_KEY0 + PG_N) {
		int page = id - SVB_KEY0;

		if (page == PG_EXIT) {
			stop_checks(a);
			open_page(a, PG_EXIT);
			if (a->s.stuck) {
				a->s.step = EX_UNPLUG;
				return SV_ACT_NONE;
			}
			if (a->cal_broken) {
				a->s.step = EX_CAL;
				return SV_ACT_NONE;
			}
			if (a->env.stock_design()) {
				a->s.step = EX_RESTART;
				return SV_ACT_RESTART;
			}
			return SV_ACT_NONE;
		}
		if (!(page == PG_CHECK && a->s.page == PG_CHECK))
			open_page(a, page);
		return SV_ACT_NONE;
	}
	switch (id) {
	case SVB_START:
		if (a->job == JOB_CHECKS) {
			stop_checks(a);
		} else {
			stop_checks(a);
			clear_checks(a);
			a->job = JOB_CHECKS;
			a->row = 0;
			a->stage = 0;
			a->s.check[0].rs = RS_RUN;
		}
		break;
	case SVB_SAVE_DEV:
		start_save(a, JOB_SAVE_FLASH);
		a->row = 0;
		a->s.step = BK_SAVE;
		break;
	case SVB_CAL_SAVE:
		start_save(a, JOB_SAVE_CAL);
		a->row = 0;
		a->s.step = CL_SAVE;
		break;
	case SVB_COPY_PC:
		stop_checks(a);
		if (a->batt_pct < SV_BATT_USB_MIN || !a->batt_mv) {
			a->s.step = BK_LOWBATT;
			break;
		}
		a->s.step = BK_WAIT;
		a->copy_started = 0;
		a->usb_seen = 0;
		break;
	case SVB_TEST_SCREEN:
		a->s.step = TS_COLOUR;
		a->s.colour = colours[0];
		break;
	case SVB_TEST_TOUCH:
	case SVB_REPEAT:
		start_touch(a);
		break;
	case SVB_DONE:
		a->s.step = TS_INTRO;
		break;
#if SV_LEVEL >= 3
	case SVB_CAL_RESTORE:
		if (a->list_rc)
			restore_failed(a, a->list_rc);
		else
			a->s.step = a->batt_mv && batt_low(a) ? CL_LOWBATT : CL_LIST;
		break;
	case SVB_NEXT:
	case SVB_AGAIN:                                 /* also a second attempt needs the held button */
		a->s.step = CL_ASK;
		break;
	case SVB_CANCEL:
		a->s.step = CL_HOME;
		break;
	case SVB_HOLD_RESTORE:
		restore_begin(a);
		break;
	case SVB_RESTART:
		return fire(a, SVB_KEY0 + PG_EXIT);
	default:
		if (id >= SVB_FILE0 && id < SVB_FILE0 + SV_FILES)
			a->s.sel = (u8)(id - SVB_FILE0);
		break;
#endif
#if SV_LEVEL >= 4
	case SVB_HOLD_RECOVERY:
		if (a->cal_broken)                      /* as Exit: restore first */
			return fire(a, SVB_KEY0 + PG_EXIT);
		if (batt_low(a)) {
			a->s.step = RC_LOWBATT;
			break;
		}
		stop_checks(a);
		a->s.step = RC_ENTER;
		return SV_ACT_RECOVERY;
#endif
	}
	return SV_ACT_NONE;
}

static int button_at(const sv_app *a, int x, int y)
{
	struct sv_btn b[SV_BTN_MAX];
	int i, n = sv_buttons(&a->s, b);

	for (i = 0; i < n; i++)
		if (!b[i].off && x >= b[i].x && x < b[i].x + b[i].w && y >= b[i].y && y < b[i].y + b[i].h)
			return b[i].id;
	return SVB_NONE;
}

static void touch_cell(sv_app *a, int x, int y)
{
	int q = x / 60, r = y / 60, i, k, hit = 0;

	if (q >= SV_COLS)
		q = SV_COLS - 1;
	if (r >= SV_LINES)
		r = SV_LINES - 1;
	a->s.touched[r][q] = 1;
	for (i = 0; i < SV_LINES; i++)
		for (k = 0; k < SV_COLS; k++)
			hit += a->s.touched[i][k] != 0;
	if (hit == SV_LINES * SV_COLS)
		a->s.step = TS_DONE;
}

/* The two buttons that act only after SV_HOLD_MS; letting go or leaving the button before that starts nothing. */
static int must_hold(int id) { return id == SVB_HOLD_RESTORE || id == SVB_HOLD_RECOVERY; }

static void hold_show(sv_app *a, int on)
{
	if (a->s.press == SVB_HOLD_RESTORE)
		a->s.step = on ? CL_HOLD : CL_ASK;
	else
		a->s.step = on ? RC_HOLD : RC_WARN;
	a->s.hold = 0;
	a->held_ms = 0;
}

static int hold_tick(sv_app *a, const struct sv_in *in)
{
	int id = a->s.press;

	if (!in->touch_bad)
		a->held_ms += a->dt < SV_HOLD_TICK_MS ? a->dt : SV_HOLD_TICK_MS;
	a->s.hold = (u8)(a->held_ms < SV_HOLD_MS ? a->held_ms * 100u / SV_HOLD_MS : 100u);
	if (a->held_ms < SV_HOLD_MS)
		return SV_ACT_NONE;
	hold_show(a, 0);
	a->s.press = SVB_NONE;                          /* the finger is still down; its release does nothing */
	return fire(a, id);
}

static int touch(sv_app *a, const struct sv_in *in)
{
	int act = SV_ACT_NONE;
	int test = a->s.page == PG_TEST && (a->s.step == TS_TOUCH || a->s.step == TS_COLOUR);

	if (in->down) {
		a->lx = in->x;
		a->ly = in->y;
		if (!a->down) {
			a->s.press = test ? SVB_NONE : (u8)button_at(a, in->x, in->y);
			if (must_hold(a->s.press))
				hold_show(a, 1);
		} else if (a->s.press && button_at(a, in->x, in->y) != a->s.press) {
			if (must_hold(a->s.press))
				hold_show(a, 0);
			a->s.press = SVB_NONE;                  /* left the button: it will not fire */
		} else if (must_hold(a->s.press)) {
			act = hold_tick(a, in);
		}
		if (a->s.page == PG_TEST && a->s.step == TS_TOUCH) {
			a->touch_ms = a->now;
			touch_cell(a, in->x, in->y);
		}
	} else if (a->down) {
		int id = a->s.press;

		if (must_hold(id)) {
			hold_show(a, 0);
			id = SVB_NONE;
		}
		a->s.press = SVB_NONE;
		if (a->s.page == PG_TEST && a->s.step == TS_COLOUR) {
			u32 i;

			for (i = 0; i < sizeof colours / sizeof colours[0] && colours[i] != a->s.colour; i++)
				;
			if (i + 1 < sizeof colours / sizeof colours[0])
				a->s.colour = colours[i + 1];
			else
				a->s.step = TS_INTRO;
		} else if (id && button_at(a, a->lx, a->ly) == id) {
			act = fire(a, id);
		}
	}
	a->down = in->down;
	return act;
}

int sv_app_step(sv_app *a, const struct sv_in *in)
{
	int act;

	a->dt = in->now_ms - a->now;
	a->now = in->now_ms;
	a->batt_mv = in->batt_mv;
	a->batt_pct = in->batt_pct;
	a->charging = in->charging;
	a->s.batt = in->batt_mv ? in->batt_pct : 255;
	a->s.empty = in->batt_empty;
	a->s.usb = copying_page(a) && in->usb_ready;

	act = touch(a, in);
	if (act != SV_ACT_NONE || a->s.stuck) {
		refresh_info(a);
		return act;
	}
#if SV_LEVEL >= 4
	if (a->s.page == PG_RECOVERY && a->s.step == RC_WARN && a->batt_mv && batt_low(a))
		a->s.step = RC_LOWBATT;
#endif
	if (a->s.page == PG_TEST && a->s.step == TS_TOUCH && !a->down && a->now - a->touch_ms >= SV_TOUCH_IDLE_MS)
		a->s.step = TS_DONE;

	if (copying_page(a)) {
		if (in->batt_mv && in->batt_pct < SV_BATT_USB_MIN && a->s.step != BK_OK && a->s.step != BK_WARN) {
			a->s.step = BK_LOWBATT;
			a->s.usb = 0;
		} else if (in->usb_ready) {
			a->usb_seen = 1;
		} else if (a->usb_seen && a->s.step == BK_COPY) {
			a->s.step = BK_LOST;
		}
	}

	switch (a->job) {
	case JOB_PROBE:
		probe_step(a);
		if (a->nor_state)
			a->job = JOB_NONE;
		break;
	case JOB_BOOT:
		boot_step(a);
		break;
	case JOB_CHECKS:
		checks_step(a);
		break;
	case JOB_SAVE_FLASH:
	case JOB_SAVE_CAL:
		save_step(a);
		break;
#if SV_LEVEL >= 3
	case JOB_LIST:
		list_step(a);
		break;
	case JOB_RESTORE:
		restore_step(a);
		break;
#endif
	default:
		if (!a->nor_state) {
			a->job = JOB_PROBE;
		} else if (a->need_scan) {
			scan(a);
#if SV_LEVEL >= 3
		} else if (a->need_list && a->fw_tried) {
			list_begin(a);
#endif
		} else if (!copying_page(a) && a->s.page != PG_TEST && (!a->fw_tried || !a->wifi_tried)) {
			int id = !a->fw_tried ? CK_FIRMWARE : CK_WIFI;  /* what "Device info" shows */

			if (ck_start(id)) {
				if (id == CK_FIRMWARE)
					a->fw_tried = 1, a->fw_res = CKR_FAIL;
				else
					a->wifi_tried = 1, a->wifi_res = CKR_FAIL;
			} else {
				a->job = JOB_BOOT;
				a->row = (u8)id;
			}
		}
		break;
	}
	chip_class(a);
	refresh_info(a);
	return act;
}

/* ---- for the USB commands ---- */

int sv_app_nor_read(sv_app *a, u32 addr, u32 n, u8 *dst)
{
	int r;

	if (!copying_page(a) || a->s.step == BK_LOWBATT || a->nor_state != 1 || a->nor.silent || !a->nor.bytes)
		return E_STATE;
	if (!n || n > SV_CHUNK || addr >= a->nor.bytes || n > a->nor.bytes - addr)
		return E_RANGE;
	if (a->job != JOB_NONE)
		return E_BUSY;
	if (nor_open())
		return E_BUSY;
	r = nor_read(addr, dst, n);
	nor_close();
	if (r)
		return E_STATE;
	if (!a->copy_started || a->s.step == BK_OK || a->s.step == BK_WARN) {
		a->copy_started = 1;
		a->copy_pass = 1;
		a->copy_pos = a->copy_end = 0;
	} else if (a->copy_pass == 1 && addr < a->copy_end) {
		a->copy_pass = 2;                           /* the PC went back: it reads the second time */
		a->copy_pos = 0;
	}
	a->copy_end = addr + n;
	if (addr + n > a->copy_pos)
		a->copy_pos = addr + n;
	a->s.step = BK_COPY;
	a->s.pass = a->copy_pass;
	a->s.total_kb = (u16)(a->nor.bytes >> 10);
	a->s.copied_kb = (u16)(a->copy_pos >> 10);
	return OK;
}

int sv_app_result(sv_app *a, int bad)
{
	if (a->s.page != PG_BACKUP || (a->s.step != BK_WAIT && a->s.step != BK_COPY && a->s.step != BK_LOST))
		return E_STATE;
	a->s.step = bad ? BK_WARN : BK_OK;
	a->s.total_kb = a->s.copied_kb = (u16)(a->nor.bytes >> 10);
	return OK;
}

/* JSON writer: fixed text and filtered strings into a buffer; `bad` when it did not fit */
struct js { char *p; u32 n, cap; int bad; };

static void put(struct js *j, const char *s)
{
	for (; *s; s++)
		if (j->n + 1 < j->cap)
			j->p[j->n++] = *s;
		else
			j->bad = 1;
}

static void put_str(struct js *j, const char *s)        /* a quoted string of printable ASCII without " and \ */
{
	char c[2] = { 0, 0 };

	put(j, "\"");
	for (; s && *s; s++) {
		c[0] = *s >= 0x20 && *s < 0x7f && *s != '"' && *s != '\\' ? *s : '?';
		put(j, c);
	}
	put(j, "\"");
}

static void put_num(struct js *j, u32 v)
{
	char t[12];

	ksnprintf(t, sizeof t, "%u", v);
	put(j, t);
}

static void put_bool(struct js *j, int v) { put(j, v ? "true" : "false"); }

int sv_app_json(const sv_app *a, int report, char *out, u32 cap)
{
	struct js j = { out, 0, cap, 0 };
	const struct nor_info *i = &a->nor;
	const char *v = a->fw_tried ? fw_version() : 0, *n = chip_name(i->jedec);
	char hex[8];
	u32 k;
	static const char *const res[] = { "not_run", "not_run", "ok", "fail", "not_installed" };

	put(&j, "{\"app\":\"Service\",\"app_version\":");
	put_str(&j, SV_APP_VERSION);
	put(&j, ",\"level\":");
	put_num(&j, SV_LEVEL);
	put(&j, ",\"firmware\":");
	put_str(&j, v ? v : "unknown");
	put(&j, ",\"firmware_ok\":");
	put(&j, !a->fw_tried ? "null" : a->fw_res == CKR_OK ? "true" : "false");
	put(&j, ",\"loader\":");
	put_str(&j, a->env.loader && a->env.loader[0] ? a->t.loader : "");
	hex_code(hex, i->jedec, 0, "0123456789abcdef");
	put(&j, ",\"flash\":{\"jedec\":");
	put_str(&j, hex);
	put(&j, ",\"name\":");
	put_str(&j, n ? n : "");
	put(&j, ",\"bytes\":");
	put_num(&j, a->nor_state == 1 ? i->bytes : 0);
	put(&j, ",\"sfdp_bytes\":");
	put_num(&j, i->sfdp_bytes);
	put(&j, ",\"jedec_bytes\":");
	put_num(&j, i->jedec_bytes);
	put(&j, ",\"wrap_bytes\":");
	put_num(&j, i->wrap_bytes);
	put(&j, ",\"undetermined\":");
	put_bool(&j, i->undetermined);
	put(&j, ",\"incomplete\":");
	put_bool(&j, i->incomplete);
	put(&j, ",\"silent\":");
	put_bool(&j, i->silent);
	put(&j, "},\"battery_pct\":");
	put_num(&j, a->batt_mv ? a->batt_pct : 0);
	put(&j, ",\"charging\":");
	put_bool(&j, a->charging == 1);
	put(&j, ",\"wifi\":");
	if (!a->wifi_tried || a->wifi_res == CKR_ABSENT)
		put(&j, "null");
	else
		put_str(&j, ck_wifi_version());
	if (report) {
		put(&j, ",\"checks\":[");
		for (k = 0; k < SV_ROWS; k++) {
			const char *why = "";
			u8 rs = a->s.check[k].rs;

			if (rs == RS_OK || rs == RS_FAIL || rs == RS_ABSENT)
				why = k == ROW_BATTERY ? a->bat_why : ck_result(ck_of_row[k])->why;
			put(&j, k ? ",{\"name\":" : "{\"name\":");
			put_str(&j, row_name[k]);
			put(&j, ",\"result\":");
			put_str(&j, res[rs]);
			put(&j, ",\"detail\":");
			put_str(&j, why);
			put(&j, "}");
		}
		put(&j, "]");
	}
	put(&j, "}");
	out[j.n] = 0;
	return j.bad ? -1 : (int)j.n;
}
