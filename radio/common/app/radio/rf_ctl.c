/* RADIO, R4: FM reception control on the RADIO design (order per the design rules; RTL rad_part.v / rad_frm.v).
 * A state machine in steps from the main loop (rf_step ≤ ≈ 2 ms, no waits; the watchdog is fed by main.c):
 *   BOOT   — design identification ("our" ID, "S9", checksum; table 0x0030: format 1, checksum, kind 6, bits 0x0035),
 *            a safe initial state (0x0900 = 0 if it is on for some reason, 0x0A00 = 0, DDC STOP), the generator PWM values
 *            are only read (C0: 2626/3990), the fplan2 level table before the measurement is empty (R4-r-2: no local data in the app);
 *   SETUP  — CLK0 by the core command ms5351_set_clk0 (80…100 MHz, ACK check) with the check "not above 0x0033 and 95 MHz,
 *            only without streaming" and waiting for the start (0x0040/41, as c1_tb_set of the base: stable 10 ms, limit 100 ms, rollback);
 *            CLK1 = 192 kHz — ONCE, before the first stream, with streaming, DDC and audio off (safety rule 10), check of 0x090A;
 *            two-channel mode 0x0308 = 0, word 0x0107 = 1, CH2 V/div, bandwidth, AC (relays ≤ 5/s, 60 ms settling, safety rule 11);
 *            raw CH2 snapshot — ADC overload check (coarser V/div, no more than 4 steps);
 *   MEAS   — (R4-e) fplan2 level table from CH2 snapshots at fs 950 / 875 / 800 (4 snapshots each; level — minimum over the three fs);
 *   PLAN   — cover of the scan channels by levels (floor rise ≤ 1 dB), fs groups; one channel per step;
 *   CAL    — (R4-e) lane delay calibration cal/skew_cal (method V) after the measurement and after EVERY fs change: CH2 snapshots with
 *            the DDC stopped, steps into port 0x0104 (≤ 16 at a time, wait for 0x0106 = 0), FAILED "not converged"/"readback" — rollback;
 *            result OK → fplan2 image suppression "cal", otherwise "uncal" (−18/−12 dBc);
 *   SCAN   — channels 87.5…108 by fs groups (few clock changes), on each: FTW, START, 3 frames → level and
 *            channel/noise ratio (dsp/rf_spec.c); stations — local maxima ≥ 12 dB; the list only in RAM (RF-5);
 *   TUNE   — audio off (RF-9: retuning does not turn it on), fs per the plan (clock change — only without streaming), computation
 *            of the FM filters, FTW/K, START, frames of the new epoch;
 *   PLAY   — frames → FM dsp → audio into rf_aud (into the DAC — only after the user's UNMUTE), RDS and measurements every 200 ms.
 * A frame cut off by a PE1 pause (rad_frm: the place is not freed, the frame is output again with the same number) is handled like this:
 * each frame is held until the next one arrives; the next one with the same number and epoch replaces it (the complete one is taken). */
#include "radio.h"
#include "fpga_bus.h"
#include "fpga_csi.h"
#include "ms5351.h"
#include "skew_cal.h"
#include "dabm.h"
#include "link.h"

static struct rf_status S;
static u32 fs_of[RF_NCH];
static u8 tab[16];
static u32 fs_max;
static int clk0_known_ok(void);
static u32 fs_achieved(void);

/* ---- stream ---- */
static int ring_on, out_on, ddc_run;
static u8 cur_epoch;
static int have_last, ddc_last_st;
static u16 last_no;
static u64 ts_next;                      /* timestamp (SCLK cycles) at which the next block must start; 0 — none */
static s16 zeros[2 * 512];
static int held;                         /* a frame was taken, waits for the next one */
static struct rf_frame hf;
static u32 nslots;

/* ---- state machine ---- */
enum { J_NONE, J_CLK0, J_CLK1, J_CHAN, J_RANGE, J_SCAN, J_TUNE, J_PLAY, J_MEAS, J_PLAN, J_CAL, J_DTUNE, J_DPLAY };
/* R6: DAB+ mode (dabmode/): the radio layer gives the module rfd_* — DDC with R2/S of the block, clock change by the same machine (pace, budget, storm) */
static int dab_mode, aud_valid = 1, scan_wait;
static u32 scan_wait_t;
static u32 t_tuned;
static u32 dd_r2 = RF_R2_FM, dd_s = RF_S_FM, d_f;
static int job, ph;
static u32 t_ph;                         /* ms: start of the phase */
static u32 tgt_fs, prev_fs;
static u32 ck_t0, ck_tl, ck_seen, ck_up, ck_launch;
static u32 t_relay, relay_ever;
static u32 tune_f, scan_c, scan_k, scan_n, scan_nacc, scan_skip;
static u8 order[RF_NCH];               /* scan order: by fs groups (clock changes — by the number of groups) */
static s16 snr_ch[RF_NCH];
static int diag_on, snap_pending, range_steps, range_n, range_clip, range_lost_n, range_why, range_hum;
#define RANGE_CLIPS 2
#define RANGE_ACPK 120                   /* AC-part peak ≥ 120 codes (94 % of the half-scale) — overload */
/* ---- snapshot series (analysis V4): a snapshot is 13 us, and at the 1 MOhm input with an antenna there may be slow
 * interference (50 Hz mains, a charger) of volts: from a single snapshot the mean code is random (V4: 64 ↔ 192, the "bracket" converged to neighbouring PWM values).
 * So both the centring and the saturation check take a SERIES of snapshots over ≥ SER_MS ms (longer than the 20 ms mains period): minimum and maximum
 * of the snapshot mean code, the largest number of 0/255 and AC-part peak, the number of "flat" snapshots (almost all samples at the edge).
 * Centring — by the middle (min + max)/2; swing (max − min) ≥ SER_HUM16 or a flat snapshot = interference at the input (S.ch2_hum).
 * Because of interference the range gets coarser no further than RANGE_LF_FLOOR (500 mV/div — the first with the 1:100 divider at the highest gain: holds
 * ±2.3 V); beyond that only a real signal overload (small swing of the mean). */
#define SER_MS 24u
#define SER_MIN 8u
#define SER_MAX 40u
#define SER_HUM16 (32 * 16)              /* swing of the mean ≥ 32 codes — interference */
#define RANGE_LF_FLOOR 5u                /* V/div index 500 mV */
#ifdef RF_HOST_MUT_F602                  /* PC only: the mutant "as in V4" — one snapshot per step, 4 snapshots per range, design 0xF602 */
#undef SER_MS
#undef SER_MIN
#define SER_MS 0u
#define SER_MIN 1u
#define RANGE_SERIES 4
#else
#define RANGE_SERIES 1
#endif
/* Analysis V5b: on the device the series had rare 0/255 samples (12–90 of 6 128) and a 125–127 code peak REGARDLESS of V/div — lane
 * receive failures at the 127 ↔ 128 transition (lane reception was not set up, see rx_*), not the signal. An input overload shows on ALL four
 * CH2 lanes, a receive failure — on single ones. So the saturation measure is the smallest number of 0/255 over the lanes in a snapshot (cmin) and the smallest
 * AC-part peak over the lanes (pmin); the full clips/acpk — only into the log. A snapshot with 0/255 not on all lanes is a "receive failure"
 * (glitch: 0/255 present, not on all lanes, and the full peak ≥ 64 codes above the "over all lanes" peak), counted and logged per lane.
 * Interference: the range is good if the mean code of the whole series stays within 128 ± SER_LF_MAX. */
#define SER_LF_MAX16 (80 * 16)          /* interference reserve: series mean code within 48…208 — 48 more codes (37 % of the half-scale) to the edge for the signal */
static struct { u32 t0, n, mn, mx, clips, acpk, flat, cmin, pmin, glitch, lc[4]; int req; } ser;
static void ser_begin(u32 now)
{
	ser.t0 = now;
	ser.n = ser.clips = ser.acpk = ser.flat = ser.cmin = ser.pmin = ser.glitch = 0;
	ser.lc[0] = ser.lc[1] = ser.lc[2] = ser.lc[3] = 0;
	ser.mn = 0xffffffffu;
	ser.mx = 0;
	ser.req = 0;
}
static void ser_add(void)                /* an arrived snapshot (rfs_raw_* — its values) → into the series */
{
	u32 m = rfs_raw_mean16(), c = rfs_raw_clips(), a = rfs_raw_acpk();
	range_lost_n = 0;                    /* R4-r-2: the limit "> 8 lost snapshots" — IN A ROW (the series is long: a count without reset
	                                      * stopped reception when every second snapshot was lost) */
	if (m < ser.mn) ser.mn = m;
	if (m > ser.mx) ser.mx = m;
	if (c > ser.clips) ser.clips = c;
	if (a > ser.acpk) ser.acpk = a;
	if (c >= (RF_FRAME - 16u) / 8u * 7u)
		ser.flat++;
	if (rfs_raw_clips_min() > ser.cmin) ser.cmin = rfs_raw_clips_min();
	if (rfs_raw_acpk_min() > ser.pmin) ser.pmin = rfs_raw_acpk_min();
	if (c && !rfs_raw_clips_min() && a >= rfs_raw_acpk_min() + 64u) {   /* 0/255 as outliers on single lanes — a receive failure, not saturation */
		ser.glitch++;
		for (u32 k = 0; k < 4; k++)
			ser.lc[k] += rfs_raw_lane_clips(k);
	}
	ser.n++;
}
static int ser_done(u32 now) { return ser.n >= SER_MAX || (ser.n >= SER_MIN && now - ser.t0 + 1u > SER_MS); }
static int ser_hum(void) { return ser.n && (ser.mx - ser.mn >= SER_HUM16 || ser.flat); }

/* ---- CH2 centring (V2 item 2b): position PWM 0x0312 such that the snapshot mean code = 128 on every range. The zero after
 * loading (1400) is not good for every V/div (base: fraction 0.399/0.352/0.330/0.459/0.304 for indices 2/5/6/9/11), without
 * centring on the sensitive ones the mean code is at the edge — and "saturation" from the offset (V2). Algorithm — the base auto-zero: start
 * from the table (or what was found before), the second point by slope, then secants; at the code edge the step doubles; step ≤ 512; PWM 200…3900;
 * 150 ms settling after a write; ≤ 14 steps per range + return to the best PWM (R4-n: bracket, the slope — its own for each V/div). What is found — in RAM (until power-off), nothing to disk (RF-5).
 * Analysis V4: the "mean code" of a step is the middle (min + max)/2 of the mean over a snapshot series ≥ 24 ms (ser_*), tolerance ±3 codes + 1/32 of the swing; with "flat" snapshots (input at the scale edge) the found PWM is not remembered. */
static int snap_req(u32 now);
/* V3 → V4: log of the auto-range steps into the link ring (radio_pc log) — why exactly this V/div was chosen */
static const u16 r_mv[12] = { 20000, 10000, 5000, 2000, 1000, 500, 200, 100, 50, 20, 10, 5 };
static void rlog(const char *fmt, s32 a, s32 b, s32 c, s32 d)
{
	char t[112];
	ksnprintf(t, sizeof t, fmt, a, b, c, d);
	link_log(t);
}
#define Z_SETTLE_MS 150u
#define Z_MAXIT 14                       /* V4: 8 → 14 — with a bracket (bisection) from the scale edge to ±1 PWM unit is enough */
#define Z_TOL16 48                       /* ±3 codes */
static const u16 z_frac[12] = { 399, 399, 399, 383, 368, 352, 330, 373, 416, 459, 382, 304 };   /* ‰ ×4096; linear between the points */
static u16 z_pwm[12];                    /* found zero per V/div; 0 — not found */
static s32 z_slope_q8 = -51;             /* slope, codes×256 per PWM unit (scope_cal: −0.2065); refined */
static s16 z_slope_v[12];                /* R4n-1: found slope per V/div (0 — none, start −51): a steep sensitive one does not spoil a flat one */
static int z_state, z_it, z_have_prev, z_final;
static s32 z_best_p, z_best_e;           /* V4: the PWM closest to 128 — stay on it if it does not centre exactly */
static s32 z_hi_p, z_lo_p;               /* V4: bracket — PWM where the mean code was above / below 128 (−1 — not yet) */
static s32 z_p, z_pp, z_mp, z_lastd;
static u32 z_t;
static int z_write(u32 p)
{
	u8 b[2] = { (u8)p, (u8)(p >> 8) }, r[2];
	if (rf_w(R_PWM_CH2, b, 2) || rf_r(R_PWM_CH2, r, 2) || r[0] != b[0] || (r[1] & 15) != b[1])
		return -1;
	S.ch2_pwm = (u16)p;
	return 0;
}
static void z_begin(void)
{
	u32 v = S.vdiv < 12 ? S.vdiv : 11;
	z_p = z_pwm[v] ? z_pwm[v] : (s32)((u32)z_frac[v] * 4096u / 1000u);
	z_it = 0;
	z_have_prev = 0;
	z_lastd = 0;
	z_final = 0;
	z_best_e = 0x7fffffff;
	z_hi_p = z_lo_p = -1;
#ifndef RF_HOST_MUT_SLOPE                 /* PC only: the mutant "one slope for all V/div" (before R4n-1) */
	z_slope_q8 = z_slope_v[v] ? z_slope_v[v] : -51;
#endif
	z_state = 1;
}
/* → 0 in progress, 1 centred, −1 no (PWM write failure / no snapshot — coarser range), −2 did not converge exactly — stay on the best PWM */
static int z_step(u32 now)
{
	if (ph == 10) {
		if (z_p < 200) z_p = 200;
		if (z_p > 3900) z_p = 3900;
		if (z_write((u32)z_p)) {
			z_state = 3;
			S.ch2_zero_ok = 0;
			rlog("range %d mV: zero pwm write/readback FAILED, pwm %d", r_mv[S.vdiv < 12 ? S.vdiv : 11], z_p, 0, 0);
			return -1;
		}
		z_t = now;
		ph = 11;
		return 0;
	}
	if (ph == 11) {
		if (now - z_t < Z_SETTLE_MS)
			return 0;
		if (snap_req(now)) {
			if (now - z_t > 1000) {
				z_state = 3;
				rlog("range %d mV: zero snapshot timeout", r_mv[S.vdiv < 12 ? S.vdiv : 11], 0, 0, 0);
				return -1;
			}
			return 0;
		}
		ser_begin(now);
		ser.req = 1;
		ph = 12;
		return 0;
	}
	if (ser.req) {                       /* ph 12: a series snapshot arrived */
		ser.req = 0;
		ser_add();
	}
	if (!ser_done(now)) {                /* series ≥ 24 ms: the next snapshot */
		if (!snap_req(now))
			ser.req = 1;
		else if (now - z_t > 2000) {
			z_state = 3;
			rlog("range %d mV: zero snapshot timeout", r_mv[S.vdiv < 12 ? S.vdiv : 11], 0, 0, 0);
			return -1;
		}
		return 0;
	}
	{   /* the series is taken: the mean code of the step — the middle between the smallest and the largest snapshot mean */
		s32 m = (s32)((ser.mn + ser.mx) / 2u), e = 128 * 16 - m, d, tol = Z_TOL16 + (s32)(ser.mx - ser.mn) / 32;
		int rail = m < 3 * 16 || m > 252 * 16;
		u32 v = S.vdiv < 12 ? S.vdiv : 11;
		S.ch2_mean_x16_ofs = (s16)(m - 128 * 16);
		if (e <= tol && e >= -tol) {
			if (!ser.flat)
				z_pwm[v] = (u16)z_p;
			z_state = 2;
			S.ch2_zero_ok = 1;
			rlog("range %d mV: zero ok, pwm %d, mean x16 %d, steps %d", r_mv[v], z_p, m, z_it);
			return 1;
		}
		if (z_final) {                   /* V4: stay on the best found PWM — the saturation check will decide the range */
			z_state = 3;
			S.ch2_zero_ok = 0;
			rlog("range %d mV: zero not exact, kept pwm %d, mean x16 %d, rail %d", r_mv[v], z_p, m, rail);
			return -2;
		}
		{
			s32 ae = e < 0 ? -e : e;
			if (ae < z_best_e) {
				z_best_e = ae;
				z_best_p = z_p;
			}
		}
		if (e < 0)
			z_hi_p = z_p;
		else
			z_lo_p = z_p;
#ifdef RF_HOST_MUT_WIDTH                 /* PC only: the mutant "no end by bracket width" (R4n-2) */
		if (++z_it > Z_MAXIT) {
#else
		if (++z_it > Z_MAXIT || (z_hi_p >= 0 && z_lo_p >= 0 && (z_hi_p - z_lo_p <= 1 && z_lo_p - z_hi_p <= 1))) {
#endif
			rlog("range %d mV: zero not converged after %d steps, pwm %d, mean x16 %d", r_mv[v], z_it, z_p, m);
			rlog("range %d mV: zero bracket hi %d lo %d, best pwm %d", r_mv[v], z_hi_p, z_lo_p, z_best_p);
			z_final = 1;                 /* return to the best PWM (write, settling, snapshot) and finish */
#ifndef RF_HOST_MUT_BEST                 /* PC only: the mutant "no return to the best PWM" (R4n-2) */
			z_p = z_best_p;
#endif
			ph = 10;
			return 0;
		}
		if (z_have_prev && !rail && z_p != z_pp) {
			s32 dm = m - z_mp;           /* ×16 */
			if (dm > 16 || dm < -16) {
				s32 sl = dm * 16 / (z_p - z_pp);   /* ×256 */
				if (sl != 0) {
					z_slope_q8 = sl;
					z_slope_v[v] = (s16)(sl < -32768 ? -32768 : sl > 32767 ? 32767 : sl);
				}
			}
		}
		d = e * 16 / z_slope_q8;         /* (codes×16 → ×256) / (codes×256 per unit) = PWM units */
		if (rail) {                      /* at the edge — a step no smaller than twice the previous one (the mean code is understated by the edge) */
			s32 a = z_lastd < 0 ? -z_lastd : z_lastd, want = a ? 2 * a : 128;
			if ((d < 0 ? -d : d) < want)
				d = d < 0 ? -want : want;
		}
		if (d > 512) d = 512;
		if (d < -512) d = -512;
		if (d == 0)
			d = e > 0 ? 1 : -1;
		/* V3 → V4: there is a bracket, but the step leads outside it (steep slope on the sensitive ranges: the secant at the edge does not work, doubling
		 * jumps over the narrow linear window) — the middle of the bracket */
		if (z_hi_p >= 0 && z_lo_p >= 0) {
			s32 lo = z_hi_p < z_lo_p ? z_hi_p : z_lo_p, hi = z_hi_p < z_lo_p ? z_lo_p : z_hi_p, n = z_p + d;
			if (n <= lo || n >= hi)
				d = (lo + hi) / 2 - z_p;
		}
		z_pp = z_p;
		z_mp = m;
		z_have_prev = 1;
		z_lastd = d;
		z_p += d;
		ph = 10;
		return 0;
	}
}
/* ---- ADC lane receive settings (analysis V5b). After loading the design stays at the reset values: receive
 * edge 0x0100 = 0, "clock earlier" 0x0130 = 0, lane clock duty 0x0101 = 2 (3/5), data lines 0, lane clock 6 — 46. The base
 * app sets them from its RXCAL calibration after every clock change; RADIO did not. Consequences: (1) some lanes
 * latch at the data change — at the 127 ↔ 128 transition (all 8 bits change) you get 0x00/0xFF/0x40…: the rare 0/255 of V5b; (2) lanes
 * without "clock earlier" sit in the stream one PCLK cycle (4 CH2 samples) off their place — images and signal loss in the DDC.
 * Values — the base RXCAL calibration on THIS device for the same lane clocks (FAST 0xF2FA: CLK_PAT/CLK_DLY/pins the same as in
 * radio.v): 800 and 850 MS/s — edge 0x66, earlier 0x91; 950 (and 1000) — edge 0xCC,
 * earlier 0xB3; duty 4/4 (0x0101 = 0); data lines 63 (lane 5 at 950 — 69); CH2 lane clocks (0x0118 + n, lanes 4…7) —
 * 76 74 30 60 / 77 74 28 60 / 77 74 26 62. Between 850 and 950 the values were not measured — the plan does not take such fs (RF_FS_RX_OK).
 * 🟡 Transfer of the FAST calibration to RADIO — by the identical lane clocks and reception in the input cells; on RADIO it is checked by the log
 * (lines "rx set", "lane clips"). Only the design receive registers are written; pins and relays are not touched. */
struct rxset { u8 edge, early, duty, clk[4], dat[4]; };   /* clk/dat — lanes 4…7 */
static const struct rxset RX_800 = { 0x66, 0x91, 0, { 76, 74, 30, 60 }, { 63, 63, 63, 63 } };
static const struct rxset RX_850 = { 0x66, 0x91, 0, { 77, 74, 28, 60 }, { 63, 63, 63, 63 } };
static const struct rxset RX_950 = { 0xCC, 0xB3, 0, { 77, 74, 26, 62 }, { 63, 69, 63, 63 } };
static const struct rxset *rx_for_fs(u32 fs_nom)
{
	if (!RF_FS_RX_OK(fs_nom))
		return 0;
	return fs_nom == 950000000u ? &RX_950 : fs_nom >= 825000000u ? &RX_850 : &RX_800;
}
/* bring a delay line (data: port 0x0103, read 0x0110 + n; clock: port 0x0104, read 0x0118 + n) to position want:
 * steps in chunks ≤ 16, wait for the queue 0x0106, verify by reading. 0 — stands at want */
static int rx_line(int clock, u32 lane, u32 want)
{
	u16 port = clock ? 0x0104u : 0x0103u, rd = (u16)((clock ? 0x0118u : 0x0110u) + lane);
	u8 b[16];
	int cur = rf_r8(rd);

	if (cur < 0 || want > 127u)
		return -1;
	for (int guard = 0; guard < 10 && (u32)cur != want; guard++) {
		u32 n = (u32)cur < want ? want - (u32)cur : (u32)cur - want;
		if (n > 16u)
			n = 16u;
		for (u32 i = 0; i < n; i++)
			b[i] = (u8)(((u32)cur < want ? 0x80u : 0u) | lane);   /* bit 7 — later (+1); bit 3 = 0 — ADC line */
		if (rf_w(port, b, n))
			return -1;
		for (int t = 0; t < 2000 && rf_r8(0x0106) > 0; t++)   /* step queue: up to 20 ms */
			delay_us(10);
		{
			int was = cur;
			u32 d0 = (u32)was < want ? want - (u32)was : (u32)was - want, d1;
			cur = rf_r8(rd);
			if (cur < 0)
				return -1;
			d1 = (u32)cur < want ? want - (u32)cur : (u32)cur - want;
			if (d1 >= d0) {              /* the line does not move toward the target (wrong step sign / no response): the same steps back and refuse — do not drive the line away */
				for (u32 i = 0; i < n; i++)
					b[i] ^= 0x80u;
				if (cur != was)
					rf_w(port, b, n);
				for (int t = 0; t < 2000 && rf_r8(0x0106) > 0; t++)   /* step queue: up to 20 ms */
					delay_us(10);
				return -1;
			}
		}
	}
	return (u32)cur == want ? 0 : -1;
}
static const struct rxset *rx_cur;
static int rx_bad;
static u32 rx_t;
/* receive setup step after the clock start (J_CLK0, ph 2…7): → 0 in progress, 1 done (result — S.rx_set, log) */
static int rx_step(u32 now)
{
#ifdef RF_HOST_MUT_V5B                   /* PC only: the mutant "as in V5b" — lane reception is not set up */
	if (ph >= 2) {
		S.rx_set = 0;
		return 1;
	}
#endif
	if (ph == 2) {
		rx_cur = rx_for_fs(S.fs_nom);
		rx_bad = 0;
		if (!rx_cur) {                   /* the plan does not take such fs; just in case — the values stay, the flag "not set" */
			S.rx_set = 0;
			rlog("rx set: fs %d kHz has no receive settings - lanes left as they are", (s32)(S.fs_nom / 1000u), 0, 0, 0);
			return 1;
		}
		if (rf_w8(0x0101, rx_cur->duty) || rf_r8(0x0101) != rx_cur->duty)
			rx_bad |= 1;
		ph = 3;
		return 0;
	}
	if (ph >= 3 && ph <= 6) {            /* per CH2 lane per step: clock, then data line */
		u32 k = (u32)ph - 3u;
		if (rx_line(1, 4u + k, rx_cur->clk[k]))
			rx_bad |= 2;
		if (rx_line(0, 4u + k, rx_cur->dat[k]))
			rx_bad |= 4;
		ph++;
		return 0;
	}
	if (ph == 7) {
		if (rf_w8(0x0100, rx_cur->edge) || rf_r8(0x0100) != rx_cur->edge)
			rx_bad |= 8;
		if (rf_w8(0x0130, rx_cur->early) || rf_r8(0x0130) != rx_cur->early)
			rx_bad |= 16;
		rf_bus_resume();
		S.rx_set = (u8)(rx_bad ? 2 : 1);
		rlog(rx_bad ? "rx set FAILED (mask %d): fs %d kHz, edge %d, early %d" : "rx set ok (%d): fs %d kHz, edge %d, early %d", rx_bad,
		     (s32)(S.fs_nom / 1000u), rx_cur->edge, rx_cur->early);
		rlog("rx set: lane clocks %d %d %d %d", rf_r8(0x011C), rf_r8(0x011D), rf_r8(0x011E), rf_r8(0x011F));
		rlog("rx set: lane data delays %d %d %d %d", rf_r8(0x0114), rf_r8(0x0115), rf_r8(0x0116), rf_r8(0x0117));
		rf_bus_resume();
		rx_t = now;
		ph = 8;
		return 0;
	}
	return now - rx_t >= 10u;            /* after a receive change the data are unreliable for 10 ms */
}
static u32 diag_avg = 16;
static u32 t_snap, t_stat;
static struct rf_raw raw;
static u32 next_after_setup;             /* J_SCAN / J_TUNE / J_MEAS */
static skew_cal_t cal;
static int cal_next, cal_next_ph, cal_active;
static u32 cal_t0, meas_i, meas_k, t_snapreq;
static u32 meas_fs[3];

static void set_state(int st, const char *why)
{
	S.state = (u8)st;
	S.why = why;
}

/* ---------------------------------------------------------------- identification */
static int design_check(void)
{
	u8 id[FPGA_ID_LEN], x = 0;

	if (fpga_bus_acquire() < 0 && !fpga_bus_ok()) {
		S.why = "FPGA not responding - receiver off";
		return 0;
	}
	fpga_bus_gpio();
	if (fpga_id_read(id) != FID_FAMILY) {
		S.why = "Radio FPGA design not loaded - install RADIO";
		return 0;
	}
	if (((u32)fpga_sig[3] << 8 | fpga_sig[4]) >> 8 != 0xF6u) {   /* build number 0xF6NN, bytes 3, 4 of the signature */
		S.why = "Wrong FPGA design (not RADIO)";
		return 0;
	}
	/* Analysis V4: in 0xF601 and 0xF602 the DDC and snapshot input is places 4…7 of the word (CH1, CH2, CH1, CH2): half of the samples are not from the antenna, reception
	 * and auto-range are wrong. Working with such a design is not allowed (silently wrong data) — refuse without a single write, like NO DESIGN. */
#ifndef RF_HOST_MUT_F602                  /* PC only: the mutant "as in V4" accepts the old design */
	if (fpga_sig[4] < RAD_BUILD_MIN) {
		S.why = "RADIO FPGA design too old (CH2 input) - install F603";
		return 0;
	}
#endif
	fpga_bus_admit(1);                   /* identified — then the table is read (before the first write) */
	if (fpga_r16(R_TABLE, tab, 16)) {
		fpga_bus_admit(0);
		S.why = "FPGA design info not readable";
		return 0;
	}
	for (u32 i = 0; i < 16; i++)
		x ^= tab[i];
	if (tab[0] != 1 || x || tab[1] != RAD_KIND || (tab[5] & RAD_C35_NEED) != RAD_C35_NEED || !(tab[4] & 0x20) ||
	    tab[3] < 80) {
		fpga_bus_admit(0);
		S.why = "FPGA design: incompatible RADIO version";
		return 0;
	}
	fs_max = (u32)tab[3] * 10000000u;    /* 0x0033 MHz → fs = 10·CLK0 */
	if (fs_max > RF_FS_CEIL)
		fs_max = RF_FS_CEIL;             /* RF-11 */
	S.fs_max = fs_max;
	return 1;
}

/* ---------------------------------------------------------------- stream */
static void flush_held(void)
{
	if (held) {
		csi_ring_release();
		held = 0;
	}
}

static void stream_off(void)             /* streaming and DDC stopped, ring stopped, bus idle */
{
	flush_held();
	rf_stream_want(0);
	if (fpga_bus_admitted()) {
		rf_w8(R_OUT, 0);
		rf_w8(R_DDC_CMD, 0x02);          /* STOP */
	}
	if (ring_on) {
		csi_ring_stop();
		ring_on = 0;
	}
	fpga_bus_gpio();
	out_on = ddc_run = 0;
	have_last = 0;
}

static int ref_hold;                    /* V6: see rf_ref_obs */
static s32 ref_ftw;                     /* reference correction (×0.1 ppm) the DDC is tuned with (ref_latch) */
/* FTW = round(f / fs_ch · 2³²), fs_ch = fs/2; K_k = ((k·FTW) mod 2³²) >> 16 (R1 §3.1) */
static int ddc_set(u32 f_hz, int start)
{
	/* R4-r-2: the reference correction goes ONLY here — into the DDC conversion frequency (real fs_ch = computed · (1 + ref)); S.fs, the FM
	 * audio resampling (ADC and DAC from one crystal: the fs / 192 kHz ratio does not depend on the reference drift) and the DAB resampling (the clock loop
	 * finds the drift itself and passes it to the audio) go by the computed fs */
	u32 fch0 = tgt_fs / 2, fch = (u32)((s32)fch0 + (s32)(fch0 / 10000u) * ref_ftw / 1000), ftw = (u32)((((u64)f_hz << 32) + fch / 2) / fch);
	u8 b[7] = { 0, (u8)dd_r2, (u8)dd_s, (u8)ftw, (u8)(ftw >> 8), (u8)(ftw >> 16), (u8)(ftw >> 24) }, k[14];
	int st, ep;

	for (u32 i = 1; i <= 7; i++) {
		u32 kk = (i * ftw) >> 16;
		k[2 * (i - 1)] = (u8)kk;
		k[2 * (i - 1) + 1] = (u8)(kk >> 8);
	}
	if (rf_w(R_DDC_MODE, b, 7) || rf_w(R_DDC_K, k, 14))
		return -1;
	if (!start)
		return 0;
	flush_held();
	if (rf_w8(R_DDC_CMD, 0x01))
		return -1;
	st = rf_r8(R_DDC_CMD);
	ep = rf_r8(R_DDC_EPOCH);
	ddc_last_st = st;
	if (st < 0 || ep < 0 || !(st & 1) || (st & 2))
		return -2;                       /* RUN = 0 or MODE_ERR: mode, w8 */
	cur_epoch = (u8)ep;
	have_last = 0;
	ddc_run = 1;
	return 0;
}

static int stream_on(void)               /* the DDC is already set up (or stopped — for a snapshot); streaming, ring, PE1 = 1 */
{
	static const u8 one[2] = { 1, 0 }, pz[2] = { 0x6A, 0x18 };   /* 0x0A02/03 = 1 line; 0x0A30/31 = 6 250 (after loading) */
	u32 ns;

	if (!clk0_known_ok() || S.fs != fs_achieved())
		return -3;                       /* review R4 N-2: stream — only with a known ADC clock within the limit */
	if (rf_w(R_OUT_LINES, one, 2) || rf_w(R_OUT_PAUSE, pz, 2) || rf_w8(R_OUT, 0x05))
		return -1;
	out_on = 1;
	ns = csi_ring_slots_fit(1);
	nslots = ns < CSI_RING_MAX ? ns : CSI_RING_MAX;
	csi_ring_set_var(1);                 /* frames come at the DDC block rate, not the line rate: the frame time is not constant */
	csi_ring_set_rate(csi_stream_rate(ms5351_clk0_mhz()));   /* streaming 2 bytes per SCLK cycle = fs/8 = CLK0·1.25 */
	if (csi_ring_start(1, nslots))       /* bus → CSI, PE1 = 1 (fpga_csi.c ring_go) */
		return -2;
	ring_on = 1;
	rf_stream_want(1);
	return 0;
}

/* ---------------------------------------------------------------- ADC clock (as c1_tb_set of the base, in steps)
 * V1 (device, 2026-12-19): the clock chip does not give exactly what was ordered (950 → 949 999 970 S/s: PLL divider). So:
 *   - the plan and all "is it the same fs" comparisons — by the NOMINAL plan grid value (S.fs_nom, multiple of 0.5 MS/s);
 *   - the CLK0 order — by the core ms5351_plan (what the chip WILL GIVE): if the achieved is above the ceiling min(0x0033, 950) — order 1 Hz
 *     lower until it fits (RF-11: we do not set even 30 Hz above 950);
 *   - everything further (DDC FTW, fplan2, FM resampling, calibration, spectrum) — by the ACHIEVED fs (S.fs, from the core mHz);
 *   - achieved further than 50 ppm from the nominal — stop (this must not happen).
 * Protection against endless changes (V1: ≈ 70/s, > 5 000 in 1.5 min): no more than 5 changes per 2 s and a change budget per job (measurement, scan,
 * tuning) — exceeding it = stop with a state word. */
/* V6: the reference (25 MHz crystal of the clock chip) drifts on the device: station 101.3 MHz was received with a −19.9 kHz shift (and −17 kHz in
 * the first reception) — that is ≈ +197 ppm on the ADC clock; at 205 MHz — −40 kHz (DAB+ did not find the ensemble, see dab_cfg.h DAB_CFO_INT_MAX).
 * The reference correction ref_ppm10 (×0.1 ppm, RAM only) goes into the DDC conversion frequency (ddc_set) at the next tuning (ref_latch).
 * It is taken from reception: FM — the carrier shift of a station with RDS (broadcast carriers are accurate to ±2 kHz) from the 100 kHz grid; DAB+ — the
 * ensemble frequency shift (transmitters better than 1 ppm).
 * R4-r-2 (review R4r-2): an estimate is accepted only when confirmed by a SECOND observation (next window / another station /
 * ensemble) agreeing within REF_AGREE; a result outside ±REF_MAX (250 ppm) is discarded — a station on a 50 kHz grid with the reference at
 * +197 ppm would give −296 ppm. The accepted correction takes effect from the next DDC tuning; until then there are no new observations (ref_hold —
 * otherwise the same shift would be counted twice). Further observations (≥ 15 ppm FM, ≥ 3 ppm DAB+) correct it the same way —
 * a wrong estimate gets fixed. */
#ifdef RF_HOST_MUT_GRID                  /* PC only: the mutant "as in V6" — no centre of gravity in the scan, no snap to the grid and no reference correction */
#define RF_GRID 0
#else
#define RF_GRID 1
#endif
#ifdef RF_HOST_MUT_NOLIM                 /* PC only: the mutant "no correction limit" */
#define REF_MAX 100000
#else
#define REF_MAX 2500                     /* ±250 ppm */
#endif
#define REF_AGREE 250                    /* two observations agree: the results differ by no more than 25 ppm */
static s32 ref_ppm10, ref_cand;
static int ref_cand_ok, ref_lim_logged;
static u32 fs_achieved(void)            /* achieved fs = 10·CLK0, Hz (from the core mHz); 0 — clock not known */
{
	return (u32)((ms5351_clk0_mhz() * 10u + 500u) / 1000u);
}
static void ref_latch(void)             /* a new DDC tuning: from now on — by the current correction, observations are valid again */
{
	ref_ftw = ref_ppm10;
	ref_hold = 0;
	ref_lim_logged = 0;
}
void rf_ref_obs(u32 f_hz, s32 off_hz, int dab)   /* observation: station f_hz received with shift off_hz at the correction ref_ftw */
{
	s32 est, nw, d, lim = dab ? 30 : 150;
#ifndef RF_HOST_MUT_NOHOLD               /* PC only: the mutant "no hold" — the same shift is counted again */
	if (ref_hold)
		return;
#endif
	if (!RF_GRID || f_hz < 10000u || off_hz > 200000 || off_hz < -200000)
		return;
	est = -off_hz * 1000 / (s32)(f_hz / 10000u);   /* ×0.1 ppm, an addition to the correction the DDC is tuned with (without 64 bits) */
	if (est < lim && est > -lim) {
		ref_cand_ok = 0;                 /* the correction is right — the previous candidate is not needed */
		return;
	}
	nw = ref_ftw + (dab || !ref_ftw ? est : est / 2);   /* FM: the first — in full, then — by halves (estimate noise) */
	if (nw > REF_MAX || nw < -REF_MAX) {
		if (!ref_lim_logged)             /* into the log — once per tuning (the observation repeats every 2 s) */
			rlog("ref clock: %d kHz offset %d Hz -> %d (x10 ppm) outside the limit - ignored", (s32)(f_hz / 1000u), off_hz, nw, 0);
		ref_lim_logged = 1;
		ref_cand_ok = 0;
		return;
	}
	d = nw - ref_cand;
	if (!ref_cand_ok || d > REF_AGREE || d < -REF_AGREE) {
		ref_cand = nw;                   /* the first observation — a candidate, waits for confirmation */
		ref_cand_ok = 1;
		return;
	}
	nw = (nw + ref_cand) / 2;
	rlog(dab ? "ref clock (DAB): %d kHz offset %d Hz -> correction x10 %d -> %d ppm" :
	     "ref clock (FM RDS): %d kHz offset %d Hz -> correction x10 %d -> %d ppm", (s32)(f_hz / 1000u), off_hz, ref_ppm10, nw);
	ref_ppm10 = nw;
	ref_cand_ok = 0;
	ref_hold = 1;
	S.ref_ppm10 = (s16)nw;
}

static u32 ck_hist[5], ck_hi, ck_budget;

static void ck_budget_set(u32 n) { ck_budget = n; }

/* CLK0 order (Hz) for a nominal fs: achieved (ms5351_plan) ≤ ceiling; 0 — not possible */
static u32 clk0_req(u32 fs)
{
	struct ms5351_plan pl;
	u32 ceil_fs = fs_max < (u32)tab[3] * 10000000u ? fs_max : (u32)tab[3] * 10000000u, req;

	for (req = fs / 10u; req + 100u >= fs / 10u; req--) {
		if (ms5351_plan(req, &pl))
			return 0;
		if ((u64)pl.actual_mhz * 10u <= (u64)ceil_fs * 1000u) {
			u64 a = (u64)pl.actual_mhz * 10u / 1000u, d = a > fs ? a - fs : fs - a;
			return d * 20000u > fs ? 0 : req;    /* further than 50 ppm from the nominal — no */
		}
	}
	return 0;
}

/* V2: CLK0 change pace — no more often than once per CK_PACE_MS (normal work: start, measurement at 3 fs, scan by groups). The "5 changes per
 * 2 s" protection remains a safety net and at this pace never fires (5 changes take ≥ 2.4 s). → 1 — wait. */
#define CK_PACE_MS 600u
static u32 ck_last_ms, ck_any;
static int clk0_paced(u32 now)
{
#ifdef RF_HOST_MUT_NOPACE
	(void)now;
	return 0;                            /* PC only: the mutant "before fix V2" — no pace */
#else
	return ck_any && now - ck_last_ms < CK_PACE_MS;
#endif
}

static int clk0_begin(u32 fs)
{
	u8 a0, st0[2];
	int rc;
	u32 req;

	if (fs < RF_FS_MIN || fs > fs_max || fs > RF_FS_CEIL || fs > (u32)tab[3] * 10000000u)
		return -1;                       /* 80 MHz…min(0x0033, 95 MHz) */
	{
		u32 now = time_ms(), old = ck_hist[ck_hi % 5];
		if (ck_hi >= 5 && now - old < 2000u)
			return -5;                   /* 5 clock changes within 2 s — a change storm: stop */
		if (!ck_budget)
			return -6;                   /* the change budget of this job is used up: stop */
		ck_budget--;
		ck_hist[ck_hi++ % 5] = now;
		ck_last_ms = now;
		ck_any = 1;
	}
	if (!(req = clk0_req(fs)))
		return -1;                       /* order such that the ACHIEVED ≤ ceiling (ms5351_plan — a pure core function) */
	stream_off();
	if (rf_r(R_OUT, &a0, 1) || (a0 & 1) || rf_r(R_CLKST, st0, 2))
		return -2;                       /* safety rule 10: ADC clock — only without streaming */
	prev_fs = S.fs_nom;
	S.fs = 0;                            /* until confirmed the ADC clock is not known — no stream (stream_on checks) */
	S.fs_nom = 0;
	rc = ms5351_set_clk0(req);
	S.clk0_changes++;
	if (!rc)
		S.fs_nom = fs;
	/* review R4 N-2: each core result (ms5351.h): −1 out of range (no write), −3 the new one failed — 95 MHz written, −2 failed
	 * and 95 MHz too — the chip state is UNKNOWN (per W-3 possibly 65…158 MHz). Anything ≠ 0 — stop with a reason. */
	if (rc == -1)
		return -1;
	if (rc == -2 || ms5351_clk0_failed())
		return -3;
	if (rc == -3)
		return -4;
	ck_t0 = ck_tl = time_us();
	ck_seen = st0[1] & 0x0Fu;
	ck_up = (st0[0] & 3) == 3;
	ck_launch = 0;
	return 0;
}

/* the ADC clock is known to the core (all bytes ACKed), not "failed", and within min(0x0033, 950) (RF-11, review R4 N-2) */
static int clk0_known_ok(void)
{
	u32 hz = ms5351_clk0();
	return hz && !ms5351_clk0_failed() && hz * 10u <= fs_max && hz <= (u32)tab[3] * 1000000u && hz * 10u >= RF_FS_MIN;
}

/* → 1 settled, 0 wait, −1 no (rollback done), −2 clock unknown / out of limit */
static int clk0_poll(void)
{
	u8 st[2];
	u32 now = time_us();

	if (!rf_r(R_CLKST, st, 2)) {
		u32 cnt = st[1] & 0x0Fu, cur = (st[0] & 3) == 3;
		if (cnt != ck_seen) {
			ck_launch += (cnt - ck_seen) & 0x0Fu;
			ck_seen = cnt;
			ck_tl = now;
		}
		if (cur != ck_up) {
			ck_up = cur;
			ck_tl = now;
		}
		if (ck_up && ck_launch && now - ck_tl >= 10000u) {
			if (!clk0_known_ok())
				return -2;
			S.fs = fs_achieved();        /* the achieved — used everywhere from now on; the nominal — S.fs_nom */
			return 1;
		}
	} else
		ck_tl = now;
	if (now - ck_t0 < 100000u)
		return 0;
	{   /* rollback, as clk_back of the base, but not above min(0x0033, 950) (review R4 N-2): the previous fs, otherwise the ceiling */
		u32 back = prev_fs && prev_fs <= fs_max ? prev_fs : fs_max - fs_max % RF_FS_STEP;
		if (back > (u32)MS5351_CLK0_SAFE * 10u)
			back = (u32)MS5351_CLK0_SAFE * 10u;
		u32 rq = clk0_req(back);
		if (!rq || ms5351_set_clk0(rq) || !clk0_known_ok())
			return -2;                   /* the rollback failed too — state unknown */
		S.fs = 0;
		S.fs_nom = 0;                        /* rollback written, but the start was not checked — reception stopped (fail) */
	}
	return -1;
}

/* ---------------------------------------------------------------- CLK1 = 192 kHz: once, without a stream (safety rule 10) */
static int clk1_set(void)
{
	int a0 = rf_r8(R_OUT), dc = rf_r8(R_DDC_CMD), as = rf_r8(R_AUD_ST), ac = rf_r8(R_AUD_CTL);

	if (S.clk1_sets)
		return -1;                       /* a second time — never */
	if (!clk0_known_ok())
		return -2;                       /* ADC clock unknown — do not touch CLK1 (review R4 N-2) */
	if (a0 < 0 || dc < 0 || as < 0 || ac < 0 || (a0 & 1) || (dc & 1) || (as & 1) || (ac & 1) || ring_on || !rf_aud_is_off())
		return -2;
	if (ms5351_set_clk1(RF_CLK1_HZ))
		return -3;
	S.clk1_sets++;
	return 0;
}

static int clk1_check(void)              /* 0x0901 bit 4 — clk_dac present; 0x090A ≈ fs/192 000 (±3 %) */
{
	int as = rf_r8(R_AUD_ST), m = rf_r16(R_AUD_MEAS);
	u32 exp = S.fs / RF_CLK1_HZ;

	S.meas090a = m < 0 ? 0 : (u32)m;
	if (as < 0 || !(as & 0x10) || m < 0)
		return 0;
	return (u32)m * 100u >= exp * 97u && (u32)m * 100u <= exp * 103u;
}

/* ---------------------------------------------------------------- channels */
struct cw { u16 a; u8 relay; };
static const struct cw CH[] = { { R_CHMODE, 1 }, { R_WORD, 0 }, { R_CH2_VDIV, 1 }, { R_CH2_BW, 1 }, { R_CH2_AC, 1 } };
static u8 ch_val(int i)
{
	switch (CH[i].a) {
	case R_CHMODE: return 0;             /* two channels: routing and the 150 MHz LPF */
	case R_WORD: return 1;               /* w8: two-channel word (CH2 — odd places; design 0xF603 selects them itself) */
	case R_CH2_VDIV: return S.vdiv;
	case R_CH2_BW: return 1;             /* 150 MHz (in two-channel mode "full" = 150) */
	default: return 1;                   /* AC: the antenna DC component is not needed */
	}
}

/* one relay write: 1 — done/not needed, 0 — wait for the window, −1 — error */
static int relay_write(u16 a, u8 v, int relay, u32 now)
{
	int cur = rf_r8(a);

	if (cur < 0)
		return -1;
	if (cur == v)
		return 1;
	if (relay && relay_ever && now - t_relay < RF_RELAY_GAP_MS)
		return 0;
	if (rf_w8(a, v) || rf_r8(a) != v)
		return -1;
	if (relay) {
		t_relay = now;
		relay_ever = 1;
	}
	return 1;
}

/* ---------------------------------------------------------------- frames */
/* DDC START with limited retries (review R4 P-3): refusal → retry after 20, 40 ms; the third refusal in a row — stop with a reason
 * word from 0x0500 (MODE_ERR with w8 = 0 / mode ≠ 0, RUN = 0, bus). → 0 started, 1 wait for a retry, −1 stop done. */
static u32 ddc_tries, ddc_next_ms;
static void fail(const char *why);
static int ddc_start_bounded(u32 f_hz, u32 now)
{
	if (ddc_tries && now - ddc_next_ms > 0x80000000u)
		return 1;                        /* the pause before a retry is still running */
	if (!ddc_set(f_hz, 1)) {
		ddc_tries = 0;
		return 0;
	}
	S.ddc_refusals++;
	rf_bus_resume();
	if (++ddc_tries >= 3) {
		int st = ddc_last_st;
		ddc_tries = 0;
		fail(st < 0 ? "Receiver start failed: FPGA not responding - stopped" :
		     (st & 2) && !(st & 0x10) ? "Receiver start failed: input not set - stopped" :
		     (st & 2) ? "Receiver start failed: mode error - stopped" :
		     "Receiver start failed: not running - stopped");
		return -1;
	}
	ddc_next_ms = now + (20u << (ddc_tries - 1));   /* 20, 40 ms */
	return 1;
}

static void restart_ddc(void)            /* after a snapshot: START, epoch */
{
	ddc_start_bounded(S.f_hz ? S.f_hz : RF_CH_HZ(scan_c < RF_NCH ? scan_c : 0), time_ms());
	rf_bus_resume();
}

static void on_raw(const struct rf_frame *f)
{
	static s16 one[2048];
	s16 nz;
	u8 pk;

	rfs_raw(f->data, RF_FRAME - 16, one, &nz, &pk);
	S.adc_peak_pct = pk;
	raw.peak_pct = pk > raw.peak_pct || !raw.navg_now ? pk : raw.peak_pct;
	/* DIAG (V1 item 4): the POWER average of N snapshots (N — diag_avg, 16 by default): weak stations are visible above the noise; shown —
	 * when N have been collected; the ADC peak — the largest over N */
	if (rfs_avg_add(diag_avg, raw.db10, &raw.noise_db10)) {
		raw.fs_ch = S.fs / 2;
		raw.navg = diag_avg;
		raw.seq++;
		raw.navg_now = 0;
	} else
		raw.navg_now++;
	S.snaps++;
	if (job == J_MEAS)
		fp2_meas_add(rfs_raw_power(), S.fs / 2);   /* level table (dsp: float inside) */
	rf_lanecal_hook(f->data, RF_FRAME - 16, S.fs / 2);
	snap_pending = 0;                    /* J_RANGE: saturation is taken into account by step_setup (rfs_raw_clips, peak) */
}

static void on_iq(const struct rf_frame *f)
{
	if (f->epoch != cur_epoch) {
		S.epoch_skip++;
		return;
	}
	if (have_last && f->no != (u16)(last_no + 1))
		S.lost_blocks += (u16)(f->no - last_no - 1);
	have_last = 1;
	last_no = f->no;
	S.frames++;
	if (f->flags & 0x40)
		S.gap_flags++;
	if (f->flags & 0x80)
		S.sat_frames++;
	if (job == J_SCAN) {
		if (scan_skip) {
			scan_skip--;                 /* the first block after START — the CIC transient */
			return;
		}
		rfs_scan_add((const s16 *)f->data, RF_NSMP);
		scan_nacc++;
	} else if (job == J_PLAY) {
		s16 pcm[512];
		u32 n;
		/* a gap by timestamp (DIAG snapshot: STOP/START; lost blocks) — fill with zeros of the same length so that the audio
		 * does not lag behind the DAC (otherwise the queue runs empty on every gap); more than 8 192 samples (≈ 7 ms) — do not fill */
		if (ts_next && f->ts > ts_next) {
			u64 gap = (f->ts - ts_next) / RF_R2_FM;
			S.gap_fill += (u32)(gap < 8192 ? gap : 0);
			while (gap && gap < 8192) {
				u32 k = gap > 512 ? 512 : (u32)gap;
				fmg_feed(zeros, k);
				gap -= k;
			}
		}
		ts_next = f->ts + (u64)RF_NSMP * RF_R2_FM;
		fmg_feed((const s16 *)f->data, RF_NSMP);
		while ((n = fmg_audio(pcm, 512)) > 0)
			rf_aud_push(pcm, n);
	}
}

static void process(const struct rf_frame *f)
{
	if (f->kind == 5)
		on_raw(f);
	else if (dab_mode) {                 /* R6: a kind-4 frame of the current epoch → the DAB chain (it fills holes by numbers itself) */
		if (f->epoch != cur_epoch) {
			S.epoch_skip++;
			return;
		}
		if (have_last && f->no != (u16)(last_no + 1))
			S.lost_blocks += (u16)(f->no - last_no - 1);
		have_last = 1;
		last_no = f->no;
		S.frames++;
		if (f->flags & 0x80)
			S.sat_frames++;
		if (job == J_DPLAY)
			dabm_frame((const u8 *)f->data - 16, RF_FRAME);
	} else
		on_iq(f);
}

static void drain(void)
{
	u32 a, l, no, n = 0, t0 = time_us();

	if (!ring_on)
		return;
	csi_ring_poll();
	while (n < 48 && time_us() - t0 < 1500u && csi_ring_get(&a, &l, &no)) {
		struct rf_frame f;
		n++;
		if (rf_frame_parse((const u8 *)(unsigned long)a, l, &f) != RFE_OK) {
			S.bad_frames++;
			if (held) {                  /* release order — the order of taking: the held one first */
				process(&hf);
				csi_ring_release();
				held = 0;
			}
			csi_ring_release();
			continue;
		}
		if (held) {
			if (f.kind == hf.kind && f.no == hf.no && f.epoch == hf.epoch) {
				S.dup_frames++;          /* a repeat after a cut-off (or an rad_frm tail): the last one is taken */
			} else
				process(&hf);
			csi_ring_release();
		}
		hf = f;
		held = 1;
	}
	if (nslots && n * 100u / nslots > S.ring_max_pct)
		S.ring_max_pct = n * 100u / nslots;
	{
		struct csi_ring_stat rs;
		csi_ring_stat(&rs);
		S.ring_lost = rs.lost;
	}
	/* a frame is held while there is no next one; if the stream is stopped (DDC stopped for a snapshot) — hand it over at once */
	if (held && (!ddc_run || snap_pending) && hf.kind == 5) {
		process(&hf);
		csi_ring_release();
		held = 0;
	}
}

/* ---------------------------------------------------------------- transitions */
static void go(int j, int p, u32 now)
{
	job = j;
	ph = p;
	t_ph = now;
}

static void fail(const char *why)
{
	radio_stop_all();
	set_state(RS_ERROR, why);
	job = J_NONE;
}

static void scan_begin(u32 now)
{
	for (u32 c = 0; c < RF_NCH; c++) {
		S.band_db10[c] = -1000;
		S.band_found[c] = 0;
		snr_ch[c] = -1000;
	}
	S.nst = 0;
	S.scan_found = 0;
	S.f_hz = 0;
	scan_n = 0;
	for (u32 c = 0; c < RF_NCH; c++)         /* first the channels of the current fs, then the groups by first appearance */
		if (fs_of[c] && fs_of[c] == S.fs_nom)
			order[scan_n++] = (u8)c;
	for (u32 c = 0; c < RF_NCH; c++) {
		u32 g = fs_of[c], dup = 0;
		if (!g || g == S.fs_nom)
			continue;
		for (u32 k = 0; k < scan_n && !dup; k++)
			dup = fs_of[order[k]] == g;
		if (dup)
			continue;
		for (u32 d = c; d < RF_NCH; d++)
			if (fs_of[d] == g)
				order[scan_n++] = (u8)d;
	}
	scan_k = 0;
	scan_c = RF_NCH;
	S.scan_n = scan_n;
	{   /* clock change budget for the scan: number of fs groups + 2 */
		u32 ng = 0;
		for (u32 k = 0; k < scan_n; k++)
			ng += !k || fs_of[order[k]] != fs_of[order[k - 1]];
		ck_budget_set(ng + 2);
	}
	set_state(RS_SCAN, 0);
	go(J_SCAN, 0, now);
}

/* 1000 · 10^(d/100) for d ≤ 0 (dB×10): power fraction without floating point (radio/ is built soft); below −30 dB — 0 */
static s32 lin_db10(s32 d)
{
	static const u16 t[31] = { 1000, 794, 631, 501, 398, 316, 251, 200, 158, 126, 100, 79, 63, 50, 40, 32, 25, 20, 16, 13, 10, 8, 6,
		5, 4, 3, 3, 2, 2, 1, 1 };
	u32 i;
	if (d >= 0)
		return 1000;
	i = (u32)(-d + 5) / 10u;
	return i > 30u ? 0 : t[i];
}
static void scan_finish(u32 now)
{
	u32 best = RF_NCH;
	s16 bs = -1000;

	S.nst = 0;
	for (u32 m = 0; m < RF_NCH && S.nst < RF_MAX_ST; m++) {
		s16 v = snr_ch[m], l = m ? snr_ch[m - 1] : -1000, r = m + 1 < RF_NCH ? snr_ch[m + 1] : -1000;
		u32 c = m;
		if (v < 120 || v < l || v <= r)
			continue;                    /* a station — a local maximum of the ratio ≥ 12 dB */
		/* V6: the ratio in the neighbouring channels of a strong station is almost the same (part of it falls into the ±80 kHz band), and the maximum
		 * jumped to the neighbouring channel: 101.3 → "101.20" with a +80 kHz shift (likewise 91.4/91.5, 96.2/96.3, 104.7/104.8 between scans).
		 * The station frequency — the centre of gravity of the LEVEL of the three channels m − 1, m, m + 1; a shift of more than half a channel — the neighbouring channel */
		if (RF_GRID) {
			s32 p0 = S.band_db10[m], pm = m ? S.band_db10[m - 1] : -1000, pp = m + 1 < RF_NCH ? S.band_db10[m + 1] : -1000;
			s32 mx = p0 > pm ? (p0 > pp ? p0 : pp) : (pm > pp ? pm : pp);
			s32 a = lin_db10(pm - mx), b = lin_db10(p0 - mx), d = lin_db10(pp - mx);   /* fractions of the largest, ×1000 */
			if (2 * (d - a) > a + b + d && m + 1 < RF_NCH)
				c = m + 1;
			else if (2 * (a - d) > a + b + d && m)
				c = m - 1;
		}
		if (S.band_found[c])
			continue;                    /* this channel is already in the list (shifted from the neighbouring maximum) */
		struct rf_station *s = &S.st[S.nst++];
		for (u32 i = 0; i < sizeof *s; i++)
			((u8 *)s)[i] = 0;
		s->f_khz = RF_CH_HZ(c) / 1000u;
		s->level_db10 = S.band_db10[c];
		s->snr_db10 = v;
		S.band_found[c] = 1;
		/* analysis V4: the fs at which the channel was scanned — a device spur (clock multiples) shows by the relation of the frequency to fs */
		rlog("scan: station %d kHz, fs %d kHz, level x10 %d, snr x10 %d", (s32)s->f_khz, (s32)(fs_of[c] / 1000u), s->level_db10, v);
		if (v > bs) {
			bs = v;
			best = c;
		}
	}
	S.scan_found = S.nst;
	if (best < RF_NCH)
		rf_tune(RF_CH_HZ(best));         /* tune to the strongest one: audio is OFF (RF-9) */
	else {
		set_state(RS_IDLE, "no stations found");
		job = J_NONE;
	}
	(void)now;
}

/* ---------------------------------------------------------------- job steps */
static void cal_begin(int nj, int nph, u32 now);
static int snap_req(u32 now);
static void step_setup(u32 now)
{
	int r;

	switch (job) {
	case J_CLK0:
		if (ph == 0) {
			if (rf_aud_st()->state != AS_OFF) {   /* clock change — only with 0x0900 = 0; RF-15: the intent "ON" is kept */
				rf_aud_suspend();
				if (now - t_ph < 300)
					return;
				rf_aud_suspend_now();
			}
			if (clk0_paced(now))
				return;                  /* change pace (V2): wait without changing anything */
			if ((r = clk0_begin(tgt_fs)) != 0) {
				fail(r == -1 ? "ADC clock out of range" :
				     r == -3 ? "ADC clock not responding - stopped" :
				     r == -4 ? "ADC clock not set - stopped" :
				     r == -5 ? "ADC clock changing too often - stopped" :
				     r == -6 ? "ADC clock changing too often - stopped (2)" : "ADC clock change blocked (output on)");
				return;
			}
			ph = 1;
		}
		r = ph == 1 ? clk0_poll() : 1;
		if (r == -2) {
			fail("ADC clock out of range - stopped");
			return;
		}
		if (r < 0) {
			fail("ADC clock did not settle - previous clock restored");
			return;
		}
		if (ph == 1 && r > 0) {
			ph = 2;                      /* clock started: lane receive settings for this fs (V5b) */
			return;
		}
		if (ph >= 2 && !rx_step(now))
			return;
		if (ph >= 2) {
			if (!S.clk1_ok)
				go(J_CLK1, 0, now);
			else if (!S.chan_ok)
				go(J_CHAN, 0, now);
			else if (next_after_setup == J_MEAS)
				go(J_MEAS, 1, now);      /* level measurement: calibration — after it */
			else if (next_after_setup == J_DTUNE)
				cal_begin(J_DTUNE, 0, now);   /* DAB: lane calibration after an fs change — as FM */
			else
				cal_begin(next_after_setup == J_TUNE ? J_TUNE : J_SCAN, 2, now);   /* after every fs change */
		}
		return;
	case J_CLK1:
		if (ph == 0) {
			if (clk1_set()) {
				fail("Audio clock not set - stopped");
				return;
			}
			go(J_CLK1, 1, now);
		} else if (now - t_ph >= 20) {
			if (!clk1_check()) {
				fail("Audio clock check failed - audio off");
				return;
			}
			S.clk1_ok = 1;
			go(J_CHAN, 0, now);
		}
		return;
	case J_CHAN:
		if (ph < (int)(sizeof CH / sizeof CH[0])) {
			r = relay_write(CH[ph].a, ch_val(ph), CH[ph].relay, now);
			if (r < 0) {
				fail("Input channel setup failed - stopped");
				return;
			}
			if (r > 0)
				ph++;
			return;
		}
		if (relay_ever && now - t_relay < RF_RELAY_SETTLE_MS)
			return;                      /* 60 ms settling */
		S.chan_ok = 1;
		go(J_RANGE, 0, now);
		return;
	case J_RANGE:
		/* CH2 auto-range (V1 item 4): the most sensitive V/div without ADC saturation. Start — 5 mV/div (index 11); on each
		 * range a series of raw CH2 snapshots ≥ 24 ms (ser_*, analysis V4) with the DDC stopped; saturation = in any snapshot ≥ RANGE_CLIPS
		 * 0/255 samples or an AC-part peak ≥ RANGE_ACPK → one step coarser (relays: ≤ 5/s, 60 ms settling — relay_write, safety rule 11); otherwise — the range is chosen. */
		if (ph == 0) {
			if (!ring_on && stream_on()) {
				fail("Data stream start failed");
				return;
			}
			range_n = range_clip = 0;
			range_lost_n = 0;
			range_hum = 0;
			ser_begin(now);
			z_state = 0;
			S.range_busy = 1;
			go(J_RANGE, 1, now);
		}
		if (snap_pending) {
			if (now - t_snapreq > 100) {
				snap_pending = 0;        /* the snapshot did not arrive: we will not count it as unsaturated — retry */
				S.bad_frames++;
				S.range_lost++;
				if (++range_lost_n > 8) {
					fail("Input range check failed");
					return;
				}
				/* P-4 (review "R4-k + R6"): a lost snapshot is not evaluated — neither saturation nor the mean code of the previous snapshot */
#ifndef RF_HOST_MUT_P4                    /* PC only: the mutant "before fix P-4" — the previous snapshot is evaluated */
				ser.req = 0;             /* series (centring ph 12, check ph 2): the same step, the snapshot again — the previous one is not taken */
#endif
			}
			return;
		}
		if (ph == 1 && z_state == 0) {   /* V2: first CH2 centring on this range */
			z_begin();
			ph = 10;
		}
		if (ph >= 10) {
			r = z_step(now);
			if (r == 0)
				return;
			t_ph = now;                  /* R4n-3: the deadline of the saturation snapshots — from the end of centring, not from the start of the range */
#ifdef RF_HOST_MUT_ZERO                  /* PC only: the mutant "as in V3" — any centring failure rejects the range */
			if (r < 0) {
#else
			if (r == -1) {               /* the PWM write or the snapshot failed — this range is unusable: coarser */
#endif
				range_clip = 1;
				range_n = RANGE_SERIES;
				range_why = 1;
			}
			ser_begin(now);
			/* r == −2 (V3 → V4): does not centre exactly, but the residual offset by itself is not saturation — the range is checked
			 * by snapshots as usual (0/255 and AC-part peak); before, such a range was rejected at once */
			ph = 1;
		}
		if (ph == 2) {                   /* a series snapshot arrived (on_raw) */
			if (ser.req) {
				ser.req = 0;
				ser_add();
			}
			if (ser_done(now)) {         /* series ≥ 24 ms taken: overload — by the AC part and real 0/255 over the whole series */
				u32 mv = r_mv[S.vdiv < 12 ? S.vdiv : 11];
				int hum = ser_hum();
#if defined(RF_HOST_MUT_V5B) || defined(RF_HOST_MUT_F602)   /* PC only: mutants "as in V5b" / "as in V4" — any 0/255 and the full peak are an overload */
				if (ser.clips >= RANGE_CLIPS || ser.acpk >= RANGE_ACPK) {
					range_clip = 1;
					range_why = hum ? 3 : 2;
				}
#else
				/* V5b: saturation — 0/255 on ALL lanes (cmin) or a peak on all lanes (pmin); interference does not fit — the series mean code
				 * leaves 128 ± 80 (or flat snapshots). Rare 0/255 on single lanes — a receive failure: not an overload, into the log */
				if (ser.cmin >= 1u || ser.pmin >= RANGE_ACPK || ser.flat) {
					range_clip = 1;
					range_why = hum ? 3 : 2;
				} else if (ser.mn + SER_LF_MAX16 < 128u * 16u || ser.mx > 128u * 16u + SER_LF_MAX16) {
					range_clip = 1;
					range_why = 4;           /* the interference fits, but without a reserve for the signal */
				}
#endif
#ifdef RF_HOST_MUT_F602                  /* PC only: the log line as in build V4 */
				rlog("range %d mV: snap clips %d, ac peak %d, mean x16 %d", (s32)mv, (s32)ser.clips, (s32)ser.acpk, (s32)ser.mn);
				hum = 0;
				if (range_why == 3)
					range_why = 2;
#else
				rlog("range %d mV: %d snaps, mean x16 %d..%d", (s32)mv, (s32)ser.n, (s32)ser.mn, (s32)ser.mx);
				rlog("range %d mV: clips max %d, ac peak max %d, flat snaps %d", (s32)mv, (s32)ser.clips, (s32)ser.acpk, (s32)ser.flat);
#ifndef RF_HOST_MUT_V5B
				rlog("range %d mV: all-lane clips max %d, all-lane peak max %d, glitch snaps %d", (s32)mv, (s32)ser.cmin, (s32)ser.pmin, (s32)ser.glitch);
				if (ser.glitch) {            /* receive failures: how many 0/255 on each CH2 lane per series (place n mod 4 = lanes 6, 5, 4, 7) */
					S.rx_glitch += ser.glitch;
					rlog("lane clips (rx glitches) by place: %d %d %d %d", (s32)ser.lc[0], (s32)ser.lc[1], (s32)ser.lc[2], (s32)ser.lc[3]);
				}
#endif
#endif
				if (hum) {               /* interference at the input: swing of the mean in codes and in mV at the input (28 codes per division) */
					u32 sw = (ser.mx - ser.mn) / 16u;
					range_hum = 1;
					rlog("range %d mV: input interference, mean swing %d codes = %d mV p-p, flat snaps %d", (s32)mv, (s32)sw,
					     (s32)(sw * mv / 28u), (s32)ser.flat);
				}
				S.ch2_swing_x16 = (u16)(ser.mx - ser.mn);
				S.ch2_hum = (u8)(range_hum ? (ser.flat ? 2 : 1) : 0);
				range_n++;
				ser_begin(now);
			}
			ph = 1;
		}
		if (range_n < RANGE_SERIES && !range_clip) {
			if (!snap_req(now)) {
				ser.req = 1;
				ph = 2;
			} else if (now - t_ph > 1000) {
				fail("Input range check failed");
				return;
			}
			return;
		}
		/* interference (range_why 3) coarsens the range no further than RANGE_LF_FLOOR: there is no reception coarser than 500 mV/div anyway, and the relays do not click
		 * up to 20 V/div; a real signal overload (range_why 2) and a centring failure (1) — as before, up to the coarsest */
		if (range_clip && (range_why == 3 || range_why == 4) && S.vdiv <= RANGE_LF_FLOOR)
			rlog("range %d mV: interference too large - range kept, not going coarser", r_mv[S.vdiv < 12 ? S.vdiv : 11], 0, 0, 0);
		else if (range_clip && S.vdiv > 0 && range_steps < 11) {
			rlog(range_why == 1 ? "range %d mV: zero failed -> coarser" : range_why == 3 ? "range %d mV: interference clipping -> coarser" :
			     range_why == 4 ? "range %d mV: interference leaves no headroom (mean outside 48..208) -> coarser" :
			     "range %d mV: clipping -> coarser", r_mv[S.vdiv < 12 ? S.vdiv : 11], 0, 0, 0);
			range_why = 0;
			stream_off();
			S.vdiv--;
			range_steps++;
			S.chan_ok = 0;
			go(J_CHAN, 2, now);          /* only V/div (CH[2]) and further — the rest are already set */
			return;
		}
		rlog("range chosen %d mV, clipped %d, zero ok %d, mean ofs x16 %d", r_mv[S.vdiv < 12 ? S.vdiv : 11], range_clip,
		     S.ch2_zero_ok, S.ch2_mean_x16_ofs);
		if (S.ch2_hum)                   /* interference at the input: swing on the chosen range, mV (hum 2 — hit the scale edge: "at least") */
			rlog(S.ch2_hum == 2 ? "range chosen %d mV: INPUT INTERFERENCE (hum) over %d mV p-p - use a 50 ohm load on CH2" :
			     "range chosen %d mV: INPUT INTERFERENCE (hum) %d mV p-p - use a 50 ohm load on CH2", r_mv[S.vdiv < 12 ? S.vdiv : 11],
			     (s32)((u32)S.ch2_swing_x16 / 16u * r_mv[S.vdiv < 12 ? S.vdiv : 11] / 28u), 0, 0);
		S.range_busy = 0;
		S.range_clipped = (u8)range_clip;   /* even the coarsest saturates — show it */
		go(J_MEAS, 0, now);
		return;
	}
}

/* raw CH2 snapshot with the DDC stopped; 0 — requested */
static int snap_req(u32 now)
{
	int r;

	if (!ring_on && stream_on())
		return -1;
	if (ddc_run) {
		rf_w8(R_DDC_CMD, 0x02);
		ddc_run = 0;
	}
	rf_w8(R_SNAP, 1);
	r = rf_r8(R_SNAP);
	rf_bus_resume();
	if (r < 0 || (r & 4))
		return -1;
	snap_pending = 1;
	t_snapreq = now;
	return 0;
}

static void cal_begin(int nj, int nph, u32 now)
{
	cal_next = nj;
	cal_next_ph = nph;
	go(J_CAL, 0, now);
}

static void cal_write(const u8 *b, u32 n)  /* steps into port 0x0104 in chunks ≤ 16, wait for 0x0106 = 0 between them */
{
	for (u32 o = 0; o < n; o += 16) {
		u32 k = n - o < 16 ? n - o : 16;
		rf_w(0x0104, b + o, k);
		for (int t = 0; t < 100 && rf_r8(0x0106) > 0; t++)
			delay_us(10);
	}
}

static void cal_read_pos(u8 pos[4])
{
	for (int p = 0; p < 4; p++) {
		int v = rf_r8((u16)(0x0118u + cal.bus[p]));
		pos[p] = (u8)(v < 0 ? 0 : v);
	}
}

/* Rollback buffer: |steps_total[p]| ≤ SKC_MAX_ROUNDS · SKC_MAX_STEPS per place (each round ≤ 40 in magnitude — skew_cal.h, the
 * "out of range" check before the write), 4 places → ≤ 4·3·40 = 480 bytes; skew_cal_revert_bytes writes one byte per step (cal/ README). Steps
 * of one round — ≤ 4·40 = 160. Review R4 N-3. */
#define CAL_REVERT_MAX (4u * SKC_MAX_ROUNDS * SKC_MAX_STEPS)
static u8 cal_buf[CAL_REVERT_MAX];
static int cal_reverted;

/* Any result except OK (WEAK, FAILED for any reason, ABORT): if steps were already written — return the lines to their initial positions.
 * Only in SKC_DONE (skew_cal.h). Review R4 N-3. */
static void cal_revert_if_needed(void)
{
	int any = 0;
	u32 n;

	if (cal_reverted || skew_cal_poll(&cal) != SKC_DONE || cal.status == SKC_ST_OK)
		return;
	for (int p = 0; p < 4; p++)
		any |= cal.steps_total[p] != 0;
	if (!any)
		return;
	n = skew_cal_revert_bytes(&cal, cal_buf, sizeof cal_buf);
	cal_write(cal_buf, n);
	cal_reverted = 1;                    /* rollback done — do not write a second time */
	rf_bus_resume();
}

static void step_cal(u32 now)
{
	u8 *b = cal_buf, pos[4];
	int a;

	if (ph == 0) {
		u8 bus[4], ord[8], seen = 0;
		if (rf_r(0x0108, ord, 8)) {
			ph = 2;                          /* the layout cannot be read — no calibration */
			S.cal_status = 1 + SKC_ST_FAILED;
			S.cal_why = "read failed";
			goto done;
		}
		/* 0xF603 (analysis V4): snapshot sample n mod 4 = p — the odd place 2p + 1 of the word (0x0109, 0x010B, 0x010D, 0x010F); its lane must
		 * be a CH2 lane (4…7), all four different, and the even places — CH1 lanes (0…3). Otherwise the layout is not the design's (0x0102 ≠ 0,
		 * other lane clocks) — calibration is not started: the 0x0104 steps would go to the wrong lines */
		for (int p = 0; p < 4; p++) {
			bus[p] = ord[2 * p + 1] & 7;
			if (bus[p] < 4 || (ord[2 * p] & 7) > 3 || (seen & (1u << bus[p])))
				seen = 0xFF;
			else
				seen |= (u8)(1u << bus[p]);
		}
		if (seen != 0xF0) {
			ph = 2;
			S.cal_status = 1 + SKC_ST_FAILED;
			S.cal_why = "lane map";
			rlog("lane cal: order %d %d %d %d ... - CH2 lanes not on odd places, calibration skipped", ord[0] & 7, ord[1] & 7, ord[2] & 7, ord[3] & 7);
			goto done;
		}
		cal.bus[0] = bus[0]; cal.bus[1] = bus[1]; cal.bus[2] = bus[2]; cal.bus[3] = bus[3];
		cal_read_pos(pos);
		if (skew_cal_start(&cal, S.fs / 2, bus, pos)) {
			S.cal_status = 1 + SKC_ST_FAILED;
			S.cal_why = "start refused";
			goto done;
		}
		cal_active = 1;
		cal_reverted = 0;
		cal_t0 = now;
		S.cal_runs++;
		S.cal_status = 0;
		S.cal_word = skew_cal_word(&cal);
		rlog("lane cal start: fs %d kHz, CH2 lanes %d %d %d ...", (s32)(S.fs_nom / 1000u), bus[0], bus[1], bus[2]);
		ph = 1;
	}
	a = skew_cal_poll(&cal);
	if (a != SKC_DONE && now - cal_t0 > 4000) {
		skew_cal_abort(&cal);            /* no longer than 4 s */
		a = skew_cal_poll(&cal);
	}
	if (a == SKC_NEED_SNAP) {
		if (!snap_pending)
			snap_req(now);
		else if (now - t_snapreq > 100)
			snap_pending = 0;            /* snapshot lost — request again */
		return;
	}
	if (a == SKC_NEED_WRITE) {
		u32 n = skew_cal_bytes(&cal, b, CAL_REVERT_MAX);
		cal_write(b, n);
		cal_read_pos(pos);
		skew_cal_applied(&cal, pos);
		rf_bus_resume();
		return;
	}
	if (a != SKC_DONE)
		return;
	cal_active = 0;
	S.cal_status = (u8)(1 + cal.status);
	S.cal_why = skew_cal_why(&cal);
	S.cal_img_before_db10 = cal.img_before_db10;
	S.cal_img_after_db10 = cal.img_after_db10;
	cal_revert_if_needed();              /* not OK (any reason) — lines back */
	{                                    /* V5b: result — into the log (on the device the calibration ran, but it was not visible in the log) */
		char t[112];
		ksnprintf(t, sizeof t, "lane cal: %s (%s), image x10 %d -> %d dBc, lane clocks now %d %d %d %d", skew_cal_word(&cal),
		          S.cal_why ? S.cal_why : "", cal.img_before_db10, cal.img_after_db10, rf_r8((u16)(0x0118u + cal.bus[0])),
		          rf_r8((u16)(0x0118u + cal.bus[1])), rf_r8((u16)(0x0118u + cal.bus[2])), rf_r8((u16)(0x0118u + cal.bus[3])));
		link_log(t);
		rf_bus_resume();
	}
done:
	S.cal_word = cal_active ? "RUNNING" : S.cal_status ? skew_cal_word(&cal) : "--";
	if (S.cal_status == 1 + SKC_ST_FAILED && !cal.status)
		S.cal_word = "FAILED";
	S.cal_fs = S.fs;
	fp2_mode(S.cal_status == 1 + SKC_ST_OK ? FP2_CAL : FP2_UNCAL);   /* image suppression by the result */
	go(cal_next, cal_next_ph, now);
}

static void step_meas(u32 now)
{
	if (ph == 0) {                       /* measurement fs: 950 (≤ fs_max), 875, 800 */
		meas_fs[0] = fs_max - fs_max % RF_FS_STEP;
		meas_fs[1] = 850000000u <= fs_max ? 850000000u : meas_fs[0];   /* V5b: was 875 — there are no receive settings between 850 and 950 */
		meas_fs[2] = RF_FS_MIN;
		fp2_meas_begin();
		meas_i = 0;
		ck_budget_set(4);                /* 3 measurement fs + 1 reserve */
		ph = 1;
	}
	if (ph == 1) {
		if (meas_i >= 3) {
			S.plan_meas = fp2_meas_end() > 0;   /* 0 — the measurement is empty: the table is empty (only ADC noise and lane tones) */
			go(J_PLAN, 0, now);
			return;
		}
#ifdef RF_HOST_MUT_CLKEQ
		if (S.fs != meas_fs[meas_i]) {   /* PC only: the mutant "as in V1" — comparison with the achieved one */
#else
		if (S.fs_nom != meas_fs[meas_i]) {   /* V1: comparison — with the nominal grid value, not with the achieved fs */
#endif
			tgt_fs = meas_fs[meas_i];
			next_after_setup = J_MEAS;
			go(J_CLK0, 0, now);
			return;
		}
		meas_k = 0;
		ph = 2;
	}
	if (ph == 2) {
		if (snap_pending) {
			if (now - t_snapreq > 100)
				snap_pending = 0;
			return;
		}
		if (meas_k >= 4) {               /* 4 snapshots per fs (no average needed: the minimum over fs is taken) */
			meas_i++;
			ph = 1;
			return;
		}
		if (!snap_req(now))
			meas_k++;
	}
}

static void step_plan(u32 now)
{
	if (ph < (int)RF_NCH) {              /* one channel per step: 301 fplan2 estimates */
		rf_plan_cov_ch((u32)ph, fs_max);
		ph++;
		return;
	}
	if (!rf_plan_groups(fs_max, fs_of)) {
		fail("No usable ADC rate - stopped");
		return;
	}
	cal_begin(J_SCAN, 1, now);           /* calibration after the level measurement, then the scan */
}

static void step_scan(u32 now)
{
	if (ph == 1) {                       /* after RANGE: start */
		scan_begin(now);
		ph = 0;
	}
	if (ph == 0) {                       /* the next channel */
		if (scan_k >= scan_n) {
			scan_finish(now);
			return;
		}
		scan_c = order[scan_k++];
		S.scan_ch = scan_c;
		S.scan_k = scan_k;
		tgt_fs = fs_of[scan_c];
		if (tgt_fs != S.fs_nom) {
			next_after_setup = J_SCAN;
			go(J_CLK0, 0, now);
			return;
		}
		ph = 2;
	}
	if (ph == 2) {                       /* the clock is right: stream and tuning */
		if (!ring_on && stream_on()) {
			fail("Data stream start failed");
			return;
		}
		tgt_fs = S.fs;
		ref_latch();
		if (ddc_start_bounded(RF_CH_HZ(scan_c), now))
			return;                      /* retry at the next step (≤ 3) or stop done */
		rf_bus_resume();
		rfs_scan_reset();
		scan_nacc = 0;
		scan_skip = 1;
		job = J_SCAN;
		ph = 3;
		t_ph = now;
		return;
	}
	if (ph == 3) {
		if (scan_nacc >= 3) {
			rfs_scan_result(S.fs / (16u * RF_R2_FM), &S.band_db10[scan_c], &snr_ch[scan_c]);
			ph = 0;
		} else if (now - t_ph > 60) {
			S.band_db10[scan_c] = -1000;  /* no frames — channel skipped */
			ph = 0;
		}
	}
}

static u32 grid_n, grid_hops, ref_n, grid_from;
static s32 ref_acc;
static int grid_keep;
static void st_update(void)
{
	int k = rf_station_idx(S.f_hz);
	struct fmg_status fs;
	struct rf_station *s;

	if (k < 0 && S.nst < RF_MAX_ST) {    /* tuned manually — into the list (RAM) */
		k = (int)S.nst++;
		s = &S.st[k];
		for (u32 i = 0; i < sizeof *s; i++)
			((u8 *)s)[i] = 0;
		s->f_khz = S.f_hz / 1000u;
		s->level_db10 = -1000;
	}
	if (k < 0)
		return;
	s = &S.st[k];
	fmg_status(&fs);
	s->stereo = fs.stereo;
	s->rds = fs.rds_sync;
	if (fmg_ps(s->ps, sizeof s->ps) > 0)
		s->ps_ok = 1;
	if (fmg_pi() >= 0)
		s->pi = (u16)fmg_pi();
	if (fmg_pty() >= 0)
		s->pty = (u8)fmg_pty();
	if (s->level_db10 == -1000 || !S.band_found[(S.f_hz - 87500000u) / 100000u])
		s->level_db10 = fs.rf_db10;
	if (!RF_GRID)
		return;
	/* V6: a station was received on the neighbouring grid channel with a +80 kHz shift (the receiver AFC pulled by 80 kHz). A stable carrier
	 * shift ≥ 60 kHz (1 s in a row, carrier present) — the tuning moves to the nearest 100 kHz grid channel (no more than 2 times
	 * per user/scan tuning); the list entry moves to the new frequency */
	if (fs.carrier && fs.cn_db10 >= 100 && time_ms() - t_tuned >= 1500u && (fs.f_off_hz >= 60000 || fs.f_off_hz <= -60000)) {
#ifdef RF_HOST_MUT_NOHOPLIM              /* PC only: the mutant "no hop limit" */
		if (++grid_n >= 5) {
#else
		if (++grid_n >= 5 && grid_hops < 2) {
#endif
			s32 st = (fs.f_off_hz + (fs.f_off_hz > 0 ? 50000 : -50000)) / 100000;
			u32 nf = (u32)((s32)S.f_hz + st * 100000);
			grid_n = 0;
			/* R4-r-2 (review R4r-7): if the user has just stepped AWAY from this station (nf — the previous tuning), do not
			 * return — otherwise one could not step past a strong station */
			if (nf >= 87500000u && nf <= 108000000u && nf != grid_from) {
				rlog("tune: %d kHz carrier offset %d Hz -> grid %d kHz", (s32)(S.f_hz / 1000u), fs.f_off_hz, (s32)(nf / 1000u), 0);
				if (rf_station_idx(nf) < 0)
					s->f_khz = nf / 1000u;       /* the entry of this station — to its frequency */
				else {                           /* the station is already in the list on its own channel — remove the entry on the other channel */
					u32 c0 = (S.f_hz - 87500000u) / 100000u;
					for (u32 i = (u32)k; i + 1 < S.nst; i++)
						S.st[i] = S.st[i + 1];
					S.nst--;
					if (c0 < RF_NCH)
						S.band_found[c0] = 0;
				}
				grid_hops++;
				grid_keep = 1;
				rf_tune(nf);
				grid_keep = 0;
				return;
			}
		}
	} else
		grid_n = 0;
	/* reference correction: a station with RDS (real broadcast), the grid shift has settled — the average over 2 s */
	if (fs.carrier && fs.rds_sync && fs.cn_db10 >= 150 && time_ms() - t_tuned >= 3000u && fs.f_off_hz > -40000 && fs.f_off_hz < 40000) {
		ref_acc += fs.f_off_hz;
		if (++ref_n >= 10) {
			rf_ref_obs(S.f_hz, ref_acc / 10, 0);
			ref_acc = 0;
			ref_n = 0;
		}
	} else {
		ref_acc = 0;
		ref_n = 0;
	}
}

static void step_tune(u32 now)
{
	if (ph == 0) {                       /* RF-15: audio — silence with ramp-down (the same fs) or OFF with the intent kept (fs change) */
		{
			int known;
			tgt_fs = fp2_best(tune_f / 1000u, 100u, RF_CN_RDS, S.fs_nom, fs_max, &S.plan_margin_db10, &S.plan_cni_db10, &known);
			S.plan_known = (u8)known;
			S.plan_mode = (u8)fp2_get_mode();
		}
		if (!tgt_fs) {
			set_state(RS_IDLE, "This frequency cannot be received");
			job = J_NONE;
			return;
		}
		if (tgt_fs != S.fs_nom) {
			rf_aud_suspend();            /* ramp-down, 0x0900 = 0 for the clock change; the user's "ON" is kept */
			ck_budget_set(3);
			next_after_setup = J_TUNE;
			go(J_CLK0, 0, now);
			return;
		}
		rf_aud_hold(1);                  /* the same fs: output ON, 20 ms ramp-down to silence */
		ph = 1;
		t_ph = now;
	}
	if (ph == 1) {
		if (!rf_aud_silent() && now - t_ph < 100)
			return;                      /* wait for the end of the ramp-down (silence in the queue) */
		ph = 2;
	}
	if (ph == 2) {
		{   /* forecast at the fs we stayed at (after calibration the suppression mode may have changed) */
			int known;
			fp2_at(tune_f / 1000u, 100u, RF_CN_RDS, S.fs, &S.plan_margin_db10, &S.plan_cni_db10, &known);   /* by the ACHIEVED fs */
			S.plan_mode = (u8)fp2_get_mode();
		}
		rf_stream_want(0);               /* filter computation ≈ 0.1–0.2 s: the stream stops (the FPGA ring drops blocks with a timestamp) */
#ifdef RF_HOST_MUT_REFFS                 /* PC only: the mutant "as R4-r" — bus without STOP, the FM receiver gets fs with the reference correction */
		if (ring_on)
			rf_r8(R_DDC_CMD);
		if (fmg_retune(S.fs + (S.fs / 10000u) * (u32)ref_ppm10 / 1000u, RF_R2_FM, tune_f) < 0) {
#else
		if (ring_on) {                   /* R4-r-2 (review R4r-1): DDC STOP — during the computation (if it is a full one, 0.1–0.2 s) the stream does not run, */
			rf_w8(R_DDC_CMD, 0x02);      /* the bus stays with the CPU without breaking the PE1 pause rule; START — below (ph 3) */
			ddc_run = 0;
		}
		if (fmg_retune(S.fs, RF_R2_FM, tune_f) < 0) {   /* the same fs — without filter computation (100 ms audio watchdog) */
#endif
			fail("FM decoder start failed");
			return;
		}
		if (!ring_on && stream_on()) {
			fail("Data stream start failed");
			return;
		}
		tgt_fs = S.fs;
		ph = 3;
	}
	if (ph == 3) {
		ref_latch();
		if (ddc_start_bounded(tune_f, now))
			return;                      /* retry (≤ 3, 20/40 ms) or stop done */
		rf_stream_want(1);
		rf_bus_resume();
		S.f_hz = tune_f;
		ts_next = 0;
		set_state(RS_PLAY, 0);
		go(J_PLAY, 0, now);
		t_stat = now;
		t_tuned = now;
		aud_valid = 0;
		st_update();
	}
}

/* RF-15: the audio of the new station is good — ≥ 150 ms after START (filters, PLL, measurements) and a carrier is present (C/N ≥ 6 dB, as the receiver's
 * "carrier"); no carrier — silence with the output ON (not the noise of an empty channel) */
static void fm_audio_gate(u32 now)
{
	const struct rf_aud_status *a = rf_aud_st();
	struct fmg_status f;
	if (aud_valid || (!a->hold && !a->resume && a->state != AS_ON))
		return;
	if (now - t_tuned < 150)
		return;
	fmg_status(&f);
	if (f.carrier) {
		aud_valid = 1;
		rf_aud_resume();
	}
}

static void step_play(u32 now)
{
	fm_audio_gate(now);
	{   /* app clock from RDS CT (the device has no RTC) */
		u32 hhmm, ver;
		if (fmg_ct_ver(&hhmm, &ver))
			rf_clock_ct(hhmm, ver, now);
	}
	if (now - t_stat >= 200) {
		t_stat = now;
		st_update();
	}
	if (diag_on && !snap_pending && ddc_run && now - t_snap >= 100) {   /* 10 snapshots/s: N = 16 — ≈ 1.6 s per spectrum */
		/* CH2 snapshot: DDC STOP, 0x0550 = 1; kind-5 frame → spectrum; then START (new epoch). The audio during this time —
		 * a gap of a few ms (the 15–30 ms DAC queue covers it) 🟡. */
		int r;
		t_snap = now;
		rf_w8(R_DDC_CMD, 0x02);
		ddc_run = 0;
		rf_w8(R_SNAP, 1);
		r = rf_r8(R_SNAP);
		if (r < 0 || (r & 4))
			restart_ddc();               /* refused (no room) — continue, retry after 0.5 s */
		else {
			snap_pending = 1;
			rf_bus_resume();
		}
	}
	if (snap_pending && now - t_snap > 30)
		snap_pending = 0;                /* the kind-5 frame did not arrive within 30 ms — without a snapshot */
	if (!snap_pending && !ddc_run)
		restart_ddc();
}

/* ---------------------------------------------------------------- DAB+ mode (R6, dabmode/README.md §3, §5) */
static u32 d_snap_t, d_resume;
static void step_dtune(u32 now)
{
	if (ph == 0) {
		if (!ring_on && stream_on()) {
			fail("Data stream start failed");
			return;
		}
		tgt_fs = S.fs;
		S.f_hz = d_f;
		ph = 1;
	}
	ref_latch();
	if (ddc_start_bounded(d_f, now))
		return;                          /* retry (≤ 3) or stop done */
	rf_bus_resume();
	go(J_DPLAY, 0, now);
}
/* DIAG in DAB mode: a CH2 snapshot requires DDC STOP/START (new epoch — the DAB chain catches the frame again in ≈ 0.5 s). Not silently: a snapshot
 * every 3 s, on the screen — "reception is interrupted for a snapshot"; when DIAG is closed — the programme is selected again (dabm_select). */
#define DAB_SNAP_MS 3000u
static void step_dplay(u32 now)
{
	if (diag_on && !snap_pending && ddc_run && now - d_snap_t >= DAB_SNAP_MS) {
		int r;
		d_snap_t = now;
		t_snap = now;
		rf_w8(R_DDC_CMD, 0x02);
		ddc_run = 0;
		rf_w8(R_SNAP, 1);
		r = rf_r8(R_SNAP);
		if (r < 0 || (r & 4))
			restart_ddc();
		else {
			snap_pending = 1;
			S.dab_snaps++;
			d_resume = 1;
			rf_bus_resume();
		}
	}
	if (snap_pending && now - t_snap > 30)
		snap_pending = 0;
	if (!snap_pending && !ddc_run)
		restart_ddc();
	if (!diag_on && d_resume) {          /* DIAG closed: the programme — again (the chain was reset by the snapshots) */
		const struct dabm_status *d = dabm_st();
		d_resume = 0;
		if (d->cur_ens >= 0 && d->cur_svc >= 0 && d->state != DS_PLAY)
			dabm_select(d->cur_ens, d->cur_svc);
	}
}

u32 rfd_fs_max(void) { return fs_max; }
u32 rfd_clk_changes(void) { return S.clk0_changes; }
void rfd_poll(void) { drain(); }
void rfd_stop(void)
{
	stream_off();
	if (job == J_DTUNE || job == J_DPLAY)
		job = J_NONE;
}
int rfd_tune(u32 f_hz, u32 fs_nom, u32 r2, u32 s)
{
	u32 now = time_ms();
	if (!dab_mode || !S.design_ok || !S.clk1_ok || !S.chan_ok || S.state == RS_ERROR || S.state == RS_STOPPED)
		return -1;
	if (fs_nom < RF_FS_MIN || fs_nom > fs_max || fs_nom % RF_FS_STEP || !r2 || r2 > 255 || s > 63 || batt_guard_state() == RB_STOPPED)
		return -2;
	d_f = f_hz;
	dd_r2 = r2;
	dd_s = s;
	if (ddc_run) {
		rf_w8(R_DDC_CMD, 0x02);
		ddc_run = 0;
	}
	if (fs_nom != S.fs_nom) {
		rf_aud_suspend();                /* clock change — 0x0900 = 0; the user's "ON" is kept (RF-15) */
		tgt_fs = fs_nom;
		ck_budget_set(2);                /* one change and one rollback per tuning; pace and "storm" — as FM */
		next_after_setup = J_DTUNE;
		go(J_CLK0, 0, now);
	} else
		go(J_DTUNE, 0, now);
	return 0;
}
int rfd_state(u32 *fs_ach)
{
	if (S.state == RS_ERROR || S.state == RS_STOPPED || S.state == RS_NODESIGN)
		return -1;
	if (job == J_DPLAY && ddc_run) {
		*fs_ach = S.fs;
		return 1;
	}
	return 0;
}

/* Entering/leaving the DAB+ mode (touching the app field in the top bar). Audio — off (RF-9: only UNMUTE turns it on). */
int rf_mode_dab(int on)
{
	if (on == dab_mode)
		return 0;
	if (!S.design_ok || !S.clk1_ok || !S.chan_ok || S.state == RS_SCAN || S.state == RS_SETUP || S.state == RS_BOOT)
		return -2;
	if (batt_guard_state() == RB_STOPPED)
		return -3;
	rf_aud_stop_now();
	if (on) {
		stream_off();
		job = J_NONE;
		S.f_hz = 0;
		dab_mode = 1;
		rf_aud_dab(1);
		dabm_init();                     /* the FPU is already on (main.c, dsp.h rule 1) */
		dabm_scan();
	} else {
		dabm_exit();
		stream_off();
		job = J_NONE;
		dab_mode = 0;
		rf_aud_dab(0);
		dd_r2 = RF_R2_FM;
		dd_s = RF_S_FM;
		S.f_hz = 0;
		set_state(RS_IDLE, 0);
	}
	S.why = 0;
	return 0;
}
int rf_mode_is_dab(void) { return dab_mode; }

static void dab_state_sync(void)         /* rf_st() in DAB mode: RS_PLAY when synchronised (README §5 item 4) */
{
	const struct dabm_status *d = dabm_st();
	if (S.state == RS_ERROR || S.state == RS_STOPPED || S.state == RS_NODESIGN)
		return;
	if (d->state == DS_SYNC || d->state == DS_PLAY || d->state == DS_NOSYNC) {
		S.state = RS_PLAY;
		S.f_hz = d->f_hz;
		/* RF-15: the programme audio is present — lift the silence / turn on per the intent; none (NOSYNC, programme change) — silence */
		if (d->state == DS_PLAY && d->audio)
			rf_aud_resume();
		else
			rf_aud_hold(1);
	} else if (d->state == DS_SCAN)
		S.state = RS_SCAN;
	else if (d->state == DS_TUNE)
		S.state = RS_TUNE;
	else
		S.state = RS_IDLE;
}

/* ---------------------------------------------------------------- outside */
void rf_init(void)
{
	for (u32 i = 0; i < sizeof S; i++)
		((u8 *)&S)[i] = 0;
	S.vdiv = RF_VDIV_CH2;
	set_state(RS_BOOT, "starting");
	rf_aud_init();
	job = J_NONE;
}

void rf_step(u32 now)
{
	if (S.state == RS_BOOT) {
		if (!design_check()) {
			set_state(RS_NODESIGN, S.why);
			return;
		}
		S.design_ok = 1;
		/* a safe start: audio off (after loading it is 0 anyway), streaming off, DDC stopped */
		if (rf_r8(R_AUD_CTL) != 0)
			rf_w8(R_AUD_CTL, 0);
		rf_w8(R_OUT, 0);
		rf_w8(R_DDC_CMD, 0x02);
		fp2_default();                   /* before the measurement — an empty table (R4-r-2: no local data); the J_MEAS measurement fills it */
		fp2_mode(FP2_UNCAL);             /* no lane calibration yet: images −18/−12 dBc */
		S.cal_word = "--";
		tgt_fs = fs_max - fs_max % RF_FS_STEP;
		ck_budget_set(2);                /* the first clock (and one rollback) */
		set_state(RS_SETUP, 0);
		next_after_setup = J_MEAS;
		go(J_CLK0, 0, now);
		return;
	}
	if (S.state == RS_NODESIGN || S.state == RS_STOPPED || S.state == RS_ERROR)
		return;
	drain();
	if (scan_wait) {                     /* P-6: scan after the audio ramp-down (rf_scan) */
		if (rf_aud_st()->state == AS_OFF || now - scan_wait_t > 300) {
			if (rf_aud_st()->state != AS_OFF) {
				stream_off();            /* fallback: stream stop, then ramp-down with waiting — the bus no longer holds anything */
				rf_aud_stop_now();
			}
			scan_wait = 0;
			scan_begin(now);
		}
	}
	if (dab_mode) {                      /* R6: layer (clock / calibration / DDC / stream) + the DAB module; audio — as FM */
		switch (job) {
		case J_CLK0: case J_CLK1: case J_CHAN: case J_RANGE: step_setup(now); break;
		case J_CAL: step_cal(now); break;
		case J_DTUNE: step_dtune(now); break;
		case J_DPLAY: step_dplay(now); break;
		}
		if (S.state != RS_ERROR && S.state != RS_STOPPED) {
			dabm_step(now);
			dab_state_sync();
		}
		rf_aud_step(now);
		rf_bus_resume();
		return;
	}
	switch (job) {
	case J_CLK0: case J_CLK1: case J_CHAN: case J_RANGE:
		step_setup(now);
		break;
	case J_SCAN:
		step_scan(now);
		break;
	case J_TUNE:
		step_tune(now);
		break;
	case J_PLAY:
		step_play(now);
		break;
	case J_MEAS:
		step_meas(now);
		break;
	case J_PLAN:
		step_plan(now);
		break;
	case J_CAL:
		step_cal(now);
		break;
	}
	if (diag_on && job == J_NONE && (S.state == RS_IDLE) && !snap_pending && now - t_snap >= 100 && clk0_known_ok() && S.fs) {
		t_snap = now;                    /* DIAG without a station: snapshots with the DDC stopped */
		snap_req(now);
	}
	if (snap_pending && job == J_NONE && now - t_snapreq > 100)
		snap_pending = 0;
	rf_aud_step(now);
	rf_bus_resume();
}

int rf_tune(u32 f_hz)
{
	u32 now = time_ms();

	if (f_hz < 87500000u || f_hz > 108000000u || dab_mode)
		return -1;
	if (!S.design_ok || !S.clk1_ok || !S.chan_ok)
		return -2;
	if (batt_guard_state() == RB_STOPPED)
		return -3;
	tune_f = f_hz;
	if (!grid_keep) {
		grid_hops = 0;                   /* a new tuning (user, scan): the grid hop count starts over */
		grid_from = S.f_hz;              /* where we left from (R4r-7): the grid hop does not return to this frequency */
	}
	grid_n = 0;
	scan_wait = 0;                       /* deferred scan (P-6) — cancelled by a station selection */
	if (S.state == RS_STOPPED || S.state == RS_ERROR || S.state == RS_IDLE)
		S.why = 0;
	set_state(RS_TUNE, 0);
	go(J_TUNE, 0, now);
	return 0;
}

int rf_scan(void)
{
	if (dab_mode)
		return dabm_scan();
	if (!S.design_ok || !S.clk1_ok || !S.chan_ok)
		return -2;
	if (batt_guard_state() == RB_STOPPED)
		return -3;
	/* scan — audio is off (RF-9) and is not turned on after the scan. P-6: audio ramp-down — over main-loop steps (the FM stream runs,
	 * do not hold the bus: before, rf_aud_stop_now waited ≈ 50 ms with the bus busy), the scan — when the output is OFF (≤ 300 ms) */
	if (!rf_aud_is_off() || rf_aud_st()->state != AS_OFF) {
		rf_aud_mute();
		scan_wait = 1;
		scan_wait_t = time_ms();
		return 0;
	}
	scan_begin(time_ms());
	return 0;
}

void rf_diag(int on) { diag_on = on; }
void rf_diag_avg(u32 n) { diag_avg = n < 1 ? 1 : n > 256 ? 256 : n; rfs_avg_reset(); }
u32 rf_diag_avg_get(void) { return diag_avg; }

void rf_stop(const char *why)
{
	radio_stop_all();
	set_state(RS_STOPPED, why);
	job = J_NONE;
}

static int stopping;
void radio_stop_all(void)
{
	/* review R4 N-4: turning the output off — first and always. A re-entry (a failure inside this function → crash_handler → sys_reset →
	 * fpga_gen_safe) does not skip it: it does the simple part (0x0900 = 0, streaming, STOP) without waits. */
	if (stopping) {
		if (fpga_bus_admitted()) {
			rf_w8(R_AUD_CTL, 0);
			rf_w8(R_OUT, 0);
			rf_w8(R_DDC_CMD, 0x02);
		}
		return;
	}
	stopping = 1;
	scan_wait = 0;
	rf_aud_stop_now();                   /* ramp-down, 0x0900 = 0 (with a read-back check), wait for OFF */
	if (fpga_bus_admitted())
		rf_w8(R_AUD_CTL, 0);             /* and once more — the write is idempotent */
	if (cal_active) {
		skew_cal_abort(&cal);            /* calibration in the middle — abort and return the lines (N-3) */
		cal_active = 0;
		if (fpga_bus_admitted())
			cal_revert_if_needed();
	}
	if (fpga_bus_admitted())
		stream_off();                    /* 0x0A00 = 0, STOP, ring stop, bus — idle */
	if (S.state != RS_NODESIGN && S.state != RS_BOOT) {
		S.state = RS_STOPPED;
		if (!S.why)
			S.why = "stopped";
	}
	job = J_NONE;
	stopping = 0;
}

const struct rf_status *rf_st(void) { return &S; }
const struct rf_raw *rf_raw_last(void) { return raw.seq ? &raw : 0; }

int rf_station_idx(u32 f_hz)
{
	for (u32 i = 0; i < S.nst; i++)
		if (S.st[i].f_khz == f_hz / 1000u)
			return (int)i;
	return -1;
}

/* Lane delay calibration hook (method V; cal/skew_cal): every CH2 snapshot; to the state machine — only when
 * it is running and asks for a snapshot. */
void rf_lanecal_hook(const u8 *rawb, u32 n, u32 fs_ch)
{
	(void)fs_ch;
	if (job == J_CAL && cal_active && skew_cal_poll(&cal) == SKC_NEED_SNAP)
		skew_cal_feed(&cal, rawb, n);
}

/* State block for the PC link (RF-12): only reads its own fields, no bus accesses. */
void rf_link_status(struct rf_link_status *b)
{
	struct fmg_status f;
	const struct rf_aud_status *a = rf_aud_st();

	for (u32 i = 0; i < sizeof *b; i++)
		((u8 *)b)[i] = 0;
	b->version = 1;
	b->uptime_ms = time_ms();
	b->state = S.state;
	b->aud_state = a->state;
	b->aud_vol_pct = a->vol_pct;
	b->page = (u8)rf_ui_page();
	b->fs = S.fs;
	b->f_hz = S.f_hz;
	fmg_status(&f);
	b->rf_db10 = f.rf_db10;
	b->cn_db10 = f.cn_db10;
	b->bler_pct10 = f.bler_pct10;
	b->stereo = f.stereo;
	b->rds_sync = f.rds_sync;
	b->plan_mode = S.plan_mode;
	b->batt_state = (u8)batt_guard_state();
	if (S.state == RS_PLAY && dab_mode) {   /* R6: programme label (8 bytes) */
		const struct dabm_status *d = dabm_st();
		if (d->cur_ens >= 0 && d->cur_svc >= 0) {
			const char *l = d->ens[(int)d->cur_ens].svc[(int)d->cur_svc].label;
			for (u32 i = 0; i + 1 < sizeof b->ps && l[i]; i++)
				b->ps[i] = l[i];
		}
	} else if (S.state == RS_PLAY) {
		int pi = fmg_pi();
		b->pi = pi >= 0 ? (u16)pi : 0;
		fmg_ps(b->ps, sizeof b->ps);
	}
	b->frames = S.frames;
	b->lost_blocks = S.lost_blocks;
	b->dup_frames = S.dup_frames;
	b->bad_frames = S.bad_frames;
	b->under = a->under;
	b->pause_max_us = rf_pause_max_us();
	b->clk0_changes = S.clk0_changes;
	b->clk1_sets = S.clk1_sets;
}
