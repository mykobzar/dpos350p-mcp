/* Analog front end, sample clock, autozero (analog.h, docs/53). */
#include "hw.h"
#include "proto.h"
#include "fpga_bus.h"
#include "fpga_csi.h"
#include "fpga_cmds.h"
#include "stream.h"
#include "ms5351.h"
#include "analog.h"
#include "analog_rate.h"
#include "fpga_map.h"
#include "owner.h"                  /* FPGA / CSI / capture memory arbiter (docs/58 §8) */

#if __has_include("cal.h")
#include "cal.h"
#include "cal_apply.h"
extern const struct cal_sc_entry *cal_scale(u32 channel, u32 vdiv_idx) __attribute__((weak));
#define HAVE_CAL 1
#else
#define HAVE_CAL 0
#endif

/* Registers through the map of the loaded design (fpga_map.c): scope8 0x28..0x30 / PWM 0x71, 0x72 (docs/12 §2.2, docs/46 §5),
 * scope9 block 0x0300 (docs/52). Only PWM 0 (CH1) and 1 (CH2) are ever written here — 2/3 are the generator. */

/* PWM start points from snapshots of the stock design at 250 px (docs/36 §17: idx 2 0.399, 5 0.352, 6 0.330, 9 0.459,
 * 11 0.304; ×4096) — only a first guess, the real zero comes from autozero. */
static const u8 START_IDX[5] = { 2, 5, 6, 9, 11 };
static const u16 START_DUTY[5] = { 1634, 1442, 1352, 1880, 1245 };

/* scope8 power-on values (scope8.v:211, 219-221): 200 mV/div, Full, DC, CH1 only, duty 1400 */
#define AN_PON(on) { on, 6, 1, 0, 0, 1, 0, 0, 0, 0, 1400 }
static struct an_ch cur[AN_CH] = { AN_PON(1), AN_PON(0) };
static struct an_ch want[AN_CH] = { AN_PON(1), AN_PON(0) };
static u32 cur_mode = 1, synced, pending, seq, rate_ksps = AN_RATE_DEFAULT_KSPS;
static u32 last_relay_ms, relay_ever, last_armed;
static struct an_zero zero[AN_CH][AN_VDIV_N];
static u8 zsrc[AN_CH][AN_VDIV_N];              /* 0 none, 1 from the calibration file (start value), 2 autozero this session */
static int az_running(void);

static u32 relay_idx(u32 vdiv) { return vdiv > 11 ? 11 : vdiv; }
static u32 mode_of(const struct an_ch *w) { return w[0].on && w[1].on ? 0 : w[1].on ? 2 : 1; }

int analog_check(const char **why)
{
	u8 id[FPGA_ID_LEN];
	int k;

	if (csi_ring_running() || fpga_bus_is_csi()) {
		*why = "the CSI stream holds the FPGA bus (STREAM_CLOSE first)";
		return E_BUSY;
	}
	if (!owner_regs_ok()) {                     /* R2 recording / CSI stream: the bus is in CSI mode between polls */
		*why = owner_busy_text(owner_holder(OWN_ACQ));
		return E_BUSY;
	}
	if (!fpga_is_armed()) {
		*why = "FPGA not armed: FPGA_ARM with the USERCODE read over JTAG first";
		return E_STATE;
	}
	k = fpga_id_read(id);
	if (k < 2) {
		*why = "FPGA ID check failed";
		return E_STATE;
	}
	if (k == 3 && fpga_map_kind() != FM_SCOPE8 && fpga_map_kind() != FM_SCOPE9) {
		*why = "unknown FPGA design signature: no register map";
		return E_UNSUPPORTED;
	}
	return OK;
}

static int put_duty(int ch, u32 d)          /* → 0 written, < 0 the map refused (nothing written) */
{
	return fm_pwm((u32)ch & 1, d) < 0 ? -1 : 0;
}

static u32 start_duty(u32 vdiv)
{
	u32 i, best = 0, bd = 99;

	for (i = 0; i < 5; i++) {
		u32 d = START_IDX[i] > vdiv ? START_IDX[i] - vdiv : vdiv - START_IDX[i];
		if (d < bd) {
			bd = d;
			best = i;
		}
	}
	return START_DUTY[best];
}

/* Codes per volt at the ADC (1X), q16: calibration file (cal.h CAL_SCALE) if loaded, else the nominal scale of docs/38
 * "D.1 result" (scope8 0xC2D6, codes per division by range: 2 V 28.27, 1 V 27.86, 0.5 V 28.45, 0.2 V 27.64, 0.1 V 27.39,
 * 50 mV 28.40; other ranges 28.0 — mean, not measured 🟡). *nominal = 1 when no calibration was used. */
static const u16 CPD_X100[12] = { 2800, 2800, 2800, 2827, 2786, 2845, 2764, 2739, 2840, 2800, 2800, 2800 };
static const u16 VDIV_MV12[12] = { 20000, 10000, 5000, 2000, 1000, 500, 200, 100, 50, 20, 10, 5 };

static s32 codes_per_volt_q16(int ch, u32 vdiv, u8 *nominal)
{
	u32 ri = vdiv > 11 ? 11 : vdiv;         /* 2 mV: relays at 11, ×2.5 digital after the ADC */
#if HAVE_CAL
	const struct cal_sc_entry *sc = cal_scale ? cal_scale((u32)ch, ri) : 0;
	if (sc && sc->codes_per_volt_q16 > 0) {
		*nominal = 0;
		return sc->codes_per_volt_q16;
	}
#else
	(void)ch;
#endif
	*nominal = 1;
	return (s32)(((u64)CPD_X100[ri] << 16) * 1000u / 100u / VDIV_MV12[ri]);
}

static s32 uv_to_codes(int ch, const struct an_ch *w, u8 *nominal)
{
	long long c = (long long)w->offset_uv * codes_per_volt_q16(ch, w->vdiv, nominal) /
	              ((long long)(w->probe ? w->probe : 1) * 1000000LL * 65536LL);
	return c < -1024 ? -1024 : c > 1024 ? 1024 : (s32)c;
}

static u32 clamp_duty(long long d) { return d < 0 ? 0 : d > AN_DUTY_MAX ? AN_DUTY_MAX : (u32)d; }

static u32 duty_for(int ch, struct an_ch *w)
{
	const struct an_zero *z = &zero[ch][w->vdiv];

	if (w->off_uv)
		w->offset_codes = uv_to_codes(ch, w, &w->nominal);
	if (w->duty_raw)
		return w->duty;
	if (!z->valid)
		return start_duty(w->vdiv);
	if (!z->slope_q16)                          /* converged at the first point: zero known, slope not */
		return z->duty;
	return clamp_duty((long long)z->duty + ((long long)w->offset_codes << 16) / z->slope_q16);
}

/* Write what differs (everything when not synced). Relays only when the C7 gate is open. → 1 if all applied. */
static int apply(u32 now)
{
	u32 m = mode_of(want), ch, relay = 0, done = 1, changed = !synced, bad = 0;

	for (ch = 0; ch < AN_CH; ch++) {
		struct an_ch *c = &cur[ch], *w = &want[ch];
		if (!synced || relay_idx(c->vdiv) != relay_idx(w->vdiv) || c->ac != w->ac || c->bw != w->bw)
			relay = 1;
	}
	if (!synced || m != cur_mode)
		relay = 1;
	if (relay && relay_ever && now - last_relay_ms < AN_RELAY_GAP_MS)
		done = 0;
	for (ch = 0; ch < AN_CH; ch++) {
		struct an_ch *c = &cur[ch], *w = &want[ch];
		u32 d;

		if (done) {                             /* the mirror changes only for what the map really wrote */
			if (!synced || relay_idx(c->vdiv) != relay_idx(w->vdiv)) {
				if (fm_vdiv(ch, relay_idx(w->vdiv)) < 0)
					bad = 1;
				else
					c->vdiv = w->vdiv;
			} else
				c->vdiv = w->vdiv;              /* 11 ↔ 12 (2 mV): same relays, digital ×2.5 only */
			if (!synced || c->bw != w->bw) {
				if (fm_bw(ch, w->bw) < 0)
					bad = 1;
				else
					c->bw = w->bw;
			}
			if (!synced || c->ac != w->ac) {
				if (fm_ac(ch, w->ac) < 0)
					bad = 1;
				else
					c->ac = w->ac;
			}
			c->on = w->on;
		}
		if (c->probe != w->probe || c->duty_raw != w->duty_raw || c->off_uv != w->off_uv ||
		    c->offset_uv != w->offset_uv || (!w->off_uv && c->offset_codes != w->offset_codes))
			changed = 1;
		c->probe = w->probe;                    /* bookkeeping only */
		c->duty_raw = w->duty_raw;
		c->off_uv = w->off_uv;
		c->offset_uv = w->offset_uv;
		if (!w->off_uv)
			c->offset_codes = w->offset_codes;
		d = duty_for(ch, c);                    /* the offset follows the V/div actually set */
		if (!synced || d != c->duty) {
			if (put_duty(ch, d))
				bad = 1;
			else {
				c->duty = d;
				changed = 1;
			}
		}
	}
	if (done) {
		if (!synced || m != cur_mode) {
			if (fm_chmode(m) < 0)
				bad = 1;
			else
				cur_mode = m;
		}
		if (relay) {
			last_relay_ms = now;
			relay_ever = 1;
			changed = 1;
		}
		synced = !bad;                          /* a refused write: everything again next time */
	}
	pending = !done;
	if (changed)                                /* docs/45 §0.1: only what really changed counts */
		seq++;
	return done;
}

int analog_ch_set(int ch, const struct an_req *rq, const char **why)
{
	struct an_ch w;
	int e;

	if (ch < 0 || ch >= AN_CH) {
		*why = "channel 0 (CH1) or 1 (CH2)";
		return E_BAD_ARG;
	}
	w = want[ch];
	if (rq->mask & AN_F_ON)
		w.on = rq->on ? 1 : 0;
	if (rq->mask & AN_F_VDIV) {
		if (rq->vdiv >= AN_VDIV_N) {
			*why = "vdiv index 0..12 (20 V .. 2 mV/div at 1X)";
			return E_BAD_ARG;
		}
		w.vdiv = rq->vdiv;
	}
	if (rq->mask & AN_F_PROBE) {
		if (rq->probe != 1 && rq->probe != 10 && rq->probe != 100) {
			*why = "probe 1, 10 or 100 (as set on the probe; the device cannot see it)";
			return E_BAD_ARG;
		}
		w.probe = rq->probe;
	}
	if (rq->mask & AN_F_AC)
		w.ac = rq->ac ? 1 : 0;
	if (rq->mask & AN_F_BW) {
		if (rq->bw > 2) {
			*why = "bw 0 full (350 MHz), 1 150 MHz, 2 20 MHz";
			return E_BAD_ARG;
		}
		w.bw = rq->bw;
	}
	if (((rq->mask & AN_F_OFFSET) != 0) + ((rq->mask & AN_F_DUTY) != 0) + ((rq->mask & AN_F_OFFSET_UV) != 0) > 1) {
		*why = "offset in volts, in codes or raw duty: one of them";
		return E_BAD_ARG;
	}
	if (rq->mask & AN_F_OFFSET) {
		if (rq->offset_codes < -1024 || rq->offset_codes > 1024) {
			*why = "offset -1024..1024 codes";
			return E_BAD_ARG;
		}
		w.offset_codes = rq->offset_codes;
		w.duty_raw = 0;
		w.off_uv = 0;
	}
	if (rq->mask & AN_F_OFFSET_UV) {                /* docs/45 §0.2: offset in volts (at the probe tip) */
		if (rq->offset_uv < -400000000 || rq->offset_uv > 400000000) {
			*why = "offset ±400 V";
			return E_BAD_ARG;
		}
		w.offset_uv = rq->offset_uv;
		w.off_uv = 1;
		w.duty_raw = 0;
	}
	if (rq->mask & AN_F_DUTY) {
		if (rq->duty > AN_DUTY_MAX) {
			*why = "duty 0..4095";
			return E_BAD_ARG;
		}
		w.duty = rq->duty;
		w.duty_raw = 1;
		w.off_uv = 0;
	}
	if (!w.on && !want[ch ^ 1].on) {
		*why = "at least one channel stays on (reg 0x2E has no 'none')";
		return E_BAD_ARG;
	}
	if (az_running()) {
		*why = "autozero is running";
		return E_BUSY;
	}
	e = analog_check(why);
	if (e)
		return e;
	want[ch] = w;
	apply(time_ms());
	return OK;
}

int analog_chmode_set(u32 mode, const char **why)
{
	int e;

	if (mode > 2) {
		*why = "mode 0 both, 1 CH1 only, 2 CH2 only";
		return E_BAD_ARG;
	}
	e = analog_check(why);
	if (e)
		return e;
	if (az_running()) {
		*why = "autozero is running";
		return E_BUSY;
	}
	want[0].on = mode != 2;
	want[1].on = mode != 1;
	apply(time_ms());
	return OK;
}

void analog_ch_get(int ch, struct an_ch *out) { *out = cur[ch & 1]; }
u32 analog_ch_pending(int ch) { (void)ch; return pending; }
u32 analog_settings_seq(void) { return seq; }
u32 analog_chmode(void) { return cur_mode; }
u32 analog_rate_ksps(void) { return rate_ksps; }

u32 analog_ready_in_ms(void)
{
	u32 t = time_ms() - last_relay_ms;
	if (pending)
		return AN_RELAY_GAP_MS + AN_SETTLE_MS;
	return !relay_ever || t >= AN_SETTLE_MS ? 0 : AN_SETTLE_MS - t;
}

u32 analog_eff_bw(int ch)
{
	u32 bw = cur[ch & 1].bw;
	return bw == 0 && cur_mode == 0 ? 1 : bw;
}

/* ---- sample clock ---- */
static struct {
	u8 state, ch, iter, steps;
	u32 lanes, tol_q8, settle_ms, t_set, saved_duty;
	u32 x0, x1;
	s32 c0, c1;
	u32 lane_next;                              /* next lane to capture in this measurement (one capture per poll) */
	u64 sum;
	u32 cnt;
	const char *why;
} az;

static int az_running(void) { return az.state == 1; }
static int streams_running(void) { return stream_running() || bstream_running() || esp_pattern_running(); }

int analog_rate_check(u32 ksps, const char **why)
{
	int e = an_rate_value(ksps, why);           /* 800000..1000000 (analog_rate.h) */

	if (e)
		return e;
	e = analog_check(why);
	if (e)
		return e;
	if (streams_running() || az.state == 1) {
		*why = "a stream or autozero is running";
		return E_BUSY;
	}
	if (!owner_acq_idle()) {                    /* R1 armed, R2 recording, R4, CSI stream: the clock stays as they started */
		*why = owner_busy_text(owner_holder(OWN_ACQ));
		return E_BUSY;
	}
	return OK;
}

static int clk_set(unsigned hz) { return ms5351_set_clk0(hz); }
static void clk_settle(void) { delay_us(10000); }    /* FPGA PLL relock (GW1N TLOCKMAX 1 ms); the stock code does not wait (4003a984) */
static int clk_fpga_ok(void)
{
	u8 id[FPGA_ID_LEN];
	return fpga_id_read(id) >= 2;
}
static const struct an_clk_ops clk_ops = { clk_set, clk_fpga_ok, clk_settle };

int analog_rate_set(u32 ksps, const char **why)
{
	int e = analog_rate_check(ksps, why), nack, commit, changed;

	if (e)
		return e;
	if (ksps == rate_ksps && ms5351_clk0())
		return OK;
	/* previous clock: rate_ksps · 100 (before the first change the launcher's 95 MHz, set by the same stock formula) */
	e = an_rate_outcome(an_clk_switch(ksps * 100u, rate_ksps * 100u, &clk_ops, &nack), &commit, &changed, why);
	if (commit)
		rate_ksps = commit == 2 ? AN_RATE_DEFAULT_KSPS : ksps;
	if (changed)
		seq++;                                  /* only when the synthesizer changed (review of c7d4a43, item 12) */
	return e;
}

/* FPGA_ARM of another design (review SEC-T-033 R2): designs are built for 95 MHz in; the rate is at most 1000000 kS/s now
 * (inside the PLL datasheet for every design we build), so the clock is set back to the default only when it is not known
 * (W-3 ESK). */
int analog_rate_new_design(const char **why)
{
	int e;

	if (rate_ksps <= AN_RATE_MAX_KSPS && !ms5351_clk0_failed())   /* W-3 ESK: an unknown clock is set to 95 MHz too */
		return OK;
	if (streams_running() || az.state == 1 || !owner_acq_idle()) {
		*why = "the clock is not known and a stream / Р1 / Р2 / Р4 / autozero runs: stop it, then FPGA_ARM "
		       "(the clock goes back to 950000 for a new design)";
		return E_BUSY;
	}
	e = ms5351_set_clk0(AN_RATE_DEFAULT_KSPS * 100u);   /* 95 MHz: 0 or -2 (its fallback is itself) */
	if (e == -1)
		return E_INTERNAL;                      /* cannot happen: 95 MHz is in range */
	clk_settle();
	seq++;
	if (e) {                                    /* W-3 ESK: no ACK even after the retries — the clock is not known */
		*why = "another FPGA design: setting 950000 (95 MHz) was not ACKed by MS5351M: CLK0 not known, TB_SET 950000 "
		       "first (or power off/on)";
		return E_INTERNAL;
	}
	rate_ksps = AN_RATE_DEFAULT_KSPS;
	*why = "another FPGA design: the clock was not known, set to 950000";
	return OK;
}

/* ---- autozero: secant on the PWM duty until the mean code of the channel's lanes is 128 (port of host/dposlib/offset.py
 * with a different start: two probe points instead of a guessed slope sign; docs/36 §17) ---- */
#define AZ_TARGET_Q8 (128 * 256)
#define AZ_LINE 6144u

/* Own 6 KiB line buffer in the app's BSS (64-aligned, whole cache lines): not in the capture pool and not in the R2 area
 * (memmap MM_APP, docs/58). One lane per call: analog_poll stays short. → 1 measurement complete (*code_q8), 0 more lanes
 * to go, -1 capture error. */
static u8 az_buf[AZ_LINE] ALIGNED(64);

static int measure_step(u32 *code_q8)
{
	struct csi_result res;
	u32 lane, i;

	for (lane = az.lane_next; lane < 8 && !(az.lanes >> lane & 1); lane++)
		;
	if (lane < 8) {
		if (fm_stream((u8)(0x81 | lane << 4)) < 0)   /* bit7 FIFO: scope8 only, ignored by scope9 */
			return -1;
		csi_capture(az_buf, 1, 100, &res);
		fm_stream(0);
		if (res.err)
			return -1;
		dcache_invalidate(az_buf, AZ_LINE);
		for (i = 64; i < AZ_LINE; i++)          /* skip the start of the line */
			az.sum += az_buf[i];
		az.cnt += AZ_LINE - 64;
		az.lane_next = lane + 1;
		for (lane = az.lane_next; lane < 8 && !(az.lanes >> lane & 1); lane++)
			;
		if (lane < 8)
			return 0;
	}
	if (!az.cnt)
		return -1;
	*code_q8 = (u32)((az.sum << 8) / az.cnt);
	az.sum = 0;
	az.cnt = 0;
	az.lane_next = 0;
	return 1;
}

static void az_fail(const char *why)
{
	struct an_ch *c = &cur[az.ch];              /* want/cur settings are not touched during autozero, only cur.duty */

	az.state = 3;
	az.why = why;
	{
		u32 d = c->duty_raw ? az.saved_duty : duty_for(az.ch, c);   /* back to what the user had */
		if (!put_duty(az.ch, d))
			c->duty = d;
		else
			synced = 0;
	}
}

static void az_set(u32 x, u32 now)
{
	if (!put_duty(az.ch, x))
		cur[az.ch].duty = x;
	else
		synced = 0;
	az.t_set = now;
	az.sum = 0;
	az.cnt = 0;
	az.lane_next = 0;
}

int analog_autozero_start(int ch, u32 lane_mask, u32 tol_q8, u32 steps, u32 settle_ms, const char **why)
{
	int e;

	if (ch < 0 || ch >= AN_CH) {
		*why = "channel 0 or 1";
		return E_BAD_ARG;
	}
	e = analog_check(why);
	if (e)
		return e;
	if (az.state == 1 || streams_running()) {
		*why = "autozero or a stream is running";
		return E_BUSY;
	}
	if (!cur[ch].on || pending) {
		*why = pending ? "relay change still pending" : "channel is off";
		return E_STATE;
	}
	if (!lane_mask)                             /* 🟡 two-channel lanes: CH1 0..3, CH2 4..7 — check on the device (docs/53) */
		lane_mask = cur_mode ? 0xFF : ch ? 0xF0 : 0x0F;
	e = owner_take(OW_AUTOZERO, OWN_ACQ, 0, 0, az_running);   /* R1/R2/R4/CSI stream/CAPTURE use 0x7E and the CSI too */
	if (e) {
		*why = owner_busy_text(e);
		return E_BUSY;
	}
	az.state = 1;
	az.ch = (u8)ch;
	az.lanes = lane_mask & 0xFF;
	az.tol_q8 = tol_q8 ? tol_q8 : 128;          /* 0.5 code */
	az.steps = (u8)(steps ? (steps > 20 ? 20 : steps) : 10);
	az.settle_ms = settle_ms ? settle_ms : 150; /* tools/scope_cal.py rd(): 0.15 s after a PWM change */
	az.iter = 0;
	az.why = 0;
	az.saved_duty = cur[ch].duty;
	az.x0 = start_duty(cur[ch].vdiv);
	az.x1 = 0xFFFFFFFFu;
	az_set(az.x0, time_ms());
	return OK;
}

static void az_step(u32 now)
{
	u32 code, x;
	s32 dc;
	long long nx;

	int m;

	if (now - az.t_set < az.settle_ms + analog_ready_in_ms())
		return;
	if (analog_check(&az.why) || streams_running() || (m = measure_step(&code)) < 0) {
		az_fail(az.why ? az.why : streams_running() ? "a stream started during autozero" :
		        "capture failed (PCLK delay reg 0x79 set? docs/53)");
		return;
	}
	if (!m)
		return;                                 /* more lanes on the next poll */
	az.iter++;
	if (az.x1 == 0xFFFFFFFFu) {                 /* first point */
		az.c0 = (s32)code;
		if ((s32)code - AZ_TARGET_Q8 <= (s32)az.tol_q8 && AZ_TARGET_Q8 - (s32)code <= (s32)az.tol_q8)
			goto done_one;
		az.x1 = az.x0 + 128 <= AN_DUTY_MAX ? az.x0 + 128 : az.x0 - 128;
		az_set(az.x1, now);
		return;
	}
	az.c1 = (s32)code;
	if ((s32)code - AZ_TARGET_Q8 <= (s32)az.tol_q8 && AZ_TARGET_Q8 - (s32)code <= (s32)az.tol_q8)
		goto done;
	if (az.iter >= az.steps) {
		az_fail("did not converge (a signal on the input? the trace must be flat)");
		return;
	}
	dc = az.c1 - az.c0;
	if (dc < 64 && dc > -64) {                  /* < 0.25 code for the step: no response */
		if (az.iter == 2 && (az.x1 > az.x0 ? az.x1 - az.x0 : az.x0 - az.x1) < 512) {
			x = az.x0 + 512 <= AN_DUTY_MAX ? az.x0 + 512 : az.x0 - 512;
			az.x1 = x;
			az_set(x, now);
			return;
		}
		az_fail("the code does not follow the offset PWM (saturated input or wrong lanes)");
		return;
	}
	/* secant: x2 = x1 + (t - c1)·(x1 - x0)/(c1 - c0); halve the step if c1 sits on a rail */
	nx = (long long)az.x1 + ((long long)(AZ_TARGET_Q8 - az.c1) * ((long long)az.x1 - (long long)az.x0)) / dc;
	if (az.c1 < 3 * 256 || az.c1 > 252 * 256)
		nx = ((long long)az.x1 + nx) / 2;
	x = clamp_duty(nx);
	if (x == az.x1) {
		az_fail("stuck at the end of the PWM range");
		return;
	}
	az.x0 = az.x1;
	az.c0 = az.c1;
	az.x1 = x;
	az_set(x, now);
	return;
done_one:
	az.x1 = az.x0;
	az.c1 = az.c0;
done:
	{
		struct an_zero *z = &zero[az.ch][cur[az.ch].vdiv];
		s32 dx = (s32)az.x1 - (s32)az.x0;
		z->valid = 1;
		zsrc[az.ch][cur[az.ch].vdiv] = 2;       /* measured now: the file does not overwrite it (cal_apply) */
		z->duty = az.x1;
		z->code_q8 = (u32)az.c1;
		if (dx)                                 /* codes × 65536 per PWM unit from the last two points */
			z->slope_q16 = (s32)(((long long)(az.c1 - az.c0) << 8) / dx);
		else if (!z->slope_q16)
			z->slope_q16 = 0;
		struct an_ch *c = &cur[az.ch];

		az.state = 2;
		if (c->duty_raw) {                      /* a raw duty has no meaning after a new zero: position 0 */
			want[az.ch].duty_raw = c->duty_raw = 0;
			want[az.ch].offset_codes = c->offset_codes = 0;
		}
		{
			u32 dd = duty_for(az.ch, c);        /* the user's offset (codes or volts) around the new zero */
			if (!put_duty(az.ch, dd))
				c->duty = dd;
			else
				synced = 0;
		}
		seq++;
	}
}

void analog_autozero_stat(struct an_az_stat *s)
{
	s->state = az.state;
	s->ch = az.ch;
	s->vdiv = cur[az.ch].vdiv;
	s->iter = az.iter;
	s->duty = az.x1 == 0xFFFFFFFFu ? az.x0 : az.x1;
	s->slope_q16 = zero[az.ch][cur[az.ch].vdiv].slope_q16;
	s->code_q8 = (u32)(az.x1 == 0xFFFFFFFFu ? az.c0 : az.c1);
	s->why = az.why;
}

void analog_zero_get(int ch, int vdiv, struct an_zero *z)
{
	*z = zero[ch & 1][vdiv < 0 || vdiv >= AN_VDIV_N ? 0 : vdiv];
}

int analog_zero_set(int ch, int vdiv, u32 duty, s32 slope_q16, u32 code_q8)
{
	if (ch < 0 || ch >= AN_CH || vdiv < 0 || vdiv >= AN_VDIV_N || duty > AN_DUTY_MAX || !slope_q16)
		return -1;
	if (zsrc[ch][vdiv] == 2)
		return 1;                               /* autozero of this session wins over the file (start value only) */
	zero[ch][vdiv] = (struct an_zero){ 1, duty, slope_q16, code_q8 };
	zsrc[ch][vdiv] = 1;
	return 0;                                   /* the next offset change uses it (as an autozero result would) */
}

void analog_poll(u32 now)
{
	u32 a = (u32)fpga_is_armed();
	const char *why;

	if (a != last_armed) {                      /* new design armed or disarmed: registers back to their power-on values */
		last_armed = a;
		synced = 0;
		pending = 0;
		if (az.state == 1)
			az.state = 3, az.why = "FPGA disarmed";
	}
	if (pending && now - last_relay_ms >= AN_RELAY_GAP_MS && analog_check(&why) == OK)
		apply(now);
	if (az.state == 1)
		az_step(now);
}

/* ---- descriptions ---- */
static const u16 VDIV_MV[AN_VDIV_N] = { 20000, 10000, 5000, 2000, 1000, 500, 200, 100, 50, 20, 10, 5, 2 };

int analog_describe(char *buf, u32 size)
{
	int n = 0, ch;

	n += ksnprintf(buf + n, size - (u32)n, "{\"rate_ksps\":%u,\"clk0_hz\":%u,\"chmode\":%u,\"channels\":[", rate_ksps,
	               ms5351_clk0() ? ms5351_clk0() : ms5351_clk0_failed() ? 0u : rate_ksps * 100u, cur_mode);   /* 0: not known */
	for (ch = 0; ch < AN_CH && n < (int)size; ch++) {
		const struct an_ch *c = &cur[ch];
		const struct an_zero *z = &zero[ch][c->vdiv];
		n += ksnprintf(buf + n, size - (u32)n, "%s{\"on\":%u,\"vdiv_idx\":%u,\"mv_per_div_1x\":%u,\"digital_gain_x10\":%u,"
		               "\"probe\":%u,\"coupling\":\"%s\",\"bw_mhz\":%u,\"duty\":%u,\"offset_codes\":%d,\"zero_cal\":%u,"
		               "\"offset_uv\":%d,\"offset_in\":\"%s\",\"scale\":\"%s\"}",
		               ch ? "," : "", c->on, c->vdiv, VDIV_MV[c->vdiv], c->vdiv == 12 ? 25 : 10, c->probe,
		               c->ac ? "AC" : "DC", (u32)(analog_eff_bw(ch) == 0 ? 350 : analog_eff_bw(ch) == 1 ? 150 : 20), c->duty,
		               (int)c->offset_codes, z->valid, (int)c->offset_uv,
		               c->off_uv ? "volts" : c->duty_raw ? "duty" : "codes", c->nominal ? "nominal (no calibration)" : "calibration");
	}
	if (n < (int)size)
		n += ksnprintf(buf + n, size - (u32)n, "],\"settings_seq\":%u,\"ms5351_nacks\":%u,\"clk0_state\":\"%s\"", seq,
		               ms5351_nacks(), ms5351_clk0() ? "set" : ms5351_clk0_failed() ? "unknown (no ACK)" : "assumed (launcher)");
	if (n < (int)size)
		n += cal_apply_json(buf + n, size - (u32)n);   /* which calibration is in the FPGA and the core (docs/54 §4) */
	if (n < (int)size)
		n += ksnprintf(buf + n, size - (u32)n, "}");
	return n < (int)size ? n : (int)size - 1;
}

int analog_caps(char *buf, u32 size)
{
	int n = 0, i;

	n += ksnprintf(buf + n, size - (u32)n, "{\"inputs\":{\"channels\":2,\"mv_per_div_1x\":[");
	for (i = 0; i < AN_VDIV_N; i++)
		n += ksnprintf(buf + n, size - (u32)n, "%s%u", i ? "," : "", VDIV_MV[i]);
	n += ksnprintf(buf + n, size - (u32)n, "],\"digital_x2_5_idx\":12,\"probe\":[1,10,100],\"probe_note\":\"set by the user, "
	               "not detected\",\"coupling\":[\"DC\",\"AC\"],\"bw_mhz\":[350,150,20],\"bw_note\":\"two channels: full = 150\","
	               "\"offset_codes\":[-1024,1024],\"offset_uv\":[-400000000,400000000],\"offset_uv_note\":\"at the probe tip, + = up; scale from /cal or nominal docs/38\",\"duty\":[0,4095],\"relay_max_per_s\":5,\"settle_ms\":%u,\"autozero\":true},"
	               "\"clock\":{\"rate_ksps\":{\"min\":%u,\"max\":%u,\"step\":%u},\"default_ksps\":%u,"
	               "\"datasheet_ksps\":%u,"
	               "\"datasheet_note\":\"MXT2088 100 MS/s per lane, lane = CLK0 x 10/8\",\"quality\":\"docs/36 §34-35: noise and SFDR "
	               "worse the higher the rate; above 1000000 kS/s the data are not trustworthy and the rate is not supported\",\"clk0_min_hz\":%u,\"clk0_max_hz\":%u,\"clk0_note\":\"actual CLK0 (fractional PLL, "
	               "a few Hz off) in the TB_SET reply clk0_hz\","
	               "\"chmode\":[\"both\",\"ch1\",\"ch2\"],\"per_channel_with_two\":\"half\"},\"fpga_map\":\"scope8|scope9 (fpga_map.c)\"}",
	               AN_SETTLE_MS, AN_RATE_MIN_KSPS, AN_RATE_MAX_KSPS, AN_RATE_STEP_KSPS, AN_RATE_DEFAULT_KSPS,
	               AN_RATE_DATASHEET_KSPS, MS5351_CLK0_MIN, MS5351_CLK0_MAX);
	return n < (int)size ? n : (int)size - 1;
}
