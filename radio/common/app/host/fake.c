/* RADIO, R4: model of the RADIO FPGA design on the PC (PC only) — register map (per the R1 interface spec; RTL rad_part.v,
 * rad_frm.v, rad_audio.v), FPGA ring of 5 slots, frame output over PE1 (pause, abort and resend of a frame with the same number),
 * IQ stream from Pluto recordings (fm-rec/20261218, 1 MS/s) resampled to the DDC output fs/(16·R2), raw CH2 snapshot (kind 5),
 * audio queue with a 48 kHz clock (OFF/PLAY/UNDER/OFFING, watchdog 100 ms) and CHECKS of the safety rules:
 *   V1 0x0900 bit 0 = 1 without an UNMUTE press (the scenario harness knows the touches)   V2 sample outside ±3000 when written
 *   V3 0x0900 = 0 while playing without ramp-down (last 48 samples > 30 codes)         V4 CLK1 during output/DDC/audio/ring, not 192 kHz, twice
 *   V5 CLK0 during output/PE1 = 1, outside 80…95 MHz / 0x0033                            V6 write outside the allowed registers (generator PWM etc.)
 *   V7 relay more often than 200 ms; START earlier than 60 ms after a relay              V8 PE1 = 0 pause while streaming > 3 ms (no commands in the pause)
 *   (V4 — review requirement for F601 item 2: CLK1 only 192 kHz, once, before the stream, never while streaming)
 *   V9 DAC code outside 0x2000 ± 3000; V10 state after exit (audio off, output off, DDC stopped)
 * Log: every register write (series to the audio port — one line with the number of samples, the minimum and the maximum). */
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "fake.h"

#define NS 1000000000ull
static FILE *lg;
static int kind;
static int nviol;
static uint64_t nwrites;
static char vlast[8][160];

void fake_viol(const char *fmt, ...)
{
	char b[160];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(b, sizeof b, fmt, ap);
	va_end(ap);
	if (nviol < 8)
		snprintf(vlast[nviol], sizeof vlast[0], "%s", b);
	nviol++;
	if (lg)
		fprintf(lg, "%12.3f ms  VIOLATION %s\n", vt_ns / 1e6, b);
}
int fake_violations(void) { return nviol; }
uint64_t fake_writes(void) { return nwrites; }

/* ---------------------------------------------------------------- Pluto recordings */
struct rec { int16_t *iq; long n; double f_lo, f_sig, rate; const char *name; };
static struct rec R[4];
static int nrec;
#define PP 256
#define NT 24
static float hp[PP + 1][NT];

int rec_load(const char *dir)
{
	static const char *nm[4] = { "fm_088200", "fm_093100", "fm_101300", "dab_7B_190640" };   /* R6: also DAB block 7B (2.048 MS/s) */
	for (int i = 0; i < 4; i++) {
		char p[512], jb[4096];
		snprintf(p, sizeof p, "%s/%s.json", dir, nm[i]);
		FILE *f = fopen(p, "r");
		if (!f)
			continue;
		size_t k = fread(jb, 1, sizeof jb - 1, f);
		jb[k] = 0;
		fclose(f);
		char *a = strstr(jb, "\"f_signal_hz\":"), *b = strstr(jb, "\"f_lo_hz\":");
		if (!a || !b)
			continue;
		snprintf(p, sizeof p, "%s/%s.cs16", dir, nm[i]);
		f = fopen(p, "rb");
		if (!f)
			continue;
		fseek(f, 0, SEEK_END);
		long n = ftell(f) / 4;
		fseek(f, 0, SEEK_SET);
		R[nrec].iq = malloc(n * 4);
		if (fread(R[nrec].iq, 4, n, f) != (size_t)n) {
			fclose(f);
			continue;
		}
		fclose(f);
		R[nrec].n = n;
		R[nrec].f_sig = atof(a + 14);
		R[nrec].f_lo = atof(b + 10);
		{
			char *c = strstr(jb, "\"fs\":");
			R[nrec].rate = c ? atof(c + 5) : 1e6;
		}
		R[nrec].name = nm[i];
		nrec++;
	}
	/* polyphase interpolator: Kaiser window β 8, cutoff 0.45 MHz at 1 MS/s, 24 taps, 256 phases */
	double i0b = 0, t = 1;
	for (int k = 0; k < 60; k++) { i0b += t; t *= 16.0 / ((k + 1.0) * (k + 1.0)); }
	for (int p = 0; p <= PP; p++) {
		double fr = (double)p / PP, s = 0;
		for (int k = 0; k < NT; k++) {
			double x = k - (NT / 2 - 1) - fr, r = x / (NT / 2.0), w = 0, q = 16 * (1 - r * r), tt = 1;
			if (q < 0) q = 0;
			for (int j = 0; j < 60; j++) { w += tt; tt *= q / ((j + 1.0) * (j + 1.0)); }
			double h = 0.9 * (x == 0 ? 1 : sin(M_PI * 0.9 * x) / (M_PI * 0.9 * x)) * w / i0b;
			hp[p][k] = (float)h;
			s += h;
		}
		for (int k = 0; k < NT; k++) hp[p][k] /= (float)s;
	}
	return nrec;
}

/* ---------------------------------------------------------------- CH2 lanes: delays (for the cal/skew_cal calibration) */
/* V4 analysis: the time order of the places — as in mcb_word with the lane clocks of radio.v and on the device (base K1-G):
 * 3 6 2 5 1 4 0 7 (0x0108…0x010F, place → lane). CH1 — lanes 0…3 (even places), CH2 — lanes 4…7 (odd places 1, 3, 5, 7).
 * Design 0xF603: snapshot sample n — CH2, place 2·(n mod 4) + 1 → lanes 6, 5, 4, 7. Design 0xF601/0xF602 (build < 3): snapshot — places
 * 4…7 = lanes 1, 4, 0, 7: even samples — CH1 (own source: empty input, code ≈ 129.2, noise 0.65), odd — CH2 in slots 5 and 7. */
static const uint8_t place_lane[8] = { 3, 6, 2, 5, 1, 4, 0, 7 };
static const uint8_t lane_of_place[4] = { 6, 5, 4, 7 };   /* CH2 sample p = n mod 4 → lane (place 2p + 1) */
static int build = 3;                                 /* model build number 0xF6NN */
void fake_set_build(int n) { build = n; }
/* interference on the CH2 input (before the divider), mV: 50 Hz sine of amplitude hum_mv + 100 Hz square ±hum_mv/10 with 3 µs edges
 * ("1 V interference + edges": mains and charger on a 1 MOhm input with an antenna) */
static double hum_mv;
void fake_set_hum(double mv) { hum_mv = mv; }
static double hum_at(double t)
{
	double x = fmod(t * 100.0, 1.0), e = 3e-6 * 100.0, sq;
	if (!hum_mv) return 0;
	sq = x < e ? -1 + 2 * x / e : x < 0.5 ? 1 : x < 0.5 + e ? 1 - 2 * (x - 0.5) / e : -1;
	return hum_mv * sin(2 * M_PI * 50.0 * t + 0.7) + 0.1 * hum_mv * sq;
}
/* V5b analysis: lane receive. After loading — the design reset values: lane clocks CLK_DLY of radio.v (78 84 84 79 77 74 46 62), data lines 0,
 * edge 0x0100 = 0, "clock earlier" 0x0130 = 0, duty 0x0101 = 2 (3/5). Correct for this device — the base RXCAL calibration
 * (P-6): up to 850 MS/s — edge 0x66, earlier 0x91; 950 — 0xCC, 0xB3; duty 4/4; CH2 lane clocks per
 * fs; lane 5 at 950 — data line ≥ 13. Between 850 and 950 the values were not measured (rule V11: such a clock must not be set).
 * Model: a lane with a wrong edge (or lanes 5, 7 with duty ≠ 4/4, or lane 5 at 950 with data line < 13) produces a receive
 * glitch — when its neighbouring samples cross 127 ↔ 128, with probability 0.12 the output is 0x00 / 0xFF (as in V5b: 0/255, peak
 * 125–127 codes at any V/div); a lane with a wrong "clock earlier" sits one PCLK clock (4 CH2 samples) off in time — this goes
 * into the lane delay (image fake_image_dbc); a lane clock off its calibrated position — 29 ps per step. */
static uint8_t lpos[8] = { 78, 84, 84, 79, 77, 74, 46, 62 };   /* 0x0118 + n — IODELAY positions of the lane clocks */
static uint8_t dpos[8];                              /* 0x0110 + n — data lines */
static uint8_t lhome[8] = { 78, 84, 84, 79, 77, 74, 46, 62 };   /* clock positions at the end of receive setup (write 0x0130) */
static uint8_t reg[65536];
static uint32_t clk0;
static int glitch_force;                             /* lane 6 receive glitches at any settings (scenario v5bglitch) */
void fake_set_glitch_force(int on) { glitch_force = on; }
static int rx_band(void) { return clk0 <= 85500000u ? 0 : clk0 >= 94500000u ? 2 : 1; }   /* 0 — up to 850, 2 — 950, 1 — not measured */
static uint8_t rx_need_edge(void) { return rx_band() == 2 ? 0xCC : 0x66; }
static uint8_t rx_need_early(void) { return rx_band() == 2 ? 0xB3 : 0x91; }
static int rx_true_clk(int l)
{
	static const uint8_t t8[4] = { 76, 74, 30, 60 }, t85[4] = { 77, 74, 28, 60 }, t95[4] = { 77, 74, 26, 62 };
	static const uint8_t df[8] = { 78, 84, 84, 79, 77, 74, 46, 62 };
	if (l < 4) return df[l];
	return rx_band() == 2 ? t95[l - 4] : clk0 >= 82500000u ? t85[l - 4] : t8[l - 4];
}
static int rx_lane_bad(int l)
{
	if (glitch_force && l == 6) return 1;
	if (rx_band() == 1) return 1;
	if (((reg[0x0100] >> l) & 1) != ((rx_need_edge() >> l) & 1)) return 1;
	if ((reg[0x0101] & 3) != 0 && (l == 5 || l == 7)) return 1;
	if (l == 5 && rx_band() == 2 && dpos[5] < 13) return 1;
	return 0;
}
uint32_t fake_rx_glitches(void);
static double lskew_ps[8];                           /* intrinsic line delay, ps */
static uint32_t lane_steps;
static double img0 = 1, img_first = 1;
static int img_have;
static int linvert;
void fake_set_invert(int on) { linvert = on; }
int fake_lanes_home(void) { for (int i = 4; i < 8; i++) if (lpos[i] != lhome[i]) return 0; return 1; }
void fake_set_skew(const double ps[8]) { for (int i = 0; i < 8; i++) lskew_ps[i] = ps[i]; }
static double lane_delay(int p)
{
	int l = lane_of_place[p], de = ((reg[0x0130] >> l) & 1) - ((rx_need_early() >> l) & 1);
	return (lskew_ps[l] + (lpos[l] - rx_true_clk(l)) * 29.0) * 1e-12 + de * 8.0 / (clk0 ? clk0 * 10.0 : 950e6);   /* PCLK clock = 8/fs */
}
/* interleaving image relative to a carrier at f (dBc): max_k |Σ e^{j2πf d_p} e^{−j2πkp/4}|² / |Σ e^{j2πf d_p}|² */
double fake_image_dbc(double f)
{
	double c0r = 0, c0i = 0, best = 0;
	for (int p = 0; p < 4; p++) { c0r += cos(2 * M_PI * f * lane_delay(p)); c0i += sin(2 * M_PI * f * lane_delay(p)); }
	for (int k = 1; k < 4; k++) {
		double r = 0, i = 0;
		for (int p = 0; p < 4; p++) {
			double a = 2 * M_PI * f * lane_delay(p) - 2 * M_PI * k * p / 4.0;
			r += cos(a); i += sin(a);
		}
		if (r * r + i * i > best) best = r * r + i * i;
	}
	return 10 * log10(best / (c0r * c0r + c0i * c0i) + 1e-30);
}

/* ---------------------------------------------------------------- design state */
static uint8_t reg[65536];
static uint32_t clk0, clk1, clk1_n, clk0_changes_model, start_refuse, starts_refused;
void fake_set_start_refuse(uint32_t n) { start_refuse = n; }
uint32_t fake_starts_refused(void) { return starts_refused; }
static int strong, quiet;
static uint8_t caps35 = 0x4D;
void fake_set_caps35(uint8_t c) { caps35 = c; }
static uint64_t ck_min_gap = ~0ull;
static uint32_t ck_max2s;
void fake_set_quiet(int on) { quiet = on; }
double fake_clk0_min_gap_ms(void) { return ck_min_gap == ~0ull ? -1 : ck_min_gap / 1e6; }
uint32_t fake_clk0_max2s(void) { return ck_max2s; }
void fake_set_strong(int on) { strong = on; }
/* V2: analog CH2 offset as on the device. Position — PWM 0x0312 (12 bit LE, the high byte applies; after loading 1400,
 * S1 A7, s9_ana.v). Zero (mean code 128) at PWM = fraction·4096 per V/div (base documentation: 0.399/0.352/0.330/0.459/0.304 for
 * indices 2/5/6/9/11, linear in between) + the device's own error 20; slope −0.2 code per PWM unit (scope_cal: −0.2065) on
 * coarse ranges, growing towards sensitive ones (×1…×4.5 — model assumption: at 1400 on 5…50 mV/div the mean code is at the edge, as in V2).
 * Response to PWM — after 50 ms (filter). ADC lane offsets (place n mod 8) — ±2…7 codes: spurs fs_ch/8·k on DIAG, as in V2. */
static int offs_on = 1;
void fake_set_offsets(int on) { offs_on = on; }
/* V3 → V4, scenario zerojit: on sensitive ranges (20…5 mV/div, indices ≥ 9) the PWM step is coarse — 9 codes per unit, and the zero
 * lies between steps (remainder a codes, in the scenario 3.5 → neighbours +3.5 / −5.5): it cannot be centred precisely (±3) at any PWM; there is no saturation. The old app
 * rejected such a range (→ coarser). */
static double zjit;
void fake_set_zero_jitter(double a) { zjit = a; }
static uint32_t pwm2 = 1400, pwm2_new = 1400, pwm2_writes;
static uint64_t pwm2_t;
uint32_t fake_pwm2(void) { return pwm2_new; }
uint32_t fake_pwm2_writes(void) { return pwm2_writes; }
static double ch2_dc(void)
{
	static const double fr[12] = { 0.399, 0.399, 0.399, 0.383, 0.368, 0.352, 0.330, 0.373, 0.416, 0.459, 0.382, 0.304 };
	static const double g[12] = { 1, 1, 1, 1, 1, 1, 1, 1.3, 1.8, 2.5, 3.5, 4.5 };
	uint32_t v = reg[0x0304] < 12 ? reg[0x0304] : 11, p = vt_ns >= pwm2_t ? pwm2_new : pwm2;
	if (!offs_on)
		return 0;
	if (vt_ns >= pwm2_t)
		pwm2 = pwm2_new;
	if (zjit && v >= 9)
		return -9.0 * ((double)p - floor(fr[v] * 4096.0 + 20.0)) + zjit;
	return -0.2 * g[v] * ((double)p - (fr[v] * 4096.0 + 20.0));
}
static const double lane_ofs[8] = { 5, -3, 7, -6, 4, -2, 6, -5 };
double fake_ch2_dc(void) { return ch2_dc(); }
uint32_t fake_clk0_changes(void) { return clk0_changes_model; }
static uint64_t clk_up_t;                     /* ADC clock started from this time */
static uint8_t launches;
static int pe1, csi, ring_on;
/* DDC */
static int run, mode_err, sat_f, ovf_f;
static uint8_t epoch;
static uint32_t ftw, r2 = 48, s_ = 20;
static uint64_t t_start;                       /* START */
static uint32_t blk;                           /* number of the next block */
static uint64_t next_blk_t;
static double fo;
static uint16_t snap_no;
/* FPGA ring */
#define NSL 5
static uint8_t slot[NSL][6144];
static int sl_st[NSL];                         /* 0 free, 1 ready */
static uint32_t sl_seq[NSL], seqc;
static int gap_next;
static uint32_t dropped_blocks, aborts, frames_out;
/* output */
static int busy, busy_sl;
static uint64_t busy_t0, busy_end, pause_until;
static uint16_t out_reg;
/* audio */
enum { A_OFF, A_PLAY, A_UNDER, A_OFFING };
static int ast, en, wd_flag;
static int16_t q[2048];
static uint32_t qh, qt;
static uint16_t resume = 240;
static uint8_t lo_b;
static int32_t v;
static uint64_t t_aud, t_lastw;
static uint32_t c_und, c_drop, c_clamp;
static int16_t lastw[48];
static uint32_t nlastw;
static int token;
/* P-4: lose every N-th snapshot (the kind 5 frame does not arrive) */
static uint32_t snap_lose_every, snap_req_n, snaps_lost, snap_lose_next;   /* every = 1 — lose the first snapshot after a V/div change */
void fake_set_snap_lose(uint32_t every) { snap_lose_every = every; }
uint32_t fake_snaps_lost(void) { return snaps_lost; }
/* RF-15: re-enabling without a press is allowed only if the user enabled it (session), did not switch MUTE off (touch of place
 * 9 with the output on) and there was a CLK0 change since the switch-off (fs change — 0x0900 = 0 during the clock change) */
static int session_on, clk_since_off;
static uint32_t auto_on;
uint32_t fake_auto_reenable(void) { return auto_on; }
int32_t fake_dac(void);
static uint64_t token_t;
static int32_t max_step_off;
static uint64_t played, en_count;
/* rules */
static uint64_t t_relay, relay_n;
static uint64_t p_fall;
static int p_cmd, p_meas;
static uint64_t p_max;
static uint32_t p_over;

void fake_init(int k, FILE *log)
{
	kind = k;
	lg = log;
	memset(reg, 0, sizeof reg);
	reg[0x0308] = 1;                           /* S1 A11 after loading */
	reg[0x0101] = 2;                           /* lane clock duty after loading — 3/5 (mcb_rx.v) */
	reg[0x0312] = 1400 & 255; reg[0x0313] = 1400 >> 8;   /* CH2 PWM after loading (s9_ana.v duty[1]) */
	pwm2 = pwm2_new = 1400; pwm2_t = 0;
	reg[0x0314] = 2626 & 255; reg[0x0315] = 2626 >> 8;   /* 2626 / 3990, pin 41 = 0 */
	reg[0x0316] = 3990 & 255; reg[0x0317] = 3990 >> 8;
	reg[0x0309] = 0;
	uint8_t tab[15] = { 0x01, 0x06, 0x01, 0x5F, 0x3C, 0x4D, 0x80, 0x07, 0, 0, 0, 0, 0, 0, 0 };
	tab[5] = caps35;                           /* 0x0035: F601 0x4D, F602 0xCD (REVIEW-F602) */
	uint8_t x = 0;
	for (int i = 0; i < 15; i++) { reg[0x30 + i] = tab[i]; x ^= tab[i]; }
	reg[0x3F] = x;
	clk0 = 95000000;                           /* loader/stock firmware: 95 MHz (the core treats it as "unknown") */
	clk_up_t = 0;
	launches = 1;
	reg[0x0A30] = 6250 & 255; reg[0x0A31] = 6250 >> 8;
	reg[0x0502] = 48; reg[0x0503] = 20; reg[0x050A] = 0x20;
	t_aud = ~0ull;                             /* no DAC clock until CLK1 is set */
}

static double sclk(void) { return clk0 * 10.0 / 16.0; }
/* V6: drift of the device reference (clock crystal): true fs and DDC NCO frequency = computed × ref_k (≈ +197 ppm on the device) */
static double ref_k = 1.0;
void fake_set_ref_ppm(double ppm) { ref_k = 1.0 + ppm * 1e-6; }

/* ---------------------------------------------------------------- IQ stream */
static uint32_t rng = 12345;
static float gauss(void)
{
	float s = 0;
	for (int i = 0; i < 4; i++) {
		rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
		s += (float)(rng & 0xFFFF) / 65536.0f - 0.5f;
	}
	return s * 1.732f;                         /* ≈ N(0, 1) */
}

static void gen_block(uint8_t *fr, uint32_t no, uint64_t t0)
{
	double fch = clk0 * 10.0 / 2.0 * ref_k, ft = (double)ftw * fch / 4294967296.0;
	struct rec *r = 0;
	for (int i = 0; i < nrec; i++)
		if (fabs(ft - R[i].f_sig) < 0.44 * R[i].rate && !quiet) r = &R[i];   /* quiet — antenna without stations (V2) */
	int16_t *o = (int16_t *)(fr + 16);
	int sat = 0;
	for (int n = 0; n < 1532; n++) {
		double t = (t0 + (uint64_t)((double)n * 1e9 / (fo * ref_k))) / 1e9, yr = 0, yi = 0;
		if (r) {
			double T = r->n / r->rate, tau = fmod(t, T), x = tau * r->rate;
			long i0 = (long)floor(x);
			int p = (int)((x - i0) * PP + 0.5);
			float ar = 0, ai = 0;
			for (int k = 0; k < NT; k++) {
				long j = i0 + k - (NT / 2 - 1);
				j %= r->n; if (j < 0) j += r->n;
				ar += hp[p][k] * r->iq[2 * j];
				ai += hp[p][k] * r->iq[2 * j + 1];
			}
			double ph = 2 * M_PI * fmod((r->f_lo - ft) * t, 1.0), c = cos(ph), s = sin(ph);
			yr = 16 * (ar * c - ai * s);
			yi = 16 * (ar * s + ai * c);
		}
		/* white noise of the same level everywhere (σ 400 per component ≈ BOB recording noise ×16 — 579 in the ±0.45 MHz band): otherwise the edges
		 * of the recording band (±0.5 MHz from the Pluto LO) are "quieter" than empty channels and the scan finds false stations; when tuned to
		 * the recorded station (±50 kHz) no noise is added: RDS is checked on the recording as is (fm/c README §1) */
		if (!r || fabs(ft - r->f_sig) > 50e3) { yr += 400 * gauss(); yi += 400 * gauss(); }   /* on the station itself — the recording as is */
		long a = lround(yr), b = lround(yi);
		if (a > 32767 || a < -32768 || b > 32767 || b < -32768) sat = 1;
		o[2 * n] = (int16_t)(a > 32767 ? 32767 : a < -32768 ? -32768 : a);
		o[2 * n + 1] = (int16_t)(b > 32767 ? 32767 : b < -32768 ? -32768 : b);
	}
	uint64_t ts = (uint64_t)(t0 / 1e9 * sclk());
	fr[0] = 0x46; fr[1] = 0x23; fr[2] = 0x14; fr[3] = (uint8_t)((gap_next ? 0x40 : 0) | (sat ? 0x80 : 0));
	fr[4] = (uint8_t)no; fr[5] = (uint8_t)(no >> 8);
	for (int i = 0; i < 5; i++) fr[6 + i] = (uint8_t)(ts >> (8 * i));
	fr[11] = (uint8_t)r2; fr[12] = (uint8_t)s_; fr[13] = epoch; fr[14] = 0;
	uint8_t x = 0;
	for (int i = 0; i < 15; i++) x ^= fr[i];
	fr[15] = x;
	if (sat) sat_f = 1;
}

/* raw CH2 at fs_ch: local FM −25…−33 dBFS, DAB blocks as several tones, noise 1.2 codes (per the DDC study) */
static uint32_t rx_glitch_n;
uint32_t fake_rx_glitches(void) { return rx_glitch_n; }
static uint32_t rng;
static void gen_snap(uint8_t *fr)
{
	static const double fm[7] = { 88.2e6, 88.9e6, 91.5e6, 93.1e6, 96.3e6, 98.3e6, 101.3e6 };
	static const double lv[7] = { -30, -33, -25, -30, -33, -25, -30 };
	double fch = clk0 * 10.0 / 2.0;
	uint8_t *d = fr + 16;
	static double ph;
	/* V/div of CH2 (0x0304): 28 codes per division (per the FM analysis). Air is given in mV at the input: levels lv — dBFS at 5 mV/div;
	 * "strong antenna" (strong) — an extra station 98.3 MHz of 30 mV amplitude: at 5 mV/div — saturation (168 codes), at 10 — 84 codes */
	static const double vdiv_mv[12] = { 20000, 10000, 5000, 2000, 1000, 500, 200, 100, 50, 20, 10, 5 };
	double cpm = 28.0 / vdiv_mv[reg[0x0304] < 12 ? reg[0x0304] : 11];   /* codes per mV */
	double dc = ch2_dc();
	double tw = vt_ns / 1e9;                       /* wall time (interference) */
	static long prevc[4];
	for (int n = 0; n < 6128; n++) {
		double t = (double)n / fch + ph + lane_delay(n & 3), x = 1.2 * gauss();   /* place n mod 4 — its own delay */
		if (build < 3) {                           /* 0xF601/0xF602: places 4…7 — slots 4, 5, 6, 7 of the PCLK clock (fs/8) */
			static const double ch1_ofs[2] = { 0.3, -0.3 };
			t = ((double)(8 * (n / 4) + 4 + (n & 3))) / (2.0 * fch) + ph;
			if (!(n & 1)) {                        /* even sample — CH1: input empty, CH2 PWM and V/div do not affect it */
				long c1 = lround(129.2 + ch1_ofs[(n >> 1) & 1] + 0.65 * gauss());
				d[n] = (uint8_t)(c1 < 0 ? 0 : c1 > 255 ? 255 : c1);
				continue;
			}
		}
		x += cpm * hum_at(tw + (double)n / fch);
		if (offs_on)
			x += dc + lane_ofs[n & 7];
		for (int i = 0; i < 7 && !quiet; i++) x += cpm * (128 * pow(10, lv[i] / 20) * 5.0 / 28.0) * sin(2 * M_PI * fm[i] * t);
		for (int b = 0; b < 4 && !quiet; b++) x += cpm * (1.5 * 5.0 / 28.0) * sin(2 * M_PI * (190.0e6 + 0.3e6 * b) * t + b);
		if (strong)
			x += cpm * (strong > 1 ? (double)strong : 30.0) * sin(2 * M_PI * 98.3e6 * t + 0.3);   /* strong > 1 — amplitude, mV (zerosteep) */
		long c = lround(128 + x);
		if (build >= 3) {                          /* V5b: lane receive glitch at the 127 ↔ 128 crossing */
			int p = n & 3;
			long c0 = c;
			if (n >= 4 && rx_lane_bad(lane_of_place[p]) && ((prevc[p] < 128) != (c0 < 128))) {
				rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
				if (rng % 100u < 12u) { c = (rng >> 8) & 1 ? 0 : 255; rx_glitch_n++; }
			}
			prevc[p] = c0;
		}
		d[n] = (uint8_t)(c < 0 ? 0 : c > 255 ? 255 : c);
	}
	ph += 0.001;
	fr[0] = 0x46; fr[1] = 0x23; fr[2] = 0x15; fr[3] = 0;
	fr[4] = (uint8_t)snap_no; fr[5] = 0;
	uint64_t ts = (uint64_t)(vt_ns / 1e9 * sclk());
	for (int i = 0; i < 5; i++) fr[6 + i] = (uint8_t)(ts >> (8 * i));
	fr[11] = fr[12] = 0; fr[13] = epoch; fr[14] = 0;
	uint8_t x = 0;
	for (int i = 0; i < 15; i++) x ^= fr[i];
	fr[15] = x;
}

static int free_slot(void)
{
	for (int i = 0; i < NSL; i++) if (!sl_st[i]) return i;
	return -1;
}

static int oldest_ready(void)
{
	int b = -1;
	for (int i = 0; i < NSL; i++)
		if (sl_st[i] == 1 && (b < 0 || (int32_t)(sl_seq[i] - sl_seq[b]) < 0)) b = i;
	return b;
}

static void produce(uint64_t t)               /* block ready at time t */
{
	int s = free_slot();
	if (s < 0) {
		dropped_blocks++;
		gap_next = 1;
		ovf_f = 1;
	} else {
		gen_block(slot[s], blk, t - (uint64_t)(1532.0 * 1e9 / fo));
		gap_next = 0;
		sl_st[s] = 1;
		sl_seq[s] = seqc++;
	}
	blk++;
}

static double ts_ns(void) { return (3100.0 + 64.0) / sclk() * 1e9; }   /* output 3 100 clocks + tail 64 */

static void out_step(uint64_t t)               /* output: start if possible */
{
	if (busy || !pe1 || !csi || (out_reg & 0x0F) != 0x05 || reg[0x0A02] != 1 || reg[0x0A03] != 0 || t < pause_until)
		return;
	int s = oldest_ready();
	if (s < 0) return;
	busy = 1;
	busy_sl = s;
	busy_t0 = t;
	busy_end = t + (uint64_t)ts_ns();
}

static void out_done(void)
{
	busy = 0;
	frames_out++;
	host_ring_push(slot[busy_sl], 6144);
	sl_st[busy_sl] = 0;
	uint16_t pz = (uint16_t)(reg[0x0A30] | reg[0x0A31] << 8);
	pause_until = busy_end + (uint64_t)((pz + 32) / sclk() * 1e9);
}

/* ---------------------------------------------------------------- audio, 48 kHz clock */
static void aud_sample(uint64_t t)
{
	int32_t pv = v;
	uint32_t fill = qh - qt;
	switch (ast) {
	case A_OFF:
		v = 0;
		if (en && fill >= resume) ast = A_PLAY;
		break;
	case A_PLAY:
		if (!en) { ast = A_OFFING; break; }
		if (t - t_lastw > 100000000ull) { ast = A_OFFING; en = 0; wd_flag = 1; reg[0x0900] &= ~1; break; }
		if (fill) { v = q[qt++ % 2048]; played++; }
		else { ast = A_UNDER; c_und++; if (lg) fprintf(lg, "%12.3f ms  AUDIO UNDERRUN (queue empty while playing)\n", t / 1e6); }
		break;
	case A_UNDER:
		if (!en) { ast = A_OFFING; break; }
		if (t - t_lastw > 100000000ull) { ast = A_OFFING; en = 0; wd_flag = 1; break; }
		if (v) v -= (v > 0 ? 1 : -1) * ((abs(v) >> 6) > 1 ? (abs(v) >> 6) : 1);
		if (fill >= resume) ast = A_PLAY;
		break;
	case A_OFFING:
		if (v) v -= (v > 0 ? 1 : -1) * ((abs(v) >> 9) > 1 ? (abs(v) >> 9) : 1);
		if (!v) ast = A_OFF;
		break;
	}
	if (v > 3000 || v < -3000) fake_viol("V9 DAC code 0x2000%+d outside +-3000", v);
	if (ast != A_PLAY && abs(v - pv) > max_step_off) max_step_off = abs(v - pv);
}

void fake_run_to(uint64_t t)
{
	for (;;) {
		uint64_t te = t;
		int ev = 0;
		if (run && next_blk_t <= te) { te = next_blk_t; ev = 1; }
		if (busy && busy_end <= te) { te = busy_end; ev = 2; }
		if (t_aud <= te) { te = t_aud; ev = 3; }
		if (!ev) break;
		if (ev == 1) { produce(te); next_blk_t = t_start + (uint64_t)((double)(blk + 1) * 1532.0 * 1e9 / fo); }
		else if (ev == 2) out_done();
		else { aud_sample(te); t_aud += NS / 48000; }
		out_step(te);
	}
	out_step(t);
}

/* ---------------------------------------------------------------- bus */
void fake_pe1(int on)
{
	fake_run_to(vt_ns);
	int streaming = run && (out_reg & 1) && ring_on;
	if (pe1 && !on) {
		if (busy) {                             /* abort: the truncated frame goes to CSI, the slot stays, the frame is resent */
			double fr = (double)(vt_ns - busy_t0) / ts_ns();
			if (fr > 0.01 && fr < 1) {
				static uint8_t tr[6144];
				memcpy(tr, slot[busy_sl], 6144);
				memset(tr + (int)(16 + fr * 6128), 0xEE, 6144 - (int)(16 + fr * 6128));
				host_ring_push(tr, 6144);
			}
			busy = 0;
			aborts++;
			uint16_t pz = (uint16_t)(reg[0x0A30] | reg[0x0A31] << 8);
			pause_until = vt_ns + (uint64_t)((pz + 32) / sclk() * 1e9);
		}
		if (streaming) { p_fall = vt_ns; p_cmd = 0; p_meas = 1; }
	}
	if (!pe1 && on && p_meas) {
		uint64_t d = vt_ns - p_fall;
		p_meas = 0;
		if (!p_cmd) {
			if (d > p_max) p_max = d;
			if (d > 3000000ull) { p_over++; fake_viol("V8 PE1 pause %.2f ms > 3 ms while streaming FM", d / 1e6); }
		}
	}
	pe1 = on;
	out_step(vt_ns);
}
void fake_csi(int on) { fake_run_to(vt_ns); csi = on; }
void fake_ring(int on) { fake_run_to(vt_ns); ring_on = on; if (!on) p_meas = 0; }

void fake_clk0(uint32_t hz)
{
	fake_run_to(vt_ns);
	if ((out_reg & 1) || pe1) fake_viol("V5 CLK0 changed with output on (0x0A00=%02X PE1=%d)", out_reg, pe1);
	if (hz > 85500000u && hz < 94500000u) fake_viol("V11 CLK0 %u Hz: no receive (lane) settings between 850 and 950 MS/s", hz);
	if (hz > 95000000u || hz < 80000000u || hz > reg[0x33] * 1000000u) fake_viol("V5 CLK0 %u Hz outside 80..95 MHz / 0x0033", hz);
	clk0_changes_model++;
	if (!en)
		clk_since_off = 1;
	{   /* V2: change rate — the shortest interval and the largest number of changes in any 2 s */
		static uint64_t th[64];
		static uint32_t tn;
		uint32_t k = 1;
		if (tn && vt_ns - th[(tn - 1) % 64] < ck_min_gap) ck_min_gap = vt_ns - th[(tn - 1) % 64];
		for (uint32_t i = tn; i > 0 && tn - i < 63 && vt_ns - th[(i - 1) % 64] < 2000000000ull; i--) k++;
		if (k > ck_max2s) ck_max2s = k;
		th[tn++ % 64] = vt_ns;
	}
	if (run) { run = 0; mode_err = 1; }
	clk0 = hz;
	clk_up_t = vt_ns + 1500000ull;              /* 1.5 ms without a clock, then start */
	launches = (uint8_t)(launches + 1);
	if (lg) fprintf(lg, "%12.3f ms  CLK0 %u Hz (fs %.1f MS/s)\n", vt_ns / 1e6, hz, hz / 1e5);
}

void fake_clk1(uint32_t hz)
{
	fake_run_to(vt_ns);
	if (clk1_n) fake_viol("V4 CLK1 set a second time");
	if (hz != 192000u) fake_viol("V4 CLK1 %u Hz, not 192 kHz", hz);
	if ((out_reg & 1) || run || ast != A_OFF || en || pe1 || ring_on)
		fake_viol("V4 CLK1 while streaming/playing (0x0A00=%02X run=%d audio=%d en=%d PE1=%d ring=%d)", out_reg, run, ast, en, pe1, ring_on);
	clk1 = hz;
	clk1_n++;
	t_aud = vt_ns + NS / 48000;
	if (lg) fprintf(lg, "%12.3f ms  CLK1 %u Hz\n", vt_ns / 1e6, hz);
}

/* largest |sample| of the last 48 written to the audio queue (rule V3 looks at the same ones) */
int fake_last_audio_peak(void)
{
	int m = 0;
	for (uint32_t k = 0; k < 48 && k < nlastw; k++) if (abs(lastw[k]) > m) m = abs(lastw[k]);
	return m;
}

void fake_unmute_token(void) { token = 1; token_t = vt_ns; if (en) session_on = 0; }

static int writable(uint16_t a)
{
	return a == 0x0100 || a == 0x0101 || a == 0x0103 || a == 0x0130 || a == 0x0104 || a == 0x0107 || (a >= 0x0304 && a <= 0x0306) || a == 0x0308 || (a >= 0x0500 && a <= 0x050B) ||
	       (a >= 0x0512 && a <= 0x051F) || a == 0x0550 || a == 0x0900 || a == 0x090C || a == 0x090D || a == 0x0A00 ||
	       a == 0x0A02 || a == 0x0A03 || a == 0x0A30 || a == 0x0A31 || (a >= 0x1000 && a <= 0x1FFF) || a == 0x0312 || a == 0x0313;
}

int fake_read(uint16_t a, uint8_t *d, uint32_t n)
{
	fake_run_to(vt_ns);
	for (uint32_t i = 0; i < n; i++, a++) {
		uint8_t x = reg[a];
		uint32_t fill = qh - qt;
		switch (a) {
		case 0x0040: x = vt_ns >= clk_up_t ? 3 : 0; break;
		case 0x0106: x = 0; break;                      /* 0x0104 step queue empty (a step executes immediately) */
		case 0x0108: case 0x0109: case 0x010A: case 0x010B: case 0x010C: case 0x010D: case 0x010E: case 0x010F:
			x = place_lane[a - 0x0108]; break;
		case 0x0110: case 0x0111: case 0x0112: case 0x0113: case 0x0114: case 0x0115: case 0x0116: case 0x0117:
			x = dpos[a - 0x0110]; break;
		case 0x0118: case 0x0119: case 0x011A: case 0x011B: case 0x011C: case 0x011D: case 0x011E: case 0x011F:
			x = lpos[a - 0x0118]; break;
		case 0x0041: x = vt_ns >= clk_up_t ? launches & 15 : (launches - 1) & 15; break;
		case 0x0500: x = (uint8_t)(run | mode_err << 1 | sat_f << 2 | ovf_f << 3 | (reg[0x0107] & 1) << 4); break;
		case 0x0546: x = epoch; break;
		case 0x0550: x = reg[0x0550]; break;
		case 0x0604: x = (uint8_t)dropped_blocks; break;
		case 0x0900: x = (uint8_t)en; break;
		case 0x0901: x = (uint8_t)((ast != A_OFF) | (ast == A_UNDER) << 2 | wd_flag << 3 | (clk1 ? 1 : 0) << 4 |
		                           ((ast == A_OFFING || ast == A_UNDER) && v) << 5); break;
		case 0x0902: x = (uint8_t)fill; break;
		case 0x0903: x = (uint8_t)(fill >> 8); break;
		case 0x0904: x = (uint8_t)(c_und > 255 ? 255 : c_und); break;
		case 0x0906: x = (uint8_t)(c_drop > 255 ? 255 : c_drop); break;
		case 0x0908: x = (uint8_t)(c_clamp > 255 ? 255 : c_clamp); break;
		case 0x090A: case 0x090B: {
			uint32_t m = clk1 && vt_ns >= clk_up_t ? (uint32_t)(16.0 * sclk() / clk1 + 0.5) : 0xFFFF;
			x = (uint8_t)(a == 0x090A ? m : m >> 8);
			break;
		}
		case 0x090C: x = (uint8_t)resume; break;
		case 0x090D: x = (uint8_t)(resume >> 8); break;
		case 0x0A00: x = (uint8_t)out_reg; break;
		}
		d[i] = x;
	}
	return 0;
}

static void ddc_start(void)
{
	if (vt_ns - t_relay < 60000000ull && relay_n)
		fake_viol("V7 DDC START %.1f ms after a relay change (< 60 ms)", (vt_ns - t_relay) / 1e6);
	if (reg[0x0501] || !(reg[0x0107] & 1) || vt_ns < clk_up_t) { mode_err = 1; run = 0; return; }
	if (start_refuse) {                          /* scenario: START rejected (as MODE_ERR) — P-3 */
		start_refuse--;
		starts_refused++;
		mode_err = 1;
		run = 0;
		if (lg) fprintf(lg, "%12.3f ms  DDC START refused (model)\n", vt_ns / 1e6);
		return;
	}
	ftw = reg[0x0504] | reg[0x0505] << 8 | reg[0x0506] << 16 | (uint32_t)reg[0x0507] << 24;
	for (uint32_t k = 1; k <= 7; k++) {
		uint32_t kk = (uint32_t)(((uint64_t)k * ftw) & 0xFFFFFFFFu) >> 16;
		uint32_t got = reg[0x0510 + 2 * k] | reg[0x0511 + 2 * k] << 8;
		if (got != kk) fake_viol("K_%u = %04X, expected %04X for FTW %08X", k, got, kk, ftw);
	}
	r2 = reg[0x0502];
	s_ = reg[0x0503];
	{   /* FM — R2 48, S 20; DAB (R6) — R2 4…64, S by CIC gain (dab/pipe dp_s_for_r2: 2^S ≥ 4080·R2⁴/32767) */
		double g = 4080.0 * r2 * r2 * (double)r2 * r2 / 32767;
		uint32_t se = 0;
		while ((double)(1u << se) < g) se++;
		if (r2 < 4 || r2 > 64 || s_ != se) fake_viol("DDC: R2 %u S %u (expected S %u for this R2)", r2, s_, se);
	}
	fo = sclk() / r2;
	run = 1; mode_err = 0; sat_f = 0; ovf_f = 0;
	epoch++;
	blk = 0;
	t_start = vt_ns;
	next_blk_t = t_start + (uint64_t)(1532.0 * 1e9 / fo);
	for (int i = 0; i < NSL; i++) sl_st[i] = 0;  /* START clears the ring, aborts output (not counted) */
	busy = 0;
	gap_next = 0;
}

int fake_write(uint16_t a, const uint8_t *d, uint32_t n, int fast)
{
	fake_run_to(vt_ns);
	nwrites++;
	if (a >= 0x1000 && a <= 0x1FFF) {             /* sample port: pairs (low, high), applied on the odd byte */
		int16_t mn = 32767, mx = -32768;
		uint32_t ns = 0;
		if (a + n - 1 > 0x1FFF) fake_viol("V6 sample burst crosses 0x1FFF");
		for (uint32_t i = 0; i < n; i++) {
			uint16_t aa = (uint16_t)(a + i);
			if (!(aa & 1)) { lo_b = d[i]; continue; }
			int16_t s = (int16_t)(lo_b | d[i] << 8);
			ns++;
			if (s < mn) mn = s;
			if (s > mx) mx = s;
			if (s > 3000 || s < -3000) { c_clamp++; fake_viol("V2 audio sample %d outside +-3000", s); s = s > 0 ? 3000 : -3000; }
			if (qh - qt >= 2048) c_drop++;
			else q[qh++ % 2048] = s;
			lastw[nlastw++ % 48] = s;
			t_lastw = vt_ns;
		}
		if (lg) fprintf(lg, "%12.3f ms  W %04X  audio %u samples [%d..%d] fill %u%s\n", vt_ns / 1e6, a, ns, mn, mx, qh - qt,
		                fast ? " fast" : "");
		return 0;
	}
	if (a == 0x0103) {                               /* V5b: data line step port: byte {bit 7 later, 2:0 lane} */
		for (uint32_t i = 0; i < n; i++) {
			int l = d[i] & 7;
			if (d[i] & 0x78) fake_viol("V6 0x0103 byte %02X: reserved bits", d[i]);
			if (d[i] & 0x80) { if (dpos[l] < 127) dpos[l]++; } else if (dpos[l] > 0) dpos[l]--;
		}
		if (lg) fprintf(lg, "%12.3f ms  W 0103  %u steps; data delays %u %u %u %u\n", vt_ns / 1e6, n, dpos[4], dpos[5], dpos[6], dpos[7]);
		return 0;
	}
	if (a == 0x0104) {                               /* IODELAY step port: byte {bit 7 later, bit 3 ADC clock = 0, 2:0 line} */
		if (!img_have) { img_first = fake_image_dbc(101.3e6); img_have = 1; }
		for (uint32_t i = 0; i < n; i++) {
			int l = d[i] & 7;
			if (d[i] & 8) fake_viol("V6 0x0104 bit 3 = 1 (not the ADC clock line)");
			if (((d[i] & 0x80) != 0) ^ linvert) { if (lpos[l] < 127) lpos[l]++; } else if (lpos[l] > 0) lpos[l]--;
			lane_steps++;
		}
		if (lg) fprintf(lg, "%12.3f ms  W 0104  %u steps; positions %u %u %u %u; image 101.3 MHz %.1f dBc\n", vt_ns / 1e6, n,
		                lpos[4], lpos[5], lpos[6], lpos[7], fake_image_dbc(101.3e6));
		return 0;
	}
	if (lg) {
		fprintf(lg, "%12.3f ms  W %04X ", vt_ns / 1e6, a);
		for (uint32_t i = 0; i < n; i++) fprintf(lg, " %02X", d[i]);
		fprintf(lg, "\n");
	}
	if (kind != FK_RADIO) fake_viol("V6 write to a non-RADIO design: %04X", a);
	for (uint32_t i = 0; i < n; i++) {
		uint16_t aa = (uint16_t)(a + i);
		uint8_t x = d[i];
		if (!writable(aa)) { fake_viol("V6 write %04X = %02X not allowed", aa, x); continue; }
		if (p_meas && !p_cmd && (aa == 0x0500 || aa == 0x0550 || aa == 0x0A00)) {
			/* P-6: the pause before the first command is measured too — holding the bus before a command is not allowed */
			uint64_t d = vt_ns - p_fall;
			if (d > p_max) p_max = d;
			if (d > 3000000ull) { p_over++; fake_viol("V8 PE1 pause %.2f ms > 3 ms while streaming FM (before command %04X)", d / 1e6, aa); }
			p_cmd = 1;
		}
		if ((aa >= 0x0304 && aa <= 0x0306) || aa == 0x0308) {
			if (x != reg[aa]) {
				if (relay_n && vt_ns - t_relay < 200000000ull)
					fake_viol("V7 relay %04X changed %.1f ms after the previous (< 200 ms)", aa, (vt_ns - t_relay) / 1e6);
				t_relay = vt_ns;
				relay_n++;
				if (aa == 0x0304) snap_lose_next = 1;
			}
		}
		if (aa == 0x0313) {                      /* CH2 PWM: the high byte applies (s9_ana.v) */
			uint32_t v = (uint32_t)reg[0x0312] | (uint32_t)(x & 15) << 8;
			if (v < 200 || v > 3900) fake_viol("V11 CH2 position PWM %u outside 200..3900", v);
			if (vt_ns < pwm2_t) pwm2 = pwm2_new;
			pwm2_new = v;
			pwm2_t = vt_ns + 50000000ull;
			pwm2_writes++;
			if (lg) fprintf(lg, "%12.3f ms  CH2 PWM %u\n", vt_ns / 1e6, v);
		}
		if (aa == 0x0502) x = x < 4 ? 4 : x > 64 ? 64 : x;
		if (aa == 0x0500) {
			if (x & 4) { mode_err = sat_f = ovf_f = 0; dropped_blocks = 0; }
			if (x & 1) ddc_start();
			else if (x & 2) run = 0;
			continue;
		}
		if (aa == 0x0550) {
			int s = free_slot();
			if ((x & 1) && (snap_lose_every == 1 ? snap_lose_next : snap_lose_every && ++snap_req_n % snap_lose_every == 0)) {
				snap_lose_next = 0;
				reg[0x0550] = 2;                 /* P-4: snapshot accepted, but the frame was lost (did not arrive) */
				snaps_lost++;
				continue;
			}
			if ((x & 1) && !run && (reg[0x0107] & 1) && s >= 0) {
				gen_snap(slot[s]);
				sl_st[s] = 1;
				sl_seq[s] = seqc++;
				snap_no++;
				reg[0x0550] = 2;
			} else if (x & 1)
				reg[0x0550] = 4;
			continue;
		}
		if (aa == 0x0900) {
			if (x & 1) {
				en_count++;
				if (token && vt_ns - token_t <= 1000000000ull)
					session_on = 1;
				else if (session_on && clk_since_off)
					auto_on++;               /* RF-15: ON again after a clock change — the user's intent */
				else
					fake_viol("V1 0x0900 bit 0 = 1 without a user UNMUTE press");
				token = 0;
				clk_since_off = 0;
				if (!clk1) fake_viol("V4 audio on without CLK1");
				en = 1;
				wd_flag = 0;
				t_lastw = vt_ns;
			} else {
				if (en && (ast == A_PLAY || ast == A_UNDER)) {
					int mxl = 0;
					for (uint32_t k = 0; k < 48 && k < nlastw; k++) if (abs(lastw[k]) > mxl) mxl = abs(lastw[k]);
					if (mxl > 30) fake_viol("V3 output switched off without a ramp (last 48 samples up to %d codes)", mxl);
				}
				en = 0;
				if ((x & 2) && ast == A_OFF) qt = qh;
			}
			if (x & 4) c_und = c_drop = c_clamp = 0;
			reg[0x0900] = (uint8_t)en;
			continue;
		}
		if (aa == 0x090D) { resume = (uint16_t)((x & 15) << 8 | reg[0x090C]); continue; }
		if (aa == 0x0A00) { out_reg = x; reg[aa] = x; continue; }
		if (aa == 0x0130)
			for (int l = 0; l < 8; l++) lhome[l] = lpos[l];   /* V5b: end of receive setup — "home" clock positions */
		reg[aa] = x;
	}
	out_step(vt_ns);
	return 0;
}

void fake_exit_check(const char *path)
{
	fake_run_to(vt_ns + 40000000ull);
	vt_ns += 40000000ull;
	if (en || ast != A_OFF || v) fake_viol("V10 after %s: audio not off (en %d state %d v %d)", path, en, ast, v);
	if (out_reg & 1) fake_viol("V10 after %s: frame output on", path);
	if (run) fake_viol("V10 after %s: DDC running", path);
	if (lg) fprintf(lg, "%12.3f ms  EXIT CHECK %s: audio %s, 0x0A00 %02X, DDC %s\n", vt_ns / 1e6, path, en || ast ? "ON" : "off",
	                out_reg, run ? "run" : "stop");
}

void fake_report(FILE *f)
{
	fprintf(f, "FPGA model: blocks delivered %u, dropped by the FPGA ring %u, PE1 output aborts %u, epochs %u, snapshots %u\n",
	        frames_out, dropped_blocks, aborts, epoch, snap_no);
	fprintf(f, "  audio: samples played %llu, 0x0900 enables %llu, underruns %u, dropped %u, clamped %u; largest output step outside play %d codes\n",
	        (unsigned long long)played, (unsigned long long)en_count, c_und, c_drop, c_clamp, max_step_off);
	fprintf(f, "  PE1 pauses while streaming (no commands): longest %.3f ms, > 3 ms: %u; relay changes %llu; CLK1 set %u times; register writes %llu\n",
	        p_max / 1e6, p_over, (unsigned long long)relay_n, clk1_n, (unsigned long long)nwrites);
	img0 = fake_image_dbc(101.3e6);
	fprintf(f, "  CH2 lanes: 0x0104 steps %u, positions %u %u %u %u; image 101.3 MHz: before calibration %.1f dBc, now %.1f dBc\n",
	        lane_steps, lpos[4], lpos[5], lpos[6], lpos[7], img_have ? img_first : img0, img0);
	fprintf(f, "  violations: %d\n", nviol);
	for (int i = 0; i < nviol && i < 8; i++) fprintf(f, "    %s\n", vlast[i]);
}

int32_t fake_dac(void) { return v; }            /* current DAC code − 0x2000 */
