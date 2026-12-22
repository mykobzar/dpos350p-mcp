/* Calibration → FPGA and core at start (cal_apply.h, docs/54 §4, docs/58 §8, acquisition/memory arbiter). */
#include "cal_apply.h"
#include "cal.h"
#include "fpga_map.h"
#include "fpga_bus.h"
#include "fpga_cmds.h"
#include "analog.h"
#include "owner.h"

static struct cal_apply_res res;
static u32 last_armed, last_uc, last_rate, t_try, t_check, busy_skip, sid_ok;
static char why_buf[128];                       /* res.why with the design numbers (T-064) */
static u32 applied_pclk;                        /* PCLK position we set (scope9 sentinel), 0xFFFFFFFF = none */
#define CA_RETRY_MS 500u                        /* skipped because the FPGA was busy: retry this often, without a limit */
#define CA_CHECK_MS 3000u                       /* scope9: sentinel read (design reloaded without a new FPGA_ARM?) */

const struct cal_apply_res *cal_apply_result(void) { return &res; }

/* USERCODE in either form (0x0000C2DA as FPGA_ARM / file, or JTAG bytes 0xDAC20000) → the 0x0000XXXX form, all 32 bits
 * compared after that (review of 344613e, item 7): a JTAG-form value has its low half 0 and the design in the high half */
static u32 uc_norm(u32 uc)
{
	if (uc & 0xffffu)
		return uc;
	return ((uc >> 24) | ((uc >> 8) & 0xff00u));
}

/* scope9: exact position (read back); scope8: no read → back to 0 (127 steps; the line stops at its end) and forward */
static int set_delay(int kind, u32 lane, u32 v, u32 *unverified)
{
	int p;
	if (v > 127)
		return -1;                              /* not a line position: a damaged or wrong section */
	p = fm_delay_pos(kind, lane);
	if (p == FM_UNSUPPORTED) {
		if (fm_delay_step(kind, lane, -127) || fm_delay_step(kind, lane, (int)v))
			return -1;
		*unverified = 1;
		return 0;
	}
	if (fm_delay_step(kind, lane, (int)v - p))
		return -1;
	return fm_delay_pos(kind, lane) == (int)v ? 0 : -1;
}

static u32 duty_code(u32 num, u32 den)          /* fm_clk_duty: 0 4/4, 1 5/3, 2 3/5 */
{
	if (num == den)
		return 0;
	return num > den ? 1 : 2;
}

/* timing.dly all 64 and rot 0 = "bus delays were not measured" (calproc.build_calfile default): leave the design's own */
static int dly_measured(const struct cal_timing *t)
{
	for (u32 i = 0; i < 8; i++)
		if (t->dly[i] != 64)
			return 1;
	return t->rot != 0;
}

/* bus correction y = 128 + (x−128)·G + O (file: offset_q8 = 256·O, gain_q14 = 16384·G) → s9_corr off = 4·O/G (¼ code),
 * gain = 1024·G (docs/52 §2, patch/fpga/scope9/s9_corr.v; same as calproc.buscorr_to_s9) */
static void corr_regs(const struct cal_buscorr_bus *b, s32 *off, u32 *gain)
{
	s32 g14 = b->gain_q14 ? b->gain_q14 : 16384, o;
	s32 num = (s32)b->offset_q8 * 256;                 /* 4·O/G = off_q8·256 / g14 */
	o = (num >= 0 ? num + g14 / 2 : num - g14 / 2) / g14;
	if (o < -512)
		o = -512;
	if (o > 511)
		o = 511;
	*off = o;
	*gain = ((u32)g14 + 8) >> 4;
	if (*gain > 4095)
		*gain = 4095;
	if (!*gain)
		*gain = 1;
}

/* PCLK position for a rate (T-038, docs/54 §3): from CAL_PCLK sections when the file has any (exact rate, «any», nearest),
 * else from timing.pclk_* (one-rate file before T-038). rice = FPGA Rice output (pclk_rice, if set). → 1 and *v, *src
 * (rate_hz of the section: 0 = «any»); 0 = nothing to set. */
static int pclk_for(u32 rate, int rice, u32 *v, u32 *src)
{
	const struct cal_pclk *p = cal_pclk(rate);
	const struct cal_timing *t;

	if (p) {                                        /* cal.c skipped short / empty-window sections */
		*v = rice && p->pclk_rice ? p->pclk_rice : p->pclk_fifo;
		*src = cal_section_rate(CAL_PCLK, rate);
		return 1;
	}
	t = cal_timing(rate);
	if (!t || !(t->pclk_fifo || t->pclk_win_hi))
		return 0;
	*v = rice && t->pclk_rice ? t->pclk_rice : t->pclk_fifo;
	*src = cal_section_rate(CAL_TIMING, rate);
	return 1;
}

int cal_apply_now(void)
{
	const struct cal_hdr *h = cal_header();
	const struct cal_timing *t;
	const struct cal_buscorr *bc;
	u32 rate = analog_rate_ksps() * 1000u, unverified = 0, auc = fpga_armed_usercode(), l8_prev = res.lanes_used;
	int s9;

	memset(&res, 0, sizeof res);
	busy_skip = 0;
	applied_pclk = 0xFFFFFFFFu;
	res.usercode = auc;
	res.rate_hz = rate;
	res.cal_rate_hz = CAL_ANY;
	res.pclk_rate_hz = CAL_ANY;
	if (cal_state() != CAL_OK || !h) {
		cal_lane8_off();
		res.state = CA_SKIPPED;
		if (cal_state() == CAL_NONE && fpga_is_armed()) {   /* T-064: the launcher looked for the file of the app's design */
			ksnprintf(why_buf, sizeof why_buf, "no calibration for this FPGA design %04X: no /cal/<SID>_%08X.cal "
			          "(a file of another design is never applied)", uc_norm(auc) & 0xffffu, uc_norm(auc));
			res.why = why_buf;
		} else
			res.why = cal_state() == CAL_USERCODE_MISMATCH ?
			          "no calibration for this FPGA design: the file is of another design (USERCODE in its header)" :
			          "no calibration (cal_state != ok: file missing, damaged, or SID/USERCODE did not match)";
		return (int)res.state;
	}
	res.id = h->crc;
	if (!fpga_is_armed() || uc_norm(h->usercode) != uc_norm(auc)) {
		cal_lane8_off();
		res.state = CA_SKIPPED;
		if (fpga_is_armed()) {
			ksnprintf(why_buf, sizeof why_buf, "the armed FPGA design %04X is not the one of the calibration file (%04X): "
			          "no calibration for this design", uc_norm(auc) & 0xffffu, uc_norm(h->usercode) & 0xffffu);
			res.why = why_buf;
		} else
			res.why = "the armed FPGA design is not the one of the calibration file (not armed)";
		return (int)res.state;
	}
	if (!sid_ok) {                                      /* the launcher's SID (cal_load) against the chip itself (item 8) */
		u32 sid[4];
		cal_sid_read(sid);
		sid_ok = memcmp(sid, h->sid, sizeof sid) ? 2 : 1;
	}
	if (sid_ok != 1) {
		cal_lane8_off();
		res.state = CA_SKIPPED;
		res.why = "chip SID (0x01C23800) is not the SID of the calibration file";
		return (int)res.state;
	}
	if (!owner_regs_ok() || !owner_acq_idle()) {
		res.state = CA_SKIPPED;
		busy_skip = 1;
		if (cal_lane8()) {                          /* the CPU table stays as it was until the retry: say so */
			res.lanes_used = l8_prev;
			res.done |= CA_LANES_CPU;
		}
		res.why = "FPGA busy (stream / Р1 / Р2 / Р4): applied when idle";
		return (int)res.state;
	}
	s9 = fpga_map_kind() == FM_SCOPE9;

	{                                                   /* PCLK window of this rate, else the nearest (T-038) */
		u32 pv, prate;
		if (pclk_for(rate, 0, &pv, &prate)) {
			res.pclk_rate_hz = prate;
			res.pclk_other = prate && prate != rate;
			if (set_delay(FM_DLY_PCLK, 0, pv, &unverified))
				res.failed |= CA_PCLK;
			else {
				res.done |= CA_PCLK;
				applied_pclk = pv;
			}
		} else if (cal_has_type(CAL_PCLK)) {         /* pclk sections, none usable: PCLK stays from before — say so */
			res.pclk_other = 1;
			res.why = "no usable PCLK window (pclk sections short or empty): PCLK left as it was";
		}
	}
	t = cal_timing(rate);
	if (t) {
		if (dly_measured(t)) {
			u32 bad = 0;
			for (u32 l = 0; l < 8; l++)
				bad |= (u32)(set_delay(FM_DLY_CLK, l, t->dly[l], &unverified) != 0);
			res.done |= bad ? 0 : CA_CLK_DLY;
			res.failed |= bad ? CA_CLK_DLY : 0;
			if (!bad) {                             /* the shift only goes with the delays it was planned for */
				u8 v = 0;
				if (fm_clk_rot(t->rot))
					res.failed |= CA_ROT;
				else if (s9 && (fpga_r16(0x0102, &v, 1), (v & 7) != (t->rot & 7)))
					res.failed |= CA_ROT;
				else
					res.done |= CA_ROT;
			}
		}
		if (t->duty_num && t->duty_den) {
			u32 dc = duty_code(t->duty_num, t->duty_den);
			u8 v = 0;
			if (fm_clk_duty(dc))
				res.failed |= CA_DUTY;
			else if (s9 && (fpga_r16(0x0101, &v, 1), (v & 3) != dc))
				res.failed |= CA_DUTY;
			else
				res.done |= CA_DUTY;
		}
	}

	{
		const struct cal_rxdelay *x = cal_rxdelay(rate);
		if (x) {                                        /* data delays and receive edge (calproc proc_delays: latch) */
			u32 bad = 0;
			for (u32 l = 0; l < 8; l++)
				bad |= (u32)(set_delay(FM_DLY_DATA, l, x->data_dly[l], &unverified) != 0);
			fm_rx_edge(x->edge_mask);
			if (s9) {
				u8 m = 0;
				fpga_r16(0x0100, &m, 1);
				bad |= m != x->edge_mask;
			}
			res.done |= bad ? 0 : CA_RXDELAY;
			res.failed |= bad ? CA_RXDELAY : 0;
		}
	}
	/* scope8: no correction block in the design — the CPU table (cal.c cal_lane8_build): R4 sums corrected codes, R1 places
	 * its label on them; frames stay raw (T-055). Only while the acquisition is idle (here), so a running R4 keeps its table. */
	if (s9)
		cal_lane8_off();
	else if ((res.lanes_used = cal_lane8_build(rate)) != 0)
		res.done |= CA_LANES_CPU;
	bc = cal_buscorr(rate);
	if (bc && s9) {                                     /* scope8 has no correction block: the CPU / PC applies the file */
		u8 want[32], got[32], en = 0;
		for (u32 l = 0; l < 8; l++) {
			s32 o;
			u32 g;
			corr_regs(&bc->bus[l], &o, &g);
			fm_buscorr(l, o, g);
			want[4 * l] = (u8)o; want[4 * l + 1] = (u8)(((u32)o >> 8) & 3);
			want[4 * l + 2] = (u8)g; want[4 * l + 3] = (u8)((g >> 8) & 0x0f);
		}
		fm_buscorr_en(1);
		fpga_r16(0x0200, got, sizeof got);
		fpga_r16(0x0220, &en, 1);
		if (memcmp(want, got, sizeof got) || !(en & 1))
			res.failed |= CA_BUSCORR;
		else
			res.done |= CA_BUSCORR;
	}

	for (u32 ch = 0; ch < AN_CH; ch++)
		for (u32 v = 0; v < AN_VDIV_N; v++) {
			const struct cal_az_entry *e = cal_autozero_cpl(ch, 0, v);   /* the analog table has no coupling: DC (or «any») */
			if (e && !analog_zero_set((int)ch, (int)v, e->pwm, e->slope_q16, (u32)e->code_q8)) {
				res.az_entries++;
				res.done |= CA_AUTOZERO;
			}
		}
	{
		u32 flip;
		if (cal_lut(rate, &flip))
			res.done |= CA_LUT;
	}
	for (u32 ch = 0; ch < AN_CH && !(res.done & CA_SCALE); ch++)
		for (u32 v = 0; v < AN_VDIV_N; v++)
			if (cal_scale(ch, v)) {
				res.done |= CA_SCALE;
				break;
			}
	{                                                   /* which rate the rate sections came from (2026-11-14) */
		static const u16 typ[5] = { CAL_TIMING, CAL_RXDELAY, CAL_BUSCORR, CAL_LUT, CAL_LANES };
		res.cal_rate_hz = CAL_ANY;
		for (u32 i = 0; i < 5; i++) {
			u32 r = cal_section_rate(typ[i], rate);
			if (r == CAL_ANY)
				continue;
			if (res.cal_rate_hz == CAL_ANY)
				res.cal_rate_hz = r;
			if (r && r != rate)
				res.other_rate = 1;
		}
		if (res.pclk_other)                             /* CAL_PCLK is not in typ[]: a file may have none */
			res.other_rate = 1;
	}
	if (s9 && !unverified && !res.failed && (res.done & (CA_PCLK | CA_CLK_DLY | CA_RXDELAY | CA_BUSCORR)))
		res.done |= CA_VERIFIED;
	res.state = res.failed ? (res.done ? CA_PARTIAL : CA_ERROR) : CA_APPLIED;
	if (res.failed)
		res.why = "a write was not read back equal (bits in failed)";
	return (int)res.state;
}

/* scope9: is what we wrote still there? (a design reloaded over JTAG without a new FPGA_ARM starts from its defaults) */
static int sentinel_lost(void)
{
	u8 v = 0;
	if (fpga_map_kind() != FM_SCOPE9 || (res.state != CA_APPLIED && res.state != CA_PARTIAL))
		return 0;
	if (res.done & CA_BUSCORR) {
		fpga_r16(0x0220, &v, 1);
		if (!(v & 1))
			return 1;
	}
	if (applied_pclk != 0xFFFFFFFFu && fm_delay_pos(FM_DLY_PCLK, 0) != (int)applied_pclk)
		return 1;
	return 0;
}

void cal_apply_poll(void)
{
	u32 a = (u32)fpga_is_armed(), uc = fpga_armed_usercode(), now = time_ms(), rate = analog_rate_ksps();

	if (!a) {
		last_armed = 0;
		return;
	}
	if (!last_armed || uc != last_uc || rate != last_rate) {   /* new arming / design / sample rate (TB_SET): apply */
		last_armed = 1;
		last_uc = uc;
		last_rate = rate;
		t_try = t_check = now;
		cal_apply_now();
		return;
	}
	if (busy_skip) {                                    /* only «busy» is retried, without a limit (review item 1) */
		if (now - t_try >= CA_RETRY_MS && owner_regs_ok() && owner_acq_idle()) {
			t_try = now;
			cal_apply_now();
		}
		return;
	}
	if (now - t_check >= CA_CHECK_MS && owner_regs_ok() && owner_acq_idle()) {
		t_check = now;
		if (sentinel_lost())
			cal_apply_now();
	}
}

/* PCLK for the stream mode (stream.c at the start/end of a stream): FPGA Rice output → pclk_rice, else pclk_fifo (of the
 * CAL_PCLK section of the current rate, else timing — pclk_for).
 * → 0 set (or nothing to set), -1 failed. Needs the bus free (the caller is about to take it). */
int cal_apply_pclk_mode(int rice)
{
	u32 v, src, unv = 0;

	if (res.state != CA_APPLIED && res.state != CA_PARTIAL)
		return 0;
	if (!pclk_for(res.rate_hz, rice, &v, &src))
		return 0;
	if (!v || v == applied_pclk)
		return 0;
	if (set_delay(FM_DLY_PCLK, 0, v, &unv))
		return -1;
	applied_pclk = v;
	return 0;
}

int cal_apply_json(char *buf, u32 size)
{
	static const char *const st[] = { "not yet", "applied", "skipped", "error", "partial" };
	int n = ksnprintf(buf, size, ",\"calibration_applied\":{\"state\":\"%s\",\"id\":\"%08x\",\"usercode\":\"%08x\","
			  "\"rate_hz\":%u,\"cal_rate_hz\":%d,\"other_rate\":%s,\"pclk_rate_hz\":%d,\"pclk_other_rate\":%s,"
			  "\"done\":\"0x%03x\",\"failed\":\"0x%03x\",\"autozero_entries\":%u,\"lanes_cpu\":%u,"
			  "\"bits\":\"1 pclk,2 clk_dly,4 rot,8 duty,16 buscorr_fpga,32 autozero,64 lut,128 scale,256 verified,512 rx_delay,"
			  "1024 lanes_cpu\",\"lanes_cpu_bits\":\"1 buscorr,2 lut,4 cycles\"%s%s%s}",
			  st[res.state < 5 ? res.state : 0], res.id, res.usercode, res.rate_hz,
			  res.cal_rate_hz == CAL_ANY ? -1 : (int)res.cal_rate_hz, res.other_rate ? "true" : "false",
			  res.pclk_rate_hz == CAL_ANY ? -1 : (int)res.pclk_rate_hz, res.pclk_other ? "true" : "false", res.done, res.failed, res.az_entries, res.lanes_used,
			  res.why ? ",\"why\":\"" : "", res.why ? res.why : "", res.why ? "\"" : "");
	return n < 0 ? 0 : (n < (int)size ? n : (int)size - 1);
}
