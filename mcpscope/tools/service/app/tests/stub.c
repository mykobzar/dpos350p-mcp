/* PC tests of "Service": sv_app.c, sv_cmd.c, service_ui.c, calfile.c and the core's proto.c and lib.c over a fake flash,
 * a fake disk and fake checks.  Python (test_service.py) drives this through the t_* functions. */
#include "sv_app.h"
#include "sv_cmd.h"
#include "proto.h"
#include "fn.h"
#include "fn_fonts.h"

#define W 1022
#define H 600
#define FLASH 0x400000u

/* ---- what the tests set ---- */
struct knobs {
	int nor_open_rc, nor_bytes, silent, flaky_addr, bad_addr;
	int same, begin_rc, step_rc, steps, check_steps, stock;
	int ck_res[CK_N], fw_found;
	u32 fw_sum[9];
	char wifi[33];
} k;
/* ---- what the tests read ---- */
struct seen { int saves, aborts, ck_aborts, last_kind; u32 part_n; char note[640]; u8 head[512]; } seen;

static u8 flash[FLASH], image[0x1000000] __attribute__((aligned(64))), chunk[SV_CHUNK] __attribute__((aligned(64)));
static int reads_of[FLASH / SV_CHUNK];
static int bk_left, ck_left, ck_cur = -1;
static struct ck_fw fw;
static struct ck_result ckr[CK_N];
static u8 jedec[3] = { 0xef, 0x40, 0x15 };

void con_line(int row, const char *s) { (void)row; (void)s; }
u32 time_ms(void) { return 0; }
void dcache_clean(const void *p, u32 len) { (void)p; (void)len; }          /* lib.c bc() */

/* flash */
void nor_bus_hold(u32 ms) { (void)ms; }
int nor_open(void) { return k.nor_open_rc; }
void nor_close(void) {}
int nor_probe(struct nor_info *i)
{
	memset(i, 0, sizeof *i);
	if (k.silent) {
		i->silent = 1;
		return 0;
	}
	memcpy(i->jedec, jedec, 3);
	i->bytes = i->sfdp_bytes = i->jedec_bytes = i->wrap_bytes = (u32)k.nor_bytes;
	return 0;
}
int nor_read(u32 a, u8 *d, u32 n)
{
	if (k.bad_addr >= 0 && (u32)k.bad_addr >= a && (u32)k.bad_addr < a + n)
		return -1;
	memcpy(d, flash + a, n);
	if (k.flaky_addr >= 0 && (u32)k.flaky_addr >= a && (u32)k.flaky_addr < a + n && reads_of[a / SV_CHUNK]++ & 1)
		d[(u32)k.flaky_addr - a] ^= 0x10;
	return 0;
}

/* disk */
static char name[13];
int bk_scan(char f[13], char c[13], u32 *kb)
{
	memcpy(f, "FLASH002.BIN", 13);
	memcpy(c, "CAL002.BIN\0\0", 13);
	*kb = 96 * 1024;
	return 0;
}
int bk_same_step(int kind, const struct bk_part *p, u32 n, u32 *d, u32 *t)
{
	(void)kind; (void)p; (void)n;
	*d = *t = 0;
	return k.same;
}
int bk_save_begin(int kind, const struct bk_part *p, u32 n, const char *note)
{
	u32 i;

	(void)n;
	if (k.begin_rc)
		return k.begin_rc;
	seen.last_kind = kind;
	seen.part_n = p->n;
	memcpy(seen.head, p->p, sizeof seen.head);
	for (i = 0; note && note[i] && i < sizeof seen.note - 1; i++)
		seen.note[i] = note[i];
	seen.note[note ? i : 0] = 0;
	memcpy(name, kind == BKK_CAL ? "CAL003.BIN\0\0" : "FLASH003.BIN", 13);
	bk_left = k.steps;
	return 0;
}
int bk_save_step(u32 *done, u32 *total, int *verifying)
{
	*total = 0x200000, *done = 0x100000, *verifying = bk_left < k.steps / 2;
	if (bk_left-- > 0)
		return 1;
	if (!k.step_rc)
		seen.saves++;
	return k.step_rc;
}
const char *bk_name(void) { return name; }
void bk_abort(void) { seen.aborts++; }

/* checks */
int ck_init(u8 *img, u32 cap) { (void)img; return cap >= CK_IMAGE_BYTES ? 0 : -1; }
int ck_start(int id)
{
	if (ck_cur >= 0)
		return -1;
	ck_cur = id;
	ck_left = k.check_steps;
	ckr[id].res = CKR_RUN;
	return 0;
}
int ck_step(u32 *done, u32 *total)
{
	*done = 0, *total = 1;
	if (ck_cur < 0)
		return 0;
	if (ck_left-- > 0)
		return 1;
	ckr[ck_cur].res = (u8)k.ck_res[ck_cur];
	memcpy(ckr[ck_cur].why, "why \"x\"", 8);
	if (ck_cur == CK_FIRMWARE) {
		fw.found = (u32)k.fw_found;
		memcpy(fw.sum, k.fw_sum, sizeof fw.sum);
	}
	ck_cur = -1;
	return 0;
}
void ck_abort(void)
{
	if (ck_cur >= 0)
		ckr[ck_cur].res = CKR_NONE, seen.ck_aborts++;
	ck_cur = -1;
}
const struct ck_result *ck_result(int id) { return &ckr[id]; }
const struct ck_fw *ck_firmware(void) { return &fw; }
const char *ck_wifi_version(void) { return k.wifi; }

/* Restore: what the screens need from calrestore.c; the real one runs in test_calrestore.py and test_join.py */
struct crk { int init_rc, begin_rc, list_rc, start_rc, step_rc, save_rc, changed, files, steps, check_steps, save_steps, list_steps; } crk;
struct crs { int inits, starts, aborts, batt, work_off, work_cap; char name[13]; } crs;
#if SV_LEVEL >= 3
static struct cr_file crf[CR_FILES];
static int cr_at = -1, cr_listing;

int cr_init(const struct cr_env *e)
{
	crs.inits++;
	crs.work_off = (int)(e->work - image), crs.work_cap = (int)e->work_cap;
	return crk.init_rc;
}
int cr_list_begin(void) { cr_listing = crk.list_steps; return crk.begin_rc; }
int cr_list_step(u32 *d, u32 *t) { *d = *t = 0; return cr_listing-- > 0 ? 1 : crk.list_rc; }
u32 cr_files(const struct cr_file **f) { *f = crf; return (u32)crk.files; }
int cr_start(const char *n)
{
	crs.starts++;
	memcpy(crs.name, n, 13);
	if (!crk.start_rc)
		cr_at = 0;
	return crk.start_rc;
}
int cr_phase(void) { return cr_at < 0 ? CRP_NONE : cr_at < crk.check_steps ? CRP_CHECK : cr_at < crk.save_steps ? CRP_SAVE : CRP_WRITE; }
int cr_step(u32 batt, u32 *d, u32 *t)
{
	crs.batt = (int)batt;
	*d = 24, *t = 52;
	if (cr_at++ < crk.steps)
		return 1;
	cr_at = -1;
	return crk.step_rc;
}
int cr_abort(void) { crs.aborts++; cr_at = -1; return 0; }
int cr_busy(void) { return cr_at >= 0; }
int cr_changed(void) { return crk.changed; }
int cr_save_error(void) { return crk.save_rc; }
void t_file(int i, const char *n, int state, int same, int other, int automatic)
{
	memcpy(crf[i].name, n, 11);
	crf[i].state = (u8)state, crf[i].same = (u8)same, crf[i].other_fw = (u8)other, crf[i].automatic = (u8)automatic;
	if (crk.files <= i)
		crk.files = i + 1;
}
#endif
struct crk *t_crk(void) { return &crk; }
struct crs *t_crs(void) { return &crs; }

/* ---- app ---- */
static sv_app app;
static struct sv_in in;
static int restarts, recoveries;
static u32 sid[4] = { 1, 2, 3, 4 };

static int stock(void) { return k.stock; }

void t_reset(void)
{
	u32 i;

	memset(&k, 0, sizeof k);
	memset(&seen, 0, sizeof seen);
	memset(&in, 0, sizeof in);
	memset(reads_of, 0, sizeof reads_of);
	for (i = 0; i < FLASH; i++)
		flash[i] = (u8)(i * 7 + (i >> 9));
	k.nor_bytes = 0x200000;
	k.flaky_addr = k.bad_addr = -1;
	k.steps = 4, k.check_steps = 2, k.stock = 1, k.fw_found = 1;
	for (i = 0; i < CK_N; i++)
		k.ck_res[i] = CKR_OK, ckr[i].res = CKR_NONE, ckr[i].why[0] = 0;
	memcpy(k.wifi, "0.15.0", 7);
	ck_cur = -1;
	restarts = recoveries = 0;
	memset(&crk, 0, sizeof crk);
	memset(&crs, 0, sizeof crs);
	crk.check_steps = 5, crk.save_steps = 10, crk.steps = 40, crk.list_steps = 2;
	in.batt_mv = 3920, in.batt_pct = 82;
}
void t_start(void)
{
	struct sv_env env = { stock, "mcpscope-ldr60", sid, image, sizeof image, chunk };

	in.now_ms = 1000;
	sv_app_init(&app, &env, in.now_ms);
	sv_cmd_init(&app);
}
struct knobs *t_knobs(void) { return &k; }
struct seen *t_seen(void) { return &seen; }
u8 *t_flash(void) { return flash; }

/* one main-loop turn, ms later */
void t_step(u32 ms)
{
	in.now_ms += ms;
	int act = sv_app_step(&app, &in);

	restarts += act == SV_ACT_RESTART;
	recoveries += act == SV_ACT_RECOVERY;
}
void t_touch(int down, int x, int y) { in.down = (u8)down; in.x = (u16)x; in.y = (u16)y; }
void t_batt(int pct, int mv) { in.batt_pct = (u8)pct; in.batt_mv = (u32)mv; }
void t_usb(int ready) { in.usb_ready = (u8)ready; }
void t_empty(int e) { in.batt_empty = (u8)e; }

int t_page(void) { return app.s.page; }
int t_state(void) { return app.s.step; }
int t_err(void) { return app.s.err; }
int t_job(void) { return app.job; }
int t_restarts(void) { return restarts; }
int t_recoveries(void) { return recoveries; }
void t_recovery_failed(const char *text, int off) { sv_app_recovery_failed(&app, text, off); }
int t_may_switch_off(void) { return sv_app_may_switch_off(&app); }
void t_app_stop(void) { sv_app_stop(&app); }
void t_touch_bad(int b) { in.touch_bad = (u8)b; }
void t_sid0(void) { memset(sid, 0, sizeof sid); }
void t_jedec(int a, int b, int c) { jedec[0] = (u8)a, jedec[1] = (u8)b, jedec[2] = (u8)c; }
int t_hold(void) { return app.s.hold; }
int t_sel(void) { return app.s.sel; }
int t_nfiles(void) { return app.s.nfiles; }
const char *t_note(int i) { return app.s.file[i].note ? app.s.file[i].note : ""; }
int t_phase(void) { return app.s.phase; }
int t_changed(void) { return app.s.changed; }
int t_chip_class(void) { return app.s.chip_class; }
const char *t_why(void) { return app.s.why; }
int t_usb_wanted(void) { return sv_app_usb_wanted(&app); }
int t_done_checks(void) { return app.s.checks_done; }
int t_check_rs(int i) { return app.s.check[i].rs; }
const char *t_info(int i) { return app.s.info[i].value; }
const char *t_check_value(int i) { return app.s.check[i].value ? app.s.check[i].value : ""; }
const char *t_last_full(void) { return app.s.last_full; }
const char *t_last_cal(void) { return app.s.last_cal; }
int t_colour(void) { return app.s.colour; }
int t_touched(int r, int q) { return app.s.touched[r][q]; }
int t_copied(void) { return app.s.copied_kb; }
int t_total(void) { return app.s.total_kb; }
int t_pass(void) { return app.s.pass; }
int t_usb_chip(void) { return app.s.usb; }
int t_press(void) { return app.s.press; }

/* ---- USB commands through the real proto.c ---- */
static struct proto_ctx ctx;
static u8 out[70000];
static u32 out_n;
static void sink(const uint8_t *f, uint32_t n) { memcpy(out + out_n, f, n); out_n += n; }
void proto_out(const uint8_t *f, uint32_t n) { sink(f, n); }
void t_link(void) { proto_ctx_init(&ctx, sink); }
u32 t_send(const u8 *p, u32 n, u8 *reply)
{
	u32 r;

	out_n = 0;
	proto_select(&ctx);
	proto_feed(p, n);
	proto_select(0);
	r = out_n;
	memcpy(reply, out, r);
	return r;
}

/* ---- drawing: every state the run passes through is drawn twice, by update and as a whole frame ---- */
static u16 lcd[W * H], ref[W * H], buf[W * H], buf2[W * H];
static fn_op ops[1200], ops2[1200];
static fn_ctx live, whole;
static int drawn;
static void put(void *u, int x, int y, int w, int h, const u16 *p) { int r; u16 *d = u; for (r = 0; r < h; r++) memcpy(d + (y + r) * W + x, p + r * w, (u32)w * 2); }
static int init(fn_ctx *c, u16 *b, fn_op *o, u16 *to)
{
	fn_config g = { W, H, FN_CLASS_T, FN_DARK, b, W * H, o, 1200, put, to,
			{ &fn_font_text15, &fn_font_text17, &fn_font_text20, &fn_font_num37, &fn_font_num46, &fn_font_num55 } };
	return fn_init(c, &g);
}
/* 0 good; bit 0: update differs from a frame, bit 1: overflow, bit 2: a colour fallback */
int t_draw(void)
{
	int bad = 0;

	if (!drawn) {
		init(&live, buf, ops, lcd);
		fn_frame(&live, sv_screen, &app.s);
		drawn = 1;
	} else {
		fn_update(&live, sv_screen, &app.s);
	}
	init(&whole, buf2, ops2, ref);
	fn_frame(&whole, sv_screen, &app.s);
	if (memcmp(lcd, ref, sizeof lcd))
		bad |= 1;
	if (live.overflow || whole.overflow)
		bad |= 2;
	if (whole.st_fallback)
		bad |= 4;
	return bad;
}
const u16 *t_pixels(void) { return ref; }
