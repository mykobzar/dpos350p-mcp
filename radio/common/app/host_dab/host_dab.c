/* RADIO, R6, PC only: check of DAB+ mode (dabmode/) with a model of the radio layer and FPGA design (fake_dab.c), the REAL radio/rf_aud.c
 * (the same audio path as FM), the ui/ui.c screen layer, and the dab/pipe + dab/c + faad2 (dab/aac) chain. Virtual time:
 * the cost of work units — A7 estimates per dab/pipe README §6 (--wrap), the rest — a model of the main.c main loop (step ≥ 1 ms).
 * Scenario: enter the mode → scan 5A…13F → LIST → touch "hr4" → MAIN → after 3 s UNMUTE (finger) → PAD/slide/time →
 * MEAS → LIST → MUTE → exit. Screens — *.rgb565 (→ PNG: host/png.py), log, result. */
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include "dabm.h"
#include "dabm_ui.h"
#include "dabm_int.h"
#include "radio.h"
#include "aac_dab.h"

void vt_advance(uint64_t ns);
extern uint64_t vt_ns;
int  fk_load(const char *cs16, double rms);
void fk_log(FILE *f);
int  fk_violations(void);
const char *fk_viol_text(int i);
void fk_viol(const char *fmt, ...);
void fk_unmute_token(void);
int  fk_audio_is_off(void);
uint32_t fk_underruns(void), fk_played(void), fk_en_count(void), fk_port_writes(void), fk_ring_max(void), fk_ring_lost(void);
uint32_t fk_frames(void), fk_fs_ach(void), fk_fs_nom(void), fk_wav_n(void);
uint64_t fk_pause_max_ns(void), fk_first_play(void);
void fk_vrange(int *mn, int *mx);
void fk_wav(FILE *f);
void fk_exit_check(const char *path);

/* ---------------------------------------------------------------- core / layer substitute for rf_aud.c and the module */
u32 time_us(void) { return (u32)(vt_ns / 1000u); }
u32 time_ms(void) { return (u32)(vt_ns / 1000000u); }
void delay_us(u32 us) { vt_advance((uint64_t)us * 1000u); }
static uint64_t wd_last, wd_gap;
void wdog_feed(void) { if (vt_ns - wd_last > wd_gap) wd_gap = vt_ns - wd_last; wd_last = vt_ns; }
int batt_guard_state(void) { return RB_OK; }
int fpga_bus_admitted(void) { return 1; }
u32 idle_percent(void) { return 60; }
u32 batt_pct(void) { return 80; }
u32 batt_mv(void) { return 3900; }
void fmg_ppm(s32 ppm) { (void)ppm; }              /* in DAB mode rf_aud does not touch the FM ppm (README §5 item 6) */
void radio_stop_all(void) { rf_aud_stop_now(); rfd_stop(); }
int ksnprintf(char *b, u32 n, const char *f, ...)
{
	va_list ap;
	va_start(ap, f);
	int r = vsnprintf(b, n, f, ap);
	va_end(ap);
	return r;
}
static struct rf_status RS;
const struct rf_status *rf_st(void)                /* README §5 item 4: in DAB mode rf_ctl gives RS_PLAY and f_hz when a service is selected */
{
	const struct dabm_status *s = dabm_st();
	RS.state = s->state == DS_PLAY || s->state == DS_SYNC || s->state == DS_NOSYNC ? RS_PLAY : RS_IDLE;
	RS.f_hz = s->f_hz;
	RS.clk1_ok = 1;
	RS.fs = s->fs_ach;
	RS.fs_nom = s->fs_nom;
	return &RS;
}

/* ---------------------------------------------------------------- cost on the A7 (estimates from dab/pipe README §6, CPI ≈ 1.2) */
static uint64_t cost_ns[8];
static uint32_t cost_n[8];
static uint64_t step_max_ns, step_sum_ns, au_max_ns, step_noau_max_ns, step_au_max_ns, au_first_ns;
static uint32_t steps, steps_over2;
static uint32_t force_fs;                          /* check: plan fs is forced (fp2_best → force_fs), 0 — fplan2 plan */
u32 __real_fp2_best(u32 f, u32 hw, s32 cn, u32 cur, u32 mx, s16 *m, s16 *c, int *k);
u32 __wrap_fp2_best(u32 f, u32 hw, s32 cn, u32 cur, u32 mx, s16 *m, s16 *c, int *k)
{
	u32 r = __real_fp2_best(f, hw, cn, cur, mx, m, c, k);
	return force_fs ? force_fs : r;
}
static uint64_t busy_ns;
int __real_dab_pipe_work(dab_pipe_t *p);
int __wrap_dab_pipe_work(dab_pipe_t *p)
{
	int w = __real_dab_pipe_work(p);
	static const uint32_t us[5] = { 30, 1000, 2700, 40, 1900 };   /* IDLE, DAB (average; FIC ≤ 2.1), AAC, open, reset */
	uint64_t c = (uint64_t)us[w] * 1000u;
	if (w == DP_W_AAC && p->st.au_dec == 1) c = au_first_ns = 7300000;   /* first AU after open — SBR tables (one-off) */
	else if (w == DP_W_AAC && c > au_max_ns) au_max_ns = c;
	cost_ns[w] += c;
	cost_n[w]++;
	busy_ns += c;
	vt_advance(c);
	return w;
}
int __real_dab_pipe_frame(dab_pipe_t *p, const uint8_t *f, uint32_t l);
int __wrap_dab_pipe_frame(dab_pipe_t *p, const uint8_t *f, uint32_t l) { busy_ns += 28000; vt_advance(28000); return __real_dab_pipe_frame(p, f, l); }
void __real_dp_rs_init(dp_rs_t *r, uint32_t fs, int r2);
void __wrap_dp_rs_init(dp_rs_t *r, uint32_t fs, int r2) { __real_dp_rs_init(r, fs, r2); busy_ns += 2200000; vt_advance(2200000); cost_n[5]++; }
s32 __real_fp2_rise_db10(u32 f, u32 hw, u32 fs);
s32 __wrap_fp2_rise_db10(u32 f, u32 hw, u32 fs) { busy_ns += 4000; vt_advance(4000); return __real_fp2_rise_db10(f, hw, fs); }
int __real_dabm_jpg_step(void);
int __wrap_dabm_jpg_step(void) { busy_ns += 600000; vt_advance(600000); cost_n[6]++; return __real_dabm_jpg_step(); }
void __real_dab_pipe_status(dab_pipe_t *p, dab_pipe_status_t *s);
void __wrap_dab_pipe_status(dab_pipe_t *p, dab_pipe_status_t *s) { busy_ns += 150000; vt_advance(150000); __real_dab_pipe_status(p, s); }

/* ---------------------------------------------------------------- screen: frame as radio/rf_ui.c (top, message, buttons) */
static u16 fbm[UI_H * UI_STRIDE / 2];
static struct ui_fb fb;
static struct ui_sched sch;
static struct ui_text st[7], msg;
static struct ui_button btn[9];
static int page = DABM_P_LIST;
static const char *outdir;
static FILE *lg;

static void field(struct ui_text *t, int c, int r, int ncol, int font, int align, int nrow)
{
	int fh = ui_font_h(font);
	ui_text_init(t, UI_X(c), UI_Y(r) + (nrow * UI_CH - fh) / 2, ncol * UI_CW, font, align, 0, UI_BG);
	ui_sched_add(&sch, &t->base);
}

int __real_ui_sched_step(struct ui_sched *s);
int __wrap_ui_sched_step(struct ui_sched *s)
{
	u32 px0 = s->fb->px;
	int r = __real_ui_sched_step(s);
	uint64_t c = 20000 + (uint64_t)(s->fb->px - px0) * 20;   /* 20 ns per pixel (≈ 50 pixels/µs, UI estimate 🟡) */
	vt_advance(c);
	return r;
}

static void chrome_set(u32 now)
{
	const char *app, *sw;
	u16 sc, cc, mc = UI_LAB;
	char clk[8], b[100];
	const struct rf_aud_status *a = rf_aud_st();
	dabm_ui_status(&app, &sw, &sc, clk, &cc);
	ui_text_set(&st[0], app, UI_VAL);
	ui_text_set(&st[1], sw, sc);
	ui_text_set(&st[2], clk, cc);
	if (a->state == AS_ON || a->state == AS_START) {
		snprintf(b, sizeof b, "ON %u %%", a->vol_pct);
		ui_text_set2(&st[3], "OUT ", UI_LAB, b, UI_VAL);
	} else
		ui_text_set2(&st[3], "OUT ", UI_LAB, "OFF", UI_AMB);
	snprintf(b, sizeof b, "%2u %%", (unsigned)(busy_ns * 100 / (vt_ns + 1)));
	ui_text_set2(&st[4], "CPU ", UI_LAB, b, UI_VAL);
	if (dabm_st()->fs_ach) { snprintf(b, sizeof b, "%uM", dabm_st()->fs_ach / 2000000u); ui_text_set2(&st[5], "CH2 ", UI_LAB, b, UI_VAL); }
	else ui_text_set2(&st[5], "CH2 ", UI_LAB, "--", UI_LAB);
	ui_text_set2(&st[6], "BAT ", UI_LAB, "80 %", UI_VAL);
	if (!dabm_ui_msg(page, b, sizeof b, &mc)) {
		if (a->state == AS_OFF && dabm_st()->state == DS_PLAY)
			snprintf(b, sizeof b, "Audio output OFF. Press UNMUTE to listen (volume starts low).");
		else if (a->state == AS_ON)
			snprintf(b, sizeof b, "Volume %u %%. Generator output: check what is connected.", a->vol_pct), mc = UI_AMB;
		else
			b[0] = 0;
	}
	ui_text_set(&msg, b, mc);
	static const char *const pg[4] = { "MAIN", "LIST", "MEAS", "DIAG" };
	const char *lab[9] = { dabm_ui_b1(page) ? dabm_ui_b1(page) : "RESET", dabm_ui_b2(page) ? dabm_ui_b2(page) : "EXIT",
	                       pg[0], pg[1], pg[2], pg[3], "VOL -", "VOL +", rf_aud_is_off() ? "UNMUTE" : "MUTE" };
	for (int i = 0; i < 9; i++)
		ui_button_set(&btn[i], lab[i], i >= 2 && i <= 5 && i - 2 == page ? UI_BTN_CURRENT : UI_BTN_NORMAL);
	dabm_ui_set(page, now);
}

static void build(int p)
{
	static const u8 pos[7][2] = { { 0, 4 }, { 5, 10 }, { 16, 5 }, { 23, 12 }, { 36, 8 }, { 45, 8 }, { 55, 8 } };
	page = p;
	ui_sched_remove_all(&sch);
	for (int i = 0; i < 7; i++)
		field(&st[i], pos[i][0], 0, pos[i][1], UI_F_M, UI_LEFT, 1);
	dabm_ui_build(&sch, p);
	field(&msg, 0, 14, 63, UI_F_M, UI_LEFT, 1);
	for (int i = 0; i < 9; i++) {
		ui_button_init(&btn[i], UI_X(7 * i), UI_Y(16), 7 * UI_CW, 2 * UI_CH, "", UI_BTN_NORMAL);
		ui_sched_add(&sch, &btn[i].base);
	}
	chrome_set(time_ms());
	ui_sched_page(&sch, UI_BG);
}

static void shot(const char *name)
{
	for (int k = 0; k < 4000 && !ui_sched_step(&sch); k++)
		;                                              /* finish drawing (in portions, as in the loop) */
	char p[600];
	snprintf(p, sizeof p, "%s/%s.rgb565", outdir, name);
	FILE *f = fopen(p, "wb");
	for (int y = 0; y < UI_H; y++)
		fwrite(fbm + (size_t)y * (UI_STRIDE / 2), 2, UI_W, f);
	fclose(f);
	fprintf(lg, "%12.3f ms  SCREEN %s\n", vt_ns / 1e6, name);
	printf("  %7.2f s  screen %s\n", vt_ns / 1e9, name);
}

/* ---------------------------------------------------------------- main loop (as main.c: step, audio, screen, WFI up to 1 ms) */
static u32 t_tick;
static void loop_once(void)
{
	u32 now = time_ms();
	uint64_t t0 = vt_ns;
	uint32_t na = cost_n[2], d1 = dabm_P.st.au_dec;
	dabm_step(now);                                    /* README §5: rf_step() in DAB mode calls dabm_step() */
	uint64_t d = vt_ns - t0;
	if (d > step_max_ns) step_max_ns = d;
	if (cost_n[2] == na) { if (d > step_noau_max_ns) step_noau_max_ns = d; }
	else if (!(d1 == 0 && dabm_P.st.au_dec >= 1) && d > step_au_max_ns) step_au_max_ns = d;
	steps++;
	steps_over2 += d > 2000000;
	step_sum_ns += d;
	rf_aud_step(time_ms());
	wdog_feed();
	if (time_ms() - t_tick >= 200u) {
		t_tick = time_ms();
		chrome_set(t_tick);
	}
	ui_sched_step(&sch);
	vt_advance(30000);                                 /* touch polling, battery, link (no client) */
	uint64_t next = (vt_ns / 1000000u + 1) * 1000000u; /* core_idle: WFI until the next 1 ms tick */
	vt_advance(next - vt_ns);
}

static void run_until(double t_s) { while (vt_ns < (uint64_t)(t_s * 1e9)) loop_once(); }

static int has(const char *h, const char *n)
{
	for (; *h; h++) {
		const char *a = h, *b = n;
		while (*a && *b && *a == *b) { a++; b++; }
		if (!*b) return 1;
	}
	return 0;
}

static int fails;
#define CHECK(c, ...) do { int ok_ = (c); fails += !ok_; printf("%s ", ok_ ? "ok:  " : "FAIL:"); printf(__VA_ARGS__); printf("\n"); \
                           fprintf(lg, "%s ", ok_ ? "CHECK ok" : "CHECK FAIL"); fprintf(lg, __VA_ARGS__); fprintf(lg, "\n"); } while (0)

int main(int argc, char **argv)
{
	if (argc < 3) { fprintf(stderr, "host_dab OUTDIR REC.cs16 [FS_HZ]\n"); return 2; }
	outdir = argv[1];
	if (argc > 3) force_fs = (uint32_t)atol(argv[3]);
	char p[600];
	snprintf(p, sizeof p, "%s/run_dab.log", outdir);
	lg = fopen(p, "w");
	fk_log(lg);
	if (fk_load(argv[2], 700.0)) return 1;
	snprintf(p, sizeof p, "%s/dab_out.raw", outdir);
	FILE *wv = fopen(p, "wb");
	fk_wav(wv);
	ui_fb_init(&fb, fbm, UI_STRIDE, UI_W, UI_H);
	ui_sched_init(&sch, &fb, 5000, 100, time_us);
	fp2_default();                                     /* level table (rf_ctl BOOT; scenario A 🟡) */
	rf_aud_init();

	/* --- enter DAB mode and scan --- */
	dabm_init();
	build(DABM_P_LIST);
	vt_advance(11000000);                              /* dab_pipe_init ≈ 11 million instructions — once on entry */
	dabm_scan();
	double t_scan0 = vt_ns / 1e9;
	while (dabm_st()->state == DS_SCAN && vt_ns < 120 * 1000000000ull)
		loop_once();
	double t_scan = vt_ns / 1e9 - t_scan0;
	run_until(vt_ns / 1e9 + 0.3);
	shot("dab_list_scan");
	const struct dabm_status *s = dabm_st();
	printf("scan: %.2f s (virt.), fs groups %u, CLK0 changes %u, ensembles %u\n", t_scan, s->scan_groups, s->scan_clk0, s->nens);
	int e7 = -1, ihr4 = -1, ndabp = 0;
	for (int i = 0; i < s->nens; i++) {
		const struct dabm_ens *e = &s->ens[i];
		printf("  %-3s %s \"%s\" EId %04X, %d dBFS×10, SNR %.1f, fs %u, services %u:\n", dabm_blk_name[e->blk], "", e->label, e->eid,
		       e->level_db10, e->snr_db10 / 10.0, e->fs_nom, e->nsvc);
		for (int k = 0; k < e->nsvc; k++)
			printf("      %08X %-16s %s %3u kbit/s EEP %u-%c PTY %u\n", e->svc[k].sid, e->svc[k].label, e->svc[k].dabplus ? "DAB+" : "DAB ",
			       e->svc[k].rate, e->svc[k].level + 1, e->svc[k].opt ? 'B' : 'A', e->svc[k].pty);
		if (e->blk == 9) {
			e7 = i;
			for (int k = 0; k < e->nsvc; k++) {
				ndabp += e->svc[k].dabplus;
				if (e->svc[k].sid == 0xD864) ihr4 = k;          /* hr4 Rhein-Main (D864): DLS "El condor pasa…" in the recording */
			}
		}
	}
	CHECK(s->state == DS_IDLE, "scan finished (state IDLE), %.1f s", t_scan);
	CHECK(e7 >= 0 && has(s->ens[e7].label, "hr Radio"), "found 7B \"hr Radio\"");
	CHECK(s->nens == 1, "no other ensembles (empty blocks are noise): %u", s->nens);
	CHECK(ndabp == 12, "DAB+ services in 7B: %d (expected 12)", ndabp);
	CHECK(s->scan_clk0 <= 8, "CLK0 changes during the scan: %u (groups %u)", s->scan_clk0, s->scan_groups);
	CHECK(fk_violations() == 0, "violations after the scan: %d", fk_violations());
	if (e7 < 0 || ihr4 < 0) { printf("RESULT: FAIL (no 7B/hr4)\n"); return 1; }

	/* --- LIST: touch hr4 (like a finger on an item of the service list) --- */
	dabm_ui_touch(DABM_P_LIST, UI_X(0) + 40, UI_Y(2) + (e7 % 5) * 64 + 20);   /* ensemble 7B */
	for (int k = 0; k < ihr4 / 10; k++)
		dabm_ui_button(DABM_P_LIST, 1);                /* PAGE: services 11–12 are on the second page */
	chrome_set(time_ms());
	run_until(vt_ns / 1e9 + 0.3);
	if (ihr4 >= 10)
		shot("dab_list_page2");
	int col = ihr4 % 10 / 5, row = ihr4 % 5;
	int tx = UI_X(23) + col * 20 * UI_CW + 40, ty = UI_Y(2) + row * 64 + 20;
	int sel = dabm_ui_touch(DABM_P_LIST, tx, ty);
	CHECK(sel == 1, "LIST touch (%d, %d) → service hr4 selected", tx, ty);
	build(DABM_P_MAIN);
	double t_sel = vt_ns / 1e9;
	run_until(t_sel + 3.0);
	CHECK(fk_audio_is_off() && fk_en_count() == 0, "3 s after selection: audio output OFF (RF-9), enables 0");
	CHECK(dabm_st()->audio, "audio is decoded (level present) while the output is off");
	printf("  selection → decoder audio: AU decoded %u\n", dabm_st()->m.au_dec);

	/* --- UNMUTE by finger (rf_ui action(8): rf_aud_unmute — the only place that enables output) --- */
	fk_unmute_token();
	int ur = rf_aud_unmute();
	CHECK(ur == 0, "UNMUTE accepted by rf_aud (%s)", ur ? rf_aud_why() : "ok");
	double t_un = vt_ns / 1e9;
	/* wait: DLS, DL+, slide, time; no longer than the end of the recording (20.1 s from tuning) */
	for (;;) {
		run_until(vt_ns / 1e9 + 0.2);
		s = dabm_st();
		int all = s->dls[0] && s->artist[0] && s->title[0] && s->slide && s->has_time && vt_ns / 1e9 > t_un + 8;
		if (all || vt_ns / 1e9 > t_sel + 19.0) break;
	}
	double t_main = vt_ns / 1e9;
	shot("dab_main");
	s = dabm_st();
	printf("  DLS \"%s\"\n  DL+ ARTIST \"%s\" TITLE \"%s\"\n  slide \"%s\" %ux%u (seq %u, rejects %u), time %02u:%02u %04u-%02u-%02u LTO %+d/2 h\n",
	       s->dls, s->artist, s->title, s->slide_name, s->slide_w, s->slide_h, s->slide_seq, s->slides_bad, s->minute_of_day / 60,
	       s->minute_of_day % 60, s->year, s->month, s->day, s->lto_half);
	CHECK(has(s->dls, "El condor pasa von Simon and Garfunkel"), "DLS «El condor pasa von Simon and Garfunkel»");
	CHECK(s->artist[0] && s->title[0], "DL+ ARTIST/TITLE present");
	CHECK(s->slide && s->slide_w == 320 && s->slide_h == 240, "slide JPEG → RGB565 320×240");
	CHECK(s->has_time, "time FIG 0/10 in the top bar");
	CHECK(s->state == DS_PLAY && s->audio, "state PLAYING");

	/* --- MEAS, LIST --- */
	build(DABM_P_MEAS);
	run_until(vt_ns / 1e9 + 1.2);
	shot("dab_meas");
	const struct dabm_meas *m = dabm_meas();
	printf("  MEAS: LEVEL %.1f dBFS, SNR %.1f, MER %.1f, BER pre %.2e post %.2e, RS err/min %u, AAC OK %.1f %%, FIC %.1f %%, "
	       "CFO %d Hz (%.2f ppm), SCO %.2f ppm, TII %d-%d, echo %s\n", m->level_db10 / 10.0, m->snr_db10 / 10.0,
	       m->mer_db10 / 10.0, m->ber_pre_e9 / 1e9, m->ber_post_e9 / 1e9, m->rs_err_min, m->aac_ok_pct10 / 10.0, m->fic_ok_pct10 / 10.0,
	       m->cfo_hz, m->freq_off_ppm100 / 100.0, m->sco_ppm100 / 100.0, m->tii_main, m->tii_sub, m->echo_us10 < 0 ? "none > -20 dB" : "present");
	CHECK(m->tii_main == 6 && m->tii_sub == 7, "TII 7B: MainId 6, SubId 7 (text/tii.c, CFO shift of the null symbol removed): %d-%d", m->tii_main, m->tii_sub);
	CHECK(m->snr_db10 > 150 && m->mer_db10 > 150, "SNR/MER > 15 dB");
	CHECK(m->aac_ok_pct10 >= 990 && m->fic_ok_pct10 >= 990, "AAC OK and FIC CRC ≥ 99 %%");
	CHECK(m->sco_ppm100 > 900 && m->sco_ppm100 < 1100, "model ADC clock drift +10 ppm found: %.2f ppm", m->sco_ppm100 / 100.0);
	build(DABM_P_LIST);
	run_until(vt_ns / 1e9 + 0.6);
	shot("dab_list");

	/* --- "SERV >" on MAIN: another service of the same ensemble (no retuning); the 7B recording ends after ≈ 0.5 s —
	 *     the model restarts it from the beginning (signal break → dab/c reacquisition): audio is held by silence, the output does not go off --- */
	build(DABM_P_MAIN);
	uint32_t clk_before = rfd_clk_changes(), sid_before = dabm_st()->ens[(int)dabm_st()->cur_ens].svc[(int)dabm_st()->cur_svc].sid;
	dabm_ui_button(DABM_P_MAIN, 1);
	double t_sw = vt_ns / 1e9, t_sw_audio = -1;
	uint32_t res0 = dabm_P.rx.ofdm.st.resync + dabm_P.rx.ofdm.st.refold;
	while (vt_ns / 1e9 < t_sw + 6.0) {
		run_until(vt_ns / 1e9 + 0.05);
		if ((time_ms() / 50) % 4 == 0)
			fprintf(lg, "%12.3f ms  SERV: ofdm frames %u resync %u refold %u fib %u/%u, audio %u, au_dec %u, msc au %u/%u, ppm %.2f, aud %u\n", vt_ns / 1e6,
			        dabm_P.rx.ofdm.st.frames, dabm_P.rx.ofdm.st.resync, dabm_P.rx.ofdm.st.refold, dabm_P.rx.fic.fib_ok,
			        dabm_P.rx.fic.fib_total, dabm_P.st.audio, dabm_P.st.au_dec, dabm_P.rx.msc.st.au_crc_ok, dabm_P.rx.msc.st.au_total,
			        dabm_P.sco_ppm, dab_pipe_audio_avail(&dabm_P));
		if (t_sw_audio < 0 && dabm_P.st.audio && dabm_P.st.au_dec > 0 && vt_ns / 1e9 > t_sw + 0.1) t_sw_audio = vt_ns / 1e9 - t_sw;
	}
	shot("dab_main_serv");
	s = dabm_st();
	const struct dabm_svc *nv = &s->ens[(int)s->cur_ens].svc[(int)s->cur_svc];
	printf("  SERV >: %08X → %08X \"%s\", audio after %.2f s, dab/c reacquisitions %u, CLK0 changes %u, silence bridges %u\n", sid_before, nv->sid,
	       nv->label, t_sw_audio, dabm_P.rx.ofdm.st.resync + dabm_P.rx.ofdm.st.refold - res0, rfd_clk_changes() - clk_before, dabm_aud_rebuf());
	CHECK(nv->sid != sid_before && rfd_clk_changes() == clk_before, "SERV >: another service, no clock change");
	CHECK(s->state == DS_PLAY && s->audio && !fk_audio_is_off(), "after the change and signal break: PLAYING, output stays ON");
	CHECK(fk_underruns() == 0 && fk_en_count() == 1, "underruns 0, output enables 1 (silence keeps the queue)");
	double t_end_play = vt_ns / 1e9;

	/* --- MUTE, exit --- */
	rf_aud_mute();
	run_until(vt_ns / 1e9 + 0.3);
	CHECK(fk_audio_is_off(), "MUTE: output off with ramp-down");
	uint32_t und = fk_underruns();
	dabm_exit();
	rf_aud_stop_now();
	fk_exit_check("EXIT");

	/* --- result --- */
	int mn, mx;
	fk_vrange(&mn, &mx);
	printf("\nfs: nominal %u, achieved %u (chain: cfg.fs_hz %u, R2 %d); CLK0 changes in total %u\n", fk_fs_nom(), fk_fs_ach(),
	       dabm_P.cfg.fs_hz, dabm_P.cfg.r2, rfd_clk_changes());
	if (force_fs) CHECK(fk_fs_nom() == force_fs, "service fs forced by the check: %u", force_fs);
	CHECK(dabm_P.cfg.fs_hz == fk_fs_ach() && fk_fs_ach() != fk_fs_nom(), "the chain runs from the ACHIEVED fs (%u ≠ nominal %u)", fk_fs_ach(), fk_fs_nom());
	printf("audio: output enables %u (UNMUTE presses 1), first DAC audio %.2f s after UNMUTE, DAC samples %u, codes 0x2000%+d…%+d, "
	       "series to the port %u, longest PE1 pause %.0f µs\n", fk_en_count(), fk_first_play() / 1e9 - t_un, fk_played(), mn, mx,
	       fk_port_writes(), fk_pause_max_ns() / 1e3);
	CHECK(fk_en_count() == 1, "output enabled exactly once — by UNMUTE");
	CHECK(und == 0, "DAC queue underruns after start: %u", und);
	CHECK(mn >= -3000 && mx <= 3000, "codes within 0x2000 ± 3000");
	CHECK(fk_violations() == 0, "rule violations: %d", fk_violations());
	for (int i = 0; i < fk_violations() && i < 8; i++) printf("   %s\n", fk_viol_text(i));
	double tt = vt_ns / 1e9;
	printf("RADIO frames %u, lost by the CSI ring %u, peak ring fill %u/64; did not fit the dab/c ring %u\n", fk_frames(),
	       fk_ring_lost(), fk_ring_max(), dabm_P.st.ring_drop);
	CHECK(fk_ring_lost() == 0 && dabm_P.st.ring_drop == 0, "frames without loss (CSI ring, dab/c ring)");
	printf("A7 (model): dabm_step max %.2f ms, AU max %.2f ms; DAB units %u, AAC %u, open %u, reset %u, fs recalculation %u, JPEG lines %u; "
	       "load %.1f %% over %.1f s; watchdog: longest gap %.1f ms\n", step_max_ns / 1e6, au_max_ns / 1e6, cost_n[1], cost_n[2],
	       cost_n[3], cost_n[4], cost_n[5], cost_n[6], 100.0 * busy_ns / vt_ns, tt, wd_gap / 1e6);
	printf("dabm_step calls: %u, > 2 ms — %u; max without AU %.2f ms, with AU %.2f ms (AU %.2f), with the first AU of a service %.2f ms (one-off: faad2 SBR tables)\n",
	       steps, steps_over2, step_noau_max_ns / 1e6, step_au_max_ns / 1e6, au_max_ns / 1e6, step_max_ns / 1e6);
	CHECK(step_noau_max_ns <= 2600000, "dabm_step call without AU ≤ ≈ 2 ms (max %.2f ms)", step_noau_max_ns / 1e6);
	CHECK(step_au_max_ns <= au_max_ns + 1000000, "call with AU: AU + ≤ 1 ms of frames (max %.2f ms)", step_au_max_ns / 1e6);
	printf("times: selection→MAIN %.2f s, UNMUTE %.2f s, MAIN snapshot %.2f s, end of play %.2f s; raw WAV %u samples → dab_out.raw\n",
	       t_sel, t_un, t_main, t_end_play, fk_wav_n());
	fclose(wv);
	printf("RESULT: %s (%d checks failed)\n", fails ? "FAIL" : "PASS", fails);
	fprintf(lg, "RESULT: %s\n", fails ? "FAIL" : "PASS");
	fclose(lg);
	return fails ? 1 : 0;
}
