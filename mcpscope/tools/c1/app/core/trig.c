/* Trigger settings (trig.h, docs/45 §0.3a, docs/53 §6). */
#include "hw.h"
#include "proto.h"
#include "fpga_bus.h"
#include "fpga_cmds.h"
#include "analog.h"
#include "trig.h"
#include "fpga_map.h"
#include "fpga_map_trig.h"

#if __has_include("cal.h")
#include "cal.h"
/* weak: the core still links without the calibration module (then levels only in codes) */
extern const struct cal_sc_entry *cal_scale(u32 channel, u32 vdiv_idx) __attribute__((weak));
#define HAVE_CAL 1
#else
#define HAVE_CAL 0
#endif

#define R8_LEVEL 0x70                   /* scope8: comparator threshold, code (scope8.v:125, 315) */
#define R8_DONE  0x0A
#define R8_HIT   0x18
#define R8_ADDR  0x14                   /* trigger word from the oldest, ×2 (scope8.v:330) */
#define R8_POS   0x15                   /* first crossing sample inside the 16-sample word */
#define CODE_MAX_Q8 (255 * 256)
#define HYST_MAX_Q8 (64 * 256)
#define T_MIN_NS 2u                     /* about two samples at 950 MS/s 🟡 */

static struct trig_cfg cfg = { TM_AUTO, TCPL_DC, 0, TU_CODE_Q8, 500, 0, 0, 0, 0, 0, 1,
                               { TT_EDGE, 0, TS_RISE, 0, 0, 0, 0, 0, 200 * 256, 0, 0, 0, 0, 0 }, { 0 } };
static s32 lv[4] = { 200 * 256, 0, 0, 0 }; /* a.lvl_a, a.lvl_b, b.lvl_a, b.lvl_b in codes q8 (as converted) */
static u32 applied, seq_seen;
static const char *last_why;

static int backend(const char **why)    /* 1 scope8, 2 scope9 (block V); negative E_* (why set) */
{
	int e = analog_check(why);
	if (e)
		return -e;
	if (fpga_map_kind() == FM_SCOPE9) {     /* trigger block V (docs/55): only when the design has it (FM_S9_TRIG) */
		if (!FM_S9_TRIG) {
			*why = "scope9: trigger block В is not in scope9.v yet (FM_S9_TRIG = 0, docs/55)";
			return -E_UNSUPPORTED;
		}
		return 2;
	}
	return 1;
}

/* ---- units ---- */
static int to_code_q8(u8 unit, int ch, s32 v, int delta, s32 *out, const char **why)
{
	struct an_ch c;
	struct an_zero z;
	s32 zero_q8;
	long long q;

	if (unit == TU_CODE_Q8) {                   /* the unit of the request being checked, not of the applied one */
		*out = v;
		return OK;
	}
#if HAVE_CAL
	{
		const struct cal_sc_entry *sc;
		u32 ri;

		analog_ch_get(ch, &c);
		ri = c.vdiv > 11 ? 11 : c.vdiv;     /* 2 mV: relays at 11, the ×2.5 is digital after the comparator */
		sc = cal_scale ? cal_scale((u32)ch, ri) : 0;
		if (!sc || !sc->codes_per_volt_q16) {
			*why = "levels in volts need the calibration scale for this channel and V/div (/cal, stage 1.4); give codes";
			return E_STATE;
		}
		analog_zero_get(ch, c.vdiv, &z);
		if (delta)
			zero_q8 = 0;
		else if (!c.duty_raw && z.valid)
			zero_q8 = (128 + c.offset_codes) * 256;
		else if (c.duty == sc->pwm)
			zero_q8 = sc->zero_q8;
		else {
			*why = "0 V code unknown: run AUTOZERO for this V/div or set the offset in codes";
			return E_STATE;
		}
		/* code_q8 = zero + V_adc · codes/V; V_adc = uV / probe / 1e6; codes/V in q16 → q8: / 256 */
		q = (long long)v * sc->codes_per_volt_q16 / ((long long)(c.probe ? c.probe : 1) * 1000000LL * 256LL);
		*out = zero_q8 + (s32)q;
		return OK;
	}
#else
	(void)ch; (void)delta; (void)c; (void)z; (void)zero_q8; (void)q; (void)v;
	*why = "no calibration module in this build: levels in codes";
	return E_UNSUPPORTED;
#endif
}

static int lvl(u8 unit, int ch, s32 v, s32 *out, const char **why)
{
	int e = to_code_q8(unit, ch, v, 0, out, why);
	if (e)
		return e;
	if (*out < 0 || *out > CODE_MAX_Q8) {
		*why = "level outside the ADC range at this V/div and offset (0..255 codes)";
		return E_RANGE;
	}
	return OK;
}

/* ---- checks of one condition (docs/45 §0.3a) ---- */
static int need_t(u32 t, const char **why)
{
	if (t < T_MIN_NS) {
		*why = "time must be >= 2 ns";
		return E_RANGE;
	}
	return OK;
}

static int check_cmp(const struct trig_cond *k, const char **why)
{
	if (k->sub > TC_BETWEEN) {
		*why = "comparison 0 >, 1 <, 2 between";
		return E_BAD_ARG;
	}
	if (need_t(k->t1_ns, why))
		return E_RANGE;
	if (k->sub == TC_BETWEEN && k->t2_ns <= k->t1_ns) {
		*why = "between: t1 < t2";
		return E_BAD_ARG;
	}
	return OK;
}

static int check_cond(const struct trig_cond *k, u8 unit, u32 chmode, s32 out[4], const char **why)
{
	s32 h;
	int e, other = k->src ^ 1;

	if (k->type >= TT_N || k->src > 1) {
		*why = "type 0 edge, 1 window, 2 pulse, 3 runt, 4 timeout, 5 slope, 6 logic; source 0 CH1 / 1 CH2";
		return E_BAD_ARG;
	}
	if ((chmode == 1 && k->src == 1) || (chmode == 2 && k->src == 0)) {
		*why = "source channel is not digitized in this channel mode (docs/12 §2.2)";
		return E_STATE;
	}
	if (k->slope > (k->type == TT_LOGIC ? TS_NONE : TS_ANY)) {
		*why = "slope 0 rise, 1 fall, 2 any (logic: 3 no edge)";
		return E_BAD_ARG;
	}
	if ((e = lvl(unit, k->src, k->lvl_a, &out[0], why)))
		return e;
	out[1] = 0;
	if (k->type == TT_WINDOW || k->type == TT_RUNT || k->type == TT_SLOPE) {
		if ((e = lvl(unit, k->src, k->lvl_b, &out[1], why)))
			return e;
		if (out[1] <= out[0]) {
			*why = "two levels: a < b";
			return E_BAD_ARG;
		}
	}
	if ((e = to_code_q8(unit, k->src, (s32)k->hyst, 1, &h, why)))
		return e;
	if (h < 0 || h > HYST_MAX_Q8) {
		*why = "hysteresis 0..64 codes";
		return E_RANGE;
	}
	out[2] = h;
	out[3] = 0;
	switch (k->type) {
	case TT_WINDOW:
		if (k->sub > TW_INSIDE_T) {
			*why = "window: 0 enter, 1 exit, 2 outside longer than t1, 3 inside longer than t1";
			return E_BAD_ARG;
		}
		if (k->sub >= TW_OUTSIDE_T)
			return need_t(k->t1_ns, why);
		return OK;
	case TT_PULSE:
	case TT_SLOPE:
		return check_cmp(k, why);
	case TT_RUNT:
		return k->t1_ns ? check_cmp(k, why) : OK;   /* t1 = 0: no width condition */
	case TT_TIMEOUT:
		return need_t(k->t1_ns, why);
	case TT_LOGIC:
		if (chmode != 0) {
			*why = "logic trigger needs both channels on (TB_SET mode 0)";
			return E_STATE;
		}
		if (k->op > 1 || k->st_src > TL_BELOW || k->st_other > TL_BELOW) {
			*why = "logic: op 0 AND / 1 OR, states 0 any / 1 above / 2 below";
			return E_BAD_ARG;
		}
		if (k->slope == TS_NONE && k->st_src == TL_ANY) {
			*why = "logic without an edge needs a state of the source channel";
			return E_BAD_ARG;
		}
		if (k->st_other != TL_ANY) {
			if ((e = lvl(unit, other, k->lvl_other, &out[3], why)))
				return e;
		}
		return OK;
	}
	return OK;
}

/* ---- what scope8 can do ---- */
static int scope8_apply(const struct trig_cfg *c, const s32 *code, const char **why)
{
	u32 m = analog_chmode(), q;

	if (c->a.type != TT_EDGE || c->a.slope != TS_RISE)
		*why = "scope8: only a rising edge (scope8.v:124-139)";
	else if (c->seq)
		*why = "scope8: no A→B sequence";
	else if (c->mode != TM_AUTO)
		*why = "scope8: only auto (the ring end fires without a crossing, scope8.v:183)";
	else if (c->coupling != TCPL_DC)
		*why = "scope8: no trigger filter";
	else if (c->a.hyst)
		*why = "scope8: no hysteresis";
	else if (c->holdoff_ns || c->holdoff_events || c->delay_ns)
		*why = "scope8: no holdoff and no delay";
	else if (c->pre_permille != 500)
		*why = "scope8: pre-trigger fixed at 500 permille (1534 of 3070 words)";
	else if (m == 0)
		*why = "scope8: the comparator sees both channels' samples — one channel mode only";
	else
		*why = 0;
	if (*why)
		return E_UNSUPPORTED;
	q = (u32)(code[0] + 128) >> 8;
	fpga_regw1(R8_LEVEL, (u8)(q > 255 ? 255 : q));
	return OK;
}

static int convert(const struct trig_cfg *c, s32 out[8], const char **why)   /* A: 0..3, B: 4..7 */
{
	u32 m = analog_chmode();
	int e;

	if (c->mode > TM_SINGLE || c->coupling > TCPL_HF_REJECT || c->seq > 1 || c->unit > TU_MICROVOLT || c->pre_permille > 1000) {
		*why = "mode 0..2, coupling 0..2, seq 0/1, unit 0 codes q8 / 1 uV, pre 0..1000";
		return E_BAD_ARG;
	}
	if (c->holdoff_ns && c->holdoff_events) {
		*why = "holdoff: time or events, not both";
		return E_BAD_ARG;
	}
	if ((e = check_cond(&c->a, c->unit, m, out, why)))
		return e;
	out[4] = out[5] = out[6] = out[7] = 0;
	if (c->seq) {
		if (!c->b_count) {
			*why = "A→B: b_count >= 1";
			return E_BAD_ARG;
		}
		if ((e = check_cond(&c->b, c->unit, m, out + 4, why)))
			return e;
	}
	return OK;
}

static int apply_to(int b, const struct trig_cfg *c, const s32 *cv, const char **why)
{
	struct fm_trig_cfg fc;
	int e;

	if (b == 1)
		return scope8_apply(c, cv, why);
	e = trig_s9_build(c, cv, analog_chmode(), analog_rate_ksps(), &fc, why);
	if (e)
		return e;
	if (fm_trig_set(&fc) < 0) {
		*why = "scope9: trigger block refused by the register map";
		return E_UNSUPPORTED;
	}
	return OK;
}

int trig_set(const struct trig_cfg *c, const char **why)
{
	s32 out[8];
	int e = convert(c, out, why), b;

	if (e)
		return e;
	b = backend(why);
	if (b < 0)
		return -b;
	e = apply_to(b, c, out, why);
	if (e)
		return e;                               /* nothing kept: the device does what it did before */
	cfg = *c;
	lv[0] = out[0]; lv[1] = out[1]; lv[2] = out[4]; lv[3] = out[5];
	applied = 1;
	last_why = 0;
	seq_seen = analog_settings_seq();
	return OK;
}

/* scope8: the integer level its comparator has (as scope8_apply wrote it to R8_LEVEL) when a rising edge is applied → 1;
 * 0 when no TRIG_SET reached the FPGA (the design's own level is not known to the core). For the place check of R1/R4. */
int trig_s8_level(u32 *code)
{
	u32 q;

	if (!applied || cfg.a.type != TT_EDGE || cfg.a.slope != TS_RISE)
		return 0;
	q = (u32)(lv[0] + 128) >> 8;
	*code = q > 255 ? 255 : q;
	return 1;
}

void trig_get(struct trig_cfg *c, s32 code_q8[4])
{
	*c = cfg;
	code_q8[0] = lv[0]; code_q8[1] = lv[1]; code_q8[2] = lv[2]; code_q8[3] = lv[3];
}

int trig_force(const char **why)
{
	int b = backend(why);
	if (b < 0)
		return -b;
	if (b == 2)
		return fm_trig_force() < 0 ? E_UNSUPPORTED : OK;
	*why = "scope8: no forced trigger (auto fires at the end of the ring)";
	return E_UNSUPPORTED;
}

int trig_stat(struct trig_stat *s, const char **why)
{
	u8 d = 0, h = 0, a[2] = { 0, 0 }, p = 0;
	int b;

	memset(s, 0, sizeof(*s));
	s->applied = (u8)applied;
	s->settings_seq = analog_settings_seq();
	b = backend(why);
	if (b < 0)
		return OK;                              /* state 0, backend 0: nothing to read; why says why */
	if (b == 2) {                               /* scope9: block V — count and the last trigger with its fraction */
		struct fm_trig_res t;
		s->backend = 2;
		if (fm_trig_read(&t) < 0)
			return OK;
		s->state = t.count ? 2 : 1;
		s->count = t.count;
		s->t_samples = t.samp;                  /* sample x0 before the crossing (channel samples since the block start) */
		s->frac256 = t.frac256;
		s->res = (u8)(t.fv | t.forced << 1);    /* bit0 fraction valid, bit1 forced */
		*why = last_why;
		return OK;
	}
	s->backend = 1;
	fpga_regr(R8_DONE, &d, 1);
	fpga_regr(R8_HIT, &h, 1);
	fpga_regr(R8_ADDR, a, 2);
	fpga_regr(R8_POS, &p, 1);
	s->state = (d & 1) ? ((h & 1) ? 2 : 3) : 1;
	s->t_samples = (((u64)(a[0] & 0x1f) << 7 | a[1] >> 1) * 16u) + (p & 15);   /* from the oldest sample of the frame */
	*why = last_why;
	return OK;
}

void trig_poll(u32 now_ms)
{
	u32 sq = analog_settings_seq();
	s32 out[8];
	const char *why = 0;

	(void)now_ms;
	if (!applied || cfg.unit != TU_MICROVOLT || sq == seq_seen)
		return;
	seq_seen = sq;
	{
		int b = backend(&why);
		if (b == -E_BUSY) {                     /* the CSI stream holds the bus: try again on a later pass */
			seq_seen = sq - 1;
			return;
		}
		if (convert(&cfg, out, &why) || b < 0 || apply_to(b, &cfg, out, &why)) {
			applied = 0;                        /* the FPGA keeps the old level; TRIG_STAT says why */
			last_why = why;
			return;
		}
	}
	lv[0] = out[0]; lv[1] = out[1]; lv[2] = out[4]; lv[3] = out[5];
}

int trig_caps(char *buf, u32 size)
{
	int n = ksnprintf(buf, size,
		"{\"types\":[\"edge\",\"window\",\"pulse\",\"runt\",\"timeout\",\"slope\",\"logic\"],\"slopes\":[\"rise\",\"fall\",\"any\"],"
		"\"window\":[\"enter\",\"exit\",\"outside_t\",\"inside_t\"],\"compare\":[\">\",\"<\",\"between\"],"
		"\"modes\":[\"auto\",\"normal\",\"single\"],\"coupling\":[\"dc\",\"lf_reject\",\"hf_reject\"],\"sequence_a_b\":true,"
		"\"logic\":{\"ops\":[\"and\",\"or\"],\"states\":[\"any\",\"above\",\"below\"],\"needs_two_channels\":true},"
		"\"level_units\":[\"code_q8\",\"uV\"],\"uV_needs_cal\":true,\"cal_in_build\":%s,\"hyst_codes_max\":64,"
		"\"time_ns\":[%u,4294967295],\"pre_permille\":[0,1000],\"holdoff\":[\"ns\",\"events\"],\"frac\":\"1/256 sample\","
		"\"fpga\":{\"scope8\":{\"types\":[\"edge\"],\"slopes\":[\"rise\"],\"modes\":[\"auto\"],\"hyst\":false,"
		"\"pre_permille\":500,\"one_channel_mode_only\":true,\"level\":\"integer code\",\"force\":false},"
		"\"scope9\":{\"in_design\":%s,\"types\":[\"edge\",\"window\",\"pulse\",\"runt\",\"timeout\",\"slope\",\"logic\"],"
		"\"window\":[\"enter\",\"exit\",\"outside_t\"],\"pulse_runt_slope_polarity\":[\"rise\",\"fall\"],"
		"\"timeout_min_samples\":15,\"sequence_a_b\":\"delay or n-th event\",\"holdoff\":\"words of 16 samples (min 12) or events\","
		"\"force\":true,\"frac\":\"1/256 sample\",\"coupling\":[\"dc\"],\"delay_after_trigger\":false}}}",
		HAVE_CAL ? "true" : "false", T_MIN_NS, FM_S9_TRIG ? "true" : "false");
	return n < (int)size ? n : (int)size - 1;
}

/* ---- wire (docs/53 §6), little-endian ---- */
static u32 g32(const u8 *p) { return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }
static void p32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }

static void cond_in(const u8 *p, struct trig_cond *k)
{
	k->type = p[0]; k->src = p[1]; k->slope = p[2]; k->sub = p[3];
	k->op = p[4]; k->st_src = p[5]; k->st_other = p[6]; k->res = 0;
	k->lvl_a = (s32)g32(p + 8); k->lvl_b = (s32)g32(p + 12); k->hyst = g32(p + 16);
	k->t1_ns = g32(p + 20); k->t2_ns = g32(p + 24); k->lvl_other = (s32)g32(p + 28);
}

static void cond_out(u8 *p, const struct trig_cond *k)
{
	p[0] = k->type; p[1] = k->src; p[2] = k->slope; p[3] = k->sub;
	p[4] = k->op; p[5] = k->st_src; p[6] = k->st_other; p[7] = 0;
	p32(p + 8, (u32)k->lvl_a); p32(p + 12, (u32)k->lvl_b); p32(p + 16, k->hyst);
	p32(p + 20, k->t1_ns); p32(p + 24, k->t2_ns); p32(p + 28, (u32)k->lvl_other);
}

/* TRIG_SET: 32-byte header + A (32) [+ B (32) when seq = 1] [+ u32 expected settings_seq]. → as TRIG_GET. */
static u32 cfg_out(u8 *o)
{
	o[0] = cfg.mode; o[1] = cfg.coupling; o[2] = cfg.seq; o[3] = cfg.unit;
	o[4] = (u8)cfg.pre_permille; o[5] = (u8)(cfg.pre_permille >> 8); o[6] = o[7] = 0;
	p32(o + 8, cfg.holdoff_ns); p32(o + 12, cfg.holdoff_events);
	p32(o + 16, (u32)cfg.delay_ns); p32(o + 20, (u32)(cfg.delay_ns >> 32));
	p32(o + 24, cfg.b_delay_ns); p32(o + 28, cfg.b_count);
	cond_out(o + 32, &cfg.a);
	cond_out(o + 64, &cfg.b);
	p32(o + 96, (u32)lv[0]); p32(o + 100, (u32)lv[1]); p32(o + 104, (u32)lv[2]); p32(o + 108, (u32)lv[3]);
	p32(o + 112, analog_settings_seq());
	o[116] = (u8)applied; o[117] = o[118] = o[119] = 0;
	return 120;
}

int trig_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r)
{
	const char *why = 0;
	int e;

	switch (cmd) {
	case C_TRIG_SET: {
		struct trig_cfg c;
		u32 body;

		if (n < 64)
			return E_BAD_LEN;
		body = p[2] ? 96u : 64u;
		if (n != body && n != body + 4)
			return E_BAD_LEN;
		if (n == body + 4 && g32(p + body) != analog_settings_seq()) {
			r->text = "settings changed by another controller (settings_seq)";
			return E_CONFLICT;                  /* docs/45 §0.1 */
		}
		memset(&c, 0, sizeof c);
		c.mode = p[0]; c.coupling = p[1]; c.seq = p[2]; c.unit = p[3];
		c.pre_permille = (u16)(p[4] | p[5] << 8);
		c.holdoff_ns = g32(p + 8); c.holdoff_events = g32(p + 12);
		c.delay_ns = g32(p + 16) | (u64)g32(p + 20) << 32;
		c.b_delay_ns = g32(p + 24); c.b_count = g32(p + 28);
		cond_in(p + 32, &c.a);
		if (c.seq)
			cond_in(p + 64, &c.b);
		e = trig_set(&c, &why);
		if (e) {
			r->text = why;
			return e;
		}
		r->out_len = cfg_out(r->out);
		return OK;
	}
	case C_TRIG_GET:
		r->out_len = cfg_out(r->out);
		return OK;
	case C_TRIG_FORCE:
		e = trig_force(&why);
		r->text = why;
		return e;
	case C_TRIG_STAT: {                         /* → u8 state, backend, applied, 0; u32 count; u64 t_samples; u32 frac256, settings_seq; text */
		struct trig_stat s;
		u8 *o = r->out;
		u32 k = 24, i;

		trig_stat(&s, &why);
		o[0] = s.state; o[1] = s.backend; o[2] = s.applied; o[3] = s.res;   /* scope9: bit0 fraction valid, bit1 forced */
		p32(o + 4, s.count);
		p32(o + 8, (u32)s.t_samples); p32(o + 12, (u32)(s.t_samples >> 32));
		p32(o + 16, s.frac256); p32(o + 20, s.settings_seq);
		for (i = 0; why && why[i] && i < 120; i++)
			o[k++] = (u8)why[i];
		r->out_len = k;
		return OK;
	}
	}
	return E_UNKNOWN_CMD;
}
