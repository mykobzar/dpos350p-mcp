/* RADIO, R6: DAB+ screens — MAIN, LIST, MEAS (rows 2…13), layout as in the mockups and ui/ui_host.c (dab_build).
 * Only the ui/ layer (elements with a shadow copy, drawn by the scheduler); no float. */
#include "dabm.h"
#include "dabm_ui.h"
#include "dabm_int.h"
#include "dab_fic.h"

static struct ui_sched *sch;

static void field(struct ui_text *t, int c, int r, int ncol, int font, int align, int nrow)
{
	int fh = ui_font_h(font);
	ui_text_init(t, UI_X(c), UI_Y(r) + (nrow * UI_CH - fh) / 2, ncol * UI_CW, font, align, 0, UI_BG);
	ui_sched_add(sch, &t->base);
}

static const char *pty(u8 p) { return p < 32 ? dab_pty_names[p] : "--"; }

static void freq(char *b, u32 n, u32 khz) { ksnprintf(b, n, "%u.%03u MHz", khz / 1000u, khz % 1000u); }

static void prot(char *b, u32 n, const struct dabm_svc *v)
{
	if (v->eep)
		ksnprintf(b, n, "EEP %u-%c", v->level + 1u, v->opt ? 'B' : 'A');
	else
		ksnprintf(b, n, "UEP");
}

static const struct dabm_svc *cur_svc(void)
{
	const struct dabm_status *s = dabm_st();
	return s->cur_ens >= 0 && s->cur_svc >= 0 ? &s->ens[(int)s->cur_ens].svc[(int)s->cur_svc] : 0;
}

/* ---------------------------------------------------------------- MAIN (§6.4) */
static struct ui_text service, ens, chan, codec, rate, prt, dpty, qsnr, qaac, qlev, dlp[2], nosls;
static struct ui_textblock dls;
static struct ui_image sls;
static u32 dls_seq_shown, slide_seq_shown;

static void main_build(void)
{
	field(&service, 0, 2, 32, UI_F_L, UI_LEFT, 2);
	field(&ens, 0, 4, 16, UI_F_M, UI_LEFT, 1);
	field(&chan, 17, 4, 15, UI_F_M, UI_LEFT, 1);
	field(&codec, 0, 5, 4, UI_F_M, UI_LEFT, 1);
	field(&rate, 5, 5, 9, UI_F_M, UI_LEFT, 1);
	field(&prt, 15, 5, 7, UI_F_M, UI_LEFT, 1);
	field(&dpty, 23, 5, 18, UI_F_M, UI_LEFT, 1);
	field(&qsnr, 0, 6, 11, UI_F_M, UI_LEFT, 1);
	field(&qaac, 12, 6, 12, UI_F_M, UI_LEFT, 1);
	field(&qlev, 25, 6, 16, UI_F_M, UI_LEFT, 1);
	field(&dlp[0], 0, 7, 41, UI_F_M, UI_LEFT, 1);
	field(&dlp[1], 0, 8, 41, UI_F_M, UI_LEFT, 1);
	field(&nosls, 46, 5, 13, UI_F_M, UI_LEFT, 1);            /* "NO SLIDESHOW" — before the picture in drawing order */
	ui_image_init(&sls, UI_X(42), UI_Y(2), 21 * UI_CW, 8 * UI_CH);
	ui_sched_add(sch, &sls.base);
	ui_textblock_init(&dls, UI_X(0), UI_Y(10), 63 * UI_CW, 3, UI_TB_PAGES, UI_BG);
	ui_sched_add(sch, &dls.base);
	dls_seq_shown = slide_seq_shown = 0xFFFFFFFFu;
}

static void main_set(u32 now)
{
	const struct dabm_status *s = dabm_st();
	const struct dabm_svc *v = cur_svc();
	char b[64], d[24];
	if (!v) {
		ui_text_set(&service, s->state == DS_SCAN ? "scanning..." : "select a service (LIST)", UI_LAB);
		ui_text_set(&ens, "", UI_LAB);
		ui_text_set(&chan, "", UI_LAB);
		ui_text_set(&codec, "", UI_LAB); ui_text_set(&rate, "", UI_LAB); ui_text_set(&prt, "", UI_LAB);
		ui_text_set(&dpty, "", UI_LAB);
	} else {
		const struct dabm_ens *e = &s->ens[(int)s->cur_ens];
		ui_text_set(&service, v->label, UI_VAL);
		ui_text_set(&ens, e->label, UI_VAL);
		freq(d, sizeof d, dabm_blk_khz[e->blk]);
		ksnprintf(b, sizeof b, "%s ", dabm_blk_name[e->blk]);
		ui_text_set2(&chan, b, UI_VAL, d, UI_LAB);
		ui_text_set(&codec, v->dabplus ? "DAB+" : "DAB", UI_VAL);
		ksnprintf(b, sizeof b, "%u kbit/s", v->rate);
		ui_text_set(&rate, b, UI_VAL);
		prot(b, sizeof b, v);
		ui_text_set(&prt, b, UI_VAL);
		ui_text_set2(&dpty, "PTY ", UI_LAB, pty(v->pty), UI_VAL);
	}
	const struct dabm_meas *m = &s->m;
	int on = v && s->sync;
	if (on && m->snr_db10 > -900) {
		dabm_fx(d, sizeof d, m->snr_db10, 1);
		ksnprintf(b, sizeof b, "%s dB", d);
		ui_text_set2(&qsnr, "SNR ", UI_LAB, b, m->snr_db10 < 60 ? UI_RED : m->snr_db10 < 100 ? UI_AMB : UI_VAL);
	} else
		ui_text_set2(&qsnr, "SNR ", UI_LAB, "--", UI_LAB);
	if (on && m->aac_ok_pct10 != 0xFFFF) {
		ksnprintf(b, sizeof b, "%u %%", (m->aac_ok_pct10 + 5u) / 10u);
		ui_text_set2(&qaac, "AAC OK ", UI_LAB, b, m->aac_ok_pct10 < 900 ? UI_RED : m->aac_ok_pct10 < 990 ? UI_AMB : UI_VAL);
	} else
		ui_text_set2(&qaac, "AAC OK ", UI_LAB, "--", UI_LAB);
	if (on && m->level_db10 > -900) {
		dabm_fx(d, sizeof d, (m->level_db10 - (m->level_db10 < 0 ? 5 : -5)) / 10, 0);
		ksnprintf(b, sizeof b, "%s dBFS", d);
		ui_text_set2(&qlev, "LEVEL ", UI_LAB, b, UI_VAL);
	} else
		ui_text_set2(&qlev, "LEVEL ", UI_LAB, "--", UI_LAB);
	ui_text_set2(&dlp[0], "ARTIST ", UI_LAB, s->artist[0] ? s->artist : "--", s->artist[0] ? UI_VAL : UI_LAB);
	ui_text_set2(&dlp[1], "TITLE  ", UI_LAB, s->title[0] ? s->title : "--", s->title[0] ? UI_VAL : UI_LAB);
	if (s->dls_seq != dls_seq_shown) {
		dls_seq_shown = s->dls_seq;
		ui_textblock_set(&dls, s->dls, UI_VAL, now);
	}
	ui_textblock_tick(&dls, now);
	if (s->slide_seq != slide_seq_shown) {
		slide_seq_shown = s->slide_seq;
		ui_image_set(&sls, s->slide, s->slide ? s->slide_w : 0, s->slide ? s->slide_h : 0);
	}
	ui_text_set(&nosls, s->slide ? "" : "NO SLIDESHOW", UI_LAB);
}

/* ---------------------------------------------------------------- LIST (§6.5) */
static struct ui_list lens, lsvc;
static struct ui_text foot;
static int sel_ens = -1;
static u32 nens_shown = 0xFFFFFFFFu, nsvc_shown, cur_shown;

static void ens_fill(void *ctx, int idx, int sel, struct ui_list_item *it)
{
	(void)ctx; (void)sel;
	const struct dabm_status *s = dabm_st();
	const struct dabm_ens *e = &s->ens[idx];
	char a[8], b[64], f[24], l[12];
	u16 c = idx == sel_ens ? UI_AMB : UI_VAL;
	ksnprintf(a, sizeof a, "%-3s ", dabm_blk_name[e->blk]);
	ui_text_begin(&it->t1);
	ui_text_add(&it->t1, a, c);
	ui_text_add(&it->t1, e->label, c);
	ui_text_end(&it->t1);
	freq(f, sizeof f, dabm_blk_khz[e->blk]);
	dabm_fx(l, sizeof l, (e->level_db10 - (e->level_db10 < 0 ? 5 : -5)) / 10, 0);
	ksnprintf(b, sizeof b, "%s  %s dBFS  %u sv", f, l, e->nsvc);
	ui_text_set(&it->t2, b, UI_LAB);
}

static void svc_fill(void *ctx, int idx, int sel, struct ui_list_item *it)
{
	(void)ctx; (void)sel;
	const struct dabm_status *s = dabm_st();
	if (sel_ens < 0 || sel_ens >= s->nens)
		return;
	const struct dabm_svc *v = &s->ens[sel_ens].svc[idx];
	int cur = sel_ens == s->cur_ens && idx == s->cur_svc;
	char b[64];
	ui_text_set(&it->t1, v->label, cur ? UI_AMB : v->dabplus ? UI_VAL : UI_LAB);
	ksnprintf(b, sizeof b, "%-5s %3u k  %s", v->dabplus ? "DAB+" : "DAB", v->rate, pty(v->pty));
	ui_text_set(&it->t2, b, UI_LAB);
}

static void list_build(void)
{
	ui_list_init(&lens, UI_X(0), UI_Y(2), 22 * UI_CW, 22 * UI_CW, 5, 1, 0, ens_fill, 0);
	ui_sched_add(sch, &lens.base);
	ui_list_init(&lsvc, UI_X(23), UI_Y(2), 20 * UI_CW, 20 * UI_CW, 5, 2, 0, svc_fill, 0);
	ui_sched_add(sch, &lsvc.base);
	field(&foot, 0, 12, 63, UI_F_M, UI_LEFT, 1);
	nens_shown = 0xFFFFFFFFu;
	{
		const struct dabm_status *s = dabm_st();       /* the current service — on the visible page */
		if (s->cur_ens >= 0 && s->cur_ens == sel_ens && s->cur_svc >= 10)
			lsvc.first = (u16)(s->cur_svc / 10 * 10);
	}
}

static void list_set(void)
{
	const struct dabm_status *s = dabm_st();
	u32 nsv = 0;
	char b[96], t[12];
	if (sel_ens < 0 || sel_ens >= s->nens)
		sel_ens = s->cur_ens >= 0 ? s->cur_ens : s->nens ? 0 : -1;
	for (int i = 0; i < s->nens; i++)
		nsv += s->ens[i].nsvc;
	u32 cur = (u32)(s->cur_ens + 1) << 8 | (u32)(s->cur_svc + 1) << 16 | (u32)(sel_ens + 1);
	if (s->nens != nens_shown || nsv != nsvc_shown || cur != cur_shown) {
		nens_shown = s->nens;
		nsvc_shown = nsv;
		cur_shown = cur;
		ui_list_set_count(&lens, s->nens);
		ui_list_refresh(&lens, -1);
		ui_list_set_count(&lsvc, sel_ens >= 0 ? s->ens[sel_ens].nsvc : 0);
		ui_list_refresh(&lsvc, -1);
	}
	char pg[16];
	{
		u32 n = sel_ens >= 0 ? s->ens[sel_ens].nsvc : 0, np = n ? (n + 9u) / 10u : 1u;
		ksnprintf(pg, sizeof pg, "PAGE %u/%u", lsvc.first / 10u + 1u, np);
	}
	if (s->state == DS_SCAN)
		ksnprintf(b, sizeof b, "%s  scanning %u/%u: %u ens, %u serv", pg, s->scan_k, s->scan_n, s->nens, nsv);
	else if (s->scanned) {
		if (s->scan_min < 1440u)
			ksnprintf(t, sizeof t, "%02u:%02u", s->scan_min / 60u, s->scan_min % 60u);
		else
			ksnprintf(t, sizeof t, "+%u min", s->scan_t_ms / 60000u);
		ksnprintf(b, sizeof b, "%s  scan %s: %u channels, %u ens, %u serv", pg, t, DABM_NBLK, s->nens, nsv);
	} else
		ksnprintf(b, sizeof b, "no scan yet: press SCAN");
	ui_text_set(&foot, b, UI_LAB);
}

/* ---------------------------------------------------------------- MEAS (§6.7) */
#define NL 10
static struct ui_text hrx, ml[NL][3], lq, lch, cscale[5], echo;
static struct ui_scatter cst;
static struct ui_spectrum chs, cir;
static u16 c_pts[1536], c_spts[1536], ch_val[336], ch_sh[2 * 336], cir_val[544], cir_sh[2 * 544];
static u32 gseq_shown;
static const char *const ml_lab[NL] = { "LEVEL", "SNR", "MER", "BER PRE", "BER POST", "RS ERR", "AAC OK", "FIC CRC", "FREQ OFF", "TII" };
static const char *const ml_unit[NL] = { "dBFS", "dB", "dB", "", "", "/min", "%", "%", "ppm", "main-sub" };

static void row(struct ui_text t[3], int c, int r, const char *label, int lw, int vw, int uw)
{
	field(&t[0], c, r, lw, UI_F_M, UI_LEFT, 1);
	field(&t[1], c + lw, r, vw, UI_F_M, UI_RIGHT, 1);
	field(&t[2], c + lw + vw + 1, r, uw - 1, UI_F_M, UI_LEFT, 1);
	ui_text_set(&t[0], label, UI_LAB);
}

static void meas_build(void)
{
	field(&hrx, 0, 2, 28, UI_F_M, UI_LEFT, 1);
	for (int i = 0; i < NL; i++) {
		row(ml[i], 0, 3 + i, ml_lab[i], 9, 9, 10);
		ui_text_set(&ml[i][2], ml_unit[i], UI_LAB);
	}
	ui_scatter_init(&cst, UI_X(29), UI_Y(2), 192, 192, c_pts, c_spts, 1536);
	ui_sched_add(sch, &cst.base);
	ui_spectrum_init(&chs, UI_X(42), UI_Y(2), 336, 192, UI_SPEC_LINE, 336, ch_val, 0, ch_sh);
	chs.grid_dy = 32;                                      /* 4 dB per division */
	ui_sched_add(sch, &chs.base);
	field(&lq, 29, 8, 12, UI_F_M, UI_LEFT, 1);
	ui_text_set(&lq, "D-QPSK", UI_LAB);
	ui_text_init(&lch, UI_X(42), UI_Y(8) + 4, 28 * 12, UI_F_S, UI_LEFT, 0, UI_BG);   /* font S, as in the mockup */
	ui_sched_add(sch, &lch.base);
	ui_text_set(&lch, "CHANNEL 1536 carr, 4 dB/div", UI_LAB);
	ui_spectrum_init(&cir, UI_X(29), UI_Y(9), 544, 64, UI_SPEC_LINE, 544, cir_val, 0, cir_sh);
	ui_sched_add(sch, &cir.base);
	for (int k = 0; k < 5; k++) {                          /* µs scale: 2.048 samples (columns) per µs */
		static const char *const lab[5] = { "0", "50", "100", "150", "200 \xc2\xb5s" };
		int len = k == 4 ? 6 : k ? (k == 1 ? 2 : 3) : 1, x = UI_X(29) + k * 50 * 2048 / 1000 - (k ? 6 * (k == 1 ? 2 : 3) : 0);
		ui_text_init(&cscale[k], x, UI_Y(11) + 4, 12 * len, UI_F_S, UI_LEFT, 0, UI_BG);
		ui_sched_add(sch, &cscale[k].base);
		ui_text_set(&cscale[k], lab[k], UI_LAB);
	}
	field(&echo, 29, 12, 34, UI_F_M, UI_LEFT, 1);
	gseq_shown = 0xFFFFFFFFu;
}

static void vset(struct ui_text *t, const char *s, int ok, u16 c) { ui_text_set(t, ok ? s : "--", ok ? c : UI_LAB); }

static void sci(char *b, u32 n, u32 e9)          /* BER × 1e9 → «2.1e-3» / «0» */
{
	if (!e9) { ksnprintf(b, n, "0"); return; }
	u32 v = e9;
	int ex = -9;
	while (v >= 100) { v = (v + 5) / 10; ex++; }    /* two significant digits */
	if (v >= 10) ksnprintf(b, n, "%u.%ue-%u", v / 10, v % 10, (u32)(-(ex + 1)));
	else ksnprintf(b, n, "%u.0e-%u", v, (u32)(-ex));
}

static void meas_set(void)
{
	const struct dabm_status *s = dabm_st();
	const struct dabm_meas *m = &s->m;
	const struct dabm_svc *v = cur_svc();
	char b[64], d[24] = "";
	int on = s->sync != 0;
	if (s->cur_ens >= 0) {
		const struct dabm_ens *e = &s->ens[(int)s->cur_ens];
		ksnprintf(b, sizeof b, "RECEPTION  %s %s", dabm_blk_name[e->blk], e->label);
	} else if (s->tuned_blk < DABM_NBLK)
		ksnprintf(b, sizeof b, "RECEPTION  %s", dabm_blk_name[s->tuned_blk]);
	else
		ksnprintf(b, sizeof b, "RECEPTION  --");
	ui_text_set(&hrx, b, UI_LAB);
	dabm_fx(d, sizeof d, m->level_db10, 1);
	vset(&ml[0][1], d, on && m->level_db10 > -900, UI_VAL);
	dabm_fx(d, sizeof d, m->snr_db10, 1);
	vset(&ml[1][1], d, on && m->snr_db10 > -900, m->snr_db10 < 60 ? UI_RED : m->snr_db10 < 100 ? UI_AMB : UI_VAL);
	dabm_fx(d, sizeof d, m->mer_db10, 1);
	vset(&ml[2][1], d, on && m->mer_db10 > -900, UI_VAL);
	sci(d, sizeof d, m->ber_pre_e9);
	vset(&ml[3][1], d, on && m->ber_pre_e9 != 0xFFFFFFFFu, UI_VAL);
	sci(d, sizeof d, m->ber_post_e9);
	vset(&ml[4][1], d, on && v && m->ber_post_e9 != 0xFFFFFFFFu, UI_VAL);
	ksnprintf(d, sizeof d, "%u", m->rs_err_min);
	vset(&ml[5][1], d, on && v, m->rs_err_min ? UI_AMB : UI_VAL);
	dabm_fx(d, sizeof d, m->aac_ok_pct10, 1);
	vset(&ml[6][1], d, on && v && m->aac_ok_pct10 != 0xFFFF, m->aac_ok_pct10 < 900 ? UI_RED : m->aac_ok_pct10 < 990 ? UI_AMB : UI_VAL);
	dabm_fx(d, sizeof d, m->fic_ok_pct10, 1);
	vset(&ml[7][1], d, on && m->fic_ok_pct10 != 0xFFFF, m->fic_ok_pct10 < 900 ? UI_RED : m->fic_ok_pct10 < 990 ? UI_AMB : UI_VAL);
	{
		s32 p = (m->freq_off_ppm100 + (m->freq_off_ppm100 < 0 ? -5 : 5)) / 10;
		dabm_fx(b, sizeof b, p, 1);
		ksnprintf(d, sizeof d, "%s%s", p >= 0 ? "+" : "", b);
		vset(&ml[8][1], d, on, UI_VAL);
	}
	if (m->tii_main >= 0)
		ksnprintf(d, sizeof d, "%02u-%02u", (u32)m->tii_main, (u32)m->tii_sub);
	vset(&ml[9][1], d, on && m->tii_main >= 0, UI_VAL);
	const struct dabm_graph *g = dabm_graph();
	if (g->seq != gseq_shown && on) {
		gseq_shown = g->seq;
		ui_scatter_set(&cst, g->pts, g->npts);
		for (int x = 0; x < 336; x++) {                       /* 0 dB — middle, 32 pixels per 4 dB */
			s32 y = 96 - g->chan_db10[x] * 32 / 40;
			ch_val[x] = (u16)(y < 0 ? 0 : y > 191 ? 191 : y);
		}
		ui_spectrum_changed(&chs);
		for (int x = 0; x < 544; x++) {                       /* 0 … −40 dB over 64 pixels */
			s32 y = -g->cir_db10[x] * 63 / 400;
			cir_val[x] = (u16)(y < 0 ? 0 : y > 63 ? 63 : y);
		}
		ui_spectrum_changed(&cir);
	}
	if (on && m->echo_us10 >= 0) {
		char a[12], c[12], e[12];
		dabm_fx(a, sizeof a, m->echo_us10, 1);
		dabm_fx(c, sizeof c, (s32)m->echo_us10 * 2998 / 10000, 1);   /* km = µs × 0.2998 */
		dabm_fx(e, sizeof e, m->echo_db10, 1);
		ksnprintf(b, sizeof b, "%s \xc2\xb5s  %s km  %s dB", a, c, e);
		ui_text_set2(&echo, "ECHO ", UI_LAB, b, UI_VAL);
	} else
		ui_text_set2(&echo, "ECHO ", UI_LAB, on ? "none > -20 dB" : "--", UI_LAB);
}

/* ---------------------------------------------------------------- common */
static int page_built = -1;

void dabm_ui_build(struct ui_sched *s, int page)
{
	sch = s;
	page_built = page;
	if (page == DABM_P_MAIN) main_build();
	else if (page == DABM_P_LIST) list_build();
	else if (page == DABM_P_MEAS) meas_build();
}

void dabm_ui_set(int page, u32 now)
{
	if (page != page_built)
		return;
	if (page == DABM_P_MAIN) main_set(now);
	else if (page == DABM_P_LIST) list_set();
	else if (page == DABM_P_MEAS) meas_set();
}

int dabm_ui_touch(int page, int x, int y)
{
	const struct dabm_status *s = dabm_st();
	if (page != DABM_P_LIST)
		return 0;
	int i = ui_list_hit(&lens, x, y);
	if (i >= 0 && i < s->nens) {
		sel_ens = i;
		lsvc.first = 0;
		cur_shown = 0xFFFFFFFFu;
		return 0;
	}
	i = ui_list_hit(&lsvc, x, y);
	if (i >= 0 && sel_ens >= 0 && i < s->ens[sel_ens].nsvc)
		return dabm_select(sel_ens, i) == 0;              /* audio stays as it was (RF-9) */
	return 0;
}

const char *dabm_ui_b1(int page)
{
	if (page == DABM_P_MAIN) return "< SERV";
	if (page == DABM_P_LIST) return dabm_st()->state == DS_SCAN ? "STOP" : "SCAN";
	return 0;
}
const char *dabm_ui_b2(int page)
{
	if (page == DABM_P_MAIN) return "SERV >";
	if (page == DABM_P_LIST) return "PAGE";
	return 0;
}

int dabm_ui_button(int page, int b)
{
	if (page == DABM_P_MAIN) {
		dabm_service_step(b ? 1 : -1);
		return 1;
	}
	if (page == DABM_P_LIST) {
		if (b == 0) {
			if (dabm_st()->state == DS_SCAN)
				dabm_scan_stop();
			else
				dabm_scan();
		} else
			ui_list_page(&lsvc, 1);
		return 1;
	}
	return 0;
}

void dabm_ui_status(const char **app, const char **state, u16 *col, char *clock6, u16 *ccol)
{
	const struct dabm_status *s = dabm_st();
	*app = "DAB+";
	switch (s->state) {
	case DS_SCAN: *state = "SCANNING"; *col = UI_AMB; break;
	case DS_TUNE: *state = "TUNING"; *col = UI_AMB; break;
	case DS_SYNC: *state = "SYNC"; *col = UI_AMB; break;
	case DS_PLAY: *state = s->audio ? "PLAYING" : "SYNC"; *col = s->audio ? UI_VAL : UI_AMB; break;
	case DS_NOSYNC: *state = "NO SYNC"; *col = UI_AMB; break;
	case DS_ERROR: *state = "ERROR"; *col = UI_RED; break;
	case DS_IDLE: *state = "IDLE"; *col = UI_LAB; break;
	default: *state = "OFF"; *col = UI_LAB; break;
	}
	if (s->has_time) {
		ksnprintf(clock6, 6, "%02u:%02u", s->minute_of_day / 60u, s->minute_of_day % 60u);
		*ccol = UI_VAL;
	} else {
		ksnprintf(clock6, 6, "--:--");
		*ccol = UI_LAB;
	}
}

int dabm_ui_msg(int page, char *b, u32 n, u16 *col)
{
	const struct dabm_status *s = dabm_st();
	if (s->state == DS_ERROR && s->why) {
		ksnprintf(b, n, "%s", s->why);
		*col = UI_RED;
		return 1;
	}
	if (s->state == DS_SCAN) {
		u32 khz = dabm_blk_khz[s->scan_blk < DABM_NBLK ? s->scan_blk : 0];
		ksnprintf(b, n, "SCAN %s %u.%03u MHz  %u/%u  found %u  fs %u.%u MS/s", dabm_blk_name[s->scan_blk], khz / 1000u,
		          khz % 1000u, s->scan_k, s->scan_n, s->nens, s->fs_nom / 1000000u, s->fs_nom / 100000u % 10u);
		*col = UI_AMB;
		return 1;
	}
	if (page == DABM_P_MEAS && s->has_time) {
		s32 h = s->lto_half;
		ksnprintf(b, n, "Clock: %04u-%02u-%02u %02u:%02u local (FIG 0/10, UTC%s%d%s)", s->year, s->month, s->day,
		          s->minute_of_day / 60u, s->minute_of_day % 60u, h < 0 ? "-" : "+", (h < 0 ? -h : h) / 2, (h & 1) ? ":30" : "");
		*col = UI_LAB;
		return 1;
	}
	if (s->why && s->state == DS_IDLE) {
		ksnprintf(b, n, "%s", s->why);
		*col = UI_LAB;
		return 1;
	}
	return 0;
}
