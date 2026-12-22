/* Register map per FPGA design (fpga_map.h). scope8 registers: patch/fpga/scope/scope8.v (docs/46 §5); multi-byte values
 * there are high byte first. scope9: patch/fpga/scope9/s9_bus.v and the s9 blocks (docs/52 §2), little-endian, 16-bit address. */
#include "fpga_map.h"
#include "fpga_bus.h"

/* From the last fpga_id_read: signature 'S' '9' → scope9; 'S' '8', no signature (scope8 < 0xC2D7 answers 00) or the stock
 * design → the scope8 map; any other signature or no ID → 0, and every fm_* call refuses (FM_UNSUPPORTED). */
int fpga_map_kind(void)
{
	return fpga_kind == 9 ? FM_SCOPE9 : fpga_kind == 8 ? FM_SCOPE8 : 0;
}

int fpga_map_detect(void)
{
	u8 id[FPGA_ID_LEN];
	fpga_id_read(id);
	return fpga_map_kind();
}

#define S9 (fpga_map_kind() == FM_SCOPE9)

static void w16le(u16 a, u32 v)
{
	u8 b[2] = { (u8)v, (u8)(v >> 8) };
	fpga_w16(a, b, 2);                          /* the high byte applies the value (scope9 commit on the last byte) */
}

static void w8be(u8 r, u32 v)
{
	u8 b[2] = { (u8)(v >> 8), (u8)v };
	fpga_regw(r, b, 2);
}

/* ---- stream */
int fm_stream(u8 mode8)
{
	if (!fpga_map_kind())
		return FM_UNSUPPORTED;
	if (!S9) {
		fpga_regw1(0x7E, mode8);
		return 0;
	}
	if (mode8 & 1)
		fpga_w16_1(0x0A01, (u8)(mode8 >> 4 & 7));   /* lane first, then on */
	fpga_w16_1(0x0A00, (u8)(mode8 & 3));
	return 0;
}

int fm_stream_lines(u32 lines)
{
	if (!fpga_map_kind())
		return FM_UNSUPPORTED;
	if (S9)
		w16le(0x0A02, lines & 0x1fff);
	else
		w8be(0x56, lines & 0x1fff);
	return 0;
}

int fm_rice(int on, u32 order, u32 bits)
{
	if (!fpga_map_kind())
		return FM_UNSUPPORTED;
	u8 c = (u8)(1 | (order & 3) << 4);
	if (S9) {
		if (on)
			fpga_w16_1(0x0A05, (u8)bits);
		fpga_w16_1(0x0A04, on ? c : 0);
	} else {
		if (on)
			fpga_regw1(0x51, (u8)bits);
		fpga_regw1(0x50, on ? c : 0);
	}
	return 0;
}

int fm_rice_mids(const u8 mid[8])
{
	if (!fpga_map_kind())
		return FM_UNSUPPORTED;
	if (S9) {
		fpga_w16(0x0A08, mid, 8);
		return 0;
	}
	for (u32 i = 0; i < 8; i++)                 /* scope8: one register per lane, 0x58 + n (scope8.v rc_mids[8*cmd[2:0]]) */
		fpga_regw1((u8)(0x58 + i), mid[i]);
	return 0;
}

int fm_rice_status(u32 *busy, u32 *ovf, u32 *drop)
{
	if (!fpga_map_kind())
		return FM_UNSUPPORTED;
	u8 s, d[2];
	if (S9) {
		fpga_r16(0x0A10, &s, 1);
		fpga_r16(0x0A11, d, 2);                 /* reading the low byte latches the high one */
		*drop = d[0] | (u32)d[1] << 8;
	} else {
		fpga_regr(0x53, &s, 1);
		fpga_regr(0x54, d, 1);
		fpga_regr(0x55, d + 1, 1);
		*drop = d[0] | (u32)d[1] << 8;
	}
	*busy = s & 1;
	*ovf = s >> 1 & 1;
	return 0;
}

/* ---- scope9-S: block G (decimation) and the Rice v2 coder (docs/63 §1–§4; addresses as built in patch/fpga/scope9/
 * s9_stream.v — 63 §4 proposed K v2 at 0x0A00 too, which is the stream register; the design keeps the stream map and adds
 * 0x0A06 source / 0x0A18-19 middle). Capabilities 0x0012/13: bit 13 G, bit 14 Rice v2 (scope9.v CAPS). */
u32 fm_caps(void)
{
	u8 c[2] = { 0, 0 };

	if (!S9)
		return 0;
	fpga_r16(0x0012, c, 2);
	return c[0] | (u32)c[1] << 8;
}

int fm_has_dec(void) { return (fm_caps() & (1u << 13 | 1u << 14)) == (1u << 13 | 1u << 14); }   /* G feeding Rice v2 */
int fm_has_rk2(void) { return (fm_caps() >> 14) & 1; }

int fm_dec_set(u32 mode, u32 n, u32 sh, u32 ow, int two_ch)
{
	if (!S9 || !fm_has_dec())
		return FM_UNSUPPORTED;
	fpga_w16_1(0x0500, (u8)((mode & 3) | (two_ch ? 0x10 : 0)));
	{
		u8 b[3] = { (u8)n, (u8)(n >> 8), (u8)(n >> 16) };   /* 24 bits LE, the high byte applies */
		fpga_w16(0x0501, b, 3);
	}
	fpga_w16_1(0x0504, (u8)(sh & 31));
	fpga_w16_1(0x0505, (u8)(ow & 31));
	return 0;
}

int fm_dec_err(void)                            /* 1 = the configuration is one G cannot do (N not a multiple of 8, sums with N < lanes etc., docs/63 §1) */
{
	u8 v = 0;

	if (!S9)
		return FM_UNSUPPORTED;
	fpga_r16(0x0506, &v, 1);
	return v & 1;
}

int fm_stream_src_dec(int on, u32 mid16)        /* stream source: G elements (16 bit) instead of the bus 0x0A01; their middle */
{
	if (!S9 || (on && !fm_has_dec()))
		return on ? FM_UNSUPPORTED : 0;
	if (on) {
		u8 m[2] = { (u8)mid16, (u8)(mid16 >> 8) };
		fpga_w16(0x0A18, m, 2);
	}
	fpga_w16_1(0x0A06, (u8)(on != 0));
	return 0;
}

int fm_stream_flags(void)                       /* 0x0A10: 0 busy, 1 blocks dropped, 2 coder input error, 3 G overran */
{
	u8 v = 0;

	if (!fpga_map_kind())
		return FM_UNSUPPORTED;
	if (S9)
		fpga_r16(0x0A10, &v, 1);
	else
		fpga_regr(0x53, &v, 1);
	return v;
}

/* ---- delays: scope8 0x77 / 0x79 = first byte {dir, [PCLK bit 3], lane}, then one byte per step; scope9 port 0x0103 / 0x0104
 * = one byte per step, 16-deep queue in the FPGA (polled empty at 0x0106 between chunks) */
int fm_delay_step(int kind, u32 lane, int steps)
{
	if (!fpga_map_kind())
		return FM_UNSUPPORTED;
	u32 n = steps < 0 ? (u32)-steps : (u32)steps;
	/* bit 7 = 1 makes the delay longer: the opposite of UG289, measured on the device (docs/36 §25, calproc.py "0x80 forward") */
	u8 c = (u8)((steps > 0 ? 0x80 : 0) | (kind == FM_DLY_PCLK ? 0x08 : lane & 7));
	u8 b[16];
	if (!n)
		return 0;
	if (!S9) {
		/* one transaction per chunk: head byte selects, every next byte is one step (scope8.v 0x77/0x79). Old 1 us strobes:
		 * scope8 holds VALUE 7 SCLK per step, a fast write (~6 SCLK per byte) would merge two steps into one. */
		u8 t[1 + 16];
		t[0] = c;
		for (u32 i = 1; i < sizeof t; i++)
			t[i] = 1;
		while (n) {
			u32 k = n > 16 ? 16 : n;
			fpga_regw_slow(kind == FM_DLY_DATA ? 0x77 : 0x79, t, k + 1);
			n -= k;
		}
		return 0;
	}
	for (u32 i = 0; i < sizeof b; i++)
		b[i] = c;
	while (n) {
		u32 k = n > 16 ? 16 : n, guard = 1000;
		u8 q = 1;
		fpga_w16(kind == FM_DLY_DATA ? 0x0103 : 0x0104, b, k);
		n -= k;
		while ((q & 1) && guard--)
			fpga_r16(0x0106, &q, 1);            /* ~8 SCLK per step: 16 steps ≈ 2.2 us */
		if (q & 1)
			return FM_UNSUPPORTED;               /* queue never emptied: no scope9 answering */
	}
	return 0;
}

int fm_delay_pos(int kind, u32 lane)
{
	if (!fpga_map_kind())
		return FM_UNSUPPORTED;
	u8 v;
	if (!S9)
		return FM_UNSUPPORTED;
	fpga_r16(kind == FM_DLY_PCLK ? 0x0120 : (u16)((kind == FM_DLY_CLK ? 0x0118 : 0x0110) + (lane & 7)), &v, 1);
	return v & 0x7f;
}

int fm_rx_edge(u8 mask)
{
	if (!fpga_map_kind())
		return FM_UNSUPPORTED;
	if (S9)
		fpga_w16_1(0x0100, mask);
	else
		fpga_regw1(0x78, mask);
	return 0;
}

int fm_clk_duty(u32 duty)
{
	if (!fpga_map_kind())
		return FM_UNSUPPORTED;
	if (S9)
		fpga_w16_1(0x0101, (u8)(duty & 3));
	else
		fpga_regw1(0x6D, (u8)(duty & 3));
	return 0;
}

int fm_clk_rot(u32 slots)
{
	if (!fpga_map_kind())
		return FM_UNSUPPORTED;
	if (S9)
		fpga_w16_1(0x0102, (u8)(slots & 7));
	else
		fpga_regw1(0x7C, (u8)(1 | (slots & 7) << 4));   /* bit 0 read_old stays 1 (scope8.v default, docs/36 §29) */
	return 0;
}

/* ---- input channels */
int fm_vdiv(u32 ch, u32 idx)
{
	if (!fpga_map_kind())
		return FM_UNSUPPORTED;
	if (S9)
		fpga_w16_1(ch ? 0x0304 : 0x0300, (u8)idx);
	else
		fpga_regw1(ch ? 0x2B : 0x28, (u8)idx);
	return 0;
}

int fm_bw(u32 ch, u32 bw)
{
	if (!fpga_map_kind())
		return FM_UNSUPPORTED;
	if (S9)
		fpga_w16_1(ch ? 0x0305 : 0x0301, (u8)bw);
	else
		fpga_regw1(ch ? 0x2C : 0x29, (u8)bw);
	return 0;
}

int fm_ac(u32 ch, int ac)
{
	if (!fpga_map_kind())
		return FM_UNSUPPORTED;
	if (S9)
		fpga_w16_1(ch ? 0x0306 : 0x0302, (u8)(ac != 0));
	else
		fpga_regw1(ch ? 0x30 : 0x2F, (u8)(ac != 0));
	return 0;
}

int fm_chmode(u32 m)
{
	if (!fpga_map_kind())
		return FM_UNSUPPORTED;
	if (S9)
		fpga_w16_1(0x0308, (u8)m);
	else
		fpga_regw1(0x2E, (u8)m);
	return 0;
}

int fm_hold_b(int v)
{
	if (!fpga_map_kind())
		return FM_UNSUPPORTED;
	if (S9)
		fpga_w16_1(0x0309, (u8)(v != 0));
	else
		fpga_regw1(0x6F, (u8)(v != 0));
	return 0;
}

int fm_pwm(u32 n, u32 duty)
{
	if (!fpga_map_kind())
		return FM_UNSUPPORTED;
	if (n > 1)                                  /* 2, 3 = generator offset / amplitude: only fm_gen_regw / fm_gen_off (windows) */
		return FM_UNSUPPORTED;
	if (S9)
		w16le((u16)(0x0310 + 2 * n), duty & 0xfff);
	else
		w8be((u8)(0x71 + n), duty & 0xfff);
	return 0;
}

/* ---- generator output of scope8 (fpga_map.h, T-044). What the FPGA does with the writes (scope8.v:268-295, 342-366):
 *   0x75 b0 b1 → gen_last = {b0[2:0], b1}; every byte of 0x75 sets the write address gen_wa = 0;
 *   0x76 hi lo [hi lo ...] → RAM[gen_wa++] = {hi, lo} (DAC takes bits 13:0), gen_on = 1 (never back to 0);
 *   the DAC plays at CLK1: read address gen_ra <= (gen_ra == gen_last) ? 0 : gen_ra + 1 (11 bits, scope8.v:357) — after
 *   gen_last is LOWERED below gen_ra the read runs on to 2047 and wraps: every RAM address can play; before the first 0x76 it
 *   holds 8192. RAM after a load = 0 (the far end of the DAC), and a reload of the same design by the ESP is not visible here.
 * So (review SEC-T-044 F1, F2): the PC's 0x76 samples go into the core's copy only (checked); the PC's 0x75 = N - 1 (N ≥ 2)
 * then writes the WHOLE form RAM in one command — samples 0..N-1 and the middle 0x2000 on N..2047 — so whatever the FPGA RAM
 * held before (zeros of a reload included), after it every address holds a checked value, and only then gen_last = N - 1.
 * The amplitude goes to its safe value before the first sample write (a fresh gen_on may play the old address 0 for 1–3 DAC
 * clocks, F4) and back to the PC's value after. 0x75 = 0 only starts a new copy (nothing written to the FPGA). */
static struct fm_gen_state gs = { .off_duty = 2600, .amp_duty = 3600 };   /* scope8.v:211 power-on values */
static u32 gen_quiet_on, gen_quiet_t;           /* T-059: "quiet" design, see gen_quiet */
static u16 gen_copy[FM_GEN_N_MAX];

int fm_gen_is_reg(u32 reg)
{
	return reg >= 0x73 && reg <= 0x76;
}

void fm_gen_forget(void)
{
	gs.wa_known = 0;
	gs.wa = 0;
	gs.valid_n = 0;
}

void fm_gen_clean(void)
{
	fm_gen_forget();
	gen_quiet_on = 0;                           /* another design loaded (proven): its read address starts at 0, gen_last 0 */
	gs.dirty = 0;
	gs.last = 0;
	gs.max_dev = 0;
	gs.off_duty = 2600;
	gs.amp_duty = 3600;
}

int fm_gen_dirty(void)
{
	return gs.dirty != 0;
}

void fm_gen_get(struct fm_gen_state *s)
{
	*s = gs;
}

static u32 dev_of(u32 v)
{
	return v > FM_GEN_MID ? v - FM_GEN_MID : FM_GEN_MID - v;
}

/* the whole form RAM from address 0: copy[0..n-1], then the middle; 128 samples per bus transaction */
static void gen_write_ram(u32 n)
{
	u8 b[256];
	u32 a = 0, i, v;

	while (a < FM_GEN_N_MAX) {
		for (i = 0; i < 128; i++, a++) {
			v = a < n ? gen_copy[a] : FM_GEN_MID;
			b[2 * i] = (u8)(v >> 8);
			b[2 * i + 1] = (u8)v;
		}
		fpga_regw(0x76, b, sizeof b);
	}
}

/* "Quiet" design (T-059, SEC-T-058 N-3): loaded again after the core's first mark read in gen_commit and before its 0x75 = N - 1,
 * so it got gen_last = N - 1 over a RAM of zeros, gen_on = 0 (output 8192 = 0x2000, off). gen_last is put back to 0 at once, but
 * the read address runs on from where it was up to 2047 (scope8.v:358) — up to 2048 DAC clocks, 819 ms at the slowest CLK1
 * 2500 Hz. A 0x76 in that time would switch gen_on on over the zeros (code 0 = the far end of the DAC). So while quiet: no 0x76
 * at all (fm_gen_off: gen_on = 0 is already "off"), and a new form only GEN_SWEEP_US after 0x75 = 0 was written or CLK1
 * last changed (GEN_CLK1 → fm_gen_clock_moved: a slower clock mid-sweep restarts the time). Only the core writes 0x76,
 * and every load leaves gen_on = 0, so "quiet" ⇒ gen_on = 0 holds until gen_commit writes the RAM. */
#define GEN_SWEEP_US 2000000u

/* Off without 0x76 for the quiet design: PWM to the safe values, gen_last 0, pin 41 as after loading; the core's state "off". */
static void gen_quiet(void)
{
	w8be(0x74, FM_GEN_AMP_SAFE);
	w8be(0x75, 0);
	w8be(0x73, FM_GEN_OFF_ZERO);
	fpga_regw1(0x6F, 1);
	gen_quiet_on = 1;
	gen_quiet_t = time_us();
	gs.amp_duty = FM_GEN_AMP_SAFE;
	gs.off_duty = FM_GEN_OFF_ZERO;
	gs.last = 0;
	gs.max_dev = 0;
}

void fm_gen_clock_moved(void)
{
	if (gen_quiet_on)
		gen_quiet_t = time_us();
}

/* Reload mark (review SEC-T-044 R1): register 0x6A (mb_idx, scope8.v:201, 278, read back at 0x68, :334) is 0 after every
 * load and used by nothing else but BUS_TEST. Written before the RAM, read after it: if the ESP loaded the design again in
 * between (same signature, invisible otherwise), the rest of the RAM went in from address 0 of a fresh design and part of
 * it may be zeros — then gen_last is NOT set: the output goes off and the PC gets an error. A load after the read leaves a
 * fresh design with gen_on = 0 (no 0x76 follows) → 8192. → 0 written, -1 reload seen (output off). */
#define GEN_MARK 0xA5u

static int gen_commit(u32 last)
{
	u32 i, m = 0;
	u8 mk = 0;

	if (gen_quiet_on) {                         /* T-059: the read address may still sweep the zeros (above): nothing yet */
		if (time_us() - gen_quiet_t < GEN_SWEEP_US)
			return -2;
		gen_quiet_on = 0;
	}
	w8be(0x74, FM_GEN_AMP_SAFE);                /* first: smaller whatever plays, also the old address 0 of a fresh gen_on */
	fpga_regw1(0x6A, GEN_MARK);
	w8be(0x75, 0);                              /* write address 0; lowering gen_last: the read may run over the RAM —
	                                               written by the last commit (checked) or zeros with gen_on = 0 (8192) */
	gen_write_ram(last + 1);
	fpga_regr(0x68, &mk, 1);
	if (mk != GEN_MARK) {
		fm_gen_off();                           /* gen_last 0: address 0 = the middle; offset 0 V, smallest amplitude */
		gs.dirty = 1;                           /* off, but the exit path writes it once more (cheap, harmless) */
		return -1;
	}
	w8be(0x75, last);
	fpga_regr(0x68, &mk, 1);                    /* T-059 (SEC-T-058 N-3): a load between the read above and this 0x75 left a
	                                               fresh design with gen_last = last over a RAM of zeros (gen_on = 0: 8192
	                                               now; a later 0x76 would switch it on while the read address sweeps the
	                                               zeros up to 2047). Seen here -> gen_last back to 0 with no 0x76 (gen_on
	                                               stays 0). A load after this read leaves gen_last = 0: only 0x74 follows. */
	if (mk != GEN_MARK) {
		/* SEC-T-059 F-1: a bus glitch on this read alone (no reload) would leave the old design with gen_on = 1 over the new,
		 * checked form: then the usual off (0x76 = mid at address 0) is right and safe. Two more reads both 0xA5 = no reload
		 * (a fresh design holds 0 there, and nothing wrote 0x6A since). Otherwise quiet (no 0x76). */
		u8 m2 = 0, m3 = 0;

		fpga_regr(0x68, &m2, 1);
		fpga_regr(0x68, &m3, 1);
		if (m2 == GEN_MARK && m3 == GEN_MARK)
			fm_gen_off();
		else
			gen_quiet();
		gs.dirty = 1;                           /* off, but the exit path writes it once more (gen_last 0: harmless) */
		return -1;
	}
	w8be(0x74, gs.amp_duty);                    /* the PC's amplitude again (inside its window) */
	for (i = 0; i <= last; i++)
		if (dev_of(gen_copy[i]) > m)
			m = dev_of(gen_copy[i]);
	gs.last = last;
	gs.max_dev = m;
	return 0;
}

int fm_gen_regw(u32 reg, const u8 *d, u32 n, const char **why)
{
	u32 i, v, k;

	*why = 0;
	if (fpga_map_kind() != FM_SCOPE8) {
		*why = "generator registers: scope8 only (scope9 has no generator block yet)";
		return FM_UNSUPPORTED;
	}
	switch (reg) {
	case 0x73:
	case 0x74:
		if (n != 2 || d[0] > 0x0F) {            /* scope8 takes {b_hi[3:0], b1}: a third byte would pair with the first */
			*why = "generator PWM 0x73/0x74: exactly 2 bytes, high byte first, 12 bits";
			return FM_GEN_E_FORMAT;
		}
		v = (u32)d[0] << 8 | d[1];
		if (reg == 0x73 && (v < FM_GEN_OFF_MIN || v > FM_GEN_OFF_MAX)) {
			*why = "generator offset PWM 0x73 outside 2448..2856 (about -0.5..+0.5 V, stock duty; rule 23)";
			return FM_GEN_E_RANGE;
		}
		if (reg == 0x74 && (v < FM_GEN_AMP_MIN || v > FM_GEN_AMP_MAX)) {
			*why = "generator amplitude PWM 0x74 outside 3600..4000 (3600 = largest amplitude allowed; rule 23)";
			return FM_GEN_E_RANGE;
		}
		if (!gs.last)                           /* T-058: no form committed yet — the mark says "this load has the core's PWM"
		                                           (with a form, gen_commit set it; a reload since then must stay visible) */
			fpga_regw1(0x6A, GEN_MARK);
		w8be((u8)reg, v);
		if (reg == 0x73)
			gs.off_duty = v;
		else
			gs.amp_duty = v;
		gs.dirty = 1;
		return 0;
	case 0x75:
		if (n != 2 || d[0] > 0x07) {
			*why = "generator 0x75: exactly 2 bytes = N - 1 (0..2047), high byte first";
			return FM_GEN_E_FORMAT;
		}
		v = (u32)d[0] << 8 | d[1];
		if (!v) {                               /* start of a new form: the core's copy from address 0, the FPGA untouched */
			gs.wa = 0;
			gs.valid_n = 0;
			gs.wa_known = 1;
			return 0;
		}
		if (!gs.wa_known || v >= gs.valid_n) {
			*why = "generator 0x75: N - 1 beyond the samples written since 0x75 = 0 (0x75 = 0, the samples 0x76, then 0x75 = N - 1)";
			return FM_GEN_E_ORDER;
		}
		k = (u32)-gen_commit(v);
		if (k == 2) {
			*why = "generator: the FPGA design was loaded again during the last form write: output off; write the form again 2 s later";
			return FM_GEN_E_ORDER;
		}
		if (k) {
			*why = "generator: the FPGA design was loaded again while the form was written (mark 0x6A lost): output off, write the form again";
			return FM_GEN_E_ORDER;
		}
		gs.dirty = 1;
		return 0;
	case 0x76:
		if (!n || (n & 1)) {
			*why = "generator 0x76: pairs of bytes (sample high, low)";
			return FM_GEN_E_FORMAT;
		}
		if (!gs.wa_known) {
			*why = "generator 0x76: write 0x75 = 0 first (start of the form)";
			return FM_GEN_E_ORDER;
		}
		k = n / 2;
		if (gs.wa + k > FM_GEN_N_MAX) {
			*why = "generator 0x76: past the 2048 samples of the form RAM";
			return FM_GEN_E_FORMAT;
		}
		for (i = 0; i < k; i++) {
			if (d[2 * i] > 0x3F) {
				*why = "generator 0x76: sample above 14 bits";
				return FM_GEN_E_FORMAT;
			}
			v = (u32)d[2 * i] << 8 | d[2 * i + 1];
			if (dev_of(v) > FM_GEN_DEV_MAX) {
				*why = "generator 0x76: sample outside 0x2000 +- 3000 (5192..11192; rule 23)";
				return FM_GEN_E_RANGE;
			}
		}
		for (i = 0; i < k; i++)                 /* the core's copy only: the FPGA gets the form at 0x75 = N - 1 */
			gen_copy[gs.wa + i] = (u16)((u32)d[2 * i] << 8 | d[2 * i + 1]);
		gs.wa += k;
		if (gs.wa > gs.valid_n)
			gs.valid_n = gs.wa;
		return 0;
	}
	*why = "not a generator register (0x73..0x76)";
	return FM_GEN_E_FORMAT;
}

/* Order: amplitude down first (whatever plays gets smaller), then 0x75 = 0 (gen_last 0; a lowering may run the read over the
 * RAM once — every address there was written by a commit, or the RAM is zeros with gen_on = 0 → 8192), 0x76 writes 0x2000 at
 * address 0, offset to 0 V, pin 41 as after loading. The core's copy of the form stays (a new 0x75 = N - 1 rewrites all). */
int fm_gen_off(void)
{
	static const u8 mid[2] = { FM_GEN_MID >> 8, FM_GEN_MID & 0xFF };

	if (fpga_map_kind() != FM_SCOPE8)
		return FM_UNSUPPORTED;
	w8be(0x74, FM_GEN_AMP_SAFE);
	w8be(0x75, 0);
	if (gen_quiet_on && time_us() - gen_quiet_t >= GEN_SWEEP_US)
		gen_quiet_on = 0;                       /* SEC-T-059 F-1: the sweep is over (gen_last 0 since): 0x76 at address 0 is safe */
	if (!gen_quiet_on)                          /* T-059: a quiet design has gen_on = 0 (off already): no 0x76 there */
		fpga_regw(0x76, mid, 2);
	w8be(0x73, FM_GEN_OFF_ZERO);
	fpga_regw1(0x6F, 1);
	gs.amp_duty = FM_GEN_AMP_SAFE;
	gs.off_duty = FM_GEN_OFF_ZERO;
	gs.last = 0;
	gs.max_dev = 0;
	gs.dirty = gen_quiet_on;                    /* F-1: without the 0x76 the core does not claim "off": every off path writes
	                                               again, and the first one after the sweep writes the middle */
	return 0;
}

/* FPGA_ARM of the design armed last (T-058): a new client on the ESP, the other transport, or the same client again. The ID
 * and signature (checked by the caller) cannot tell a reload of the same design by the ESP; the reload mark can: 0x6A is 0
 * after every load and holds GEN_MARK from the last generator write of the core (gen_commit, or 0x73/0x74 before a form).
 *   mark held → the FPGA still holds what the core wrote: copy, form, PWM and "dirty" stay, the output plays on;
 *   mark lost → reloaded (output of a fresh design off: gen_on = 0) or BUS_TEST of another load: the core forgets the form
 *   (a new one starts with 0x75 = 0) and, if anything was written, turns the output off now (harmless on a fresh design),
 *   so the core's state is "off" exactly when the FPGA is.
 * bus_free = 0 (CSI ring holds the bus): nothing read or written, the form forgotten, "dirty" kept for the off paths (as
 * before T-058). → 1 kept, 0 not. */
int fm_gen_rearm(int bus_free)
{
	u8 mk = 0;

	if (bus_free && fpga_map_kind() == FM_SCOPE8) {
		fpga_regr(0x68, &mk, 1);
		if (mk == GEN_MARK)
			return 1;
	}
	fm_gen_forget();
	if (bus_free && gs.dirty)
		fm_gen_off();
	return 0;
}

/* BUS_TEST writes 0x6A (fpga_cmds.c): the mark is put back after it, if it was there before (a reload before the test stays
 * visible; one during the test is missed — that only leaves a fresh design's output off while the core thinks it plays, and
 * every off path still writes). */
int fm_gen_mark_held(void)
{
	u8 mk = 0;

	if (fpga_map_kind() != FM_SCOPE8)
		return 0;
	fpga_regr(0x68, &mk, 1);
	return mk == GEN_MARK;
}

void fm_gen_mark_put(void)
{
	if (fpga_map_kind() == FM_SCOPE8)
		fpga_regw1(0x6A, GEN_MARK);
}

/* ---- bus correction */
int fm_buscorr(u32 lane, int off_q, u32 gain)
{
	if (!fpga_map_kind())
		return FM_UNSUPPORTED;
	if (!S9)
		return FM_UNSUPPORTED;
	w16le((u16)(0x0200 + 4 * (lane & 7)), (u32)off_q & 0x3ff);
	w16le((u16)(0x0202 + 4 * (lane & 7)), gain & 0xfff);
	return 0;
}

int fm_buscorr_en(int on)
{
	if (!fpga_map_kind())
		return FM_UNSUPPORTED;
	if (!S9)
		return FM_UNSUPPORTED;
	fpga_w16_1(0x0220, (u8)(on != 0));
	return 0;
}

/* ---- power. scope9 always gets both command bytes (a lone byte after a broken transfer could pair with another into an
 * address) and powers off only with the value 0xA5 (s9_svc.v). scope8 and the stock design keep the checked 0x03 = 0x01
 * (docs/36 §14 V): whether the stock design takes 0xA5 is not known. */
int fm_btn_disable(int on)
{
	if (!fpga_map_kind())
		return FM_UNSUPPORTED;
	if (S9)
		fpga_w16_1(0x0B00, (u8)(on != 0));
	else
		fpga_regw1(0x6C, (u8)(on != 0));
	return 0;
}

int fm_power_off(void)
{
	u8 v = 0xA5, one = 0x01;
	int k = fpga_map_kind();
	if (k == FM_SCOPE9) {
		fpga_w16(0x0B02, &v, 1);
		return 0;
	}
	fpga_regw_slow(0x03, &one, 1);              /* old 1 us strobes, as the firmware's fpga_power_off (stock, scope8) */
	if (k == FM_SCOPE8)
		return 0;
	/* design not recognised (ID or signature unreadable): power off matters more than the unknown map — after the stock
	 * form wait 0.3 s (the stock design is off in ~0.15 s, docs/36 §14 V), then the scope9 form with both command bytes */
	for (u32 i = 0; i < 300; i++)
		delay_us(1000);
	fpga_w16(0x0B02, &v, 1);
	return 0;
}

int fm_charge_flag(void)
{
	if (!fpga_map_kind())
		return FM_UNSUPPORTED;
	u8 v = 0;
	if (S9)
		fpga_r16(0x0002, &v, 1);
	else
		fpga_regr(0x02, &v, 1);
	return v & 1;
}

/* ---- R1 ring / trigger result / measurements (fpga_map.h, docs/55) */
#define S8_RING_WORDS 3070u                     /* scope8.v:165 */
#define D9 0x0600u                              /* block D (docs/46 §2, docs/55 §4) */
#define M9 0x0800u                              /* block Zh */

static u64 r9le(u16 a, u32 n)                   /* n ≤ 8 bytes little-endian */
{
	u8 b[8] = { 0 };
	u64 v = 0;
	fpga_r16(a, b, n);
	while (n--)
		v = v << 8 | b[n];
	return v;
}

static void w9le(u16 a, u32 v, u32 n)
{
	u8 b[4] = { (u8)v, (u8)(v >> 8), (u8)(v >> 16), (u8)(v >> 24) };
	fpga_w16(a, b, n);
}

int fm_ring_geometry(u32 *words, u32 *maxseg, u32 *spw)
{
	if (!fpga_map_kind())
		return FM_UNSUPPORTED;
	if (S9) {
		if (!FM_S9_RING)
			return FM_UNSUPPORTED;
		*words = (u32)r9le(D9 + 0x18, 2);       /* DEPTH */
		*maxseg = (u32)r9le(D9 + 0x1A, 1);
		*spw = 16;
		return 0;
	}
	*words = S8_RING_WORDS;
	*maxseg = 1;
	*spw = 16;
	return 0;
}

int fm_ring_arm(const struct fm_ring_cfg *c)
{
	if (!fpga_map_kind())
		return FM_UNSUPPORTED;
	if (S9) {
		if (!FM_S9_RING)
			return FM_UNSUPPORTED;
		w9le(D9 + 0x02, c->nseg ? c->nseg : 1, 2);
		w9le(D9 + 0x04, c->seg_words, 2);
		w9le(D9 + 0x06, c->pre_words, 2);
		w9le(D9 + 0x08, c->post_words, 2);
		w9le(D9 + 0x0C, c->auto_words, 4);
		fpga_w16_1(D9 + 0x00, (u8)(1u | (c->autom ? 2u : 0) | 8u));   /* arm, auto, walk the frame for Zh */
		return 0;
	}
	if ((c->nseg && c->nseg != 1) || c->seg_words || c->pre_words || c->post_words || c->auto_words)
		return FM_UNSUPPORTED;                  /* scope8: one fixed frame, auto always on (scope8.v:183) */
	fpga_regw1(0x7E, 0);                        /* CSI lines carry the ring output */
	fpga_regw1(0x0F, 0);                        /* stop/start as the stock firmware (docs/12 §2: 0x0F) */
	fpga_regw1(0x0F, 1);
	return 0;
}

int fm_ring_stop(void)
{
	if (!fpga_map_kind())
		return FM_UNSUPPORTED;
	if (S9 && FM_S9_RING) {
		fpga_w16_1(D9 + 0x00, 4u);
		return 0;
	}
	return FM_UNSUPPORTED;
}

int fm_ring_ready(u32 *nready)
{
	if (!fpga_map_kind())
		return FM_UNSUPPORTED;
	u8 d = 0;
	if (S9) {
		if (!FM_S9_RING)
			return FM_UNSUPPORTED;
		fpga_r16(D9 + 0x10, &d, 1);
		*nready = (u32)r9le(D9 + 0x12, 2);
		return (d >> 1) & 1;
	}
	fpga_regr(0x0A, &d, 1);
	*nready = d & 1;
	return d & 1;
}

int fm_ring_seg(u32 k, struct fm_seg *s)
{
	if (!fpga_map_kind())
		return FM_UNSUPPORTED;
	u8 h = 0, a[2] = { 0, 0 }, p = 0, fl;
	if (S9) {
		if (!FM_S9_RING)
			return FM_UNSUPPORTED;
		fpga_w16_1(D9 + 0x20, (u8)k);
		s->frame_addr = (u32)r9le(D9 + 0x28, 2);
		fl = (u8)r9le(D9 + 0x2A, 1);
		s->frac256 = (u32)r9le(D9 + 0x2B, 1);
		s->trig_sample = r9le(D9 + 0x2C, 6);
		s->frame_word = r9le(D9 + 0x34, 6);
		s->hit = !(fl & 6);                     /* fv bit0, forced bit1, auto bit2 (ring_blk.v tfl, 96be33c) */
		s->forced = (fl >> 1) & 1;
		s->autof = (fl >> 2) & 1;
		return 0;
	}
	if (k)
		return FM_UNSUPPORTED;
	fpga_regr(0x18, &h, 1);                     /* hit (scope8.v:329) */
	fpga_regr(0x14, a, 2);                      /* trigger word from the oldest ×2 (scope8.v:330) */
	fpga_regr(0x15, &p, 1);                     /* first crossing inside the 16-sample word */
	s->hit = h & 1;
	s->autof = !(h & 1);
	s->forced = 0;
	s->frac256 = 0;
	s->frame_addr = 0;
	s->frame_word = 0;
	s->trig_sample = (u64)((a[0] & 0x1f) << 7 | a[1] >> 1) * 16u + (p & 15u);
	return 0;
}

int fm_ring_out_lane(u32 lane, u32 bytes)
{
	if (!fpga_map_kind())
		return FM_UNSUPPORTED;
	if (S9 || lane > 7 || !bytes || bytes > 6144)
		return FM_UNSUPPORTED;                  /* scope9: the output K reads rd_* — not mapped yet (docs/55 §7) */
	fpga_regw1(0x1F, (u8)lane);
	w8be(0x22, 2u * bytes + 14u);               /* length = 2 × bytes + 14 (scope8.v:385) */
	return 0;
}

int fm_meas_read(u32 ch, struct fm_meas *m)
{
	if (!fpga_map_kind())
		return FM_UNSUPPORTED;
	u16 b = (u16)(M9 + (ch ? 0x40 : 0x10));
	if (!S9 || !FM_S9_RING || ch > 1)
		return FM_UNSUPPORTED;
	m->vmin = (u32)r9le(b + 0x00, 1);
	m->vmax = (u32)r9le(b + 0x01, 1);
	m->sum = r9le(b + 0x02, 5);
	m->sumsq = r9le(b + 0x08, 6);
	m->n = (u32)r9le(b + 0x10, 4);
	m->edges = (u32)r9le(b + 0x14, 4);
	m->first_edge = r9le(b + 0x18, 6);
	m->last_edge = r9le(b + 0x20, 6);
	m->had_edges = (u32)r9le(b + 0x26, 1) & 1;
	return 0;
}

/* ---- raw register writes from the PC (FPGA_REGW 0x0F51 / FPGA_REGW16 0x0F59) on scope9: the range [a, a + k) as the bus
 * autoincrement could walk it (ports stop it, so this is a superset) must not touch power, button, front end, generator.
 * Also a 16-bit address must not wrap 0xFFFF → 0x0000 (the FPGA counter wraps). → 0 allowed, else the reason. */
const char *fm_regw16_refuse(u32 a, u32 k)
{
	if (!k || a > 0xFFFFu || a + k > 0x10000u)
		return "scope9: empty write or the address range passes 0xFFFF (it would wrap to 0x0000)";
	if ((a <= 0x0003 && a + k > 0x0003) || (a <= 0x006C && a + k > 0x006C) || (a <= 0x0B02 && a + k > 0x0B00) ||
	    (a <= 0x0309 && a + k > 0x0300) || (a <= 0x0317 && a + k > 0x0310))
		return "scope9: power/button 0x0003 0x006C 0x0B00..02, front end 0x0300..0x0309 and channel PWM 0x0310..0x0313 (CH_SET/TB_SET), "
		       "generator PWM 0x0314..0x0317 — not from here";
	/* reserved for the generator block Z (docs/46 §2: 0x0900..0x09FF) and its table (0x1000..0x1FFF), not in the scope9 base
	 * yet: refused until the block exists and the core checks its values as for scope8 (fm_gen_regw, rule 23) */
	if ((a <= 0x09FF && a + k > 0x0900) || (a <= 0x1FFF && a + k > 0x1000))
		return "scope9: generator block 0x0900..0x09FF / table 0x1000..0x1FFF — not in the design yet, no raw writes";
	return 0;
}

int fm_same_design(u8 id[8], u32 want16, int had_sig)
{
	int r = fpga_id_read(id);

	if (r < 2)
		return -1;
	if (had_sig)
		return r == 3 && ((u32)fpga_sig[3] << 8 | fpga_sig[4]) == want16 ? 0 : -2;
	return r == 2 ? 0 : -2;                     /* armed without a signature: one appearing means another design */
}

const char *fm_regw8_refuse(u32 reg)
{
	/* one command byte = 0x00XX on scope9 and the address steps on: 0x00 / 0x02 with 2 bytes reach 0x0003 (power off),
	 * anything below 0x6C reaches 0x006C — the 8-bit raw write is not offered on scope9 at all.
	 * 0x6C (the button does not power off) is not a raw write on any design: only the core's own path (fm_btn_disable).
	 * scope8 has no autoincrement (every data byte goes to the command's register), so the register itself is the range. */
	if (fpga_map_kind() == FM_SCOPE9)
		return "scope9: use FPGA_REGW16 0x0F59 (16-bit address, range checked)";
	if (reg == 0x6C)
		return "register 0x6C (button power-off disable) is not written from here (core path only)";
	return 0;
}
