/* CPU conversions of stage 1.10 (xform.h, docs/61_xform.md). Fixed point, no floats. */
#include "hw.h"
#include "proto.h"
#include "cal.h"
#include "rice.h"
#include "analog.h"
#include "caps.h"
#include "xform.h"

typedef long long s64;

#define CPU_HZ 1152000000u              /* PLL_CPU (fw/hw_state.md:81) */

static struct xform_cfg cfg = { 0, XD_PICK, 0, 1, 1000, 8, 1, 128, 0, 0 };
static struct xform_layout lay = { 2, { 0, 0, 0 }, { 0 }, { 0, 1 } };
static const s16 *lut;                  /* corr_q8[8][2][256] while LUT is on */
static u32 lut_flip;
static s32 zero_q8;                     /* VOLTS: code of 0 V ×256 at the current PWM */
static s64 uv_mul;                      /* VOLTS: µV/k = (code_q8 − zero_q8) · uv_mul >> 32 */
static u32 rate_auto;                   /* rate_hz was 0 in XFORM_SET: follow the analog clock */
static u32 seq_used = 0xFFFFFFFFu;      /* analog_settings_seq the LUT/VOLTS constants were made for */
static const char *run_err;             /* set when a settings change made the constants impossible: output stops */
static char run_err_buf[200];
int stream_uses_xform(void) __attribute__((weak));   /* stream.c: XFORM_SET is refused while a stream converts */
static u32 recalcs;
static u32 made_vdiv = 255, made_duty;    /* VOLTS: the V/div and PWM the constants are for */
static struct { s32 acc, mn, mx, pick; u32 cnt; } dc;   /* decimator carry between calls */
static u32 rice_seq;
static struct xform_stat st;
static s16 work[2 * XF_CHUNK];            /* min/max with N = 1 doubles the count */
static s16 wmax[XF_CHUNK];
static u8 work8[2 * XF_CHUNK];

/* ---- cycle counter: ARM PMU PMCCNTR (enabled in xform_init); on the PC test build a monotonic ns clock ---- */
#ifdef XFORM_HOST
#include <time.h>
static u32 cyc(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (u32)(t.tv_sec * 1000000000ull + t.tv_nsec); }
static void pmu_on(void) { }
#define CYC_HZ 1000000000u
#else
static u32 cyc(void) { u32 v; __asm__ volatile("mrc p15, 0, %0, c9, c13, 0" : "=r"(v)); return v; }
static void pmu_on(void)
{
	u32 v;
	__asm__ volatile("mrc p15, 0, %0, c9, c12, 0" : "=r"(v));
	v |= 1u | 4u;                       /* E, C (reset cycle counter); D = 0: count every cycle */
	v &= ~8u;
	__asm__ volatile("mcr p15, 0, %0, c9, c12, 0" :: "r"(v));
	__asm__ volatile("mcr p15, 0, %0, c9, c12, 1" :: "r"(1u << 31));   /* PMCNTENSET: cycle counter */
}
#define CYC_HZ CPU_HZ
#endif

static void put32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }
static u32 get32(const u8 *p) { return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }

int xform_active(void) { return cfg.flags != 0; }

u32 xform_out_format(void)
{
	if (cfg.flags & XF_RICE)
		return XO_RICE;
	if (cfg.flags & XF_VOLTS)
		return XO_UV;
	if ((cfg.flags & XF_LUT) || ((cfg.flags & XF_DECIM) && cfg.decim_mode == XD_MEAN))
		return XO_Q4;
	return XO_U8;
}

u32 xform_out_max(u32 n)
{
	u32 m = (cfg.flags & XF_DECIM) ? (cfg.decim_mode == XD_MINMAX ? 2 * (n / cfg.decim_n + 1) : n / cfg.decim_n + 1) : n;
	u32 f = xform_out_format();
	if (f == XO_RICE)
		return (m / RICE_PKT_SAMPLES + 1) * RICE_PKT_MAX;
	return f == XO_U8 ? m : 2 * m;
}

void xform_reset(void)
{
	dc.acc = dc.cnt = 0;
	dc.mn = 0x7fffffff;
	dc.mx = -0x7fffffff;
	rice_seq = 0;
}

void xform_layout_set(const struct xform_layout *l)
{
	if (l->period >= 1 && l->period <= XF_PERIOD)
		lay = *l;
}

void xform_get(struct xform_cfg *c) { *c = cfg; }

/* calibration for VOLTS: scale of channel/V-div, zero moved to the current PWM by the autozero slope */
static int volts_setup(const char **why)
{
	struct an_ch ch;
	const struct cal_sc_entry *sc;
	const struct cal_az_entry *az;
	s64 z;

	analog_ch_get(cfg.channel, &ch);
	sc = cal_scale(cfg.channel, ch.vdiv);
	if (!sc || sc->codes_per_volt_q16 == 0) {
		*why = "VOLTS: no scale for this channel and V/div in the calibration file (cal_state, docs/54)";
		return E_STATE;
	}
	z = sc->zero_q8;
	if (ch.duty != sc->pwm) {
		az = cal_autozero(cfg.channel, ch.vdiv);
		if (!az) {
			*why = "VOLTS: PWM differs from the one of the scale and the file has no autozero slope for it";
			return E_STATE;
		}
		z += ((s64)az->slope_q16 * ((s32)ch.duty - (s32)sc->pwm)) >> 8;
	}
	zero_q8 = (s32)z;
	made_vdiv = ch.vdiv;
	made_duty = ch.duty;
	/* µV = (code_q8 − zero_q8)/256 · 1e6 / (cpv_q16/65536) = d · 1e6 · 256 / cpv_q16 ; /k ; as a 32.32 multiplier */
	{                                       /* divide by |cpv| (signed field), the sign afterwards */
		u32 a = sc->codes_per_volt_q16 < 0 ? 0u - (u32)sc->codes_per_volt_q16 : (u32)sc->codes_per_volt_q16;
		uv_mul = (s64)(((u64)1000000u * 256u << 32) / ((u64)a * cfg.uv_per_lsb));
		if (sc->codes_per_volt_q16 < 0)
			uv_mul = -uv_mul;
	}
	return OK;
}

/* LUT and VOLTS constants for the current analog settings (V/div, PWM, clock) → OK or E_STATE with *why */
static int consts(const char **why)
{
	int e;
	if (rate_auto)
		cfg.rate_hz = analog_rate_ksps() * 1000u;
	lut = 0;
	if (cfg.flags & XF_LUT) {
		lut = cal_lut(cfg.rate_hz, &lut_flip);
		if (!lut) {
			*why = "LUT: no ADC table for this sample rate in the calibration file (cal_state, docs/54)";
			return E_STATE;
		}
	}
	if ((cfg.flags & XF_VOLTS) && (e = volts_setup(why)))
		return e;
	seq_used = analog_settings_seq();
	return OK;
}

int xform_set(const struct xform_cfg *c, const char **why)
{
	/* everything XFORM_SET changes, to put back on a refusal */
	struct xform_cfg o = cfg;
	const s16 *o_lut = lut;
	u32 o_flip = lut_flip, o_auto = rate_auto, o_seq = seq_used;
	s32 o_zero = zero_q8;
	s64 o_mul = uv_mul;
	int e;

	if (c->flags & ~XF_ALL) {
		*why = "flags: bit0 LUT, bit1 DECIM, bit2 VOLTS, bit3 RICE";
		return E_BAD_ARG;
	}
	if ((c->flags & XF_DECIM) && (c->decim_n < 1 || c->decim_n > 4096 || c->decim_mode > XD_MEAN)) {
		*why = "DECIM: N 1..4096, mode 0 pick / 1 min-max / 2 mean";
		return E_BAD_ARG;
	}
	if ((c->flags & XF_VOLTS) && (c->flags & XF_RICE)) {
		*why = "RICE is for 8-bit codes; VOLTS gives 16-bit values";
		return E_BAD_ARG;
	}
	if ((c->flags & XF_RICE) && (c->rice_bits < 4 || c->rice_bits > 8 || c->rice_order > 2)) {
		*why = "RICE: B 4..8, order 0..2";
		return E_BAD_ARG;
	}
	if ((c->flags & XF_VOLTS) && (!c->uv_per_lsb || c->channel > 1)) {
		*why = "VOLTS: channel 0/1, uv_per_lsb >= 1";
		return E_BAD_ARG;
	}
	cfg = *c;
	rate_auto = !cfg.rate_hz;
	if ((e = consts(why))) {
		cfg = o;
		lut = o_lut;
		lut_flip = o_flip;
		rate_auto = o_auto;
		seq_used = o_seq;
		zero_q8 = o_zero;
		uv_mul = o_mul;
		return e;
	}
	run_err = 0;
	if (cfg.flags & XF_RICE)
		rice_simd_init();
	xform_reset();
	return OK;
}

static s32 to_uv(s32 q4)
{
	s64 v = ((s64)(q4 * 16 - zero_q8) * uv_mul) >> 32;
	return v > 32767 ? 32767 : v < -32768 ? -32768 : (s32)v;
}

u32 xform_run(const u8 *in, u32 n, u64 first, void *outv, u32 *out_samples)
{
	u8 *out = outv;
	u32 i, m = 0, t, ph = (u32)(first % lay.period), fmt = xform_out_format();
	s16 *w = work;

	if (n > XF_CHUNK) {                         /* contract: n ≤ XF_CHUNK; more is refused, not cut silently */
		*out_samples = 0;
		return 0;
	}
	if ((cfg.flags & (XF_LUT | XF_VOLTS)) && analog_settings_seq() != seq_used && !run_err) {
		const char *why = 0;
		recalcs++;                              /* V/div, offset or clock changed: constants for the new settings */
		if (consts(&why)) {
			ksnprintf(run_err_buf, sizeof run_err_buf, "conversions stopped: the input settings changed and %s; "
			          "they do not resume by themselves, send XFORM_SET again", why);
			run_err = run_err_buf;
		}
	}
	if (run_err) {                              /* no table/scale for the new settings: stop, xform_error() says why */
		*out_samples = 0;
		return 0;
	}
	st.runs++;
	/* LUT: code×16 + corr/16 (Q8 → Q4, rounded) */
	t = cyc();
	if (cfg.flags & XF_LUT) {
		const s16 *rows[XF_PERIOD];
		u32 k = ph;
		for (i = 0; i < lay.period; i++)
			rows[i] = lut + ((u32)(lay.bus[i] & 7) * 2u + ((lay.par[i] ^ lut_flip) & 1u)) * 256u;
		for (i = 0; i < n; i++) {               /* no division per sample: the map index wraps by compare */
			w[i] = (s16)(in[i] * 16 + ((rows[k][in[i]] + 8) >> 4));
			if (++k == lay.period)
				k = 0;
		}
		st.cycles[0] += cyc() - t;
		st.samples[0] += n;
	} else {
		for (i = 0; i < n; i++)
			w[i] = (s16)(in[i] * 16);
		st.cycles[4] += cyc() - t;             /* fill (no LUT) */
		st.samples[4] += n;
	}
	/* DECIM */
	m = n;
	if (cfg.flags & XF_DECIM) {
		u32 N = cfg.decim_n;
		t = cyc();
		m = 0;
		for (i = 0; i < n; i++) {
			s32 v = w[i];
			if (!dc.cnt)
				dc.pick = v;                    /* pick = the first sample of each group (as stream.c) */
			dc.acc += v;
			if (v < dc.mn)
				dc.mn = v;
			if (v > dc.mx)
				dc.mx = v;
			if (++dc.cnt == N) {
				if (cfg.decim_mode == XD_PICK)
					w[m++] = (s16)dc.pick;        /* in place: m ≤ i */
				else if (cfg.decim_mode == XD_MEAN)
				{
					s32 q = dc.acc + (s32)(N / 2);   /* round half up, also for negative sums (LUT near code 0) */
					w[m++] = (s16)(q >= 0 ? q / (s32)N : -((-q + (s32)N - 1) / (s32)N));
				}
				else {
					w[m] = (s16)dc.mn;
					wmax[m] = (s16)dc.mx;
					m++;
				}
				dc.acc = 0;
				dc.cnt = 0;
				dc.mn = 0x7fffffff;
				dc.mx = -0x7fffffff;
			}
		}
		if (cfg.decim_mode == XD_MINMAX) {        /* interleave min, max (m pairs → 2m values, from the end) */
			for (i = m; i-- > 0;) {
				w[2 * i + 1] = wmax[i];
				w[2 * i] = w[i];
			}
			m *= 2;
		}
		st.cycles[1] += cyc() - t;
		st.samples[1] += n;
	}
	/* output */
	if (fmt == XO_UV) {
		s16 *o = (s16 *)out;
		t = cyc();
		for (i = 0; i < m; i++)
			o[i] = (s16)to_uv(w[i]);
		st.cycles[2] += cyc() - t;
		st.samples[2] += n;
		*out_samples = m;
		st.out_bytes += 2 * m;
		return 2 * m;
	}
	if (fmt == XO_Q4) {
		s16 *o = (s16 *)out;
		for (i = 0; i < m; i++)
			o[i] = w[i];
		*out_samples = m;
		st.out_bytes += 2 * m;
		return 2 * m;
	}
	{                                             /* 8-bit codes, rounded (Rice input or plain u8 output) */
		u8 *b = fmt == XO_RICE ? work8 : out;
		t = cyc();
		for (i = 0; i < m; i++) {
			s32 v = (w[i] + 8) >> 4;
			b[i] = (u8)(v < 0 ? 0 : v > 255 ? 255 : v);
		}
		st.cycles[5] += cyc() - t;             /* pack to u8 */
		st.samples[5] += n;
		if (fmt == XO_U8) {
			*out_samples = m;
			st.out_bytes += m;
			return m;
		}
	}
	{                                             /* RICE: whole packets of up to 1024 samples */
		struct rice_cfg rc = { cfg.rice_bits, cfg.rice_order, cfg.rice_mid };
		u32 bytes = 0, k;
		t = cyc();
		for (i = 0; i < m; i += k) {
			k = m - i < RICE_PKT_SAMPLES ? m - i : RICE_PKT_SAMPLES;
			bytes += rice_packet(&rc, work8 + i, k, rice_seq, out + bytes);
			rice_seq += (k + RICE_BLOCK - 1) / RICE_BLOCK;
		}
		st.cycles[3] += cyc() - t;
		st.samples[3] += n;
		*out_samples = m;
		st.out_bytes += bytes;
		return bytes;
	}
}

void xform_stat(struct xform_stat *s)
{
	*s = st;
	s->cpu_hz = CYC_HZ;
}

/* cycles per input sample ×100 of stage k (0 if not run) */
static u32 cps100(u32 k) { return st.samples[k] ? (u32)(st.cycles[k] * 100u / st.samples[k]) : 0; }

const char *xform_error(void) { return run_err; }

#define STAT_LEN 60u
static u32 stat_out(u8 *o)
{
	u32 k;
	put32(o, cfg.flags);
	o[4] = cfg.decim_mode; o[5] = cfg.channel; o[6] = (u8)cfg.decim_n; o[7] = (u8)(cfg.decim_n >> 8);
	put32(o + 8, cfg.uv_per_lsb);
	o[12] = cfg.rice_bits; o[13] = cfg.rice_order; o[14] = cfg.rice_mid; o[15] = (u8)xform_out_format();
	put32(o + 16, cfg.rate_hz);
	for (k = 0; k < 4; k++)
		put32(o + 20 + 4 * k, cps100(k));
	put32(o + 36, st.runs);
	put32(o + 40, CYC_HZ);
	put32(o + 44, (u32)(cal_state() & 0xff) | (lut ? 0x100u : 0) | ((cfg.flags & XF_VOLTS) ? 0x200u : 0) |
	               (run_err ? 0x400u : 0));
	put32(o + 48, cps100(4));                   /* fill without LUT */
	put32(o + 52, cps100(5));                   /* pack to u8 */
	put32(o + 56, recalcs);
	return STAT_LEN;
}

int xform_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r)
{
	switch (cmd) {
	case C_XFORM_SET: {                 /* u32 flags, u8 decim_mode, u8 channel, u16 decim_n, u32 uv_per_lsb,
	                                       u8 rice_bits, u8 rice_order, u8 rice_mid, u8 0 [, u32 rate_hz] → as XFORM_STAT */
		struct xform_cfg c;
		const char *why = 0;
		int e;

		if (n != 16 && n != 20)
			return E_BAD_LEN;
		if (stream_uses_xform && stream_uses_xform()) {
			r->text = "a stream is running through the conversions: STREAM_CLOSE first (its format is in its kind-1 block)";
			return E_BUSY;
		}
		memset(&c, 0, sizeof c);
		c.flags = get32(p);
		c.decim_mode = p[4];
		c.channel = p[5];
		c.decim_n = (u16)(p[6] | p[7] << 8);
		c.uv_per_lsb = get32(p + 8);
		c.rice_bits = p[12];
		c.rice_order = p[13];
		c.rice_mid = p[14];
		c.rate_hz = n == 20 ? get32(p + 16) : 0;
		if (!(c.flags & XF_DECIM))
			c.decim_n = 1;
		e = xform_set(&c, &why);
		if (e) {
			r->text = why;
			return e;
		}
		r->out_len = stat_out(r->out);
		return OK;
	}
	case C_XFORM_STAT:                  /* [u8 1 = clear the counters] */
		if (n >= 1 && (p[0] & 1))
			memset(&st, 0, sizeof st);
		r->out_len = stat_out(r->out);
		return OK;
	default:
		return E_UNKNOWN_CMD;
	}
}

int xform_caps(char *buf, u32 size)
{
	return ksnprintf(buf, size,
		"{\"on\":%u,\"stages\":[\"lut\",\"decim\",\"volts\",\"rice\"],\"default\":\"off\","
		"\"decim_modes\":[\"pick\",\"minmax\",\"mean\"],\"decim_n\":[1,4096],\"rice_bits\":[4,8],"
		"\"out\":[\"u8\",\"q4\",\"uv\",\"rice\"],\"out_now\":%u,\"lut\":%u,\"volts\":%u,"
		"\"cycles_per_sample_x100\":[%u,%u,%u,%u,%u,%u],\"stages_cycles\":[\"lut\",\"decim\",\"volts\",\"rice\",\"fill\",\"pack\"],"
		"\"cpu_hz\":%u,\"commands\":[\"XFORM_SET\",\"XFORM_STAT\"]}",
		cfg.flags, xform_out_format(), lut ? 1u : 0u, (cfg.flags & XF_VOLTS) ? 1u : 0u,
		cps100(0), cps100(1), cps100(2), cps100(3), cps100(4), cps100(5), CYC_HZ);
}

int xform_describe(char *buf, u32 size)
{
	static const char *const fm[] = { "u8", "q4", "uv", "rice" }, *const dm[] = { "pick", "minmax", "mean" };
	return ksnprintf(buf, size,
		"{\"flags\":%u,\"lut\":%u,\"decim\":{\"on\":%u,\"n\":%u,\"mode\":\"%s\"},\"volts\":{\"on\":%u,\"uv_per_lsb\":%u,"
		"\"channel\":%u},\"rice\":{\"on\":%u,\"bits\":%u,\"order\":%u,\"mid\":%u},\"out\":\"%s\",\"cal_id\":\"%x\","
		"\"made_for\":{\"settings_seq\":%u,\"rate_hz\":%u,\"vdiv_idx\":%u,\"pwm\":%u,\"zero_q8\":%d},\"recalcs\":%u,"
		"\"error\":\"%s\"}",
		cfg.flags, (cfg.flags & XF_LUT) ? 1u : 0u, (cfg.flags & XF_DECIM) ? 1u : 0u, cfg.decim_n, dm[cfg.decim_mode % 3],
		(cfg.flags & XF_VOLTS) ? 1u : 0u, cfg.uv_per_lsb, cfg.channel + 1u, (cfg.flags & XF_RICE) ? 1u : 0u,
		cfg.rice_bits, cfg.rice_order, cfg.rice_mid, fm[xform_out_format()], cal_header() ? cal_header()->crc : 0u,
		seq_used, cfg.rate_hz, made_vdiv, made_duty, zero_q8, recalcs, run_err ? run_err : "");
}

#define D_XFORM_SET "\"doc\":\"CPU conversions, each off by default (docs/61)\",\"params\":[" \
	"{\"name\":\"flags\",\"type\":\"u32\",\"mask_of\":[\"lut\",\"decim\",\"volts\",\"rice\"]}," \
	"{\"name\":\"decim_mode\",\"type\":\"u8\",\"enum\":[\"pick\",\"minmax\",\"mean\"],\"default\":\"pick\"}," \
	"{\"name\":\"channel\",\"type\":\"u8\",\"min\":1,\"max\":2,\"add\":-1,\"default\":1}," \
	"{\"name\":\"decim_n\",\"type\":\"u16\",\"min\":1,\"max\":4096,\"default\":1}," \
	"{\"name\":\"uv_per_lsb\",\"type\":\"u32\",\"min\":1,\"default\":1000}," \
	"{\"name\":\"rice_bits\",\"type\":\"u8\",\"min\":4,\"max\":8,\"default\":8}," \
	"{\"name\":\"rice_order\",\"type\":\"u8\",\"min\":0,\"max\":2,\"default\":1}," \
	"{\"name\":\"rice_mid\",\"type\":\"u8\",\"default\":128},{\"name\":\"res\",\"type\":\"u8\",\"const\":0}," \
	"{\"name\":\"rate_hz\",\"type\":\"u32\",\"optional\":true}]"
#define D_XFORM_STAT "\"doc\":\"conversions state and CPU budget (cycles per input sample x100 per stage)\"," \
	"\"params\":[{\"name\":\"clear\",\"type\":\"u8\",\"optional\":true}]"

void xform_init(void)
{
	pmu_on();
	xform_reset();
#ifndef XFORM_HOST
	caps_part("xform", xform_caps);
	caps_command("XFORM_SET", C_XFORM_SET, D_XFORM_SET);
	caps_command("XFORM_STAT", C_XFORM_STAT, D_XFORM_STAT);
#endif
}
