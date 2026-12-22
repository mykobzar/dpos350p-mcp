/* RADIO, R4: FM screens — MAIN, LIST, MEAS, DIAG (mock-ups common/ui/fm_main.png and others, layout as
 * ui/ui_host.c and mock_ui.py). Drawing only through the ui_sched scheduler (portions ≤ 5 000 pixels / 100 us, ui/README.md);
 * fields are updated every 200 ms and cost 0 pixels if unchanged. Touch: the action happens on release over the same target
 * (shift < 15 pixels); while the finger is on a button — an AMB frame.
 * RF-9: UNMUTE is the only place rf_aud_unmute() is called from. EXIT — with the SURE? confirmation (3 s). */
#include "radio.h"
#include "ui.h"
#include "fpga_bus.h"
#include "link.h"
#include "dabm.h"
#include "dabm_ui.h"

enum { P_MAIN, P_LIST, P_MEAS, P_DIAG };
static int page = P_LIST;
static struct ui_fb fb;
static struct ui_sched sch;

/* ---------------------------------------------------------------- common parts */
static struct ui_text st[7], msg;
static struct ui_button btn[9];
static char msg_txt[96];
const char *rf_ui_msg_text(void) { return msg_txt; }
static u16 msg_col = UI_LAB;
static u32 msg_t, t_unmute_warn;
static int exit_armed, exit_refused;
static u32 scan_hhmm, scan_hhmm_ok, prev_state;   /* scan end time (clock from RDS CT), if known */
static u32 exit_t;
static int step_khz = 100;

static void field(struct ui_text *t, int c, int r, int ncol, int font, int align, int nrow)
{
	int fh = ui_font_h(font);
	ui_text_init(t, UI_X(c), UI_Y(r) + (nrow * UI_CH - fh) / 2, ncol * UI_CW, font, align, 0, UI_BG);
	ui_sched_add(&sch, &t->base);
}

static void fx10(char *b, u32 n, s32 v)  /* v×10 → «-38.2» */
{
	u32 a = (u32)(v < 0 ? -v : v);
	ksnprintf(b, n, "%s%u.%u", v < 0 ? "-" : "", a / 10, a % 10);
}

static const char *const pty_name[32] = {
	"None", "News", "Current Affairs", "Information", "Sport", "Education", "Drama", "Culture", "Science", "Varied",
	"Pop Music", "Rock Music", "Easy Listening", "Light Classics", "Serious Classics", "Other Music", "Weather", "Finance",
	"Children's", "Social Affairs", "Religion", "Phone-In", "Travel", "Leisure", "Jazz Music", "Country Music",
	"National Music", "Oldies Music", "Folk Music", "Documentary", "Alarm Test", "Alarm",
};
static const char *const pty_short[32] = {
	"--", "News", "Affairs", "Inform", "Sport", "Educate", "Drama", "Culture", "Science", "Varied", "Pop M", "Rock M",
	"Easy M", "Light M", "Classics", "Other M", "Weather", "Finance", "Children", "Social", "Religion", "Phone In",
	"Travel", "Leisure", "Jazz", "Country", "Nation M", "Oldies", "Folk M", "Document", "TEST", "Alarm !",
};

void rf_ui_msg(const char *s, u16 color)
{
	u32 i = 0;
	while (s && s[i] && i + 1 < sizeof msg_txt) {
		msg_txt[i] = s[i];
		i++;
	}
	msg_txt[i] = 0;
	msg_col = color;
	msg_t = time_ms() | 1;
}

static void status_init(void)
{
	static const u8 pos[7][2] = { { 0, 4 }, { 5, 10 }, { 16, 5 }, { 23, 12 }, { 36, 8 }, { 45, 8 }, { 55, 8 } };
	for (int i = 0; i < 7; i++)
		field(&st[i], pos[i][0], 0, pos[i][1], UI_F_M, UI_LEFT, 1);
}

static const char *const pages[4] = { "MAIN", "LIST", "MEAS", "DIAG" };

static const char *b1_label(void)
{
	static char b[8];
	if (rf_mode_is_dab() && page != P_DIAG && dabm_ui_b1(page))
		return dabm_ui_b1(page);         /* R6: MAIN "< SERV", LIST "SCAN"/"STOP"; MEAS — as FM (NULL) */
	switch (page) {
	case P_MAIN: ksnprintf(b, sizeof b, "-%uk", step_khz); return b;
	case P_LIST: return rf_st()->state == RS_SCAN ? "STOP" : "SCAN";
	case P_MEAS: return "RESET";
	default: return "SPAN";
	}
}
static const char *b2_label(void)
{
	static char b[8];
	if (rf_mode_is_dab() && page != P_DIAG && dabm_ui_b2(page))
		return dabm_ui_b2(page);
	switch (page) {
	case P_MAIN: ksnprintf(b, sizeof b, "+%uk", step_khz); return b;
	case P_LIST: return "PAGE";
	case P_MEAS: return exit_armed ? "SURE?" : "EXIT";
	default: return "HOLD";
	}
}

static void bottom_init(void)
{
	for (int i = 0; i < 9; i++) {
		ui_button_init(&btn[i], UI_X(7 * i), UI_Y(16), 7 * UI_CW, 2 * UI_CH, "", UI_BTN_NORMAL);
		ui_sched_add(&sch, &btn[i].base);
	}
}

static void bottom_set(void)
{
	const char *lab[9] = { b1_label(), b2_label(), pages[0], pages[1], pages[2], pages[3], "VOL -", "VOL +",
	                       rf_aud_is_off() ? "UNMUTE" : "MUTE" };
	for (int i = 0; i < 9; i++) {
		int s = (i >= 2 && i <= 5 && i - 2 == page) || (i == 1 && page == P_MEAS && exit_armed) ? UI_BTN_CURRENT : UI_BTN_NORMAL;
		ui_button_set(&btn[i], lab[i], s);
	}
}

static void status_set(void)
{
	const struct rf_status *s = rf_st();
	const struct rf_aud_status *a = rf_aud_st();
	char b[24];
	u32 hhmm;
	const char *w = "STARTING";
	u16 c = UI_AMB;

	if (rf_mode_is_dab()) {              /* R6: app "DAB+", the state word and the FIG 0/10 clock — from the module */
		const char *app, *sw;
		u16 sc, cc;
		char clk[8];
		dabm_ui_status(&app, &sw, &sc, clk, &cc);
		ui_text_set(&st[0], app, UI_VAL);
		if (s->state == RS_ERROR || s->state == RS_STOPPED)
			ui_text_set(&st[1], s->state == RS_ERROR ? "ERROR" : "STOPPED", s->state == RS_ERROR ? UI_RED : UI_AMB);
		else
			ui_text_set(&st[1], sw, sc);
		ui_text_set(&st[2], clk, cc);
		goto rest;
	}
	ui_text_set(&st[0], "FM", UI_VAL);
	switch (s->state) {
	case RS_NODESIGN: w = "NO DESIGN"; c = UI_RED; break;
	case RS_SETUP: w = "SETUP"; break;
	case RS_IDLE: w = "IDLE"; c = UI_LAB; break;
	case RS_SCAN: w = "SCANNING"; break;
	case RS_TUNE: w = "TUNING"; break;
	case RS_PLAY: {
		struct fmg_status f;
		fmg_status(&f);
		if (f.cn_db10 < 60) w = "NO SIGNAL";
		else { w = "PLAYING"; c = UI_VAL; }
		break;
	}
	case RS_STOPPED: w = "STOPPED"; break;
	case RS_ERROR: w = "ERROR"; c = UI_RED; break;
	}
	ui_text_set(&st[1], w, c);
	if (rf_clock_get(time_ms(), &hhmm)) {   /* clock from RDS CT, runs even without a station */
		ksnprintf(b, sizeof b, "%02u:%02u", hhmm / 100, hhmm % 100);
		ui_text_set(&st[2], b, UI_VAL);
	} else
		ui_text_set(&st[2], "--:--", UI_LAB);
rest:
	if (a->state == AS_ON || a->state == AS_START || a->resume) {   /* RF-15: during retuning — "ON" */
		ksnprintf(b, sizeof b, "ON %u %%", a->vol_pct);
		ui_text_set2(&st[3], "OUT ", UI_LAB, b, UI_VAL);
	} else
		ui_text_set2(&st[3], "OUT ", UI_LAB, "OFF", UI_AMB);
	{
		u32 cpu = 100u - idle_percent();
		ksnprintf(b, sizeof b, "%2u %%", cpu > 99 ? 99 : cpu);
		ui_text_set2(&st[4], "CPU ", UI_LAB, b, cpu > 95 ? UI_RED : cpu > 80 ? UI_AMB : UI_VAL);
	}
	if (s->fs) {
		ksnprintf(b, sizeof b, "%uM", s->fs / 2000000u);
		ui_text_set2(&st[5], "CH2 ", UI_LAB, b, UI_VAL);
	} else
		ui_text_set2(&st[5], "CH2 ", UI_LAB, "--", UI_LAB);
	if (batt_mv()) {
		u32 p = batt_pct();
		ksnprintf(b, sizeof b, "%2u %%", p);
		ui_text_set2(&st[6], "BAT ", UI_LAB, b, p <= 10 ? UI_RED : p <= 20 ? UI_AMB : UI_VAL);
	} else
		ui_text_set2(&st[6], "BAT ", UI_LAB, "--", UI_LAB);
}

/* ---------------------------------------------------------------- MAIN */
static struct ui_text freq, fstep, funit, ps, fl[4], pi, pty, rtp[2], mlab, mval, mcn, mbler, madc, scale[11];
static struct ui_textblock rt;
static struct ui_spectrum band;
static struct ui_bar level;
static u16 band_val[RF_NCH], band_col[RF_NCH], band_sh[2 * RF_NCH];
static u32 rt_ver_shown = 0xFFFFFFFFu;

static void main_build(void)
{
	field(&freq, 0, 2, 12, UI_F_L, UI_RIGHT, 2);
	field(&fstep, 12, 2, 4, UI_F_M, UI_LEFT, 1);
	field(&funit, 12, 3, 4, UI_F_M, UI_LEFT, 1);
	field(&ps, 18, 2, 16, UI_F_L, UI_LEFT, 2);
	field(&fl[0], 36, 2, 6, UI_F_M, UI_LEFT, 1);
	field(&fl[1], 44, 2, 6, UI_F_M, UI_LEFT, 1);
	field(&fl[2], 52, 2, 4, UI_F_M, UI_LEFT, 1);
	field(&fl[3], 57, 2, 6, UI_F_M, UI_LEFT, 1);
	field(&pi, 36, 3, 7, UI_F_M, UI_LEFT, 1);
	field(&pty, 45, 3, 18, UI_F_M, UI_LEFT, 1);
	ui_textblock_init(&rt, UI_X(0), UI_Y(5), 63 * UI_CW, 2, UI_TB_ELLIPSIS, UI_BG);
	ui_sched_add(&sch, &rt.base);
	rt_ver_shown = 0xFFFFFFFFu;
	field(&rtp[0], 0, 7, 31, UI_F_M, UI_LEFT, 1);
	field(&rtp[1], 32, 7, 31, UI_F_M, UI_LEFT, 1);
	ui_spectrum_init(&band, UI_X(0), UI_Y(9), 63 * UI_CW, 2 * UI_CH, UI_SPEC_BARS, RF_NCH, band_val, band_col, band_sh);
	ui_sched_add(&sch, &band.base);
	for (int k = 0; k < 11; k++) {                 /* scale labels — as mock_ui.fm_main() / ui_host.c */
		int mhz = 88 + 2 * k, ch = mhz * 10 - 875, len = mhz >= 100 ? 3 : 2;
		int px = band.x + 2 + (2 * ch * 1002 + 205) / 410 + 1;
		int x = px - len * 6, xr = band.x + band.w - 12 * len;
		char s[8];
		ui_text_init(&scale[k], x < xr ? x : xr, UI_Y(11) + 4, 12 * len, UI_F_S, UI_LEFT, 0, UI_BG);
		ui_sched_add(&sch, &scale[k].base);
		ksnprintf(s, sizeof s, "%d", mhz);
		ui_text_set(&scale[k], s, UI_LAB);
	}
	field(&mlab, 0, 12, 6, UI_F_M, UI_LEFT, 1);
	ui_bar_init(&level, UI_X(6), UI_Y(12) + 8, 12 * UI_CW, 16, -900, -100);
	ui_sched_add(&sch, &level.base);
	field(&mval, 19, 12, 9, UI_F_M, UI_LEFT, 1);
	field(&mcn, 29, 12, 10, UI_F_M, UI_LEFT, 1);
	field(&mbler, 40, 12, 10, UI_F_M, UI_LEFT, 1);
	field(&madc, 51, 12, 12, UI_F_M, UI_LEFT, 1);
}

static void band_update(void)
{
	const struct rf_status *s = rf_st();
	for (u32 c = 0; c < RF_NCH; c++) {
		s32 v = s->band_db10[c], h = (v + 900) * 60 / 800;   /* −90…−10 dBFS → 0…60 pixels */
		band_val[c] = (u16)(v <= -1000 ? 0 : h < 2 ? 2 : h > 60 ? 60 : h);
		band_col[c] = s->band_found[c] ? UI_VAL : UI_BAR;
	}
	ui_spectrum_changed(&band);
	if (s->f_hz >= 87500000u && s->f_hz <= 108000000u)
		ui_spectrum_marker(&band, ui_spectrum_bar_x(&band, (int)((s->f_hz - 87500000u + 50000u) / 100000u)) - band.x, 2, UI_AMB);
	else
		ui_spectrum_marker(&band, -1, 0, 0);
}

static void main_set(void)
{
	const struct rf_status *s = rf_st();
	struct fmg_status f;
	char b[200];                              /* RT 64 codes → up to 193 bytes (text/README §6 item 2) */
	int tpta, v;
	u32 ver;

	fmg_status(&f);
	if (s->f_hz) {
		ksnprintf(b, sizeof b, "%3u.%02u", s->f_hz / 1000000u, s->f_hz / 10000u % 100u);
		ui_text_set(&freq, b, s->state == RS_PLAY ? UI_VAL : UI_AMB);
	} else
		ui_text_set(&freq, "---.--", UI_LAB);
	ksnprintf(b, sizeof b, "%uk", step_khz);
	ui_text_set(&fstep, b, UI_LAB);
	ui_text_set(&funit, "MHz", UI_LAB);
	if (s->state == RS_PLAY && fmg_ps(b, sizeof b) > 0)
		ui_text_set(&ps, b, UI_VAL);
	else
		ui_text_set(&ps, "--------", UI_LAB);
	ui_text_set(&fl[0], s->state == RS_PLAY && f.stereo ? "STEREO" : "MONO", s->state == RS_PLAY && f.stereo ? UI_VAL : UI_LAB);
	ui_text_set(&fl[1], f.rds_sync && s->state == RS_PLAY ? "RDS OK" : "NO RDS", f.rds_sync && s->state == RS_PLAY ? UI_VAL : UI_LAB);
	tpta = s->state == RS_PLAY ? fmg_tp_ta() : -1;
	ui_text_set(&fl[2], "TP", tpta > 0 && (tpta & 1) ? UI_VAL : UI_LAB);   /* a 4-cell field: none — grey (LAB) */
	ui_text_set(&fl[3], "TA", tpta > 0 && (tpta & 2) ? UI_VAL : UI_LAB);
	v = s->state == RS_PLAY ? fmg_pi() : -1;
	if (v >= 0) {
		ksnprintf(b, sizeof b, "%04X", v);
		ui_text_set2(&pi, "PI ", UI_LAB, b, UI_VAL);
	} else
		ui_text_set2(&pi, "PI ", UI_LAB, "----", UI_LAB);
	v = s->state == RS_PLAY ? fmg_pty() : -1;
	ui_text_set2(&pty, "PTY ", UI_LAB, v >= 0 ? pty_name[v & 31] : "--", v >= 0 ? UI_VAL : UI_LAB);
	if (s->state == RS_PLAY && fmg_rt(b, sizeof b, &ver) > 0) {
		if (ver != rt_ver_shown) {
			ui_textblock_set(&rt, b, UI_VAL, time_ms());
			rt_ver_shown = ver;
		}
	} else if (rt_ver_shown != 0xFFFFFFFEu) {
		ui_textblock_set(&rt, "", UI_VAL, time_ms());
		rt_ver_shown = 0xFFFFFFFEu;
	}
	if (s->state == RS_PLAY && fmg_rtp(4, b, sizeof b) > 0)
		ui_text_set2(&rtp[0], "ARTIST ", UI_LAB, b, UI_VAL);
	else
		ui_text_set2(&rtp[0], "ARTIST ", UI_LAB, "--", UI_LAB);
	if (s->state == RS_PLAY && fmg_rtp(1, b, sizeof b) > 0)
		ui_text_set2(&rtp[1], "TITLE ", UI_LAB, b, UI_VAL);
	else
		ui_text_set2(&rtp[1], "TITLE ", UI_LAB, "--", UI_LAB);
	ui_text_set(&mlab, "LEVEL", UI_LAB);
	if (s->state == RS_PLAY && f.rf_db10 > -1000) {
		char d[12];
		ui_bar_set(&level, f.rf_db10, UI_VAL);
		ksnprintf(b, sizeof b, "%d dBFS", f.rf_db10 / 10);
		ui_text_set(&mval, b, UI_VAL);
		ksnprintf(b, sizeof b, "%d dB", f.cn_db10 / 10);
		ui_text_set2(&mcn, "C/N ", UI_LAB, b, f.cn_db10 < 100 ? UI_RED : f.cn_db10 < 200 ? UI_AMB : UI_VAL);
		if (f.rds_sync) {
			if (f.bler_pct10 < 100)
				fx10(d, sizeof d, f.bler_pct10);
			else
				ksnprintf(d, sizeof d, "%d", (f.bler_pct10 + 5) / 10);   /* a 10-cell field: "BLER 25 %" */
			ksnprintf(b, sizeof b, "%s %%", d);
			ui_text_set2(&mbler, "BLER ", UI_LAB, b, f.bler_pct10 > 300 ? UI_RED : f.bler_pct10 > 50 ? UI_AMB : UI_VAL);
		} else
			ui_text_set2(&mbler, "BLER ", UI_LAB, "--", UI_LAB);
	} else {
		ui_bar_set(&level, -900, UI_VAL);
		ui_text_set(&mval, "-- dBFS", UI_LAB);
		ui_text_set2(&mcn, "C/N ", UI_LAB, "--", UI_LAB);
		ui_text_set2(&mbler, "BLER ", UI_LAB, "--", UI_LAB);
	}
	ui_text_set2(&madc, "ADC ", UI_LAB, s->adc_peak_pct >= 98 || s->sat_frames ? "OVERLOAD" : s->adc_peak_pct >= 90 ? "HIGH" : "ok",
	             s->adc_peak_pct >= 98 || s->sat_frames ? UI_RED : s->adc_peak_pct >= 90 ? UI_AMB : UI_VAL);
	band_update();
}

/* ---------------------------------------------------------------- LIST */
static struct ui_list list;
static struct ui_text foot;
static u32 list_n_shown = 0xFFFFFFFFu, list_f_shown;

static void list_fill(void *ctx, int idx, int sel, struct ui_list_item *it)
{
	const struct rf_station *s = &rf_st()->st[idx];
	char a[16], b[16], c[12], d[48];
	u16 fc = sel ? UI_AMB : UI_VAL;

	(void)ctx;
	ksnprintf(a, sizeof a, "%3u.%02u ", s->f_khz / 1000, s->f_khz / 10 % 100);
	if (s->ps_ok) {
		u32 i = 0;
		for (; s->ps[i] && i < 8; i++)
			b[i] = s->ps[i];
		for (; i < 8; i++)
			b[i] = ' ';
		b[8] = ' ';
		b[9] = 0;
	} else
		ksnprintf(b, sizeof b, "%s", "-------- ");
	ksnprintf(c, sizeof c, "%4d", s->level_db10 / 10);
	ui_text_begin(&it->t1);
	ui_text_add(&it->t1, a, fc);
	ui_text_add(&it->t1, b, fc);
	ui_text_add(&it->t1, c, UI_VAL);
	ui_text_end(&it->t1);
	if (s->pi)
		ksnprintf(d, sizeof d, "%s %s %04X  %s", s->stereo ? "ST" : "MO", s->rds ? "RDS" : "---", s->pi, pty_short[s->pty & 31]);
	else
		ksnprintf(d, sizeof d, "%s %s ----  C/N %d", s->stereo ? "ST" : "MO", s->rds ? "RDS" : "---", s->snr_db10 / 10);
	ui_text_set(&it->t2, d, UI_LAB);
	ui_bar_set(&it->bar, s->level_db10, UI_VAL);
}

static void list_build(void)
{
	ui_list_init(&list, UI_X(0), UI_Y(2), 20 * UI_CW, 21 * UI_CW, 5, 3, 4 * UI_CW, list_fill, 0);
	for (int i = 0; i < UI_LIST_MAX; i++) {
		list.item[i].bar.lo = -900;
		list.item[i].bar.hi = -100;
	}
	ui_sched_add(&sch, &list.base);
	field(&foot, 0, 12, 63, UI_F_M, UI_LEFT, 1);
	list_n_shown = 0xFFFFFFFFu;
}

static void list_set(void)
{
	const struct rf_status *s = rf_st();
	char b[64];
	int sel = rf_station_idx(s->f_hz);
	u32 np = (s->nst + 14) / 15;

	if (s->nst != list_n_shown) {
		ui_list_set_count(&list, (int)s->nst);
		list_n_shown = s->nst;
	}
	if (sel >= 0)
		ui_list_select(&list, sel);
	if (s->f_hz != list_f_shown || s->state == RS_PLAY) {
		ui_list_refresh(&list, sel);          /* PS / PI arrive along the way — only the difference is redrawn */
		list_f_shown = s->f_hz;
	}
	ui_text_begin(&foot);
	ui_text_add(&foot, "PAGE ", UI_LAB);
	ksnprintf(b, sizeof b, "%u/%u", np ? list.first / 15 + 1 : 0, np);
	ui_text_add(&foot, b, UI_VAL);
	if (scan_hhmm_ok)
		ksnprintf(b, sizeof b, "  %u stations, scan %02u:%02u", s->nst, scan_hhmm / 100u, scan_hhmm % 100u);
	else
		ksnprintf(b, sizeof b, "  %u stations", s->nst);
	ui_text_add(&foot, b, UI_LAB);
	ui_text_end(&foot);
}

/* ---------------------------------------------------------------- MEAS */
#define NL 10
#define NR 6
static struct ui_text hrx, hout, hdev, ml[NL][3], mr[NR][3], md[2][3], maf;

static void row(struct ui_text t[3], int c, int r, const char *label, int lw, int vw, int uw)
{
	field(&t[0], c, r, lw, UI_F_M, UI_LEFT, 1);
	field(&t[1], c + lw, r, vw, UI_F_M, UI_RIGHT, 1);
	field(&t[2], c + lw + vw + 1, r, uw - 1, UI_F_M, UI_LEFT, 1);
	ui_text_set(&t[0], label, UI_LAB);
}

static const char *const ml_lab[NL] = { "LEVEL", "AT INPUT", "C/N", "MULTIPATH", "OFFSET", "PILOT", "DEVIATION", "MPX POWER",
	                                    "RDS BLER", "CLOCK" };
static const char *const ml_unit[NL] = { "dBFS", "dBuV ~", "dB", "%", "Hz", "%", "kHz pk", "dBr 60s", "%", "RDS CT" };
static const char *const mr_lab[NR] = { "STATE", "VOLUME", "QUEUE", "UNDERRUN", "BURST MAX", "CHECK" };
static const char *const mr_unit[NR] = { "", "%", "ms", "", "us", "" };

static void meas_build(void)
{
	field(&hrx, 0, 2, 30, UI_F_M, UI_LEFT, 1);
	for (int i = 0; i < NL; i++) {
		row(ml[i], 0, 3 + i, ml_lab[i], 10, 11, 9);
		ui_text_set(&ml[i][2], ml_unit[i], UI_LAB);
	}
	field(&hout, 32, 2, 31, UI_F_M, UI_LEFT, 1);
	ui_text_set(&hout, "AUDIO OUTPUT  (CH1)", UI_LAB);
	for (int i = 0; i < NR; i++) {
		row(mr[i], 32, 3 + i, mr_lab[i], 9, 12, 9);
		ui_text_set(&mr[i][2], mr_unit[i], UI_LAB);
	}
	field(&maf, 32, 9, 31, UI_F_M, UI_LEFT, 1);     /* AF (RDS 0A, method A): count and the first frequencies */
	field(&hdev, 32, 10, 31, UI_F_M, UI_LEFT, 1);
	ui_text_set(&hdev, "DEVICE", UI_LAB);
	row(md[0], 32, 11, "RING MAX", 9, 12, 9);
	ui_text_set(&md[0][2], "%", UI_LAB);
	row(md[1], 32, 12, "DRAW MAX", 9, 12, 9);
	ui_text_set(&md[1][2], "us", UI_LAB);
}

static void vset(struct ui_text *t, const char *s, int ok)
{
	ui_text_set(t, ok ? s : "--", ok ? UI_VAL : UI_LAB);
}

static void meas_set(void)
{
	const struct rf_status *s = rf_st();
	const struct rf_aud_status *a = rf_aud_st();
	struct fmg_status f;
	char b[48], d[16];
	int on = s->state == RS_PLAY;
	u32 hhmm;

	fmg_status(&f);
	if (s->f_hz) {
		int k = rf_station_idx(s->f_hz);
		ksnprintf(b, sizeof b, "RECEPTION  %u.%02u MHz %s", s->f_hz / 1000000u, s->f_hz / 10000u % 100u,
		          k >= 0 && s->st[k].ps_ok ? s->st[k].ps : "");
	} else
		ksnprintf(b, sizeof b, "RECEPTION  --");
	ui_text_set(&hrx, b, UI_LAB);
	fx10(d, sizeof d, f.rf_db10);
	vset(&ml[0][1], d, on && f.rf_db10 > -1000);
	vset(&ml[1][1], "", 0);                       /* estimate by V/div — no RADIO scale calibration ❓ */
	fx10(d, sizeof d, f.cn_db10);
	vset(&ml[2][1], d, on);
	fx10(d, sizeof d, f.multipath_pct10);
	vset(&ml[3][1], d, on);
	ksnprintf(d, sizeof d, "%s%d", f.f_off_hz >= 0 ? "+" : "", f.f_off_hz);
	vset(&ml[4][1], d, on);
	fx10(d, sizeof d, f.pilot_pct10);
	vset(&ml[5][1], d, on);
	fx10(d, sizeof d, f.dev_khz10);
	vset(&ml[6][1], d, on);
	fx10(d, sizeof d, f.mpx_dbr100 / 10);
	vset(&ml[7][1], d, on);
	fx10(d, sizeof d, f.bler_pct10);
	vset(&ml[8][1], d, on && f.rds_sync);
	if (rf_clock_get(time_ms(), &hhmm)) {
		ksnprintf(d, sizeof d, "%02u:%02u", hhmm / 100, hhmm % 100);
		vset(&ml[9][1], d, 1);
	} else
		vset(&ml[9][1], "", 0);
	{
		static const char *const sw[] = { "OFF", "STARTING", "ON", "RAMP DOWN", "OFFING" };
		ui_text_set(&mr[0][1], sw[a->state], a->state == AS_ON ? UI_VAL : UI_AMB);
	}
	ksnprintf(d, sizeof d, "%u", a->vol_pct);
	vset(&mr[1][1], d, 1);
	ksnprintf(d, sizeof d, "%u", (u32)a->fill / 48u);
	vset(&mr[2][1], d, a->state != AS_OFF);
	ksnprintf(d, sizeof d, "%u", a->under);
	vset(&mr[3][1], d, 1);
	ksnprintf(d, sizeof d, "%u", a->burst_max_us);
	vset(&mr[4][1], d, a->bursts != 0);
	vset(&mr[5][1], "", 0);                       /* the CH1 monitor (CH1MON) is not built into the F601 design — R1 §6 */
	{
		u32 af[6], n = on ? (u32)fmg_af(af, 6) : 0, k = 0;
		char t[64];
		int o = ksnprintf(t, sizeof t, "%u:", n);
		for (; k < n && k < 6 && o < 26; k++)
			o += ksnprintf(t + o, sizeof t - (u32)o, " %u.%u", af[k] / 1000u, af[k] / 100u % 10u);
		if (n > k && o < 30)
			ksnprintf(t + o, sizeof t - (u32)o, "%s", " +");
		ui_text_set2(&maf, "AF ", UI_LAB, n ? t : "--", n ? UI_VAL : UI_LAB);
	}
	ksnprintf(d, sizeof d, "%u", s->ring_max_pct);
	vset(&md[0][1], d, 1);
	ksnprintf(d, sizeof d, "%u", sch.max_us);
	vset(&md[1][1], d, 1);
}

/* ---------------------------------------------------------------- DIAG */
static struct ui_text dspan, drbw, davg, dfs, din, dbs[6], dfsc[5], dts[2];
static struct ui_spectrum spec;
static struct ui_waterfall wf;
static u16 sp_val[928], sp_sh[2 * 928], wf_ring[928 * 96];
static int span_band, hold, mark_x = -1;
static u32 raw_seq_shown;
static const u16 vdiv_mv[12] = { 20000, 10000, 5000, 2000, 1000, 500, 200, 100, 50, 20, 10, 5 };

static void diag_build(void)
{
	field(&dspan, 0, 2, 19, UI_F_M, UI_LEFT, 1);
	field(&drbw, 20, 2, 12, UI_F_M, UI_LEFT, 1);
	field(&davg, 33, 2, 6, UI_F_M, UI_LEFT, 1);
	field(&dfs, 40, 2, 12, UI_F_M, UI_LEFT, 1);
	field(&din, 52, 2, 11, UI_F_M, UI_LEFT, 1);
	for (int k = 0; k < 6; k++) {
		char b[8];
		ui_text_init(&dbs[k], UI_X(0), UI_Y(3) + 32 * k + 4, 4 * UI_CW, UI_F_S, UI_LEFT, 0, UI_BG);
		ui_sched_add(&sch, &dbs[k].base);
		ksnprintf(b, sizeof b, "%4d", -20 * k);
		ui_text_set(&dbs[k], b, UI_LAB);
	}
	ui_spectrum_init(&spec, UI_X(4), UI_Y(3), 58 * UI_CW, 6 * UI_CH, UI_SPEC_LINE, 928, sp_val, 0, sp_sh);
	spec.grid_dy = 32;
	spec.grid_nv = 6;
	ui_sched_add(&sch, &spec.base);
	for (int k = 0; k < 5; k++) {
		ui_text_init(&dfsc[k], UI_X(4) + k * 928 / 4 - (k == 4 ? 48 : k ? 24 : 0), UI_Y(9) + 4, 48, UI_F_S, UI_LEFT, 0, UI_BG);
		ui_sched_add(&sch, &dfsc[k].base);
	}
	for (int k = 0; k < 2; k++) {
		ui_text_init(&dts[k], UI_X(0), UI_Y(10) + 4 + k * 64, 4 * UI_CW, UI_F_S, UI_LEFT, 0, UI_BG);
		ui_sched_add(&sch, &dts[k].base);
	}
	ui_text_set(&dts[0], "  0s", UI_LAB);
	ui_text_set(&dts[1], "-48s", UI_LAB);     /* 96 lines, a snapshot every 0.5 s */
	ui_waterfall_init(&wf, UI_X(4), UI_Y(10), 58 * UI_CW, 3 * UI_CH, wf_ring, -1000, -300);
	ui_sched_add(&sch, &wf.base);
	raw_seq_shown = 0;
}

static void diag_set(void)
{
	const struct rf_status *s = rf_st();
	const struct rf_raw *r = rf_raw_last();
	char b[96];
	/* V1 item 5: axis and header — by the snapshot fs (achieved); while there is none — "--", not zeros */
	u32 fch = r && r->fs_ch ? r->fs_ch : s->fs / 2, k0 = 0, nb = 2048, lo_mhz = 0, hi_mhz;

	if (span_band && fch) {
		k0 = (u32)((u64)87500000u * 4096u / fch);
		nb = (u32)((u64)108000000u * 4096u / fch) + 1 - k0;
		lo_mhz = 875;
		hi_mhz = 1080;
	} else
		hi_mhz = fch / 200000u;              /* 0…fs_ch/2, unit 0.1 MHz */
	if (fch) {
		ksnprintf(b, sizeof b, span_band ? "BAND 87.5-108" : "FULL 0-%u MHz", fch / 2000000u);
		ui_text_set2(&dspan, hold ? "HOLD " : "SPAN ", hold ? UI_BLU : UI_LAB, b, UI_VAL);
		ksnprintf(b, sizeof b, "%u kHz", fch / 4096u * 3u / 2000u);   /* 1.5 bins (Hann) */
		ui_text_set2(&drbw, "RBW ", UI_LAB, b, UI_VAL);
		ksnprintf(b, sizeof b, "%u.%04uM", fch / 1000000u, fch / 100u % 10000u);   /* achieved fs_ch, truncated */
		ui_text_set2(&dfs, "fs ", UI_LAB, b, UI_VAL);
	} else {
		ui_text_set2(&dspan, hold ? "HOLD " : "SPAN ", hold ? UI_BLU : UI_LAB, "--", UI_LAB);
		ui_text_set2(&drbw, "RBW ", UI_LAB, "--", UI_LAB);
		ui_text_set2(&dfs, "fs ", UI_LAB, "--", UI_LAB);
	}
	ksnprintf(b, sizeof b, "%u", rf_diag_avg_get());   /* touch — 1 / 4 / 16 / 64 */
	ui_text_set2(&davg, "AVG ", UI_LAB, b, UI_VAL);
	ksnprintf(b, sizeof b, "%u mV", vdiv_mv[s->vdiv < 12 ? s->vdiv : 11]);   /* chosen automatically */
	/* analysis V4: interference at the CH2 input (mains/charger on the 1 MOhm input) — "HUM" instead of "CH2", in amber */
	ui_text_set2(&din, s->range_busy ? "RNG " : s->ch2_hum ? "HUM " : "CH2 ", s->range_busy || s->ch2_hum ? UI_AMB : UI_LAB, b,
	             s->range_clipped ? UI_RED : UI_VAL);
	for (int k = 0; k < 5; k++) {
		u32 m = lo_mhz + (hi_mhz - lo_mhz) * (u32)k / 4u;
		ksnprintf(b, sizeof b, "%u", (m + 5) / 10);
		ui_text_set(&dfsc[k], b, UI_LAB);
	}
	if (r && r->seq != raw_seq_shown && !hold) {
		static s16 col[928];
		raw_seq_shown = r->seq;
		ui_spectrum_set_db10(&spec, r->db10 + k0, nb, 0, 1200);
		for (int x = 0; x < 928; x++) {   /* waterfall: maximum of the column bins */
			u32 a = k0 + (u32)x * nb / 928u, e = k0 + (u32)(x + 1) * nb / 928u;
			s16 m = -1000;
			if (e <= a)
				e = a + 1;
			for (u32 i = a; i < e && i < 2048; i++)
				if (r->db10[i] > m)
					m = r->db10[i];
			col[x] = m;
		}
		ui_waterfall_push_db10(&wf, col, 928);
	}
	if (mark_x >= 0)
		ui_spectrum_marker(&spec, mark_x, 2, UI_AMB);
	if (r) {
		char n[12];
		fx10(n, sizeof n, r->noise_db10);
		/* fplan2 plan (R1-I) for the tuned station: ADC fs and the predicted margin (RDS 14 dB); lane calibration — the cal/skew_cal word */
		char c[12], mg[16], pl[40];
		fx10(c, sizeof c, s->plan_cni_db10);
		fx10(mg, sizeof mg, s->plan_margin_db10);
		if (s->f_hz && s->plan_known)
			ksnprintf(pl, sizeof pl, "fs %u.%u RDS %s%s %s %s", s->fs_nom / 1000000u, s->fs_nom / 100000u % 10u,
			          s->plan_margin_db10 >= 0 ? "+" : "", mg, s->plan_mode == FP2_CAL ? "cal" : "uncal", s->cal_word ? s->cal_word : "--");
		else
			ksnprintf(pl, sizeof pl, "fs %u.%u RDS ? %s %s", s->fs_nom / 1000000u, s->fs_nom / 100000u % 10u,
			          s->plan_mode == FP2_CAL ? "cal" : "uncal", s->cal_word ? s->cal_word : "--");
		if (mark_x >= 0) {
			u32 bin = k0 + (u32)mark_x * nb / 928u;
			u32 fk = (u32)((u64)bin * fch / 4096u / 10000u);
			char m[12];
			fx10(m, sizeof m, r->db10[bin < 2048 ? bin : 2047]);
			ksnprintf(b, sizeof b, "MARK %u.%02u MHz %s dBFS  %s", fk / 100, fk % 100, m, pl);
		} else if (s->f_hz && s->plan_known)
			ksnprintf(b, sizeof b, "PLAN %s C/NI %s  NOISE %s", pl, c, n);
		else
			ksnprintf(b, sizeof b, "PLAN %s  NOISE %s dBFS", pl, n);
		rf_ui_msg(b, r->peak_pct >= 98 ? UI_RED : s->cal_status == 1 + 3 ? UI_AMB : UI_LAB);   /* 1 + SKC_ST_FAILED */
	}
}

/* ---------------------------------------------------------------- pages */
static void build(int p)
{
	page = p;
	exit_armed = 0;
	ui_sched_remove_all(&sch);
	status_init();
	if (rf_mode_is_dab() && p != P_DIAG)
		dabm_ui_build(&sch, p);          /* R6: the MAIN/LIST/MEAS pages of the DAB+ mode — the module; DIAG — common */
	else switch (p) {
	case P_MAIN: main_build(); break;
	case P_LIST: list_build(); break;
	case P_MEAS: meas_build(); break;
	default: diag_build(); break;
	}
	field(&msg, 0, 14, 63, UI_F_M, UI_LEFT, 1);
	bottom_init();
	rf_diag(p == P_DIAG);
	rf_ui_tick(time_ms() + 1000u);           /* fill everything at once */
	ui_sched_page(&sch, UI_BG);
}

int rf_ui_page(void) { return page; }

void rf_ui_init(void)
{
	const struct fb_info *fi = fb_info();
	ui_fb_init(&fb, (void *)(unsigned long)fi->addr, fi->stride, (u16)fi->width, (u16)fi->height);
	ui_sched_init(&sch, &fb, 5000, 100, time_us);   /* budget — a placeholder until the fb_bench measurement ❓ */
	build(P_LIST);                            /* start — the list and the scan at once (RF-5) */
}

static u32 t_tick;
static int dab_msg_now(u32 now)
{
	char b[96];
	u16 col = UI_LAB;
	(void)now;
	if (!dabm_ui_msg(page, b, sizeof b, &col))
		return 0;
	rf_ui_msg(b, col);
	return 1;
}

void rf_ui_tick(u32 now)
{
	const struct rf_status *s = rf_st();
	const struct rf_aud_status *a = rf_aud_st();

	if (now - t_tick < 200)
		return;
	t_tick = now;
	if (exit_armed && now - exit_t > 3000)
		exit_armed = 0;
	status_set();
	if (rf_mode_is_dab() && page != P_DIAG)
		dabm_ui_set(page, now);
	else switch (page) {
	case P_MAIN: main_set(); break;
	case P_LIST: list_set(); break;
	case P_MEAS: meas_set(); break;
	default: diag_set(); break;
	}
	bottom_set();
	if (prev_state == RS_SCAN && s->state != RS_SCAN)
		scan_hhmm_ok = (u32)rf_clock_get(now, &scan_hhmm);
	prev_state = s->state;
	/* message line: the most important (RED > AMB > LAB) */
	if (s->state == RS_NODESIGN || s->state == RS_ERROR)
		rf_ui_msg(s->why, UI_RED);
	else if (now < 20000u)                    /* review F601 item 3: while the design loads (2.8–3.8 s) the output is ≈ +3.5 V */
		rf_ui_msg("Output CH1 ~+3.5 V while starting: connect phones only now", UI_AMB);
	else if (batt_guard_state() == RB_STOPPED)
		rf_ui_msg("BATTERY 10 %: receiver and audio stopped - charge the device", UI_RED);
	else if (s->state == RS_STOPPED && exit_refused)
		rf_ui_msg("Stopped, audio off. To return to the scope: power off and on", UI_RED);
	else if (s->state == RS_STOPPED)
		rf_ui_msg(s->why ? s->why : "stopped", UI_AMB);
	else if (s->ch2_hum && !s->range_busy && page != P_DIAG && (now / 4000u & 1u) && !(a->state == AS_ON && now - t_unmute_warn < 20000u)) {
		/* analysis V4: interference at the input — half of the time (4 s every 4 s) instead of the usual line; does not hide errors and the volume warning */
		char b[96];                          /* screen line — up to 62 characters */
		ksnprintf(b, sizeof b, "INPUT INTERFERENCE (hum) %s%u mV p-p: add 50 ohm load", s->ch2_hum == 2 ? "over " : "",
		          (u32)s->ch2_swing_x16 / 16u * vdiv_mv[s->vdiv < 12 ? s->vdiv : 11] / 28u);
		rf_ui_msg(b, UI_AMB);
	}
	else if (rf_mode_is_dab() && page == P_DIAG)
		rf_ui_msg("DAB pauses 0.5 s for each spectrum (3 s); resumes on exit", UI_AMB);
	else if (rf_mode_is_dab() && dab_msg_now(now))
		;                                     /* R6: DAB mode line (scan progress, error, clock on MEAS) */
	else if (rf_mode_is_dab() && a->state == AS_ON && now - t_unmute_warn < 20000u) {
		char b[80];
		ksnprintf(b, sizeof b, "Volume %u %%. Generator output: check what is connected.", a->vol_pct);
		rf_ui_msg(b, UI_AMB);
	} else if (rf_mode_is_dab()) {
		if (s->state == RS_PLAY && a->state == AS_OFF && !a->resume)
			rf_ui_msg("Audio output OFF. Press UNMUTE to listen (volume starts low).", UI_LAB);
		else if (now - msg_t > 5000u)
			rf_ui_msg("", UI_LAB);
	} else if (s->state == RS_SCAN) {
		char b[64];
		u32 c = s->scan_ch < RF_NCH ? s->scan_ch : RF_NCH - 1;
		ksnprintf(b, sizeof b, "SCAN %u.%u MHz  %u/%u  fs %u.%u MS/s", RF_CH_HZ(c) / 1000000u, RF_CH_HZ(c) / 100000u % 10u,
		          s->scan_k, s->scan_n, s->fs_nom / 1000000u, s->fs_nom / 100000u % 10u);
		rf_ui_msg(b, UI_AMB);
	} else if (a->state == AS_ON && now - t_unmute_warn < 20000u)
		{
			char b[80];
			ksnprintf(b, sizeof b, "Volume %u %%. Generator output: check what is connected.", a->vol_pct);
			rf_ui_msg(b, UI_AMB);
		}
	else if (rf_aud_why() && a->state == AS_OFF && now - msg_t < 5000u)
		;                                     /* the reason for the audio refusal stays for 5 s */
	else if (page == P_MEAS) {
		char b[96];
		ksnprintf(b, sizeof b, "fs %u Hz  bus pause max %u us  lost %u  dup %u  bad %u", s->fs, rf_pause_max_us(), s->lost_blocks, s->dup_frames, s->bad_frames);
		rf_ui_msg(b, UI_LAB);
	} else if (page != P_DIAG && s->state == RS_PLAY && a->state == AS_OFF && !a->resume)
		rf_ui_msg("Audio output OFF. Press UNMUTE to listen (volume starts low).", UI_LAB);
	else if (page != P_DIAG && now - msg_t > 5000u)
		rf_ui_msg("", UI_LAB);
	ui_text_set(&msg, msg_txt, msg_col);
}

void rf_ui_draw(void) { ui_sched_step(&sch); }

/* ---------------------------------------------------------------- touch */
static void do_exit(void)
{
	u8 id[FPGA_ID_LEN];

	radio_stop_all();                         /* audio: ramp-down and off; stream stop (safety rule 23) */
	rf_stop("Stopped, audio off");
	fpga_bus_gpio();
	if (fpga_bus_ok() && fpga_id_read(id) == FID_STOCK) {
		ui_fill(&fb, 0, 0, UI_W, UI_H, UI_BG);
		sys_reset();                          /* the stock design in the FPGA: watchdog → loader */
	}
	exit_armed = 0;
	exit_refused = 1;                         /* the message stays (rf_ui_tick) while the receiver is stopped */
}

/* remote = 1 — press and release came from the PC (LINK_EV_REMOTE); 0 — both from the device panel (separate touch state machines) */
static void action(int b, int remote)
{
	const struct rf_status *s = rf_st();

	if (b == 0 || b == 8 || (page == P_MAIN && b == 1))
		exit_refused = 0;
	if (b >= 2 && b <= 5) {
		if (b - 2 != page)
			build(b - 2);
		return;
	}
	if (b == 6 || b == 7) {
		rf_aud_vol(b == 7 ? 1 : -1);
		return;
	}
	if (b == 8) {
		if (rf_aud_is_off()) {
			if (remote) {                    /* RF-9, Ch-R6, review R4 N-1: audio is turned on only by a finger on the device */
				rf_ui_msg("Remote asks for sound: press UNMUTE on the device", UI_AMB);
				return;
			}
			if (rf_aud_unmute())             /* RF-9: the only place audio is turned on — press and release on the panel */
				rf_ui_msg(rf_aud_why(), UI_AMB);
			else
				t_unmute_warn = time_ms();
		} else
			rf_aud_mute();
		return;
	}
	if (rf_mode_is_dab() && page != P_DIAG && dabm_ui_button(page, b))
		return;                          /* R6: buttons 1–2 of the DAB mode (MEAS — no: RESET/EXIT, as FM) */
	switch (page) {
	case P_MAIN:
		if (rf_mode_is_dab())
			break;
		if (s->f_hz) {
			u32 f = b == 0 ? s->f_hz - (u32)step_khz * 1000u : s->f_hz + (u32)step_khz * 1000u;
			if (f >= 87500000u && f <= 108000000u)
				rf_tune(f);
		}
		break;
	case P_LIST:
		if (rf_mode_is_dab())
			break;
		if (b == 0) {
			if (s->state == RS_SCAN)
				rf_stop("scan stopped");
			else
				rf_scan();
		} else
			ui_list_page(&list, 1);
		break;
	case P_MEAS:
		if (b == 0)
			rf_pause_reset();
		else if (!exit_armed) {
			exit_armed = 1;
			exit_t = time_ms();
		} else
			do_exit();
		break;
	default:
		if (b == 0) {
			span_band ^= 1;
			raw_seq_shown = 0;
			mark_x = -1;
			ui_spectrum_marker(&spec, -1, 0, 0);
		} else
			hold ^= 1;
		break;
	}
}

/* A touch state machine — ITS OWN for each source (review R4 N-1): [0] device panel, [1] touches from the PC (link/). A press of one
 * source is completed only by a release of the same source: a finger release does not complete a PC press and vice versa. */
static struct tstate { int down, press, x0, y0, xl, yl; u32 t0; } T[2] = { { 0, -1, 0, 0, 0, 0, 0 }, { 0, -1, 0, 0, 0, 0, 0 } };

static int btn_hit(int x, int y)
{
	for (int i = 0; i < 9; i++)
		if (ui_button_hit(&btn[i], x, y))
			return i;
	return -1;
}

static void tap(int x, int y, int press, int remote)
{
	int b = btn_hit(x, y);

	if (b >= 0) {
		if (b != press)
			return;                          /* a button — only if the press was not lifted (the same source, the same target) */
		action(b, remote);
		rf_ui_tick(time_ms() + 1000u);
		return;
	}
	if (y >= st[0].y && y < st[0].y + 32 && x >= st[0].x && x < st[0].x + 4 * UI_CW) {
		/* R6: touching the app field ("FM" / "DAB+") — mode change; audio is turned off (RF-9), turned on only by UNMUTE */
		int r = rf_mode_dab(!rf_mode_is_dab());
		if (r)
			rf_ui_msg(r == -3 ? "Battery low: mode change refused" : "Mode change possible after setup/scan", UI_AMB);
		else
			build(P_LIST);
		return;
	}
	if (rf_mode_is_dab()) {
		if (page != P_DIAG) {
			if (dabm_ui_touch(page, x, y))
				build(P_MAIN);
			rf_ui_tick(time_ms() + 1000u);
			return;
		}
	} else if (page == P_LIST) {
		int i = ui_list_hit(&list, x, y);
		if (i >= 0 && (u32)i < rf_st()->nst) {
			rf_tune(rf_st()->st[i].f_khz * 1000u);   /* audio stays off (RF-9) */
			build(P_MAIN);
		}
	} else if (page == P_MAIN) {
		if (y >= band.y && y < band.y + band.h && x >= band.x && x < band.x + band.w) {
			u32 c = (u32)(x - band.x) * RF_NCH / band.w;
			rf_tune(RF_CH_HZ(c < RF_NCH ? c : RF_NCH - 1));
		} else if (y >= freq.y && y < freq.y + 64 && x < UI_X(16))
			step_khz = step_khz == 100 ? 50 : 100;
	}
	if (page == P_DIAG) {
		if (y >= davg.y && y < davg.y + 32 && x >= davg.x && x < davg.x + 6 * UI_CW) {
			u32 n = rf_diag_avg_get();
			rf_diag_avg(n >= 64 ? 1 : n >= 16 ? 64 : n >= 4 ? 16 : 4);
		} else if (y >= spec.y && y < spec.y + spec.h && x >= spec.x && x < spec.x + spec.w)
			mark_x = x - spec.x;
	}
	rf_ui_tick(time_ms() + 1000u);
}

void rf_ui_touch(const struct touch_pt *t, int remote)
{
	struct tstate *q;
	int x = t->x, y = t->y;

#ifdef RF_HOST_MUT_N1
	remote = 0;                                  /* PC check only: the mutant "before fix N-1" (one state machine, the origin is lost) */
#endif
	q = &T[remote ? 1 : 0];

	if (t->down && !q->down) {
		q->down = 1;
		q->x0 = q->xl = x;
		q->y0 = q->yl = y;
		q->t0 = time_ms();
		q->press = btn_hit(x, y);
		if (q->press >= 0)
			ui_button_press(&btn[q->press], 1);
	} else if (t->down && q->down) {
		int dx = x - q->x0, dy = y - q->y0;
		q->xl = x;
		q->yl = y;
		if (q->press >= 0 && (dx * dx + dy * dy > 225 || btn_hit(x, y) != q->press)) {
			ui_button_press(&btn[q->press], 0);
			q->press = -1;
		}
	} else if (!t->down && q->down) {
		int dx = q->xl - q->x0, dy = q->yl - q->y0, pr = q->press;   /* on release the panel gives the last point or 0 */
		q->down = 0;
		q->press = -1;
		if (pr >= 0)
			ui_button_press(&btn[pr], 0);
		if (dx * dx + dy * dy <= 225)
			tap(q->x0, q->y0, pr, remote);
	}
}

/* Link to the PC (RF-12, link/README §8): guard of place 9 (UNMUTE/MUTE, 112×64) — while audio is off, a touch from the PC on it is not
 * executed (LINK_TOUCH_GUARD = 0: such touches do not reach the app; RF-9 — audio is turned on only by a person). */
void rf_ui_link_guard(void)
{
	if (rf_aud_is_off())
		link_guard(0, btn[8].x, btn[8].y, btn[8].w, btn[8].h);
	else
		link_guard(0, 0, 0, 0, 0);               /* audio on: the button = MUTE, allowed from the PC */
}

void rf_ui_exit_remote(void) { do_exit(); }
