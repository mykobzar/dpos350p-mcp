/* Stage 1.3 commands (cmds_v2.h). Formats: docs/53 §3. Numbers little-endian. */
#include "hw.h"
#include "proto.h"
#include "analog.h"
#include "analog_rate.h"
#include "ms5351.h"
#include "cmds_v2.h"
#include "trig.h"                         /* 0x0120..0x0123 (docs/53 §6) */
#include "p1frame.h"                      /* 0x0200..0x0203 frame mode R1 (docs/56 §3) */
#include "xform.h"                        /* 0x0310/0x0311 CPU transforms (docs/61) */
#include "caps.h"
#include "capmeas.h"                      /* CAPTURE 0x0030, MEAS_READ 0x0300 (docs/45, docs/53 §7) */
#include "p4acc.h"                        /* 0x0230..0x0233 accumulation R4 (docs/45 §0.3, docs/59) */

static void put32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }
static u32 get32(const u8 *p) { return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }
static u32 get16(const u8 *p) { return p[0] | (u32)p[1] << 8; }

static u32 ch_out(int ch, u8 *o)                /* 28 bytes */
{
	struct an_ch c;
	struct an_zero z;

	analog_ch_get(ch, &c);
	analog_zero_get(ch, c.vdiv, &z);
	o[0] = (u8)ch; o[1] = c.on; o[2] = c.vdiv; o[3] = c.probe; o[4] = c.ac; o[5] = c.bw; o[6] = (u8)analog_eff_bw(ch);
	o[7] = (u8)(analog_ch_pending(ch) | c.duty_raw << 1 | z.valid << 2 | (c.vdiv == 12) << 3 | c.nominal << 4 | c.off_uv << 5);
	put32(o + 8, c.duty);
	put32(o + 12, (u32)c.offset_codes);
	put32(o + 16, analog_settings_seq());
	put32(o + 20, analog_ready_in_ms());
	put32(o + 24, (u32)c.offset_uv);
	return 28;
}

static u32 tb_out(u8 *o)                        /* 16 bytes */
{
	put32(o, analog_rate_ksps());               /* asked */
	put32(o + 4, ms5351_clk0());                /* actual CLK0 from the synthesizer registers, Hz (0 = not known: never set by the core,
	                                               launcher's 95 MHz assumed, or the last write missed an ACK) */
	o[8] = (u8)analog_chmode(); o[9] = o[10] = o[11] = 0;
	put32(o + 12, analog_settings_seq());
	return 16;
}

static int seq_ok(const u8 *p, struct cmd_result *r)
{
	if (get32(p) != analog_settings_seq()) {
		r->text = "settings changed by another controller (settings_seq)";
		return 0;
	}
	return 1;
}

int cmds_v2(u16 cmd, const u8 *p, u32 n, struct cmd_result *r)
{
	u8 *o = r->out;
	const char *why = 0;
	int e, i;

	switch (cmd) {
	case C_GET_CAPS:                            /* the whole description, assembled by caps.c (inputs/clock from analog_caps) */
		r->out_len = caps_build((char *)o, MAX_RESP);
		if (!r->out_len) {
			r->text = "GET_CAPS does not fit the response buffer (MAX_RESP)";
			return E_OVERFLOW;
		}
		return OK;
	case C_SETTINGS_GET:
		r->out_len = (u32)analog_describe((char *)o, 2048);
		return OK;
	case C_CH_SET: {                            /* u8 ch, u8 mask, u8 on, u8 vdiv, u8 probe, u8 ac, u8 bw, u8 0, s32 offset_codes,
	                                               u32 duty, s32 offset_uv [, u32 expected settings_seq] */
		struct an_req q;

		if (n != 20 && n != 24)
			return E_BAD_LEN;
		if (n == 24 && !seq_ok(p + 20, r))
			return E_CONFLICT;
		q.mask = p[1]; q.on = p[2]; q.vdiv = p[3]; q.probe = p[4]; q.ac = p[5]; q.bw = p[6];
		q.offset_codes = (s32)get32(p + 8);
		q.duty = get32(p + 12);
		q.offset_uv = (s32)get32(p + 16);
		e = analog_ch_set(p[0], &q, &why);
		if (e) {
			r->text = why;
			return e;
		}
		r->out_len = ch_out(p[0], o);
		return OK;
	}
	case C_CH_GET:
		if (n != 1 || p[0] > 1)
			return E_BAD_ARG;
		r->out_len = ch_out(p[0], o);
		return OK;
	case C_TB_SET: {                            /* u32 rate_ksps (0 keep), u8 chmode (0xFF keep), u8 decim_mode, u8 bits,
	                                               u8 flags (reserved, must be 0: the flag above_1g was removed 2026-11-20),
	                                               u32 decim_n [, u32 expected settings_seq] */
		u32 rate, mode, flags;

		if (n != 12 && n != 16)
			return E_BAD_LEN;
		if (n == 16 && !seq_ok(p + 12, r))
			return E_CONFLICT;
		rate = get32(p);
		mode = p[4];
		flags = p[7];                           /* reserved; an old PC with above_1g = 1 gets a clear refusal */
		if (p[5] || (p[6] && p[6] != 8) || get32(p + 8) > 1) {
			r->text = "decimation and other widths come with stage 1.6 (FPGA block G)";
			return E_UNSUPPORTED;
		}
		e = an_rate_byte7(flags, &why);
		if (e) {
			r->text = why;
			return e;
		}
		if (mode != 0xFF && mode > 2) {
			r->text = "mode 0 both, 1 CH1 only, 2 CH2 only";
			return E_BAD_ARG;
		}
		if (rate) {                             /* check everything before changing anything (review item 12) */
			e = analog_rate_check(rate, &why);
			if (e) {
				r->text = why;
				return e;
			}
		}
		if (mode != 0xFF) {
			e = analog_chmode_set(mode, &why);
			if (e) {
				r->text = why;
				return e;
			}
		}
		if (rate) {
			e = analog_rate_set(rate, &why);
			if (e) {
				r->text = why;
				return e;
			}
		}
		r->out_len = tb_out(o);
		if (why)                                /* set, with a warning (MS5351M ACK) */
			r->text = why;
		return OK;
	}
	case C_TB_GET:
		r->out_len = tb_out(o);
		return OK;
	case C_AUTOZERO:                            /* u8 ch, u8 lane_mask (0 = channel's lanes), u8 steps (0 = 10), u8 0,
	                                               u16 tol in 1/256 code (0 = 128), u16 settle_ms (0 = 150) */
		if (n != 8)
			return E_BAD_LEN;
		e = analog_autozero_start(p[0], p[1], get16(p + 4), p[2], get16(p + 6), &why);
		if (e) {
			r->text = why;
			return e;
		}
		return OK;
	case C_AUTOZERO_STAT: {                     /* → u8 state, ch, vdiv, iter, u32 duty, s32 slope_q16, u32 code_q8, why text */
		struct an_az_stat s;
		u32 k = 16;

		analog_autozero_stat(&s);
		o[0] = s.state; o[1] = s.ch; o[2] = s.vdiv; o[3] = s.iter;
		put32(o + 4, s.duty);
		put32(o + 8, (u32)s.slope_q16);
		put32(o + 12, s.code_q8);
		for (i = 0; s.why && s.why[i] && i < 120; i++)
			o[k++] = (u8)s.why[i];
		r->out_len = k;
		return OK;
	}
	case C_ZERO_GET:                            /* u8 ch → 13 × {u8 valid, u8 vdiv, u16 0, u32 duty, s32 slope_q16, u32 code_q8} */
		if (n != 1 || p[0] > 1)
			return E_BAD_ARG;
		for (i = 0; i < AN_VDIV_N; i++) {
			struct an_zero z;
			u8 *q = o + 16 * i;

			analog_zero_get(p[0], i, &z);
			q[0] = z.valid; q[1] = (u8)i; q[2] = q[3] = 0;
			put32(q + 4, z.duty);
			put32(q + 8, (u32)z.slope_q16);
			put32(q + 12, z.code_q8);
		}
		r->out_len = 16 * AN_VDIV_N;
		return OK;
	}
	if (cmd >= C_TRIG_SET && cmd <= C_TRIG_GET)    /* trigger (docs/45 §0.3a) */
		return trig_cmd(cmd, p, n, r);
	if (cmd >= 0x0200 && cmd <= 0x0203)          /* R1 frame from the FPGA (docs/56 §3) */
		return p1_cmd(cmd, p, n, r);
	if (cmd == C_CAPTURE_V2 || cmd == C_MEAS_READ)
		return capmeas_cmd(cmd, p, n, r);
	if (cmd >= C_ACCUM_START && cmd <= C_ACCUM_STOP)
		return p4_cmd(cmd, p, n, r);
	if (cmd == C_XFORM_SET || cmd == C_XFORM_STAT)   /* CPU transforms (docs/61) */
		return xform_cmd(cmd, p, n, r);
	return E_UNKNOWN_CMD;
}
