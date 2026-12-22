/* CH1/CH2 channel input (chan.h; 0x0100…0x0105; P-8 B1).
 *
 * Addresses and values (as mcpscope/fpga/s9_ana.v and the former fw/core/fpga_map.c:260-323 for scope9):
 *   0x0300 / 0x0304  V/div CH1 / CH2, index 0…11 (0 — the coarsest)         — relay
 *   0x0301 / 0x0305  bandwidth: 0 full, 1 150 MHz, 2 20 MHz                  — relays and switches
 *   0x0302 / 0x0306  coupling: 1 AC, 0 DC                                    — relay
 *   0x0310 / 0x0312  vertical position, 12-bit PWM, 2 bytes (low first; the high byte applies)
 * Layout of the CH_SET request and the CH_GET reply — of the former core (fw/core/cmds_v2.c:72-97, ch_out; host/dpos2/calproc.py:418-420):
 *   u8 ch (0 CH1, 1 CH2), u8 mask, u8 on, u8 vdiv, u8 probe, u8 ac, u8 bw, u8 0, s32 offset_codes, u32 duty, s32 offset_uv
 *   [, u32 expected settings_seq] → 28 bytes ch_out.
 * Differences from the former core (there — analog.c for scope8): offset in codes and volts (mask bits 32, 128) requires zero and
 * scale calibration (B4) — E_UNSUPPORTED; position is set only by PWM (bit 64, "duty"); channel on/off (bit 1) is
 * the channel mode 0x0308, the app does not write it — E_UNSUPPORTED; index 12 (2 mV = 5 mV relay + digital ×2.5) — E_BAD_ARG;
 * changes apply at once (not deferred), relays — waiting for the safety rule item 11 window inside the command.
 * settings_seq — the channel state number: +1 for every write actually made and every probe change. */
#include "hw.h"
#include "proto.h"
#include "fpga_bus.h"
#include "c1_cmds.h"
#include "chan.h"
#include "design.h"
#include "trig_fast.h"
#include "series.h"

enum { F_ON = 1, F_VDIV = 2, F_PROBE = 4, F_AC = 8, F_BW = 16, F_OFFSET = 32, F_DUTY = 64, F_OFFSET_UV = 128 };

static const u16 A_VDIV[CHAN_N] = { 0x0300, 0x0304 }, A_BW[CHAN_N] = { 0x0301, 0x0305 }, A_AC[CHAN_N] = { 0x0302, 0x0306 },
                 A_DUTY[CHAN_N] = { 0x0310, 0x0312 };

struct chm { u8 vdiv, bw, ac, probe; u16 duty; };
static struct chm m[CHAN_N] = { { 0, 0, 0, 1, 1400 }, { 0, 0, 0, 1, 1400 } };   /* after load 0, 0, DC; PWM 1400 */
static u8 m_mode = 1;                                            /* 0x0308 after load — 1 */
static u32 seq, relay_ms, relay_ever;
/* P-10 Z1 (Ch-037 §8): input at SERIES_ARM — for the series description, SERIES_STAT and CH_GET/SETTINGS_GET during a series */
static struct { struct chm m[CHAN_N]; u8 mode, valid; u32 seq; } snap;

static void put32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }
static u32 get32(const u8 *p) { return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }

int chan_is_cmd(u16 cmd) { return cmd >= C_CH_SET && cmd <= C_SETTINGS_GET; }
int chan_has_ch2(const u8 c[16]) { return (c[4] & 0x20) != 0; }

/* Input relays (V/div, divider, coupling, bandwidth — relays and switches, "at most 5 times per second"): register and channel. */
static int relay_reg(u32 a, u32 *ch)
{
	for (u32 i = 0; i < CHAN_N; i++)
		if (a == A_VDIV[i] || a == A_BW[i] || a == A_AC[i]) {
			*ch = i;
			return 1;
		}
	return 0;
}

static void relay_wait(u32 ms_from_last)
{
	while (relay_ever && time_ms() - relay_ms < ms_from_last) {
		wdog_feed();
		delay_us(1000);
	}
}

const char *chan_writable(u32 a, u32 n, const u8 *d, const u8 c[16])
{
	u32 ch, e = a + n - 1, v;

	if (!n || e > 0xffffu || a > 0x03FFu || e < 0x0300u)
		return "not an input channel register (0x0300..0x03FF)";
	if (relay_reg(a, &ch) && n == 1) {
		if (ch && !chan_has_ch2(c))
			return "CH2 0x0304..6: design has no CH2 (0x0034 bit 5 = 0)";
		v = d[0];
		if (a == A_VDIV[ch])
			return v <= CHAN_VDIV_MAX ? 0 : "V/div 0x0300/0x0304: index 0..11 (20 V..5 mV/div)";
		if (a == A_BW[ch])
			return v <= CHAN_BW_MAX ? 0 : "bandwidth 0x0301/0x0305: 0 full, 1 150 MHz, 2 20 MHz";
		return v <= 1 ? 0 : "coupling 0x0302/0x0306: 0 DC, 1 AC";
	}
	if ((a == A_DUTY[0] || a == A_DUTY[1]) && n == 2) {
		if (a == A_DUTY[1] && !chan_has_ch2(c))
			return "CH2 0x0312: design has no CH2 (0x0034 bit 5 = 0)";
		v = d[0] | (u32)d[1] << 8;
		return v >= CHAN_DUTY_MIN && v <= CHAN_DUTY_MAX ? 0 : "position 0x0310/0x0312 (PWM, 2 bytes): 200..3900";
	}
	if (a <= 0x0309 && e >= 0x0308)
		return "0x0308 channel mode, 0x0309 pin 41: not written by this app";
	if (a <= 0x0317 && e >= 0x0314)
		return "0x0314..0x0317 generator PWM: not written (rule 23)";
	return "0x03xx: one register per write; relays 1 byte, position 2";
}

int chan_write_pre(u32 a, u32 n, const u8 *d)
{
	u32 ch;
	u8 cur;

	if (n != 1 || !relay_reg(a, &ch))
		return 0;
	if (!fpga_r16((u16)a, &cur, 1) && cur == d[0]) {
		chan_write_post(a, 0, d);                /* mirror = register; relays are not touched */
		return 1;
	}
	relay_wait(CHAN_RELAY_GAP_MS);
	return c1_design_same() ? 0 : -1;        /* review P-8 B1, finding 1: the FPGA design may have been changed during the wait — recognise again */
}

/* n == 0 — mirror only (the value is already in the register). */
void chan_write_post(u32 a, u32 n, const u8 *d)
{
	u32 ch;

	for (ch = 0; ch < CHAN_N; ch++) {
		if (a == A_VDIV[ch])
			m[ch].vdiv = d[0];
		else if (a == A_BW[ch])
			m[ch].bw = d[0];
		else if (a == A_AC[ch])
			m[ch].ac = d[0];
		else if (a == A_DUTY[ch] && n == 2)
			m[ch].duty = (u16)(d[0] | d[1] << 8);
		else
			continue;
		break;
	}
	if (!n || ch == CHAN_N)
		return;
	seq++;
	if (relay_reg(a, &ch)) {
		relay_ms = time_ms();
		relay_ever = 1;
		relay_wait(CHAN_SETTLE_MS);
	}
}

/* After admission: relays 0x0300…0x0306 (what is needed to return to the coarse range). PWM and 0x0308 are read in CH_GET/CH_SET (refresh). */
void chan_after_arm(const u8 c[16])
{
	u8 b[7];

	(void)c;
	if (fpga_r16(0x0300, b, 7))
		return;
	for (u32 ch = 0; ch < CHAN_N; ch++) {
		m[ch].vdiv = b[A_VDIV[ch] - 0x0300];
		m[ch].bw = b[A_BW[ch] - 0x0300];
		m[ch].ac = b[A_AC[ch] - 0x0300];
	}
}

u32 chan_safe_list(u16 out[CHAN_N])
{
	u8 c[16];
	u32 k = 0;

	if (!c1_design(c, 0, 0, 0))
		return 0;
	/* review P-8 B1, finding 2: always, not by the mirror (the read at FPGA_ARM may have failed); already 0 — chan_write_pre does not write */
	for (u32 ch = 0; ch < (chan_has_ch2(c) ? 2u : 1u); ch++)
		out[k++] = A_VDIV[ch];
	return k;
}

/* Read back through the admission check (need_armed) — c1_reg_read; → OK or a code. */
static int refresh(struct cmd_result *r)
{
	u8 b[9], w[4];
	int e;

	if ((e = c1_reg_read(0x0300, 9, b, r)) != OK || (e = c1_reg_read(0x0310, 4, w, r)) != OK)
		return e;
	for (u32 ch = 0; ch < CHAN_N; ch++) {
		m[ch].vdiv = b[A_VDIV[ch] - 0x0300];
		m[ch].bw = b[A_BW[ch] - 0x0300];
		m[ch].ac = b[A_AC[ch] - 0x0300];
		m[ch].duty = (u16)(w[2 * ch] | w[2 * ch + 1] << 8);
	}
	m_mode = b[8];
	r->out_len = 0;
	return OK;
}

int chan_ctx(u32 ch, u32 *vdiv, u32 *duty, u32 *probe, struct cmd_result *r)
{
	int e = refresh(r);

	if (e != OK || ch >= CHAN_N)
		return e != OK ? e : E_BAD_ARG;
	*vdiv = m[ch].vdiv;
	*duty = m[ch].duty;
	*probe = m[ch].probe;
	return OK;
}

u32 chan_seq(void) { return seq; }

static u32 ch_out_of(u32 ch, const u8 c[16], u8 *o, const struct chm *m, u8 m_mode, u32 seq)   /* 28 bytes, layout fw/core/cmds_v2.c ch_out; m — set of CHAN_N channels */
{
	u32 bw = m[ch].bw;

	o[0] = (u8)ch;
	o[1] = (u8)(ch == 0 ? 1 : chan_has_ch2(c) && m_mode == 0);
	o[2] = m[ch].vdiv; o[3] = m[ch].probe; o[4] = m[ch].ac; o[5] = (u8)bw;
	o[6] = (u8)(bw == 0 && m_mode == 0 ? 1 : bw);   /* s9_ana.v: with two channels "full" = 150 MHz */
	o[7] = 1 << 1;                                  /* bit 1: position set by PWM; no pending, autozero, 2 mV */
	put32(o + 8, m[ch].duty);
	put32(o + 12, 0);
	put32(o + 16, seq);
	put32(o + 20, 0);                               /* the 60 ms settling was already waited out in the command */
	put32(o + 24, 0);
	return 28;
}

static u32 ch_out(u32 ch, const u8 c[16], u8 *o) { return ch_out_of(ch, c, o, m, m_mode, seq); }

int chan_snapshot(struct cmd_result *r)
{
	int e = refresh(r);

	if (e != OK)
		return e;
	memcpy(snap.m, m, sizeof m);
	snap.mode = m_mode;
	snap.seq = seq;
	snap.valid = 1;
	r->out_len = 0;
	return OK;
}

static const u16 MV12[12] = { 20000, 10000, 5000, 2000, 1000, 500, 200, 100, 50, 20, 10, 5 };
static const u16 BWM[3] = { 350, 150, 20 };

int chan_snap_get(u32 ch, struct chan_snap *o)
{
	if (!snap.valid || ch >= CHAN_N)
		return 0;
	o->vdiv = snap.m[ch].vdiv;
	o->probe = snap.m[ch].probe;
	o->ac = snap.m[ch].ac;
	o->bw = snap.m[ch].bw;
	o->duty = snap.m[ch].duty;
	o->vdiv_mv = snap.m[ch].vdiv <= 11 ? MV12[snap.m[ch].vdiv] : 0;
	o->bw_mhz = snap.m[ch].bw <= 2 ? BWM[snap.m[ch].bw] : 0;
	o->seq = snap.seq;
	return 1;
}

struct wr { u16 a; u8 n; u8 d[2]; };

static int ch_set(const u8 *p, u32 n, struct cmd_result *r)
{
	struct wr w[4];
	u32 ch, mask, k = 0, duty, i;
	u8 c[16];
	const char *why;
	int e;

	if (n != 20 && n != 24)
		return E_BAD_LEN;
	ch = p[0];
	mask = p[1];
	if (ch >= CHAN_N) {
		r->text = "channel 0 (CH1) or 1 (CH2)";
		return E_BAD_ARG;
	}
	if (!c1_design(c, 0, 0, 0)) {
		r->text = "no family design admitted: FPGA_ARM first (S1 A4)";
		return E_STATE;
	}
	if (n == 24 && get32(p + 20) != seq) {
		r->text = "channel settings changed by another controller (seq)";
		return E_CONFLICT;
	}
	if (ch && !chan_has_ch2(c)) {
		return design_unsupported_need(r, 0, "CH2: design has no CH2 (0x0034 bit 5 = 0); need one with CH2");   /* Ch-034 §5: 0x0200 (kind unknown) */
	}
	if (mask & F_ON) {
		r->text = "channel on/off = mode 0x0308: not set by this app";
		return E_UNSUPPORTED;
	}
	if (mask & (F_OFFSET | F_OFFSET_UV)) {
		r->text = "offset codes/volts need zero calibration (B4): use duty";
		return E_UNSUPPORTED;
	}
	if (p[7]) {
		r->text = "byte 7 is 0";
		return E_BAD_ARG;
	}
	if ((mask & F_VDIV) && p[3] > CHAN_VDIV_MAX) {
		r->text = "vdiv index 0..11 (20 V..5 mV/div at 1X); no 2 mV";
		return E_BAD_ARG;
	}
	if ((mask & F_PROBE) && p[4] != 1 && p[4] != 10 && p[4] != 100) {
		r->text = "probe 1, 10 or 100 (as on the probe; not detected)";
		return E_BAD_ARG;
	}
	if ((mask & F_AC) && p[5] > 1) {
		r->text = "coupling 0 DC, 1 AC";
		return E_BAD_ARG;
	}
	if ((mask & F_BW) && p[6] > CHAN_BW_MAX) {
		r->text = "bw 0 full (350 MHz), 1 150 MHz, 2 20 MHz";
		return E_BAD_ARG;
	}
	duty = get32(p + 12);
	if ((mask & F_DUTY) && (duty < CHAN_DUTY_MIN || duty > CHAN_DUTY_MAX)) {
		r->text = "duty (position PWM) 200..3900";
		return E_BAD_ARG;
	}
	if (mask & F_VDIV)
		w[k++] = (struct wr){ A_VDIV[ch], 1, { p[3], 0 } };
	if (mask & F_BW)
		w[k++] = (struct wr){ A_BW[ch], 1, { p[6], 0 } };
	if (mask & F_AC)
		w[k++] = (struct wr){ A_AC[ch], 1, { p[5], 0 } };
	if (mask & F_DUTY)
		w[k++] = (struct wr){ A_DUTY[ch], 2, { (u8)duty, (u8)(duty >> 8) } };
	for (i = 0; i < k; i++)                     /* check everything before the first write */
		if ((why = chan_writable(w[i].a, w[i].n, w[i].d, c)) != 0) {
			r->text = why;
			return E_BAD_ARG;
		}
	for (i = 0; i < k; i++)                     /* the same check once more inside — c1_writable in reg_write */
		if ((e = c1_reg_write(w[i].a, w[i].d, w[i].n, r)) != OK)
			return e;
	if ((mask & F_PROBE) && m[ch].probe != p[4]) {
		m[ch].probe = p[4];
		seq++;
		if (!ch)
			trig_fast_resync();               /* P-10 Z1: trigger level in uV — to the new probe (Ch-037 §2.1) */
	}
	if ((e = refresh(r)) != OK)
		return e;
	r->text = 0;
	r->out_len = ch_out(ch, c, r->out);
	return OK;
}

struct jw { char *b; u32 size, n, over; };
static void js(struct jw *w, const char *s)
{
	while (*s) {
		if (w->n + 1 >= w->size) {
			w->over = 1;
			return;
		}
		w->b[w->n++] = *s++;
	}
	w->b[w->n] = 0;
}
static void jf(struct jw *w, const char *fmt, u32 a, u32 b)
{
	char t[96];
	ksnprintf(t, sizeof t, fmt, a, b);
	js(w, t);
}

static u32 settings_json_of(const u8 c[16], char *buf, u32 size, const struct chm *m, u8 m_mode, u32 seq)
{
	static const u16 mv[12] = { 20000, 10000, 5000, 2000, 1000, 500, 200, 100, 50, 20, 10, 5 };
	static const u16 mhz[3] = { 350, 150, 20 };
	struct jw w = { buf, size, 0, 0 };

	if (!size)
		return 0;
	buf[0] = 0;
	js(&w, "{\"channels\":[");
	for (u32 ch = 0; ch < CHAN_N; ch++) {
		js(&w, ch ? ",{" : "{");
		jf(&w, "\"ch\":%u,\"vdiv\":%u", ch + 1, m[ch].vdiv);
		js(&w, ch == 0 || chan_has_ch2(c) ? ",\"writable\":true" : ",\"writable\":false");
		jf(&w, ",\"vdiv_mV\":%u,\"probe\":%u", m[ch].vdiv <= 11 ? mv[m[ch].vdiv] : 0, m[ch].probe);
		js(&w, m[ch].ac ? ",\"coupling\":\"ac\"" : ",\"coupling\":\"dc\"");
		jf(&w, ",\"bw_MHz\":%u,\"duty\":%u}", m[ch].bw <= 2 ? mhz[m[ch].bw] : 0, m[ch].duty);
	}
	jf(&w, "],\"chmode\":%u,\"settings_seq\":%u}", m_mode, seq);
	return w.over ? 0 : w.n;
}

static u32 settings_json(const u8 c[16], char *buf, u32 size) { return settings_json_of(c, buf, size, m, m_mode, seq); }

int chan_cmd(u16 cmd, const u8 *p, u32 n, struct cmd_result *r)
{
	u8 c[16];
	int e;

	switch (cmd) {
	case C_CH_SET:
		return ch_set(p, n, r);
	case C_CH_GET:
		if (n != 1)
			return E_BAD_LEN;
		if (p[0] >= CHAN_N) {
			r->text = "channel 0 (CH1) or 1 (CH2)";
			return E_BAD_ARG;
		}
		if (!c1_design(c, 0, 0, 0)) {
			r->text = "no family design admitted: FPGA_ARM first (S1 A4)";
			return E_STATE;
		}
		if (series_running() && snap.valid) {  /* P-10 Z1 (Ch-037 §8): the bus belongs to CSI — input at arming */
			r->out_len = ch_out_of(p[0], c, r->out, snap.m, snap.mode, snap.seq);
			return OK;
		}
		if ((e = refresh(r)) != OK)
			return e;
		r->out_len = ch_out(p[0], c, r->out);
		return OK;
	case C_AUTOZERO:
	case C_AUTOZERO_STAT:
	case C_ZERO_GET:
		r->text = "autozero/zero table: zero calibration method is B4, not here";
		return E_UNSUPPORTED;
	case C_SETTINGS_GET:
		if (n)
			return E_BAD_LEN;
		if (!c1_design(c, 0, 0, 0)) {
			r->text = "no family design admitted: FPGA_ARM first (S1 A4)";
			return E_STATE;
		}
		if (series_running() && snap.valid)    /* P-10 Z1 (Ch-037 §8): input at arming */
			r->out_len = settings_json_of(c, (char *)r->out, MAX_RESP, snap.m, snap.mode, snap.seq);
		else if ((e = refresh(r)) != OK)
			return e;
		else
			r->out_len = settings_json(c, (char *)r->out, MAX_RESP);
		if (!r->out_len) {
			r->text = "settings do not fit";
			return E_OVERFLOW;
		}
		return OK;
	}
	return E_UNKNOWN_CMD;
}

/* Parameter description for GET_CAPS (host/dpos2/mcp2/caps.py: params/reply, mask_of, index_of, add, optional). The "offset_*" fields
 * stay in the layout (fields are never removed), their mask bit gives E_UNSUPPORTED — stated in doc. */
#define VDIV_LIST "[20000,10000,5000,2000,1000,500,200,100,50,20,10,5]"
#define BW_LIST "[350,150,20]"
#define CH_REPLY "[{\"name\":\"ch\",\"type\":\"u8\",\"add\":-1},{\"name\":\"enabled\",\"type\":\"u8\"}," \
	"{\"name\":\"vdiv_mV\",\"type\":\"u8\",\"index_of\":" VDIV_LIST "},{\"name\":\"probe\",\"type\":\"u8\"}," \
	"{\"name\":\"coupling\",\"type\":\"u8\",\"enum\":[\"dc\",\"ac\"]},{\"name\":\"bw_MHz\",\"type\":\"u8\",\"index_of\":" BW_LIST "}," \
	"{\"name\":\"bw_effective_MHz\",\"type\":\"u8\",\"index_of\":" BW_LIST "}," \
	"{\"name\":\"flags\",\"type\":\"u8\",\"doc\":\"bit1 position set by duty (always)\"}," \
	"{\"name\":\"duty\",\"type\":\"u32\"},{\"name\":\"_offset_codes\",\"type\":\"i32\"},{\"name\":\"settings_seq\",\"type\":\"u32\"}," \
	"{\"name\":\"ready_in_ms\",\"type\":\"u32\"},{\"name\":\"_offset_uv\",\"type\":\"i32\"}]"
#define CH_PARAM "{\"name\":\"ch\",\"type\":\"u8\",\"min\":1,\"max\":2,\"add\":-1,\"doc\":\"2 only with a design that has CH2 " \
	"(GET_CAPS design.caps common_blocks bit 5); else E_UNSUPPORTED\"}"

static const char CAPS[] =
	"\"CH_SET\":{\"cmd\":256,\"doc\":\"input of one channel (S1 A7); relays at most 5 changes/s, 60 ms settle - the command "
	"waits; probe is what the user says (not detected)\",\"params\":[" CH_PARAM ","
	"{\"name\":\"mask\",\"type\":\"u8\",\"mask_of\":[\"enabled\",\"vdiv_mV\",\"probe\",\"coupling\",\"bw_MHz\",\"offset_codes\",\"duty\",\"offset_uv\"]},"
	"{\"name\":\"enabled\",\"type\":\"u8\",\"min\":0,\"max\":1,\"doc\":\"not in this app: E_UNSUPPORTED (channel mode)\"},"
	"{\"name\":\"vdiv_mV\",\"type\":\"u8\",\"index_of\":" VDIV_LIST ",\"unit\":\"mV/div at 1X\"},"
	"{\"name\":\"probe\",\"type\":\"u8\",\"values\":[1,10,100]},"
	"{\"name\":\"coupling\",\"type\":\"u8\",\"enum\":[\"dc\",\"ac\"]},"
	"{\"name\":\"bw_MHz\",\"type\":\"u8\",\"index_of\":" BW_LIST "},"
	"{\"name\":\"_pad\",\"type\":\"u8\",\"const\":0},"
	"{\"name\":\"offset_codes\",\"type\":\"i32\",\"min\":-1024,\"max\":1024,\"doc\":\"not in this app: E_UNSUPPORTED (zero calibration B4)\"},"
	"{\"name\":\"duty\",\"type\":\"u32\",\"min\":200,\"max\":3900,\"doc\":\"vertical position, 12-bit PWM\"},"
	"{\"name\":\"offset_uv\",\"type\":\"i32\",\"doc\":\"not in this app: E_UNSUPPORTED (zero and scale calibration B4)\"},"
	"{\"name\":\"expect_seq\",\"type\":\"u32\",\"optional\":true,\"doc\":\"settings_seq the PC last saw: changed -> E_CONFLICT (14)\"}],"
	"\"reply\":" CH_REPLY "},"
	"\"CH_GET\":{\"cmd\":257,\"params\":[" CH_PARAM "],\"reply\":" CH_REPLY "},"
	"\"SETTINGS_GET\":{\"cmd\":261,\"doc\":\"channel settings read back from the design\",\"params\":[],\"reply\":[],\"reply_tail\":\"json\"}";

u32 chan_caps_json(char *buf, u32 size)
{
	u32 k = sizeof CAPS - 1;

	if (k + 1 > size)
		return 0;
	memcpy(buf, CAPS, k + 1);
	return k;
}
