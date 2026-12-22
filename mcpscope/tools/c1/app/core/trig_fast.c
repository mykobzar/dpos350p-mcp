/* P-10 Z1: trigger of the FAST FPGA design — see trig_fast.h; layout per Ch-037 §2, §3. All writes go through c1_reg_write
 * (need_armed, c1_writable, bus admission; a write to 0x0414…0x0416 recomputes the place thresholds, fpga_cmds.c reg_write_admitted). */
#include "hw.h"
#include "proto.h"
#include "trig_fast.h"
#include "c1_cmds.h"
#include "chan.h"
#include "cal.h"
#include "design.h"
#include "lanecal.h"
#include "series.h"
#include "rxcal.h"

#define CODE_MAX_Q8 (255 * 256)

static struct {
	u8 valid, unit, conv_ok, slope;     /* valid: TRIG_SET passed after the FPGA design admission */
	u8 r410, r411, r414, r416;          /* what was written */
	s32 lvl_uv;
	u32 hyst_uv;
} T;
static int in_resync;

static u32 get32(const u8 *p) { return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }
static void put32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }

void trig_fast_reset(void) { memset(&T, 0, sizeof T); }

int trig_fast_uv_q8(s32 uv, int delta, s32 cpv_q16, s32 zero_q8, u32 pwm, int have_slope, s32 slope_q16, u32 duty, u32 probe,
                    s32 *q8)
{
	long long z = 0, q;

	if (!delta) {
		z = zero_q8;
		if (duty != pwm) {
			if (!have_slope)
				return -1;
			z += ((long long)slope_q16 * ((s32)duty - (s32)pwm)) >> 8;   /* as core/xform.c volts_setup, PC calfile.volts */
		}
	}
	q = (long long)uv * cpv_q16 / ((long long)(probe ? probe : 1) * 1000000LL * 256LL);   /* as fw/core/trig.c:86 */
	*q8 = (s32)(z + q);
	return 0;
}

/* uV CH1 → codes × 256 by the calibration and the current channel. → OK or E_* with text. */
static int uv_to_q8(s32 v, int delta, s32 *out, struct cmd_result *r)
{
	u32 vd, duty, probe;
	const struct cal_sc_entry *sc;
	const struct cal_az_entry *az;
	int e;

	if ((e = chan_ctx(0, &vd, &duty, &probe, r)) != OK)
		return e;
	sc = cal_scale(0, vd);
	if (!sc || !sc->codes_per_volt_q16) {
		r->text = "levels in volts need the calibration scale for CH1 at this V/div (cal section 4); give codes";
		return E_STATE;
	}
	az = cal_autozero(0, vd);
	if (trig_fast_uv_q8(v, delta, sc->codes_per_volt_q16, sc->zero_q8, sc->pwm, az != 0, az ? az->slope_q16 : 0, duty, probe,
	                    out)) {
		r->text = "0 V code unknown: position PWM differs from the scale's and the file has no autozero slope for this V/div";
		return E_STATE;
	}
	return OK;
}

static int to_code(u8 unit, s32 v, int delta, u8 *code, struct cmd_result *r)
{
	s32 q8 = v;
	int e;

	if (unit == 1 && (e = uv_to_q8(v, delta, &q8, r)) != OK)
		return e;
	if (q8 < 0 || q8 > CODE_MAX_Q8) {
		r->text = delta ? "hysteresis outside 0..255 codes" : "level outside the ADC range at this V/div and position (0..255 codes)";
		return E_RANGE;
	}
	*code = (u8)((q8 + 128) >> 8);
	return OK;
}

static int bad(struct cmd_result *r, const char *t) { r->text = t; return E_BAD_ARG; }

/* Request values (Ch-037 §2), without accessing the FPGA design. */
static int check_req(const u8 *p, u32 n, struct cmd_result *r)
{
	u32 i;

	if (n < TRIG_SET_LEN)
		return E_BAD_LEN;
	if (n != (p[2] == 1 ? 96u : 64u) && n != (p[2] == 1 ? 100u : 68u))
		return E_BAD_LEN;
	if (p[2] == 1)
		return design_unsupported_need(r, 0, "trigger sequence A->B: needs a design with it (0x0039 bit 7); FAST has an edge only");
	if (p[2])
		return bad(r, "seq 0 (A only)");
	if (p[0])
		return bad(r, "mode 0: in FAST the event mode is SERIES_ARM byte 12");
	if (p[1] == 1 || p[1] == 2)
		return design_unsupported_need(r, 0, "trigger coupling filter: needs a design with it; FAST compares raw codes (dc)");
	if (p[1])
		return bad(r, "coupling 0 dc");
	if (p[3] > 1)
		return bad(r, "unit 0 codes x256, 1 uV");
	for (i = 4; i < 32; i++)
		if (p[i])
			return bad(r, "pre_permille, holdoff, delay, B: 0 (position - SERIES_ARM pre/post, hold - SERIES_ARM H)");
	if (p[32] >= 1 && p[32] <= 6)
		return design_unsupported_need(r, 0, "trigger type: FAST has the edge only (0x0039 = 1); needs a design with this type");
	if (p[32])
		return bad(r, "type 0 edge (1..6 other designs)");
	if (p[33] == 1)
		return design_unsupported_need(r, 0, "trigger source CH2: FAST triggers on CH1 only; needs a design with CH2");
	if (p[33])
		return bad(r, "source 0 CH1");
	if (p[34] > 2)
		return bad(r, "slope 0 rise, 1 fall, 2 any");
	for (i = 35; i < 40; i++)
		if (p[i])
			return bad(r, "sub, op, states: 0 (edge)");
	if (get32(p + 44) || get32(p + 52) || get32(p + 56) || get32(p + 60))
		return bad(r, "level_b, t1, t2, other_level: 0 (edge)");
	return OK;
}

/* Trigger registers: 0x0400, 0x0410…0x0416, 0x044F — read now from the FPGA design or the SERIES_ARM snapshot. → OK, *src 0/1. */
static int regs_get(u8 *r400, u8 *r41x, u8 *r44f, u8 *src, struct cmd_result *r)
{
	const u8 *s = series_r400();
	u8 o[8];
	int e;

	if (s) {
		*r400 = s[0];
		memcpy(r41x, s + 0x10, 7);
		*r44f = s[0x4F];
		*src = 1;
		return OK;
	}
	if ((e = c1_reg_read(0x0400, 1, o, r)) != OK)
		return e;
	*r400 = o[0];
	if ((e = c1_reg_read(0x0410, 7, r41x, r)) != OK || (e = c1_reg_read(0x044F, 1, r44f, r)) != OK)
		return e;
	*src = 0;
	return OK;
}

static int applied_now(const u8 *x)
{
	return T.valid && T.conv_ok && x[0] == T.r410 && x[1] == T.r411 && x[4] == T.r414 && x[6] == T.r416;
}

static int reply(u8 *o, struct cmd_result *r)
{
	u8 ev, x[7], f, src;
	int e, ap, uv;

	if ((e = regs_get(&ev, x, &f, &src, r)) != OK)
		return e;
	ap = applied_now(x);
	uv = ap && T.unit == 1;
	memset(o, 0, TRIG_OUT);
	o[3] = (u8)uv;
	o[32] = x[0];
	o[33] = (x[1] >> 5) & 1u;
	o[34] = ((x[1] >> 1) & 3u) == 3u ? 2u : (x[1] >> 1) & 3u;
	put32(o + 40, uv ? (u32)T.lvl_uv : (u32)x[4] << 8);
	put32(o + 48, uv ? T.hyst_uv : (u32)x[6] << 8);
	put32(o + 96, (u32)x[4] << 8);
	put32(o + 112, chan_seq());
	o[116] = (u8)ap;
	o[120] = x[4];
	o[121] = x[6];
	o[122] = x[1];
	o[123] = x[0];
	o[124] = ev;
	o[125] = f;
	o[126] = src;
	r->text = 0;
	r->out_len = TRIG_OUT;
	return OK;
}

/* Writing the condition (Ch-037 §2 "Write order"). → OK or E_*. */
static int write_cond(u8 r411, u8 lvl, u8 hyst, struct cmd_result *r)
{
	u8 ev, off, b[3], rb[7];
	int e, e2;

	if ((e = c1_reg_write(0x0600, (const u8 *)"\x04", 1, r)) != OK || (e = c1_reg_read(0x0400, 1, &ev, r)) != OK ||
	    (e = c1_reg_read(0x0415, 1, b + 1, r)) != OK)
		return e;
	off = ev & 0xFEu;
	if ((ev & 1u) && (e = c1_reg_write(0x0400, &off, 1, r)) != OK)
		return e;
	b[0] = lvl;
	b[2] = hyst;
	e = c1_reg_write(0x0410, (const u8 *)"\x00", 1, r);
	if (e == OK)
		e = c1_reg_write(0x0411, &r411, 1, r);
	if (e == OK)
		e = c1_reg_write(0x0414, b, 3, r);          /* place thresholds — in the same place (lanecal_after_order) */
	if (e == OK && lanecal_apply_state() == LCA_ERROR) {
		r->text = "trigger set, but per-place thresholds 0x0460..0x047F not written or not read back";
		e = E_STATE;
	}
	if ((ev & 1u) && (e2 = c1_reg_write(0x0400, &ev, 1, r)) != OK && e == OK)
		e = e2;                                   /* the event — as it was */
	if (e != OK)
		return e;
	if ((e = c1_reg_read(0x0410, 7, rb, r)) != OK)
		return e;
	if (rb[0] != 0 || rb[1] != r411 || rb[4] != lvl || rb[6] != hyst) {
		r->text = "trigger registers 0x0410..0x0416 read back differ";
		return E_STATE;
	}
	return OK;
}

static int fast_admit(struct cmd_result *r)
{
	u8 c[16];

	if (!c1_design(c, 0, 0, 0)) {
		r->text = "no family design admitted: FPGA_ARM first (S1 A4)";
		return E_STATE;
	}
	if (c[1] != 2)
		return design_unsupported_need(r, 2, "TRIG_SET/TRIG_GET need the FAST design (0x0031 = 2): FAST is loaded by power off and the loader menu");
	return OK;
}

static int trig_set(const u8 *p, u32 n, struct cmd_result *r)
{
	u8 lvl, hy, r411;
	int e;

	if ((e = check_req(p, n, r)) != OK)
		return e;
	if ((e = fast_admit(r)) != OK)
		return e;
	if (series_running()) {
		r->text = "series running: SERIES_STOP first";
		return E_BUSY;
	}
	if (n == 68) {
		u32 vd, duty, probe;
		if ((e = chan_ctx(0, &vd, &duty, &probe, r)) != OK)
			return e;
		if (get32(p + 64) != chan_seq()) {
			r->text = "settings changed by another controller (settings_seq)";
			return E_CONFLICT;
		}
	}
	if ((e = to_code(p[3], (s32)get32(p + 40), 0, &lvl, r)) != OK || (e = to_code(p[3], (s32)get32(p + 48), 1, &hy, r)) != OK)
		return e;
	r411 = (u8)(p[34] << 1);
	T.valid = 0;                                  /* while writing — "not applied" (refused midway — applied 0) */
	if ((e = write_cond(r411, lvl, hy, r)) != OK)
		return e;
	T.valid = 1;
	T.conv_ok = 1;
	T.unit = p[3];
	T.slope = p[34];
	T.r410 = 0; T.r411 = r411; T.r414 = lvl; T.r416 = hy;
	T.lvl_uv = (s32)get32(p + 40);
	T.hyst_uv = get32(p + 48);
	return reply(r->out, r);
}

void trig_fast_resync(void)
{
	static u8 scratch[64];
	struct cmd_result r = { scratch, 0, 0, 0 };
	u8 x[7], lvl, hy;

	if (in_resync || !T.valid || T.unit != 1 || series_running() || rxcal_busy() || lanecal_busy())
		return;                                   /* the calibration drives the channel itself: recalculation — at TRIG_GET / SERIES_ARM after it */
	in_resync = 1;
	if (c1_reg_read(0x0410, 7, x, &r) != OK || !(x[0] == T.r410 && x[1] == T.r411 && x[4] == T.r414 && x[6] == T.r416))
		goto out;                                 /* registers changed from the PC — the recalculation is not ours */
	if (to_code(1, T.lvl_uv, 0, &lvl, &r) != OK || to_code(1, (s32)T.hyst_uv, 1, &hy, &r) != OK) {
		T.conv_ok = 0;                            /* the FPGA design keeps the previous level; TRIG_GET: applied 0 */
		goto out;
	}
	T.conv_ok = 1;
	if (lvl == T.r414 && hy == T.r416)
		goto out;
	if (write_cond(T.r411, lvl, hy, &r) != OK) {
		T.conv_ok = 0;
		goto out;
	}
	T.r414 = lvl;
	T.r416 = hy;
out:
	in_resync = 0;
}

int trig_fast_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r)
{
	int e;

	if (cmd == C_TRIG_SET)
		return trig_set(p, n, r);
	if (cmd != C_TRIG_GET)
		return E_UNKNOWN_CMD;
	if (n)
		return E_BAD_LEN;
	if ((e = fast_admit(r)) != OK)
		return e;
	trig_fast_resync();                           /* uV: to the current channel (if a change went past, e.g. during calibration) */
	return reply(r->out, r);
}

int trig_fast_desc_json(char *b, u32 cap, const u8 *x)
{
	static const char *const sl[4] = { "rise", "fall", "any", "any" };
	char lu[16], hu[16];
	int ap = applied_now(x + 0x10), uv = ap && T.unit == 1, n;

	if (uv) {
		ksnprintf(lu, sizeof lu, "%d", T.lvl_uv);
		ksnprintf(hu, sizeof hu, "%u", T.hyst_uv);
	} else {
		memcpy(lu, "null", 5);
		memcpy(hu, "null", 5);
	}
	n = ksnprintf(b, cap, "\"trigger\":{\"type\":\"%s\",\"source\":\"CH%u\",\"slope\":\"%s\",\"level_code\":%u,\"hyst_code\":%u,"
	              "\"level_uV\":%s,\"hyst_uV\":%s,\"applied\":%s}", x[0x10] ? "other" : "edge", ((x[0x11] >> 5) & 1u) + 1u,
	              sl[(x[0x11] >> 1) & 3u], x[0x14], x[0x16], lu, hu, ap ? "true" : "false");
	return n > 0 && (u32)n < cap - 1u ? n : 0;
}

/* GET_CAPS commands (format host/dpos2/mcp2/caps.py; fields of the former fw/core/caps.c D_TRIG_SET, those not executed in FAST — const 0). */
#define Z(nm, t) "{\"name\":\"" nm "\",\"type\":\"" t "\",\"const\":0}"
#define TRIG_REPLY "[{\"name\":\"mode\",\"type\":\"u8\"},{\"name\":\"coupling\",\"type\":\"u8\"},{\"name\":\"seq\",\"type\":\"u8\"}," \
	"{\"name\":\"unit\",\"type\":\"u8\",\"enum\":[\"codes_q8\",\"uV\"]},{\"name\":\"_r4\",\"type\":\"u32\"},{\"name\":\"_r8\",\"type\":\"u32\"}," \
	"{\"name\":\"_r12\",\"type\":\"u32\"},{\"name\":\"_r16\",\"type\":\"u64\"},{\"name\":\"_r24\",\"type\":\"u32\"},{\"name\":\"_r28\",\"type\":\"u32\"}," \
	"{\"name\":\"a_type\",\"type\":\"u8\",\"enum\":[\"edge\",\"window\",\"pulse\",\"runt\",\"timeout\",\"slope\",\"logic\"]}," \
	"{\"name\":\"a_source\",\"type\":\"u8\",\"enum\":[\"CH1\",\"CH2\"]},{\"name\":\"a_slope\",\"type\":\"u8\",\"enum\":[\"rise\",\"fall\",\"any\"]}," \
	"{\"name\":\"_a35\",\"type\":\"u8\"},{\"name\":\"_a36\",\"type\":\"u32\"},{\"name\":\"a_level\",\"type\":\"i32\",\"doc\":\"unit\"}," \
	"{\"name\":\"_a44\",\"type\":\"i32\"},{\"name\":\"a_hyst\",\"type\":\"u32\",\"doc\":\"unit\"},{\"name\":\"_a52\",\"type\":\"u32\"}," \
	"{\"name\":\"_a56\",\"type\":\"u32\"},{\"name\":\"_a60\",\"type\":\"i32\"},{\"name\":\"_b0\",\"type\":\"u64\"},{\"name\":\"_b8\",\"type\":\"u64\"},{\"name\":\"_b16\",\"type\":\"u64\"},{\"name\":\"_b24\",\"type\":\"u64\"}," \
	"{\"name\":\"level_code_q8\",\"type\":\"i32\"},{\"name\":\"_l100\",\"type\":\"u32\"},{\"name\":\"_l104\",\"type\":\"u32\"},{\"name\":\"_l108\",\"type\":\"u32\"}," \
	"{\"name\":\"settings_seq\",\"type\":\"u32\"},{\"name\":\"applied\",\"type\":\"u8\"},{\"name\":\"_p117\",\"type\":\"u8\"},{\"name\":\"_p118\",\"type\":\"u16\"}," \
	"{\"name\":\"level_code\",\"type\":\"u8\"},{\"name\":\"hyst_code\",\"type\":\"u8\"},{\"name\":\"reg_0411\",\"type\":\"u8\"}," \
	"{\"name\":\"reg_0410\",\"type\":\"u8\"},{\"name\":\"reg_0400\",\"type\":\"u8\",\"doc\":\"bit0 event on, bits5:4 source\"}," \
	"{\"name\":\"reg_044F\",\"type\":\"u8\",\"doc\":\"bit7 not accepted by the design\"}," \
	"{\"name\":\"from\",\"type\":\"u8\",\"enum\":[\"design\",\"series_arm_snapshot\"]},{\"name\":\"_p127\",\"type\":\"u8\"}]"
static const char D_SET[] =
	",\"doc\":\"FAST trigger condition (Ch-037 2): edge on CH1, level and hysteresis in codes x256 or uV "
	"(calibration of CH1 at the current V/div, position and probe); the event mode, pre/post and hold are SERIES_ARM fields; "
	"E_BUSY while a series runs\",\"params\":["
	Z("mode", "u8") "," Z("coupling", "u8") "," Z("seq", "u8") ","
	"{\"name\":\"unit\",\"type\":\"u8\",\"enum\":[\"codes_q8\",\"uV\"],\"default\":\"codes_q8\"},"
	Z("pre_permille", "u16") "," Z("_pad", "u16") "," Z("holdoff_ns", "u32") "," Z("holdoff_events", "u32") ","
	Z("delay_ns", "u64") "," Z("b_delay_ns", "u32") "," Z("b_count", "u32") ","
	"{\"name\":\"a_type\",\"type\":\"u8\",\"enum\":[\"edge\"],\"default\":\"edge\"},"
	"{\"name\":\"a_source\",\"type\":\"u8\",\"enum\":[\"CH1\",\"CH2\"],\"default\":\"CH1\",\"doc\":\"CH2: E_UNSUPPORTED 0x0200 (needs a design)\"},"
	"{\"name\":\"a_slope\",\"type\":\"u8\",\"enum\":[\"rise\",\"fall\",\"any\"],\"default\":\"rise\"},"
	Z("a_sub", "u8") "," Z("a_op", "u8") "," Z("a_state_src", "u8") "," Z("a_state_other", "u8") "," Z("_a_pad", "u8") ","
	"{\"name\":\"a_level\",\"type\":\"i32\",\"default\":32768,\"doc\":\"codes x256 (0..65280) or uV; rounded to a whole code\"},"
	Z("a_level_b", "i32") ","
	"{\"name\":\"a_hyst\",\"type\":\"u32\",\"default\":0,\"doc\":\"codes x256 (0..65280) or uV\"},"
	Z("a_t1_ns", "u32") "," Z("a_t2_ns", "u32") "," Z("a_other_level", "i32") ","
	"{\"name\":\"expect_seq\",\"type\":\"u32\",\"optional\":true,\"doc\":\"channel settings_seq -> E_CONFLICT (14)\"}],"
	"\"reply\":" TRIG_REPLY;
static const char D_GET[] =
	",\"doc\":\"FAST trigger as the design has it (Ch-037 3); during a series - the SERIES_ARM snapshot\","
	"\"params\":[],\"reply\":" TRIG_REPLY;

const char *trig_fast_cmd_desc(u16 cmd) { return cmd == C_TRIG_SET ? D_SET : cmd == C_TRIG_GET ? D_GET : 0; }
