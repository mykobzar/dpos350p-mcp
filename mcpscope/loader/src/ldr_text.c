/* Screen texts of loader 3.0.0: interface and use - ldr_text.h.
 * Built both for the device (loader.c) and for the PC (host/files.c). Nothing here goes to the PC and nothing here is read from the
 * texts for the PC (al_msg, r->text): the sentence follows from the place of the refusal (LN_*) or from the state of a question. */
#include "ldr_text.h"
#include "ldr_apps.h"                          /* struct app_info, AS_*, DS_*, AE_BATT_MIN, SP_BATT_MIN */

typedef char lt_name_len[APP_NAME_LEN > APP_NAME_MAX && APP_NAME_LEN > APP_FNAME_MAX ? 1 : -1];

/* The outcomes of the questions: after the places of ldr_text.h. */
enum {
	LQ_UPD_DONE = LN_PLACES, LQ_UPD_DECLINED, LQ_UPD_TIMEOUT, LQ_UPD_COND, LQ_UPD_OLD, LQ_UPD_NEW, LQ_UPD_DAMAGED,
	LQ_ESP_DECLINED, LQ_ESP_TIMEOUT, LQ_ESP_COND, LQ_ESP_FAILED, LQ_ESP_UNVERIFIED, LQ_ESP_DONE,
	LQ_RST_DECLINED, LQ_RST_TIMEOUT, LQ_RST_COND, LQ_RST_OLD, LQ_RST_FAILED, LQ_RST_UNVERIFIED, LQ_RST_DONE,   /* 3.1.0 */
	LQ_DEL_DECLINED, LQ_DEL_TIMEOUT, LQ_DEL_COND, LQ_DEL_FAILED, LQ_DEL_DONE,
	LQ_KEY_UNVERIFIED,
	LQ_BLOCK_NO_ESP,                       /* only the tile: an app with an FPGA design, the module does not answer */
	LQ_COUNT
};

/* In the texts: \1 name, \2 FPGA design, \3 battery needed, \4 battery now, \5 deleted path. */
#define T_NOSTART "\1 did not start: "
#define T_NOPOWER " The power button does not work for now."
#define T_AGAIN   " Install it again from the PC."
static const struct { u32 kind; const char *text; } lt_tab[LQ_COUNT] = {
	[LN_LOCK_PENDING] = { LDR_UI_WARN, T_NOSTART "the power button does not work yet. Wait for the message that it works." },
	[LN_KEY_HELD] = { LDR_UI_WARN, T_NOSTART "the module keeps the power on. Start an app with the FPGA mark." },
	[LN_NO_APP] = { LDR_UI_ERROR, "This app is no longer on the instrument." },
	[LN_DAMAGED] = { LDR_UI_ERROR, "\1 is damaged." T_AGAIN },
	[LN_NO_INF] = { LDR_UI_ERROR, "\1 is not fully installed." T_AGAIN },
	[LN_NOT_APP] = { LDR_UI_ERROR, T_NOSTART "it is not an app." },
	[LN_NO_KIND] = { LDR_UI_ERROR, T_NOSTART "it has no such FPGA design." },
	[LN_DESIGN_MISSING] = { LDR_UI_ERROR, "The FPGA design of \1 is missing. Install the app again from the PC." },
	[LN_DESIGN_DAMAGED] = { LDR_UI_ERROR, "The FPGA design of \1 is damaged. Install the app again from the PC." },
	[LN_BATT_UNKNOWN] = { LDR_UI_WARN, T_NOSTART "the battery level is not known yet. Try again." },
	[LN_BATT_LOW] = { LDR_UI_WARN, "\1 needs battery \3 %, it is at \4 %. Charge the instrument." },
	[LN_ESP_ABSENT] = { LDR_UI_ERROR, T_NOSTART "the module does not answer." },
	[LN_ESP_SILENT] = { LDR_UI_ERROR, T_NOSTART "the module stopped answering. Try again." },
	[LN_ESP_REFUSED] = { LDR_UI_ERROR, T_NOSTART "the module did not accept the FPGA design. Try again." },
	[LN_ESP_REFUSED_NB] = { LDR_UI_ERROR, T_NOSTART "the module did not accept the FPGA design." T_NOPOWER },
	/* No advice: the design in the FPGA is not known, so nothing proves that the power button works with it. */
	[LN_FPGA_UNKNOWN] = { LDR_UI_ERROR, T_NOSTART "the present FPGA design is not known." },
	[LN_LOCK_SET] = { LDR_UI_ERROR, T_NOSTART "the FPGA does not answer as expected. Try again." },
	[LN_LOCK_SET_NB] = { LDR_UI_ERROR, T_NOSTART "the FPGA does not answer as expected." T_NOPOWER },
	[LN_LOAD_SILENT] = { LDR_UI_ERROR, T_NOSTART "the module does not answer." },
	[LN_LOAD_SILENT_NB] = { LDR_UI_ERROR, T_NOSTART "the module does not answer. The power button does not work until it does." },
	[LN_ESP_BUSY] = { LDR_UI_WARN, T_NOSTART "the module is busy. Try again." },
	[LN_ESP_BUSY_NB] = { LDR_UI_ERROR, T_NOSTART "the module is busy." T_NOPOWER },
	[LN_LOAD_TIME] = { LDR_UI_ERROR, T_NOSTART "the FPGA design did not load in time." },
	[LN_LOAD_TIME_NB] = { LDR_UI_ERROR, T_NOSTART "the FPGA design did not load in time. The power button does not work until the module "
	                                              "answers." },
	[LN_FPGA_FAILED] = { LDR_UI_ERROR, T_NOSTART "the FPGA design \2 did not load." },    /* + the factory design, lt_build */
	[LN_FPGA_FAILED_NB] = { LDR_UI_ERROR, T_NOSTART "the FPGA design \2 did not load." T_NOPOWER },
	/* "off and on" only here, where the lock was read back as off (al_unlock() >= 0): the power button works. */
	[LN_IDENT] = { LDR_UI_ERROR, T_NOSTART "the FPGA design is not the expected one. Turn the instrument off and on." },
	[LN_IDENT_NB] = { LDR_UI_ERROR, T_NOSTART "the FPGA design is not the expected one." T_NOPOWER },
	[LN_LOCK_NOT_CLEARED] = { LDR_UI_ERROR, T_NOSTART "the FPGA design loaded, but the power button does not work for now." },
	[LN_CAL_READ] = { LDR_UI_ERROR, T_NOSTART "its calibration cannot be read." },
	[LN_CAL_NEEDED] = { LDR_UI_ERROR, T_NOSTART "it needs a calibration of this instrument, and there is none." },
	[LN_APP_ENDED] = { LDR_UI_WARN, "\1 ended." },
	[LN_SP_DESIGN] = { LDR_UI_WARN, T_NOSTART "it needs the factory FPGA design. Turn the instrument off and on." },
	[LN_SP_ISO] = { LDR_UI_WARN, T_NOSTART "a firmware file (.iso) on the disk would be installed. Delete it from the PC first." },
	[LN_SP_DISK] = { LDR_UI_ERROR, T_NOSTART "the disk cannot be read." },
	[LN_SP_STATE] = { LDR_UI_ERROR, T_NOSTART "turn the instrument off and on, then try again." },
	[LN_SP_NOR] = { LDR_UI_ERROR, T_NOSTART "the factory firmware cannot be read. Try again." },
	[LN_SP_BASE] = { LDR_UI_ERROR, T_NOSTART "it was made for another factory firmware." },
	[LN_SP_BACK] = { LDR_UI_ERROR, "\1 did not start. Turn the instrument off and on." },
	[LN_UNLOCKED] = { LDR_UI_INFO_MSG, "The power button works again." },
	[LN_KEY_RELEASED] = { LDR_UI_WARN, "The FPGA design did not load. The module no longer keeps the power on." },
	[LN_LOWBATT_FAILED] = { LDR_UI_ERROR, "Battery empty, but the instrument did not turn off. Turn it off with the power button." },

	[LQ_UPD_DONE] = { LDR_UI_INFO_MSG, "Loader updated. Turn the instrument off and on to use it." },
	[LQ_UPD_DECLINED] = { LDR_UI_INFO_MSG, "Loader update cancelled. Nothing changed." },
	[LQ_UPD_TIMEOUT] = { LDR_UI_INFO_MSG, "Loader update: no answer in 60 s. Nothing changed." },
	[LQ_UPD_COND] = { LDR_UI_WARN, "The loader was not updated: battery under 40 %, or the instrument was busy. Nothing changed." },
	[LQ_UPD_OLD] = { LDR_UI_ERROR, "Loader update failed. The old loader is in place." },
	[LQ_UPD_NEW] = { LDR_UI_ERROR, "Loader update ended with an error, but the new loader is in place." },
	/* "send again" is true: the running loader is in memory, UPD_FAIL_COPY starts no 60 s pause, a new file and request are accepted
	 * (tests/test_ldr_text.py test_update_again_after_a_damaged_loader). */
	[LQ_UPD_DAMAGED] = { LDR_UI_ERROR, "Loader update failed, the loader is damaged. Do not power off: send the update again from the PC." },
	[LQ_ESP_DECLINED] = { LDR_UI_INFO_MSG, "Module update cancelled. Nothing changed." },
	[LQ_ESP_TIMEOUT] = { LDR_UI_INFO_MSG, "Module update: no answer in 60 s. Nothing changed." },
	[LQ_ESP_COND] = { LDR_UI_WARN, "The module was not updated: battery under 40 %, or the module was busy. Nothing changed." },
	[LQ_ESP_FAILED] = { LDR_UI_ERROR, "Module update failed. Send it again from the PC." },
	[LQ_ESP_UNVERIFIED] = { LDR_UI_WARN, "Module update sent, but the module has not answered yet. It may be restarting." },
	[LQ_ESP_DONE] = { LDR_UI_INFO_MSG, "The module restarts with the new version. Confirm it from the PC within 5 minutes, or the old one "
	                                   "returns." },
	[LQ_RST_DECLINED] = { LDR_UI_INFO_MSG, "Module reset cancelled. Nothing changed." },
	[LQ_RST_TIMEOUT] = { LDR_UI_INFO_MSG, "Module reset: no answer in 60 s. Nothing changed." },
	[LQ_RST_COND] = { LDR_UI_WARN, "The module was not reset: the instrument was busy, or the module did not answer. Nothing changed." },
	[LQ_RST_OLD] = { LDR_UI_WARN, "The module was not reset: its version is too old. Nothing changed." },
	[LQ_RST_FAILED] = { LDR_UI_ERROR, "Module reset failed. Send it again from the PC." },
	[LQ_RST_UNVERIFIED] = { LDR_UI_WARN, "Module reset sent, but the module has not answered yet. Check it from the PC." },
	[LQ_RST_DONE] = { LDR_UI_INFO_MSG, "The module settings are erased. Restart the module from the PC to open its setup network." },
	[LQ_DEL_DECLINED] = { LDR_UI_INFO_MSG, "Delete cancelled. Nothing was deleted." },
	[LQ_DEL_TIMEOUT] = { LDR_UI_INFO_MSG, "Delete: no answer in 60 s. Nothing was deleted." },
	[LQ_DEL_COND] = { LDR_UI_WARN, "Nothing was deleted: battery under 40 %, or the instrument was busy." },
	[LQ_DEL_FAILED] = { LDR_UI_ERROR, "Delete failed. Some files may remain: delete again from the PC." },
	[LQ_DEL_DONE] = { LDR_UI_INFO_MSG, "Deleted: \5" },
	[LQ_KEY_UNVERIFIED] = { LDR_UI_WARN, "The module no longer keeps the power on. This is not checked yet." },
	[LQ_BLOCK_NO_ESP] = { LDR_UI_WARN, "\1 needs the module, and the module does not answer." },
};

struct lt_args {
	char name[APP_NAME_LEN], design[APP_KIND_MAX + 1];
	u32 need, have, stock;
};
static struct {
	u32 place;                             /* LN_*, LQ_*; LN_NONE - no message */
	struct lt_args a;
	char path[96];                         /* LQ_DEL_DONE */
	char out[256];
	u32 upd, esp, del, unv, rst;           /* states seen by the last ldr_note_poll */
} lt;

static void lt_build(char *d, char *e, u32 place, const struct lt_args *a)
{
	const char *s = lt_tab[place].text;

	*d = 0;
	for (; *s; s++) {
		switch (*s) {
		case 1: d = t_field(d, a->name, sizeof a->name, e); break;
		case 2:
			if (a->design[0])
				d = t_field(d, a->design, sizeof a->design, e);
			else
				s++;                           /* not named: without its space */
			break;
		case 3: d = t_dec(d, a->need, e); break;
		case 4: d = t_dec(d, a->have, e); break;
		case 5: d = t_cat(d, lt.path, e); break;
		default:
			if (d + 1 < e)
				*d++ = *s;
			*d = 0;
		}
	}
	if (place == LN_FPGA_FAILED && a->stock)
		t_cat(d, " The factory design is back.", e);
}

/* ---- outcome ---- */
static void ldr_note(u32 place) { lt.place = place < LQ_COUNT ? place : LN_NONE; }
static void ldr_note_close(void) { lt.place = LN_NONE; }
static const char *ldr_note_who(void) { return lt.a.name; }

static void ldr_note_start(const char *dir, u32 dl)
{
	lt.place = LN_NONE;
	kh_copy(lt.a.name, dir, dl, sizeof lt.a.name);
	lt.a.design[0] = 0;
}

static void ldr_note_name(const char *name)
{
	if (name[0])
		kh_copy(lt.a.name, name, sizeof lt.a.name, sizeof lt.a.name);
}

static void ldr_note_design(const char *kind) { kh_copy(lt.a.design, kind, sizeof lt.a.design, sizeof lt.a.design); }

static void ldr_note_batt(u32 need, u32 have)
{
	lt.a.need = need;
	lt.a.have = have;
	ldr_note(LN_BATT_LOW);
}

static void ldr_note_fpga(u32 stock)
{
	lt.a.stock = stock;
	ldr_note(LN_FPGA_FAILED);
}

static u32 lt_upd(void)
{
	switch (upd.state) {
	case UPD_DONE: return LQ_UPD_DONE;             /* the temporary file may be left (UF_TMP_LEFT): the PC sees the flag */
	case UPD_DECLINED: return LQ_UPD_DECLINED;
	case UPD_TIMEOUT: return LQ_UPD_TIMEOUT;
	case UPD_FAIL_COND: return LQ_UPD_COND;
	case UPD_FAIL_COPY: return upd.flags & UF_FILE_OLD ? LQ_UPD_OLD : upd.flags & UF_FILE_NEW ? LQ_UPD_NEW : LQ_UPD_DAMAGED;
	}
	return LN_NONE;
}

static u32 lt_esp(void)
{
	switch (ldr_esp_q()->state) {
	case EQ_DECLINED: return LQ_ESP_DECLINED;
	case EQ_TIMEOUT: return LQ_ESP_TIMEOUT;
	case EQ_FAIL_COND: return LQ_ESP_COND;
	case EQ_FAIL_MODULE: return LQ_ESP_FAILED;
	case EQ_UNVERIFIED: return LQ_ESP_UNVERIFIED;
	case EQ_DONE: return LQ_ESP_DONE;
	}
	return LN_NONE;
}

static u32 lt_rst(void)
{
	const struct esp_rq *q = ldr_esp_rst_q();

	switch (q->state) {
	case RQ_DECLINED: return LQ_RST_DECLINED;
	case RQ_TIMEOUT: return LQ_RST_TIMEOUT;
	case RQ_FAIL_COND: return LQ_RST_COND;
	/* 15 = BAD_ARG: an ESP module older than 0.16.0 does not know the reset. Busy (1, 2, 19): nothing was changed either. */
	case RQ_FAIL_MODULE: return q->reason == 15u ? LQ_RST_OLD : q->reason == 1u || q->reason == 2u || q->reason == 19u ? LQ_RST_COND
	                                                                                                          : LQ_RST_FAILED;
	case RQ_UNVERIFIED: return LQ_RST_UNVERIFIED;
	case RQ_DONE: return LQ_RST_DONE;
	}
	return LN_NONE;
}

static u32 lt_del(void)
{
	char *d, *e = lt.path + sizeof lt.path;

	switch (dq.state) {
	case DQ_DECLINED: return LQ_DEL_DECLINED;
	case DQ_TIMEOUT: return LQ_DEL_TIMEOUT;
	case DQ_COND: return LQ_DEL_COND;
	case DQ_FAILED: return LQ_DEL_FAILED;
	case DQ_DONE:
		d = delq_folder(lt.path, e);
		if (dq.target != GT_APP)
			d = t_cat(d, "/CAL", e);
		if (dq.target == GT_CALFILE)
			t_field(t_cat(d, "/", e), dq.calname, sizeof dq.calname, e);
		return LQ_DEL_DONE;
	}
	return LN_NONE;
}

static int ldr_note_poll(void)
{
	u32 n, rescan = 0;

	if (upd.state != lt.upd) {
		lt.upd = upd.state;
		if ((n = lt_upd()) != LN_NONE)
			ldr_note(n);
	}
	if (ldr_esp_q()->state != lt.esp) {
		lt.esp = ldr_esp_q()->state;
		if ((n = lt_esp()) != LN_NONE)
			ldr_note(n);
	}
	if (ldr_esp_rst_q()->state != lt.rst) {
		lt.rst = ldr_esp_rst_q()->state;
		if ((n = lt_rst()) != LN_NONE)
			ldr_note(n);
	}
	if (dq.state != lt.del) {
		lt.del = dq.state;
		if ((n = lt_del()) != LN_NONE) {
			ldr_note(n);
			rescan = 1;                    /* there may be fewer folders now */
		}
	}
	if (kh.unv != lt.unv) {                        /* M-3: released, but the state of the key was not read; the next read decides */
		lt.unv = kh.unv;
		if (kh.unv)
			ldr_note(LQ_KEY_UNVERIFIED);
		else if (lt.place == LQ_KEY_UNVERIFIED)
			ldr_note(LN_NONE);
	}
	return (int)rescan;
}

static int ldr_note_ui(ldr_ui_state *s)
{
	if (lt.place == LN_NONE)
		return 0;
	lt_build(lt.out, lt.out + sizeof lt.out, lt.place, &lt.a);
	s->msg = lt.out;
	s->msg_kind = (u8)lt_tab[lt.place].kind;
	return 1;
}

/* ---- questions ---- */
/* Number and, when the two versions have the same number, the build string. */
static void upd_ui_ver(char *d, char *e, u32 v, const char *build, int same)
{
	d = t_ver(d, v, e);
	if (same)
		t_field(t_cat(d, "   ", e), build, 16, e);
}

static void upd_ui(ldr_ui_state *s, u32 now)
{
	int same = upd_self && upd.neu.has_desc && upd.neu.version == upd_self->version;

	if (upd.state == UPD_REPLACING) {
		q_ui_work(s, "Updating the loader", "Do not power off.");
		return;
	}
	if (q_ui_wait(s, &upd.q, "Update the loader? Lift your finger to answer.", LDR_UI_INFO_MSG))
		return;
	q_ui_ask(s, &upd.q, now, "Update the loader?", "Cancel", "Update: hold 2 s");
	q_asked(upd.channel, qs.body + sizeof qs.body);
	s->ask.body = qs.body;
	qs.val[0][0] = 0;
	if (upd_self)
		upd_ui_ver(qs.val[0], qs.val[0] + sizeof qs.val[0], upd_self->version, (const char *)upd_self->build, same);
	if (upd.neu.has_desc)
		upd_ui_ver(qs.val[1], qs.val[1] + sizeof qs.val[1], upd.neu.version, upd.neu.build, same);
	s->ask.label[0] = "Now";
	s->ask.value[0] = qs.val[0];
	s->ask.label[1] = "New";
	s->ask.value[1] = upd.neu.has_desc ? qs.val[1] : "Not known, an old loader";
	s->ask.warn = "Do not power off during the update.";
}

static int ldr_q_ui(ldr_ui_state *s, u32 now)
{
	const char *line = ldr_key_line();

	if (line) {
		s->held_msg = line;
		s->held_key = ldr_key_off_button() && !ldr_q_busy() ? "Power off" : 0;   /* not beside the keys of a question */
	}
	if (upd_busy())
		upd_ui(s, now);
	else if (espq_busy())
		espq_ui(s, now);
	else if (rstq_busy())
		rstq_ui(s, now);
	else if (delq_busy())
		delq_ui(s, now);
	else if (keyq_busy())
		keyq_ui(s, now);
	else
		return 0;
	return 1;
}

/* ---- tiles ---- */
static u32 lt_blocked(const struct app_info *a, u32 esp_absent, u32 batt, struct lt_args *x, const char **reason)
{
	u32 need;

	if (!a)
		return LN_NONE;
	kh_copy(x->name, a->name[0] ? a->name : a->dir, sizeof x->name, sizeof x->name);
	if (a->state == AS_DAMAGED) {
		*reason = "Damaged";
		return LN_DAMAGED;
	}
	if (a->state == AS_NO_INF) {
		*reason = "Not fully installed";
		return LN_NO_INF;
	}
	if (a->n_designs && a->dflt < a->n_designs && a->d[a->dflt].st != DS_OK) {
		*reason = a->d[a->dflt].st == DS_MISSING ? "FPGA design missing" : "FPGA design damaged";
		return a->d[a->dflt].st == DS_MISSING ? LN_DESIGN_MISSING : LN_DESIGN_DAMAGED;
	}
	if (a->n_designs && esp_absent) {
		*reason = "Needs the module";
		return LQ_BLOCK_NO_ESP;
	}
	need = a->flags & AF_STOCK_PATCH ? SP_BATT_MIN : a->n_designs ? AE_BATT_MIN : 0;
	if (batt <= 10 && batt < need) {               /* above 10: not measured - the start itself decides */
		*reason = need == AE_BATT_MIN ? "Battery under 50 %" : "Battery under 20 %";
		x->need = need * 10u;
		x->have = batt * 10u;
		return LN_BATT_LOW;
	}
	return LN_NONE;
}
typedef char lt_batt_words[AE_BATT_MIN == 5u && SP_BATT_MIN == 2u ? 1 : -1];   /* the numbers in the words above */

static struct { struct lt_args a; char out[160]; } lt_tile;

static int ldr_blocked_ui(const struct app_info *a, u32 esp_absent, u32 batt, struct ldr_blocked *b)
{
	u32 p = lt_blocked(a, esp_absent, batt, &lt_tile.a, &b->reason);

	if (p == LN_NONE)
		return 0;
	lt_build(lt_tile.out, lt_tile.out + sizeof lt_tile.out, p, &lt_tile.a);
	b->text = lt_tile.out;
	b->kind = lt_tab[p].kind;
	return 1;
}

static int ldr_note_blocked(const struct app_info *a, u32 esp_absent, u32 batt)
{
	const char *reason;
	u32 p = lt_blocked(a, esp_absent, batt, &lt.a, &reason);

	ldr_note(p);
	return p != LN_NONE;
}

/* ---- battery empty ---- */
static void ldr_lowbatt_ui(ldr_ui_state *s)
{
	q_ui_work(s, "Battery empty", "The instrument turns off now. Charge it.");
	s->ask.warn_kind = LDR_UI_ERROR;
}
