/* R4-b. PC check of the screen layer (PC only: gcc, stdio — allowed here, not in ui.c).
 * Draws the FM MAIN, DAB MAIN and FM LIST screens with the mockup contents (common/ui/mock_ui.py) into a 1022×600 RGB565 buffer with
 * a 2044-byte row (as on the device) and writes *.rgb565 frames; comparison with the mockup PNGs — host_cmp.py.
 * Checks: redrawing an unchanged screen writes 0 pixels; drawing in portions (pixel budget, time budget
 * on a fake clock) gives the same frame; changing one frequency character writes one L cell (2048 pixels).
 * Run: run_host.sh (the FM band data and the SlideShow picture are prepared by host_data.py). */
#include <stdio.h>
#include <string.h>
#include "ui.h"

static u16 fbmem[UI_H * UI_STRIDE / 2];
static u16 ref[UI_H * UI_STRIDE / 2];
static struct ui_fb fb;
static struct ui_sched sch;
static const char *dir;
static int fails;

/* fake clock: each call is +7 µs (as if each cell takes ~7 µs to draw) */
static u32 fake_t;
static u32 fake_now(void) { return fake_t += 7; }

#define CHECK(cond, ...) do { if (!(cond)) { fails++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } \
                              else { printf("ok:   "); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ---------- common screen parts ---------- */
static struct ui_text st[7], msg;
static struct ui_button btn[9];

static void field(struct ui_text *t, int c, int r, int ncol, int font, int align, int nrow)
{
	int fh = ui_font_h(font);
	ui_text_init(t, UI_X(c), UI_Y(r) + (nrow * UI_CH - fh) / 2, ncol * UI_CW, font, align, 0, UI_BG);
	ui_sched_add(&sch, &t->base);
}

static void status_init(void)
{
	static const u8 pos[7][2] = { { 0, 4 }, { 5, 10 }, { 16, 5 }, { 23, 12 }, { 36, 8 }, { 45, 8 }, { 55, 8 } };
	for (int i = 0; i < 7; i++)
		field(&st[i], pos[i][0], 0, pos[i][1], UI_F_M, UI_LEFT, 1);
}

/* RF-9: at app start the audio output is OFF (OUT OFF, UNMUTE button); the mockups show OUT ON —
 * for comparison with them out_on = 1, for the start-up frame fm_start — 0. */
static int out_on = 0;

static void status_set(const char *app)
{
	ui_text_set(&st[0], app, UI_VAL);
	ui_text_set(&st[1], "PLAYING", UI_VAL);
	ui_text_set(&st[2], "14:32", UI_VAL);
	if (out_on) ui_text_set2(&st[3], "OUT ", UI_LAB, "ON 12 %", UI_VAL);
	else ui_text_set2(&st[3], "OUT ", UI_LAB, "OFF", UI_AMB);
	ui_text_set2(&st[4], "CPU ", UI_LAB, "41 %", UI_VAL);
	ui_text_set2(&st[5], "CH2 ", UI_LAB, "480M", UI_VAL);
	ui_text_set2(&st[6], "BAT ", UI_LAB, "80 %", UI_VAL);
}

static const char *pages[4] = { "MAIN", "LIST", "MEAS", "DIAG" };
static void bottom_init(const char *b1, const char *b2, const char *page)
{
	const char *lab[9] = { b1, b2, pages[0], pages[1], pages[2], pages[3], "VOL -", "VOL +", out_on ? "MUTE" : "UNMUTE" };
	for (int i = 0; i < 9; i++) {
		ui_button_init(&btn[i], UI_X(7 * i), UI_Y(16), 7 * UI_CW, 2 * UI_CH, lab[i],
		               strcmp(lab[i], page) ? UI_BTN_NORMAL : UI_BTN_CURRENT);
		ui_sched_add(&sch, &btn[i].base);
	}
}

static void bottom_set(void)          /* "the same contents again" — to check a zero redraw */
{
	for (int i = 0; i < 9; i++)
		ui_button_set(&btn[i], btn[i].label, btn[i].state);
}

/* ---------- FM MAIN ---------- */
static struct ui_text freq, fstep, funit, ps, fl[4], pi, pty, rtp[2], mlab, mval, mcn, mbler, madc, scale[11];
static struct ui_textblock rt;
static struct ui_spectrum band;
static struct ui_bar level;
static u16 band_val[206], band_col[206], band_sh[412];

static int load_band(void)
{
	char p[512];
	snprintf(p, sizeof p, "%s/band.txt", dir);
	FILE *f = fopen(p, "r");
	if (!f) return 0;
	for (int i = 0; i < 206; i++) {
		int h, found;
		if (fscanf(f, "%d %d", &h, &found) != 2) { fclose(f); return 0; }
		band_val[i] = (u16)h; band_col[i] = found ? UI_VAL : UI_BAR;
	}
	fclose(f);
	return 1;
}

static void fm_set(const char *fq)
{
	status_set("FM");
	ui_text_set(&freq, fq, UI_VAL);
	ui_text_set(&fstep, "100k", UI_LAB);
	ui_text_set(&funit, "MHz", UI_LAB);
	ui_text_set(&ps, "DASDING ", UI_VAL);
	ui_text_set(&fl[0], "STEREO", UI_VAL);
	ui_text_set(&fl[1], "RDS OK", UI_VAL);
	ui_text_set(&fl[2], "TP", UI_VAL);
	ui_text_set(&fl[3], "TA --", UI_LAB);
	ui_text_set2(&pi, "PI ", UI_LAB, "D3C3", UI_VAL);
	ui_text_set2(&pty, "PTY ", UI_LAB, "Pop Music", UI_VAL);
	ui_textblock_set(&rt, "DASDING: Nina Chuba \xe2\x80\x93 Wildberry Lillet. Gr\xc3\xbc\xc3\x9f" "e an alle H\xc3\xb6rer!",
	                 UI_VAL, 0);
	ui_text_set2(&rtp[0], "ARTIST ", UI_LAB, "Nina Chuba", UI_VAL);
	ui_text_set2(&rtp[1], "TITLE ", UI_LAB, "Wildberry Lillet", UI_VAL);
	ui_spectrum_changed(&band);
	ui_spectrum_marker(&band, ui_spectrum_bar_x(&band, 7) - band.x, 2, UI_AMB);   /* cursor: 88.2 MHz = channel 7 */
	for (int k = 0; k < 11; k++) {
		char s[8];
		snprintf(s, sizeof s, "%d", 88 + 2 * k);
		ui_text_set(&scale[k], s, UI_LAB);
	}
	ui_text_set(&mlab, "LEVEL", UI_LAB);
	ui_bar_set(&level, -38, UI_VAL);
	ui_text_set(&mval, "-38 dBFS", UI_VAL);
	ui_text_set2(&mcn, "C/N ", UI_LAB, "32 dB", UI_VAL);
	ui_text_set2(&mbler, "BLER ", UI_LAB, "0.8 %", UI_VAL);
	ui_text_set2(&madc, "ADC ", UI_LAB, "ok", UI_VAL);
	ui_text_set(&msg, "Start volume 12 %. Generator output: check what is connected.", UI_AMB);
	bottom_set();
}

static void fm_build(void)
{
	ui_sched_remove_all(&sch);
	status_init();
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
	field(&rtp[0], 0, 7, 31, UI_F_M, UI_LEFT, 1);
	field(&rtp[1], 32, 7, 31, UI_F_M, UI_LEFT, 1);
	ui_spectrum_init(&band, UI_X(0), UI_Y(9), 63 * UI_CW, 2 * UI_CH, UI_SPEC_BARS, 206, band_val, band_col, band_sh);
	load_band();                                   /* after init: init clears val */
	ui_sched_add(&sch, &band.base);
	for (int k = 0; k < 11; k++) {                 /* scale labels — as in mock_ui.fm_main() */
		int mhz = 88 + 2 * k, ch = mhz * 10 - 875, len = mhz >= 100 ? 3 : 2;
		int px = band.x + 2 + (2 * ch * 1002 + 205) / 410 + 1;
		int x = px - len * 6, xr = band.x + band.w - 12 * len;
		ui_text_init(&scale[k], x < xr ? x : xr, UI_Y(11) + 4, 12 * len, UI_F_S, UI_LEFT, 0, UI_BG);
		ui_sched_add(&sch, &scale[k].base);
	}
	field(&mlab, 0, 12, 6, UI_F_M, UI_LEFT, 1);
	ui_bar_init(&level, UI_X(6), UI_Y(12) + 8, 12 * UI_CW, 16, -90, -10);
	ui_sched_add(&sch, &level.base);
	field(&mval, 19, 12, 9, UI_F_M, UI_LEFT, 1);
	field(&mcn, 29, 12, 10, UI_F_M, UI_LEFT, 1);
	field(&mbler, 40, 12, 10, UI_F_M, UI_LEFT, 1);
	field(&madc, 51, 12, 12, UI_F_M, UI_LEFT, 1);
	field(&msg, 0, 14, 63, UI_F_M, UI_LEFT, 1);
	bottom_init("-100k", "+100k", "MAIN");
}

/* ---------- DAB MAIN ---------- */
static struct ui_text service, ens, chan, codec, rate, prot, dpty, qsnr, qaac, qlev, dlp[2];
static struct ui_textblock dls;
static struct ui_image sls;
static u16 sls_px[320 * 240];

static int load_sls(void)
{
	char p[512];
	snprintf(p, sizeof p, "%s/sls.rgb565", dir);
	FILE *f = fopen(p, "rb");
	if (!f) return 0;
	size_t n = fread(sls_px, 2, 320 * 240, f);
	fclose(f);
	return n == 320 * 240;
}

static void dab_set(void)
{
	status_set("DAB+");
	ui_text_set(&service, "hr3", UI_VAL);
	ui_text_set(&ens, "hr Radio", UI_VAL);
	ui_text_set2(&chan, "7B ", UI_VAL, "190.640 MHz", UI_LAB);
	ui_text_set(&codec, "DAB+", UI_VAL);
	ui_text_set(&rate, "96 kbit/s", UI_VAL);
	ui_text_set(&prot, "EEP 3-A", UI_VAL);
	ui_text_set2(&dpty, "PTY ", UI_LAB, "Pop Music", UI_VAL);
	ui_text_set2(&qsnr, "SNR ", UI_LAB, "18.6 dB", UI_VAL);
	ui_text_set2(&qaac, "AAC OK ", UI_LAB, "100 %", UI_VAL);
	ui_text_set2(&qlev, "LEVEL ", UI_LAB, "-31 dBFS", UI_VAL);
	ui_text_set2(&dlp[0], "ARTIST ", UI_LAB, "Nina Chuba", UI_VAL);
	ui_text_set2(&dlp[1], "TITLE  ", UI_LAB, "Wildberry Lillet", UI_VAL);
	ui_textblock_set(&dls, "hr3 Verkehr: A661 Bad Homburger Kreuz \xe2\x80\x93 Oberursel, 2 km Stau. Danach: Nina Chuba mit "
	                       "\xe2\x80\x9eWildberry Lillet\xe2\x80\x9c. Gr\xc3\xbc\xc3\x9f" "e nach Gie\xc3\x9f" "en!", UI_VAL, 0);
	ui_text_set(&msg, "Start volume 12 %. Generator output: check what is connected.", UI_AMB);
	bottom_set();
}

static void dab_build(void)
{
	ui_sched_remove_all(&sch);
	status_init();
	field(&service, 0, 2, 32, UI_F_L, UI_LEFT, 2);
	field(&ens, 0, 4, 16, UI_F_M, UI_LEFT, 1);
	field(&chan, 17, 4, 15, UI_F_M, UI_LEFT, 1);
	field(&codec, 0, 5, 4, UI_F_M, UI_LEFT, 1);
	field(&rate, 5, 5, 9, UI_F_M, UI_LEFT, 1);
	field(&prot, 15, 5, 7, UI_F_M, UI_LEFT, 1);
	field(&dpty, 23, 5, 18, UI_F_M, UI_LEFT, 1);
	field(&qsnr, 0, 6, 11, UI_F_M, UI_LEFT, 1);
	field(&qaac, 12, 6, 12, UI_F_M, UI_LEFT, 1);
	field(&qlev, 25, 6, 15, UI_F_M, UI_LEFT, 1);
	field(&dlp[0], 0, 7, 41, UI_F_M, UI_LEFT, 1);
	field(&dlp[1], 0, 8, 41, UI_F_M, UI_LEFT, 1);
	ui_image_init(&sls, UI_X(42), UI_Y(2), 21 * UI_CW, 8 * UI_CH);
	ui_sched_add(&sch, &sls.base);
	ui_textblock_init(&dls, UI_X(0), UI_Y(10), 63 * UI_CW, 3, UI_TB_ELLIPSIS, UI_BG);
	ui_sched_add(&sch, &dls.base);
	field(&msg, 0, 14, 63, UI_F_M, UI_LEFT, 1);
	bottom_init("< SERV", "SERV >", "MAIN");
	if (load_sls())
		ui_image_set(&sls, sls_px, 320, 240);
}

/* ---------- FM LIST ---------- */
struct st { int f100; const char *ps, *pi, *pty; int lv, stereo, rds; };
static const struct st fm_st[15] = {
	{ 8790, "BOB", "D4B1", "Rock M", -52, 1, 1 }, { 8820, "DASDING", "D3C3", "Pop M", -38, 1, 1 },
	{ 8930, "hr3", "D383", "Pop M", -35, 1, 1 }, { 9040, "YOU FM", "D385", "Pop M", -41, 1, 1 },
	{ 9120, "SWR1 RP", "D3B1", "Pop M", -57, 1, 1 }, { 9200, "hr-iNFO", "D386", "News", -44, 0, 1 },
	{ 9350, "FFH", "D311", "Pop M", -39, 1, 1 }, { 9440, "hr1", "D381", "Inform", -33, 1, 1 },
	{ 9510, "harmony", "D4C2", "Easy M", -60, 1, 0 }, { 9670, "hr2", "D382", "Classic", -36, 1, 1 },
	{ 9760, "planet", "D312", "Pop M", -47, 1, 1 }, { 9860, "SWR3", "D3B3", "Pop M", -49, 1, 1 },
	{ 9940, "Antenne", "D4A1", "Pop M", -63, 0, 0 }, { 10040, "RadioFFM", "D4F1", "Varied", -55, 1, 1 },
	{ 10140, "hr4", "D384", "Varied", -42, 1, 1 },
};
static struct ui_list list;
static struct ui_text foot;

static void list_fill(void *ctx, int idx, int sel, struct ui_list_item *it)
{
	(void)ctx;
	const struct st *s = &fm_st[idx];
	char a[16], b[16], c[8], d[40];
	u16 fc = sel ? UI_AMB : UI_VAL;
	snprintf(a, sizeof a, "%3d.%02d ", s->f100 / 100, s->f100 % 100);
	snprintf(b, sizeof b, "%-8s ", s->ps);
	snprintf(c, sizeof c, "%4d", s->lv);
	ui_text_begin(&it->t1);
	ui_text_add(&it->t1, a, fc); ui_text_add(&it->t1, b, fc); ui_text_add(&it->t1, c, UI_VAL);
	ui_text_end(&it->t1);
	snprintf(d, sizeof d, "%-2s %-3s %s  %s", s->stereo ? "ST" : "MO", s->rds ? "RDS" : "---", s->rds ? s->pi : "----",
	         s->pty);
	ui_text_set(&it->t2, d, UI_LAB);
	ui_bar_set(&it->bar, (s16)s->lv, UI_VAL);
}

static void list_set(void)
{
	status_set("FM");
	ui_list_set_count(&list, 15);
	ui_list_select(&list, 1);
	ui_text_begin(&foot);
	ui_text_add(&foot, "PAGE ", UI_LAB); ui_text_add(&foot, "1/2", UI_VAL);
	ui_text_add(&foot, "  23 stations, scan 14:30", UI_LAB);
	ui_text_end(&foot);
	ui_text_set(&msg, "", UI_LAB);
	bottom_set();
}

static void list_build(void)
{
	ui_sched_remove_all(&sch);
	status_init();
	ui_list_init(&list, UI_X(0), UI_Y(2), 20 * UI_CW, 21 * UI_CW, 5, 3, 4 * UI_CW, list_fill, 0);
	for (int i = 0; i < 15; i++) list.item[i].bar.lo = -90, list.item[i].bar.hi = -10;
	ui_sched_add(&sch, &list.base);
	field(&foot, 0, 12, 63, UI_F_M, UI_LEFT, 1);
	field(&msg, 0, 14, 63, UI_F_M, UI_LEFT, 1);
	bottom_init("SCAN", "PAGE", "LIST");
}

static void fm_set0(void) { fm_set(" 88.20"); }

/* ---------- run ---------- */
static int run(u32 *steps)
{
	int n = 0;
	while (!ui_sched_step(&sch)) {
		if (++n > 1000000) return -1;
	}
	if (steps) *steps = (u32)n + 1;
	return 0;
}

static void save(const char *name)
{
	char p[512];
	snprintf(p, sizeof p, "%s/%s.rgb565", dir, name);
	FILE *f = fopen(p, "wb");
	for (int y = 0; y < UI_H; y++)                 /* only the visible 1022 pixels of a row */
		fwrite((u8 *)fbmem + y * UI_STRIDE, 2, UI_W, f);
	fclose(f);
}

static int same_as_ref(void) { return !memcmp(fbmem, ref, sizeof fbmem); }
static u16 ref_fm[UI_H * UI_STRIDE / 2];
static int same_as_ref_fm(void) { return !memcmp(fbmem, ref_fm, sizeof fbmem); }

static void screen_tests(const char *name, void (*build)(void), void (*set)(void))
{
	u32 steps, px;
	printf("--- %s\n", name);
	/* 1) in one portion with no limit */
	memset(fbmem, 0x5a, sizeof fbmem);             /* garbage: the page clear must cover all of it */
	ui_sched_init(&sch, &fb, 0xFFFFFFFFu, 0, 0);
	build(); set();
	ui_sched_page(&sch, UI_BG);
	px = fb.px; run(&steps);
	printf("      full frame: %u pixels (of them clear %u), portions %u\n", fb.px - px, UI_W * UI_H, steps);
	save(name);
	memcpy(ref, fbmem, sizeof ref);
	if (!strcmp(name, "fm_main")) memcpy(ref_fm, fbmem, sizeof ref_fm);
	/* 2) the same contents again: 0 pixels */
	set();
	px = fb.px; run(&steps);
	CHECK(fb.px - px == 0, "%s: redrawing an unchanged screen writes %u pixels", name, fb.px - px);
	/* 3) in portions of 4000 pixels: the same frame */
	memset(fbmem, 0x33, sizeof fbmem);
	ui_sched_init(&sch, &fb, 4000, 0, 0);
	build(); set();
	ui_sched_page(&sch, UI_BG);
	u32 maxp = 0, n = 0;
	while (!ui_sched_step(&sch)) { if (sch.last_px > maxp) maxp = sch.last_px; n++; }
	CHECK(same_as_ref(), "%s: in portions of 4000 pixels (%u portions, largest %u pixels) the frame is the same", name, n + 1, maxp);
	/* 4) time budget 100 µs on the fake clock (+7 µs per clock call) */
	memset(fbmem, 0x77, sizeof fbmem);
	ui_sched_init(&sch, &fb, 0xFFFFFFFFu, 100, fake_now);
	build(); set();
	ui_sched_page(&sch, UI_BG);
	n = 0;
	while (!ui_sched_step(&sch)) n++;
	CHECK(same_as_ref(), "%s: budget 100 µs (%u portions, largest %u µs of fake time) the frame is the same",
	      name, n + 1, sch.max_us);
	set(); px = fb.px; run(0);
	CHECK(fb.px - px == 0, "%s: after drawing in portions a repeat writes %u pixels", name, fb.px - px);
}

/* redraw of the difference: how many pixels one change writes */
static u32 delta(void)
{
	u32 px = fb.px;
	run(0);
	return fb.px - px;
}

static void diff_tests_fm(void)
{
	printf("--- fm_main: difference\n");
	ui_sched_init(&sch, &fb, 0xFFFFFFFFu, 0, 0);
	fm_build(); fm_set0(); ui_sched_page(&sch, UI_BG); run(0);
	fm_set(" 88.30");
	u32 d = delta();
	CHECK(d == 32 * 64, "frequency 88.20 -> 88.30: %u pixels (one L cell = 2048)", d);
	fm_set(" 88.20"); delta();
	ui_bar_set(&level, -37, UI_VAL);
	d = delta();
	CHECK(d == 2 * 16, "level -38 -> -37 dB: %u pixels (bar end 2×16)", d);
	ui_bar_set(&level, -38, UI_VAL); delta();
	ui_button_press(&btn[0], 1);
	d = delta();
	CHECK(d == 2 * (104 + 104 + 56 + 56), "button press: frame %u pixels", d);
	ui_button_press(&btn[0], 0); d = delta();
	ui_spectrum_marker(&band, ui_spectrum_bar_x(&band, 9) - band.x, 2, UI_AMB);
	d = delta();
	printf("      FM band cursor 88.20 -> 88.40: %u pixels\n", d);
	ui_spectrum_marker(&band, ui_spectrum_bar_x(&band, 7) - band.x, 2, UI_AMB);
	delta();
	CHECK(same_as_ref_fm(), "fm_main after changes and revert — again as the mockup frame");
}

static void diff_tests_list(void)
{
	printf("--- fm_list: difference\n");
	ui_sched_init(&sch, &fb, 0xFFFFFFFFu, 0, 0);
	list_build(); list_set(); ui_sched_page(&sch, UI_BG); run(0);
	ui_list_select(&list, 2);
	u32 d = delta();
	printf("      selection 88.20 -> 89.30: %u pixels (two items, only the frequency and PS cells)\n", d);
	CHECK(d == 20 * 512, "selection: %u pixels = 20 non-empty M cells (\" 88.20 DASDING\" 12 + \" 89.30 hr3\" 8) × 512", d);
	CHECK(ui_list_hit(&list, UI_X(21) + 5, UI_Y(4) + 3) == 6, "touch in the 2nd column, 2nd row -> item 6");
	CHECK(ui_list_hit(&list, UI_X(20) + 5, UI_Y(4) + 3) == -1, "touch in the gap between columns -> -1");
}

/* other elements: line spectrum with grid, waterfall, constellation, text wrapping and pages */
static u16 sp_val[928], sp_sh[2 * 928], wf_ring[96 * 928], c_pts[1536], c_spts[1536];
static s16 bins[4096];
static void smoke_graphics(void)
{
	static struct ui_spectrum sp;
	static struct ui_waterfall wf;
	static struct ui_scatter sc;
	static struct ui_textblock tb;
	printf("--- graphics (DIAG/MEAS): smoke\n");
	ui_sched_init(&sch, &fb, 5000, 0, 0);
	ui_sched_remove_all(&sch);
	ui_spectrum_init(&sp, UI_X(4), UI_Y(3), 58 * UI_CW, 6 * UI_CH, UI_SPEC_LINE, 0, sp_val, 0, sp_sh);
	sp.grid_dy = 32; sp.grid_nv = 6;
	ui_waterfall_init(&wf, UI_X(4), UI_Y(10), 58 * UI_CW, 3 * UI_CH, wf_ring, -1100, -400);
	ui_scatter_init(&sc, UI_X(54), UI_Y(13), 128, 128, c_pts, c_spts, 1536);
	ui_textblock_init(&tb, UI_X(0), UI_Y(14), 20 * UI_CW, 1, UI_TB_PAGES, UI_BG);
	ui_sched_add(&sch, &sp.base); ui_sched_add(&sch, &wf.base); ui_sched_add(&sch, &sc.base); ui_sched_add(&sch, &tb.base);
	ui_sched_page(&sch, UI_BG);
	u32 seed = 1;
	for (int frame = 0; frame < 3; frame++) {
		for (int i = 0; i < 4096; i++) {
			seed = seed * 1103515245u + 12345u;
			bins[i] = (s16)(-1040 + (int)((seed >> 16) % 32) - (i == 1700 + frame * 10 ? -500 : 0));
		}
		ui_spectrum_set_db10(&sp, bins, 4096, 0, 1200);
		ui_waterfall_push_db10(&wf, bins, 4096);
		for (int i = 0; i < 1536; i++) {
			seed = seed * 1103515245u + 12345u;
			int q = (seed >> 16) & 3, px = 64 + ((q & 1) ? 30 : -30) + (int)((seed >> 20) % 17) - 8;
			int py = 64 + ((q & 2) ? 30 : -30) + (int)((seed >> 24) % 17) - 8;
			c_pts[i] = (u16)(py << 8 | px);
		}
		ui_scatter_set(&sc, c_pts, 1536);
		u32 d = delta();
		printf("      frame %d: %u pixels\n", frame, d);
	}
	ui_textblock_set(&tb, "one two three four five six seven eight nine ten eleven", UI_VAL, 0);
	delta();
	ui_textblock_tick(&tb, 4000);
	u32 d = delta();
	CHECK(tb.npages >= 2 && tb.page == 1 && d > 0, "text pages: %u pages, page change %u pixels", tb.npages, d);
	ui_spectrum_set_db10(&sp, bins, 4096, 0, 1200);
	d = delta();
	CHECK(d == 0, "the same spectrum again: %u pixels", d);
	save("graphics");
}

int main(int argc, char **argv)
{
	dir = argc > 1 ? argv[1] : ".";
	ui_fb_init(&fb, fbmem, UI_STRIDE, UI_W, UI_H);
	if (!load_band() || !load_sls()) { printf("no band.txt / sls.rgb565 in %s (host_data.py)\n", dir); return 2; }

	out_on = 0;                                    /* start-up state (RF-9) */
	screen_tests("fm_start", fm_build, fm_set0);
	CHECK(!strcmp(btn[8].label, "UNMUTE"), "start-up: output off, button 9 = UNMUTE (RF-9)");
	out_on = 1;                                    /* from here on — as in the mockups (OUT ON 12 %%) */
	screen_tests("fm_main", fm_build, fm_set0);
	diff_tests_fm();
	screen_tests("dab_main", dab_build, dab_set);
	screen_tests("fm_list", list_build, list_set);
	diff_tests_list();
	smoke_graphics();
	printf("%s: %d errors\n", fails ? "RESULT FAIL" : "RESULT ok", fails);
	return fails ? 1 : 0;
}
