/* RADIO, R6: DAB+ mode — state machine (scan, service selection), frames, work scheduler, PAD, time, measurements.
 * Description and hook-up order — dabm.h. All hardware goes through rfd_* (radio layer) and rf_aud_* (audio, as for FM). */
#include "dabm_int.h"
#include "radio.h"
#include "dab_tab.h"
#include "dab_fft.h"
#include "dab_math.h"
#include "text.h"                      /* common/app/text: DAB charsets 0/6/15 -> UTF-8 with font glyphs (R4-z) */
#include "tii.h"

dab_pipe_t dabm_P;
struct dabm_status dabm_S;
#define P dabm_P
#define S dabm_S
static struct dabm_graph G;

const char *const dabm_blk_name[DABM_NBLK] = {
	"5A", "5B", "5C", "5D", "6A", "6B", "6C", "6D", "7A", "7B", "7C", "7D", "8A", "8B", "8C", "8D", "9A", "9B", "9C", "9D",
	"10A", "10B", "10C", "10D", "11A", "11B", "11C", "11D", "12A", "12B", "12C", "12D", "13A", "13B", "13C", "13D", "13E", "13F" };
const u32 dabm_blk_khz[DABM_NBLK] = {   /* EN 50248 / ETSI TS 101 758, Band III */
	174928, 176640, 178352, 180064, 181936, 183648, 185360, 187072, 188928, 190640, 192352, 194064, 195936, 197648, 199360,
	201072, 202928, 204640, 206352, 208064, 209936, 211648, 213360, 215072, 216928, 218640, 220352, 222064, 223936, 225648,
	227360, 229072, 230784, 232496, 234208, 235776, 237488, 239200 };

#define HW_KHZ       768u               /* half of the DAB bandwidth (fplan2 hw_kind 0.768) */
#define CN_DAB       80                 /* C/N for DAB, dB×10 (fplan2 CN_REQ dab 8) */
#define SLICE_US     1000u              /* a new unit of work — only if less than this has passed since the call started */
#define AU_US        2600u              /* estimate of a faad2 AU on the A7 (dab/pipe: 2.2–3.3 ms) */
#define CLK_GAP_MS   450u               /* CLK0 changes no more often than this (layer: ≤ 5 per 2 s — change storm = stop) */
#define T_STREAM_MS  1500u              /* layer setup (clock change ≤ 100 ms + DDC) */
#define T_EMPTY_MS   300u               /* no null symbol (fold over ≥ 3 frames without a 3 dB dip) */
#define T_SYNC_MS    2000u              /* no FIB with a valid CRC arrived (V6: was 1200 — with a large frequency offset, lock takes 1–3 relocks) */
#define T_FIC_MS     4000u              /* FIC: wait for the full service list no longer than this */
#define T_FIC_STABLE 400u
#define OFDM_ST_FOLD 0                  /* dab_ofdm.c enum { ST_FOLD, ST_NULL, ST_CFO0, ST_PRS, ST_SYM, ST_END } — keep in sync */
#define OFDM_ST_SYM  4

/* ---------------------------------------------------------------- state machine */
enum { J_NONE, J_SCAN, J_PLAY };
enum { SP_PLAN, SP_TUNE, SP_STREAM, SP_SYNC, SP_FIC, SP_NEXT };
enum { PP_TUNE, PP_STREAM, PP_RUN };
static int job, ph;
static u32 t_ph, t_sig, t_clk, sig_last;
static u32 good[DABM_NBLK][(RF_NFS + 31) / 32];
static u32 fs_of[DABM_NBLK];
static u8 order[DABM_NBLK], n_order, plan_k, scan_i, have_clk;
static u32 clk0_at_scan;
/* stream */
static u8 ready, rs_pending, reset_seen;
static u32 want_r2, want_fs_nom, want_sid, t_reset, frames_at;
static u32 t_frames_seen;
/* IQ level */
static float lv_acc;
static u32 lv_n, fcnt, dropped;
/* PAD */
static u8 dls_raw[128], dls_cs;
static int dls_len;
static u8 dlp_tags[4][3];
static int dlp_n;
static u8 jpg_in[2][DAB_MOT_BODY_MAX];
static u32 jpg_len[2];
static u8 jpg_have[2], jpg_cur, jpg_active;
/* time from FIG 0/10 */
static u8 t_last[5];
static u32 t_ref_ms, t_ref_min;
static u16 t_y; static u8 t_mo, t_d;
/* measurements */
static u32 t_meas, t_cpu, cpu_max, au_max;
static u8 want_prs, want_const, chan_pending, const_have;
static float prs_re[DAB_K], prs_im[DAB_K];
static s8 soft_cap[2 * DAB_K];
static float amp_cap[DAB_K];
static float fre[DAB_TU], fim[DAB_TU], wre[DAB_TU], wim[DAB_TU];
static u32 rs_hist[120], rs_hi;
static u32 base_au_err, base_au_dec;

static void set_state(int st, const char *why) { S.state = (u8)st; S.why = why; }
const struct dabm_status *dabm_st(void) { return &S; }
const struct dabm_meas *dabm_meas(void) { return &S.m; }
const struct dabm_graph *dabm_graph(void) { return &G; }

/* ---------------------------------------------------------------- strings */
void dabm_fx(char *b, u32 n, s32 v, int dec)
{
	u32 a = (u32)(v < 0 ? -v : v), d = dec == 2 ? 100u : dec == 1 ? 10u : 1u;
	if (dec)
		ksnprintf(b, n, dec == 2 ? "%s%u.%02u" : "%s%u.%u", v < 0 ? "-" : "", a / d, a % d);
	else
		ksnprintf(b, n, "%s%u", v < 0 ? "-" : "", a);
}

static void utf8_label(char *dst, const u8 *lbl, int n, int cs)
{
	char t[3 * 16 + 1];
	int k = dab_text_to_ui(cs, lbl, n, t, sizeof t);
	while (k > 0 && t[k - 1] == ' ')
		k--;
	t[k] = 0;
	for (int i = 0; i <= k && i < DABM_LBL - 1; i++)
		dst[i] = t[i];
	dst[DABM_LBL - 1] = 0;
}

/* ---------------------------------------------------------------- PAD (path callbacks: cheap) */
static int char_off(int ci)                 /* DLS character number -> byte offset (charsets: 0/4 — byte, 6 — UCS-2, 15 — UTF-8) */
{
	if (dls_cs == 6)
		return 2 * ci;
	if (dls_cs != 15)
		return ci;
	int o = 0;
	for (int k = 0; k < ci && o < dls_len; k++) {
		o++;
		while (o < dls_len && (dls_raw[o] & 0xC0) == 0x80)
			o++;
	}
	return o;
}

static void dlp_apply(void)
{
	char *dst;
	S.artist[0] = S.title[0] = 0;
	for (int i = 0; i < dlp_n; i++) {
		int ty = dlp_tags[i][0], st = dlp_tags[i][1], ln = dlp_tags[i][2] + 1;
		if (ty == 1) dst = S.title;              /* TS 102 980 table 3: 1 ITEM.TITLE, 4 ITEM.ARTIST */
		else if (ty == 4) dst = S.artist;
		else continue;
		int a = char_off(st), b = char_off(st + ln);
		if (a >= dls_len || b > dls_len || b <= a)
			continue;
		char t[3 * 128 + 1];
		int k = dab_text_to_ui(dls_cs, dls_raw + a, b - a, t, sizeof t);
		int m = 0;
		for (; m < k && m < (int)sizeof S.artist - 1; m++)
			dst[m] = t[m];
		dst[m] = 0;
	}
	S.dlp_seq++;
}

static void on_dls(void *ctx, const uint8_t *raw, int len, int cs)
{
	(void)ctx;
	if (len > 128) len = 128;
	for (int i = 0; i < len; i++)
		dls_raw[i] = raw[i];
	dls_len = len;
	dls_cs = (u8)cs;
	int k = dab_text_to_ui(cs, raw, len, S.dls, sizeof S.dls);
	S.dls[k < DABM_DLS ? k : DABM_DLS - 1] = 0;
	S.dls_seq++;
	if (dlp_n)
		dlp_apply();
}

static void on_dlplus(void *ctx, const uint8_t (*tags)[3], int n)
{
	(void)ctx;
	dlp_n = n > 4 ? 4 : n;
	for (int i = 0; i < dlp_n; i++)
		for (int j = 0; j < 3; j++)
			dlp_tags[i][j] = tags[i][j];
	if (dls_len)
		dlp_apply();
}

static void on_slide(void *ctx, const char *name, int ctype, int csub, const uint8_t *data, int len)
{
	(void)ctx;
	int k = 0;
	for (; name && name[k] && k < (int)sizeof S.slide_name - 1; k++)
		S.slide_name[k] = name[k];
	S.slide_name[k] = 0;
	if (ctype != 2 || csub != 1 || len <= 0 || len > DAB_MOT_BODY_MAX) {   /* MOT: 2 — image, 1 — JFIF; PNG (3) is not shown */
		S.slides_bad++;
		return;
	}
	int b = jpg_active ? jpg_cur ^ 1 : jpg_cur;     /* decoding in progress — into the other buffer (the last pending one is replaced) */
	for (int i = 0; i < len; i++)
		jpg_in[b][i] = data[i];
	jpg_len[b] = (u32)len;
	jpg_have[b] = 1;
}

/* ---------------------------------------------------------------- time from FIG 0/10 */
static int mdays(int y, int m)
{
	static const u8 d[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
	return m == 2 && (y % 4 == 0 && (y % 100 || y % 400 == 0)) ? 29 : d[(m - 1) % 12];
}

static void on_ens(void *ctx, const dab_ens_t *e)
{
	(void)ctx;
	if (!e->has_time || !e->year)
		return;
	u8 cur[5] = { e->day, e->hour, e->minute, e->second, (u8)(e->ms >> 2) };
	int same = 1;
	for (int i = 0; i < 5; i++)
		same &= cur[i] == t_last[i];
	if (same && S.has_time)
		return;
	for (int i = 0; i < 5; i++)
		t_last[i] = cur[i];
	s32 m = (s32)e->hour * 60 + e->minute + e->lto_half * 30;
	int y = e->year, mo = e->month, d = e->day;
	if (m < 0) {
		m += 1440;
		if (--d < 1) { if (--mo < 1) { mo = 12; y--; } d = mdays(y, mo); }
	} else if (m >= 1440) {
		m -= 1440;
		if (++d > mdays(y, mo)) { d = 1; if (++mo > 12) { mo = 1; y++; } }
	}
	t_ref_min = (u32)m;
	t_ref_ms = time_ms() - (u32)e->second * 1000u - e->ms;
	t_y = (u16)y; t_mo = (u8)mo; t_d = (u8)d;
	S.lto_half = e->lto_half;
	S.has_time = 1;
}

static void time_tick(u32 now)
{
	if (!S.has_time)
		return;
	u32 m = t_ref_min + (now - t_ref_ms) / 60000u;
	S.minute_of_day = (u16)(m % 1440u);
	S.year = t_y; S.month = t_mo; S.day = t_d;       /* date — from the last FIG 0/10 (day change — with the next one) */
}

/* ---------------------------------------------------------------- frame input */
void dabm_frame(const u8 *f, u32 len)
{
	if (!ready) {
		dropped++;                                /* stream not set up yet (resampling for the new fs) — not needed */
		return;
	}
	dab_pipe_frame(&P, f, len);
	if ((++fcnt & 7) == 0 && len >= 16 + 4 * 256) {   /* IQ level: 256 samples of every 8th frame */
		const int16_t *x = (const int16_t *)(const void *)(f + 16);
		float s = 0;
		for (int i = 0; i < 512; i++)
			s += (float)x[i] * (float)x[i];
		lv_acc += s * (1.0f / 256.0f);
		lv_n++;
	}
}

static s16 level_db10(void)
{
	if (!lv_n || lv_acc <= 0)
		return -999;
	float p = lv_acc / (float)lv_n / (32768.0f * 32768.0f);
	return (s16)(100.0f * dab_log10f(p));
}

/* ---------------------------------------------------------------- stream */
static u32 udiff(u32 a, u32 b) { return a > b ? a - b : b - a; }

static void stream_setup(u32 fs_ach)       /* the stream is running: path set to the achieved fs (resampling — a separate unit) */
{
	S.fs_ach = fs_ach;
	S.fs_nom = want_fs_nom;
	S.r2 = (u8)want_r2;
	S.s = (u8)dp_s_for_r2((int)want_r2);
	/* "same fs?" — achieved values are compared with a 1 ppm tolerance (V1: ms5351 gives 949 999 970 instead of 950 000 000) */
	if ((int)want_r2 != P.cfg.r2 || (u64)udiff(fs_ach, P.cfg.fs_hz) * 1000000u > (u64)fs_ach)
		rs_pending = 1;
	else {
		dab_pipe_retune(&P);
		ready = 1;
	}
	reset_seen = 0;
	lv_acc = 0;
	lv_n = 0;
}

static int tune(u32 f_khz, u32 fs_nom, u32 now)   /* -> 0 accepted, 1 wait for the clock-change window, < 0 refused */
{
	u32 r2 = (u32)dp_r2_for_fs(fs_nom), s = (u32)dp_s_for_r2((int)r2);
	int need_clk = fs_nom != S.fs_nom;           /* grid nominals are whole multiples of 0.5 MS/s: exact comparison is valid */
	if (need_clk && have_clk && now - t_clk < CLK_GAP_MS)
		return 1;
	ready = 0;
	rs_pending = 0;
	int r = rfd_tune(f_khz * 1000u, fs_nom, r2, s);
	if (r < 0)
		return r;
	if (need_clk) {
		t_clk = now;
		have_clk = 1;
	}
	want_r2 = r2;
	want_fs_nom = fs_nom;
	S.f_hz = f_khz * 1000u;
	S.tuned_blk = 0xFF;
	S.sync = 0;
	return 0;
}

/* ---------------------------------------------------------------- scan plan: fs per block (fplan2), groups by fs */
static void plan_block(int b)
{
	static s32 rise[RF_NFS];
	u32 fsmax = rfd_fs_max(), n = 0;
	s32 best = 10000;
	for (u32 w = 0; w < (RF_NFS + 31) / 32; w++)
		good[b][w] = 0;
	for (u32 i = 0; i < RF_NFS; i++) {
		u32 fs = RF_FS_MIN + i * RF_FS_STEP;
		if (fs > fsmax)
			break;
		rise[i] = RF_FS_RX_OK(fs) ? fp2_rise_db10(dabm_blk_khz[b], HW_KHZ, fs) : 10000;   /* noise-floor rise in the block band over the ADC noise, dB×10; V5b: only fs with bus receive settings */
		if (rise[i] < best)
			best = rise[i];
		n = i + 1;
	}
	if (best >= 10000)
		return;                                   /* no usable fs (self-aliasing everywhere) — the block is skipped */
	s32 lim = best > 10 ? best + 10 : 10;         /* usable: rise ≤ 1 dB, otherwise no worse than the best by 1 dB */
	for (u32 i = 0; i < n; i++)
		if (rise[i] <= lim)
			good[b][i >> 5] |= 1u << (i & 31);
}

static int gbit(int b, u32 i) { return (good[b][i >> 5] >> (i & 31)) & 1; }

static void plan_groups(void)               /* greedy cover: the fs usable for the largest number of remaining blocks */
{
	u8 done[DABM_NBLK];
	u32 cur = S.fs_nom, ng = 0;
	n_order = 0;
	for (int b = 0; b < DABM_NBLK; b++) {
		int any = 0;
		for (u32 w = 0; w < (RF_NFS + 31) / 32; w++)
			any |= good[b][w] != 0;
		done[b] = (u8)!any;
	}
	for (;;) {
		int bi = -1, bc = 0;
		for (int i = RF_NFS - 1; i >= 0; i--) {   /* tie — the current fs (no clock change), otherwise the larger one */
			int c = 0;
			for (int b = 0; b < DABM_NBLK; b++)
				c += !done[b] && gbit(b, (u32)i);
			u32 fs = RF_FS_MIN + (u32)i * RF_FS_STEP;
			if (c > bc || (c && c == bc && fs == cur)) {
				bc = c;
				bi = i;
			}
		}
		if (bi < 0)
			break;
		u32 fs = RF_FS_MIN + (u32)bi * RF_FS_STEP;
		for (int b = 0; b < DABM_NBLK; b++)
			if (!done[b] && gbit(b, (u32)bi)) {
				done[b] = 1;
				order[n_order++] = (u8)b;
				fs_of[b] = fs;
			}
		cur = fs;
		ng++;
	}
	S.scan_groups = (u8)ng;
}

/* ---------------------------------------------------------------- ensemble -> table */
static int ens_sig(const dab_ens_t *e, int *complete)
{
	int sig = e->nsvc * 7 + e->has_label, ok = e->has_label && e->nsvc > 0;
	for (int i = 0; i < e->nsvc; i++) {
		const dab_service_t *s = &e->svc[i];
		sig += s->has_label * 3 + s->has_comp * 5;
		if (!s->has_label || !s->has_comp)
			ok = 0;
		else if (s->ncomp && s->comp[0].tmid == 0 && !e->subch[s->comp[0].subch & 63].used)
			ok = 0;
	}
	*complete = ok;
	return sig;
}

static const dab_comp_t *primary(const dab_service_t *s)
{
	for (int c = 0; c < s->ncomp; c++)
		if (s->comp[c].ps)
			return &s->comp[c];
	return s->ncomp ? &s->comp[0] : 0;
}

static void ens_store(int blk)
{
	const dab_ens_t *e = &P.rx.ens;
	struct dabm_ens *d = 0;
	for (int i = 0; i < S.nens; i++)
		if (S.ens[i].blk == blk)
			d = &S.ens[i];
	if (!d) {
		if (S.nens >= DABM_MAX_ENS)
			return;
		d = &S.ens[S.nens++];
	}
	d->blk = (u8)blk;
	d->eid = e->eid;
	utf8_label(d->label, e->label, 16, e->label_charset);
	d->level_db10 = level_db10();
	float snr = dab_ofdm_snr_db(&P.rx.ofdm);
	d->snr_db10 = (s16)(snr * 10.0f);
	d->fs_nom = want_fs_nom;
	d->nsvc = 0;
	for (int i = 0; i < e->nsvc && d->nsvc < DABM_MAX_SVC; i++) {
		const dab_service_t *s = &e->svc[i];
		const dab_comp_t *c = primary(s);
		if (!c || c->tmid != 0)
			continue;                             /* audio only (TMId 0); data/packets are not listed */
		struct dabm_svc *v = &d->svc[d->nsvc++];
		const dab_subch_t *sc = &e->subch[c->subch & 63];
		v->sid = s->sid;
		utf8_label(v->label, s->label, 16, s->charset);
		v->dabplus = c->ty == 63;
		v->pty = s->pty;
		v->subch = c->subch;
		v->eep = sc->eep;
		v->opt = sc->opt;
		v->level = sc->level;
		v->rate = sc->rate;
		v->start = sc->start;
		v->size = sc->size;
	}
}

/* ---------------------------------------------------------------- scan */
int dabm_scan(void)
{
	if (job == J_SCAN)
		return 0;
	rf_aud_mute();                               /* RF-9: a scan turns audio off (smooth ramp-down — rf_aud) */
	S.nens = 0;
	S.cur_ens = S.cur_svc = -1;
	want_sid = 0;
	plan_k = 0;
	scan_i = 0;
	clk0_at_scan = rfd_clk_changes();
	job = J_SCAN;
	ph = SP_PLAN;
	S.scan_k = 0;
	S.scan_n = DABM_NBLK;
	set_state(DS_SCAN, 0);
	return 0;
}

static void scan_end(const char *why)
{
	rfd_stop();
	ready = 0;
	S.tuned_blk = 0xFF;
	S.sync = 0;
	S.scanned = 1;
	S.scan_t_ms = time_ms();
	time_tick(S.scan_t_ms);
	S.scan_min = S.has_time ? S.minute_of_day : 0xFFFFu;
	S.scan_clk0 = rfd_clk_changes() - clk0_at_scan;
	job = J_NONE;
	set_state(DS_IDLE, why);
}

void dabm_scan_stop(void)
{
	if (job == J_SCAN)
		scan_end("scan stopped");
}

/* V6: the result of each scan block goes to the link log (on the device there was "0 ensembles" without a single line: impossible to tell empty, no
 * lock or no FIB). Integers: OFDM frames, relocks, frequency offset (Hz), null-symbol dip (dB ×10) */
void link_log(const char *s);
static u32 t_refobs;
static void scan_log(int b, const char *what)
{
	char t[112];
	const dab_ofdm_stat_t *o = &P.rx.ofdm.st;
	ksnprintf(t, sizeof t, "dab scan: %u kHz, fs %u kHz: %s; frames %u, resync %u, cfo %d Hz, null x10 %d", dabm_blk_khz[b], S.fs_nom / 1000u,
	          what, o->frames, o->resync, (s32)o->cfo_hz, (s32)(o->depth_db * 10.0f));
	link_log(t);
}
static void scan_ctl(u32 now)
{
	int b = scan_i < n_order ? order[scan_i] : 0, complete;
	u32 fsa;
	switch (ph) {
	case SP_PLAN:
		return;                                   /* the plan — in units of work (unit) */
	case SP_TUNE: {
		if (scan_i >= n_order) {
			scan_end(0);
			return;
		}
		S.scan_k = (u8)(scan_i + 1);
		S.scan_n = n_order;
		S.scan_blk = (u8)b;
		int r = tune(dabm_blk_khz[b], fs_of[b], now);
		if (r == 1)
			return;
		if (r < 0) {
			scan_end("tune refused by the radio layer (clock budget / limits)");
			set_state(DS_ERROR, "DAB scan: tune refused by the radio layer");
			return;
		}
		ph = SP_STREAM;
		t_ph = now;
		return;
	}
	case SP_STREAM: {
		int r = rfd_state(&fsa);
		if (r < 0 || (r == 0 && now - t_ph > T_STREAM_MS)) {
			scan_end(0);
			set_state(DS_ERROR, "DAB scan: radio layer did not start the stream");
			return;
		}
		if (r == 1) {
			stream_setup(fsa);
			S.tuned_blk = (u8)b;
			ph = SP_SYNC;
			t_ph = now;
		}
		return;
	}
	case SP_SYNC:
		if (!reset_seen) {
			t_ph = now;
			return;
		}
		if (P.rx.fic.fib_ok) {
			ph = SP_FIC;
			t_ph = t_sig = now;
			sig_last = 0xFFFFFFFFu;
		} else if (P.rx.ofdm.state == OFDM_ST_FOLD && P.rx.ofdm.fold_target >= 3 && now - t_ph >= T_EMPTY_MS) {
			if (P.rx.ofdm.st.frames)              /* log only blocks with at least one frame (empty ones are 30 or more) */
				scan_log(b, "lost (no null symbol)");
			ph = SP_NEXT;                         /* empty: no null-symbol dip */
		} else if (now - t_ph > T_SYNC_MS) {
			scan_log(b, "NO FIB (frames without a valid FIB CRC)");
			ph = SP_NEXT;                         /* frames present, no FIB */
		}
		return;
	case SP_FIC: {
		u32 sg = (u32)ens_sig(&P.rx.ens, &complete);
		if (sg != sig_last) {
			sig_last = sg;
			t_sig = now;
		}
		if ((complete && now - t_sig >= T_FIC_STABLE) || now - t_ph > T_FIC_MS) {
			ens_store(b);
			scan_log(b, complete ? "ENSEMBLE" : "ensemble (service list incomplete)");
			rf_ref_obs(dabm_blk_khz[b] * 1000u, (s32)P.rx.ofdm.st.cfo_hz, 1);   /* V6: ensemble frequency offset -> reference correction */
			ph = SP_NEXT;
		}
		return;
	}
	default:
		scan_i++;
		ph = SP_TUNE;
		return;
	}
}

/* ---------------------------------------------------------------- service */
static void pad_clear(void)
{
	S.dls[0] = S.artist[0] = S.title[0] = 0;
	dls_len = 0;
	dlp_n = 0;
	S.dls_seq++;
	S.dlp_seq++;
	S.slide = 0;
	S.slide_w = S.slide_h = 0;
	S.slide_seq++;
	S.slide_name[0] = 0;
	jpg_have[0] = jpg_have[1] = 0;
	jpg_active = 0;
}

int dabm_select(int e, int s)
{
	if (e < 0 || e >= S.nens || s < 0 || s >= S.ens[e].nsvc)
		return -1;
	const struct dabm_svc *v = &S.ens[e].svc[s];
	if (!v->dabplus) {
		S.why = "DAB (MP2) service: not supported, DAB+ only";
		return -2;
	}
	if (job == J_SCAN)
		scan_end(0);
	S.cur_ens = (s8)e;
	S.cur_svc = (s8)s;
	want_sid = v->sid;
	pad_clear();
	base_au_err = P.st.au_err;
	base_au_dec = P.st.au_dec;
	u32 fsa;
	if (S.tuned_blk == S.ens[e].blk && ready && rfd_state(&fsa) == 1) {
		dab_pipe_select(&P, want_sid);           /* same block: no retuning (audio after ≈ 0.5 s) */
		job = J_PLAY;
		ph = PP_RUN;
		t_reset = time_ms();
		frames_at = P.rx.ofdm.st.frames;
		set_state(DS_SYNC, 0);
	} else {
		job = J_PLAY;
		ph = PP_TUNE;
		set_state(DS_TUNE, 0);
	}
	return 0;
}

int dabm_service_step(int dir)
{
	if (S.cur_ens < 0)
		return -1;
	const struct dabm_ens *e = &S.ens[(int)S.cur_ens];
	int k = S.cur_svc;
	for (int n = 0; n < e->nsvc; n++) {
		k = (k + (dir > 0 ? 1 : e->nsvc - 1)) % e->nsvc;
		if (e->svc[k].dabplus)
			return dabm_select(S.cur_ens, k);
	}
	return -1;
}

static void play_ctl(u32 now)
{
	const struct dabm_ens *e = &S.ens[(int)S.cur_ens];
	u32 fsa;
	switch (ph) {
	case PP_TUNE: {
		s16 mg, cni;
		int known;
		u32 khz = dabm_blk_khz[e->blk];
		u32 fs = fp2_best(khz, HW_KHZ, CN_DAB, S.fs_nom, rfd_fs_max(), &mg, &cni, &known);   /* tie within ±1 dB — the current one */
		if (!fs)
			fs = e->fs_nom;
		int r = tune(khz, fs, now);
		if (r == 1)
			return;
		if (r < 0) {
			job = J_NONE;
			set_state(DS_ERROR, "DAB: tune refused by the radio layer");
			return;
		}
		ph = PP_STREAM;
		t_ph = now;
		return;
	}
	case PP_STREAM: {
		int r = rfd_state(&fsa);
		if (r < 0 || (r == 0 && now - t_ph > T_STREAM_MS)) {
			job = J_NONE;
			set_state(DS_ERROR, "DAB: radio layer did not start the stream");
			return;
		}
		if (r == 1) {
			stream_setup(fsa);
			dab_pipe_select(&P, want_sid);       /* waits for the FIC of the new lock (want_sid survives the reset) */
			S.tuned_blk = e->blk;
			ph = PP_RUN;
			t_reset = now;
			frames_at = P.rx.ofdm.st.frames;
			set_state(DS_SYNC, 0);
		}
		return;
	}
	default: {
		int r = rfd_state(&fsa);
		if (r < 0) {
			job = J_NONE;
			ready = 0;
			set_state(DS_ERROR, "DAB: stream stopped by the radio layer");
			return;
		}
		if (P.rx.ofdm.st.frames != frames_at) {
			frames_at = P.rx.ofdm.st.frames;
			t_frames_seen = now;
			S.sync = 1;
			if (P.rx.fic.fib_ok && now - t_refobs > 5000u && now - t_reset > 3000u) {   /* V6: reference correction from the received ensemble */
				t_refobs = now;
				rf_ref_obs(dabm_blk_khz[S.tuned_blk < DABM_NBLK ? S.tuned_blk : 0] * 1000u, (s32)P.rx.ofdm.st.cfo_hz, 1);
			}
		} else if (now - t_frames_seen > 1000u)
			S.sync = 0;
		if (S.sync)
			set_state(DS_PLAY, 0);
		else if (now - t_reset > 2000u)
			set_state(DS_NOSYNC, 0);
		return;
	}
	}
}

/* ---------------------------------------------------------------- measurements */
/* TII — common/app/text/tii.c (EN 300 401 §14.8, table 26; on recording 7B — SubId 7, MainId 6) from the accumulated power
 * of the null-symbol carriers (null_acc dab/c, KIDX order); threshold 10 dB. Called every 0.5 s (float in software in tii.c). */
static void tii_find(void)
{
	/* ⚠ dab/c computes the null-symbol spectrum WITHOUT CFO correction (load(…, nco = 0)): carrier k lies in bin k + round(CFO/1 kHz).
	  * On the Pluto recording CFO is +115 Hz — no shift; on the device a ±10 ppm crystal gives ±2 kHz = ±2 carriers (SubId would be off by 1) —
	  * the shift is removed here (model: crystal +10 ppm, CFO −1 790 Hz -> −2 carriers). */
	static float pw[DAB_K];
	tii_hit_t h[4];
	const float *na = P.rx.ofdm.null_acc;
	double c = P.rx.ofdm.st.cfo_hz / 1000.0;
	int sh = (int)(c < 0 ? c - 0.5 : c + 0.5);
	for (int i = 0; i < DAB_K; i++) {
		int k = tii_i_to_k(i) + sh;
		pw[i] = k >= -768 && k <= 768 && k ? na[tii_k_to_i(k)] : 0.0f;
	}
	int n = tii_decode(pw, 10.0f, h, 4);
	S.m.tii_main = S.m.tii_sub = -1;
	if (n > 0 && h[0].main_id >= 0) {
		S.m.tii_main = (s16)h[0].main_id;
		S.m.tii_sub = (s16)h[0].sub_id;
	}
}

static void chan_compute(void)              /* frequency response from the PRS and impulse response (IFFT), echo */
{
	double tot = 0;
	for (int n = 0; n < DAB_TU; n++)
		fre[n] = fim[n] = 0;
	for (int i = 0; i < DAB_K; i++) {
		float a = prs_re[i], c = prs_im[i], hr, hi;
		int ph = dab_prs_ph[i];                      /* H = Y·j^-ph (as cir_peak in dab/c) */
		if (ph == 0) { hr = a; hi = c; } else if (ph == 1) { hr = c; hi = -a; } else if (ph == 2) { hr = -a; hi = -c; } else { hr = -c; hi = a; }
		int b = dab_kidx_bin(i);
		fre[b] = hr;
		fim[b] = -hi;                                /* FFT(conj H) — same magnitude as IFFT(H) */
		prs_re[i] = hr * hr + hi * hi;
		tot += prs_re[i];
	}
	float mean = (float)(tot / DAB_K) + 1e-30f;
	for (int x = 0; x < 336; x++) {
		int i0 = x * DAB_K / 336, i1 = (x + 1) * DAB_K / 336;
		float s = 0;
		for (int i = i0; i < i1; i++)
			s += prs_re[i];
		s /= (float)(i1 - i0);
		G.chan_db10[x] = (s16)(100.0f * dab_log10f(s / mean + 1e-12f));
	}
	dab_fft2048(fre, fim, wre, wim);
	float mx = 0;
	int im = 0;
	for (int n = 0; n < DAB_TU; n++) {
		wre[n] = fre[n] * fre[n] + fim[n] * fim[n];
		if (wre[n] > mx) { mx = wre[n]; im = n; }
	}
	mx += 1e-30f;
	int n0 = im < DAB_TU / 2 ? im : im - DAB_TU;          /* main path (≈ 0 after timing correction) */
	int org = n0 > 0 && n0 < 32 ? 0 : n0;                  /* scale origin: 0 if the main path is close */
	for (int x = 0; x < 544; x++) {
		float v = wre[(org + x) & (DAB_TU - 1)] / mx;
		G.cir_db10[x] = (s16)(100.0f * dab_log10f(v + 1e-6f));
	}
	float e2 = 0;
	int ie = -1;
	for (int d = 6; d < 544; d++) {                        /* echo: the largest after the main one (±6 samples — the main one itself) */
		float v = wre[(n0 + d) & (DAB_TU - 1)];
		if (v > e2) { e2 = v; ie = d; }
	}
	if (ie > 0 && e2 / mx > 0.01f) {                       /* > −20 dB */
		S.m.echo_us10 = (s16)(ie * 10000 / 2048);
		S.m.echo_db10 = (s16)(100.0f * dab_log10f(e2 / mx));
	} else
		S.m.echo_us10 = S.m.echo_db10 = -1;
	G.seq++;
}

static void const_compute(void)
{
	/* soft bits = q·k (weight |H|² kept) -> the point is divided by the mean |q| of its carrier (amp dab/c), as for MER:
	  * clouds around (±1 ± j)/√2, 45 pixels from the centre */
	float ms = 0, ma = 0;
	for (int i = 0; i < DAB_K; i++) {
		float r = soft_cap[i], q = soft_cap[i + DAB_K];
		ms += dab_sqrtf(r * r + q * q);
		ma += amp_cap[i];
	}
	int n = 0;
	if (ms <= 0 || ma <= 0)
		return;
	for (int i = 0; i < DAB_K; i++) {
		float den = ms / DAB_K * (amp_cap[i] / (ma / DAB_K)) + 1e-6f, k = 64.0f / den;
		int x = 96 + (int)(soft_cap[i] * k), y = 96 - (int)(soft_cap[i + DAB_K] * k);
		if (x < 0 || x > 191 || y < 0 || y > 191)
			continue;
		G.pts[n++] = (u16)(y << 8 | x);
	}
	G.npts = (u16)n;
	G.seq++;
}

static u32 ber_e9(u32 err, u32 bits) { return bits ? (u32)((u64)err * 1000000000ull / bits) : 0xFFFFFFFFu; }

static void meas_update(u32 now)
{
	dab_pipe_status_t st;
	dab_pipe_status(&P, &st);
	struct dabm_meas *m = &S.m;
	const dab_msc_stat_t *ms = &P.rx.msc.st;
	m->level_db10 = level_db10();
	m->snr_db10 = st.sync_frames ? (s16)(st.snr_db * 10.0f) : -999;
	m->mer_db10 = st.sync_frames ? (s16)(dab_ofdm_mer_db(&P.rx.ofdm) * 10.0f) : -999;
	m->ber_pre_e9 = ms->previt_bits ? ber_e9(ms->previt_err, ms->previt_bits) : ber_e9(P.rx.fic.previt_err, P.rx.fic.previt_bits);
	m->ber_post_e9 = ms->rs_cw ? ber_e9(ms->rs_corr_bytes, ms->rs_cw * 120u * 8u) : 0xFFFFFFFFu;   /* 🟡 RS-corrected bytes ≈ bits */
	rs_hist[rs_hi++ % 120] = ms->rs_fail_cw;
	{
		u32 old = rs_hi > 120 ? rs_hist[rs_hi % 120] : rs_hist[0];
		m->rs_err_min = ms->rs_fail_cw - old;           /* 120 measurements of 0.5 s each */
	}
	u32 derr = st.au_err - base_au_err;
	m->aac_ok_pct10 = ms->au_total ? (u16)((ms->au_crc_ok > derr ? ms->au_crc_ok - derr : 0) * 1000u / ms->au_total) : 0xFFFF;
	m->fic_ok_pct10 = P.rx.fic.fib_total ? (u16)(P.rx.fic.fib_ok * 1000u / P.rx.fic.fib_total) : 0xFFFF;
	m->cfo_hz = (s16)st.cfo_hz;
	m->freq_off_ppm100 = S.f_hz ? (s32)((double)st.cfo_hz * 1e8 / (double)S.f_hz) : 0;
	m->sco_ppm100 = (s32)(st.sco_ppm * 100.0f);
	m->frames = st.sync_frames;
	m->resync = st.resync;
	m->au_dec = st.au_dec - base_au_dec;
	m->au_err = derr;
	m->au_crc_ok = ms->au_crc_ok;
	m->au_total = ms->au_total;
	m->rs_fail = ms->rs_fail_cw;
	m->ring_drop = st.ring_drop;
	m->lost_blocks = st.lost_blocks;
	m->sat_frames = st.sat_frames;
	m->aac_rate_khz = (u16)(st.rate / 1000u);
	m->aac_ch = st.ch;
	m->aac_sbr = st.sbr;
	m->aac_ps = st.ps;
	m->under = rf_aud_st()->under;
	S.audio = st.audio;
	if (st.sync_frames > 2)
		tii_find();
	if (const_have) {
		const_compute();
		const_have = 0;
	}
	want_prs = want_const = 1;
	(void)now;
}

/* ---------------------------------------------------------------- work: one unit */
static void capture(void)                   /* after an OFDM event: PRS (for the response/CIR) or a symbol (constellation) */
{
	const dab_ofdm_t *o = &P.rx.ofdm;
	if (o->state != OFDM_ST_SYM)
		return;
	if (want_prs && o->l == 2) {                 /* a PRS event was just delivered: the PRS spectrum (corrected) in yre[ycur] */
		for (int i = 0; i < DAB_K; i++) {
			prs_re[i] = o->yre[o->ycur][i];
			prs_im[i] = o->yim[o->ycur][i];
		}
		want_prs = 0;
		chan_pending = 1;
	} else if (want_const && o->l > 2) {         /* a symbol was just delivered: D-QPSK soft bits */
		for (int i = 0; i < 2 * DAB_K; i++)
			soft_cap[i] = o->soft[i];
		for (int i = 0; i < DAB_K; i++)
			amp_cap[i] = o->amp[i];
		want_const = 0;
		const_have = 1;
	}
}

static int own_unit(u32 now)                /* own units (≤ ≈ 1.5 ms each) -> 1 done */
{
	if (rs_pending) {                            /* new fs/R2: resampling FIR for the ACHIEVED fs (≈ 2 M instructions) */
		P.cfg.fs_hz = S.fs_ach;
		P.cfg.r2 = (int)want_r2;
		dp_rs_init(&P.rs, S.fs_ach, (int)want_r2);
		dab_pipe_retune(&P);
		rs_pending = 0;
		ready = 1;
		return 1;
	}
	if (job == J_SCAN && ph == SP_PLAN) {
		if (plan_k < DABM_NBLK)
			plan_block(plan_k++);
		else {
			plan_groups();
			ph = SP_TUNE;
		}
		return 1;
	}
	if (now - t_meas >= 500u && ready) {
		t_meas = now;
		meas_update(now);
		return 1;
	}
	if (chan_pending) {
		chan_pending = 0;
		chan_compute();
		return 1;
	}
	if (jpg_active) {
		int r = dabm_jpg_step();
		if (r <= 0) {
			jpg_active = 0;
			if (r == 0) {
				S.slide = dabm_jpg_out(&S.slide_w, &S.slide_h);
				S.slide_seq++;
			} else
				S.slides_bad++;
		}
		return 1;
	}
	for (int k = 0; k < 2; k++) {
		int b = jpg_cur ^ k;
		if (jpg_have[b]) {
			jpg_have[b] = 0;
			jpg_cur = (u8)b;
			if (dabm_jpg_start(jpg_in[b], jpg_len[b]) == 0)
				jpg_active = 1;
			else
				S.slides_bad++;
			return 1;
		}
	}
	return 0;
}

void dabm_step(u32 now)
{
	u32 t0 = time_us(), el;
	rfd_poll();
	if (job == J_SCAN)
		scan_ctl(now);
	else if (job == J_PLAY)
		play_ctl(now);
	time_tick(now);
	for (int n = 0;; n++) {
		el = time_us() - t0;
		if (n && el >= SLICE_US)
			break;
		if (ready && P.qh != P.qt && n && el + AU_US > SLICE_US + 1000u)
			break;                                /* AU — at the start of the next call (a call ≤ ≈ 2 ms or one AU) */
		int w = DP_W_IDLE;
		if (ready && !rs_pending) {
			u32 ta = time_us();
			w = dab_pipe_work(&P);
			if (w == DP_W_AAC) {
				u32 d = time_us() - ta;
				if (d > au_max) au_max = d;
			} else if (w == DP_W_DAB)
				capture();
			else if (w == DP_W_RESET) {
				reset_seen = 1;
				base_au_err = P.st.au_err;
				base_au_dec = P.st.au_dec;
			}
		}
		if (w == DP_W_IDLE && !own_unit(now))
			break;
		rfd_poll();                               /* CSI ring — after every unit */
	}
	dabm_aud_pump(now, job == J_PLAY && ph == PP_RUN);
	el = time_us() - t0;
	if (el > cpu_max)
		cpu_max = el;
	if (now - t_cpu >= 1000u) {
		t_cpu = now;
		S.m.cpu_max_us = (u16)(cpu_max > 65535 ? 65535 : cpu_max);
		S.m.au_max_us = (u16)(au_max > 65535 ? 65535 : au_max);
		cpu_max = au_max = 0;
	}
}

/* ---------------------------------------------------------------- enter / exit */
void dabm_init(void)
{
	dab_pipe_cfg_t c = { .fs_hz = 840000000u, .r2 = 0, .sco_track = 1, .aud_ff = 1, .ctx = 0, .on_ens = on_ens,
	                     .pad = { 0, on_dls, on_dlplus, on_slide } };
	u8 *z = (u8 *)&S;
	for (u32 i = 0; i < sizeof S; i++)
		z[i] = 0;
	dab_pipe_init(&P, &c);                       /* ≈ 11 M instructions: once on entering the mode */
	S.cur_ens = S.cur_svc = -1;
	S.tuned_blk = 0xFF;
	S.m.tii_main = S.m.tii_sub = -1;
	S.m.echo_us10 = S.m.echo_db10 = -1;
	job = J_NONE;
	ready = rs_pending = 0;
	have_clk = 0;
	dabm_aud_reset();
	set_state(DS_IDLE, 0);
}

void dabm_exit(void)
{
	rfd_stop();
	ready = 0;
	job = J_NONE;
	S.tuned_blk = 0xFF;
	set_state(DS_OFF, 0);
}
