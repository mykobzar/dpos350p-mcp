/* RADIO, R6, PC only: model of the "radio layer + RADIO FPGA design" for DAB mode (dabmode/) on virtual time.
 *  - rfd_*: the dabm.h contract as radio/rf_ctl.c must fulfil it: CLK0 change only for a different nominal fs (budget,
 *    "change storm" ≤ 5 per 2 s), ACHIEVED fs ≠ nominal (as ms5351 on the device: 950 000 000 → 949 999 970), START → new
 *    epoch, frames of kind 4 (per the R1 frame format) with numbers and tags, CSI ring of 64 slots (overflow → block lost, gap in numbers);
 *  - IQ: Pluto 7B recording (2.048 MS/s) → DDC output Fo = fs_true/(16·R2), fs_true = fs_ach·(1 + 10 ppm) (device crystal drift:
 *    clock and frequency shift −f·ppm), polyphase FIR 24 × 256; other blocks — white noise (empty air);
 *  - audio: registers 0x0900/0901/0902/090A, PWM 0x0314/0316, port 0x1000 — for the REAL radio/rf_aud.c (the same path as
 *    FM): queue of 2 048 at a 48 kHz clock, OFF/PLAY/UNDER/OFFING, watchdog 100 ms, and checks
 *      V1 0x0900 bit 0 = 1 without an UNMUTE press; V2 sample outside ±3000; V3 switch-off without ramp-down; V9 code outside 0x2000 ± 3000;
 *      V4 clock change while audio is on; V5 fs off the grid/limit, change storm; V8 PE1 pause (audio series) > 400 µs (DAB). */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fake_dab.h"

#define NS 1000000000ull
uint64_t vt_ns;
static FILE *lg;
static int nviol;
static char vtxt[8][200];

void fk_viol(const char *fmt, ...)
{
	char b[200];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(b, sizeof b, fmt, ap);
	va_end(ap);
	if (nviol < 8)
		snprintf(vtxt[nviol], sizeof vtxt[0], "%s", b);
	nviol++;
	if (lg)
		fprintf(lg, "%12.3f ms  VIOLATION %s\n", vt_ns / 1e6, b);
	fprintf(stderr, "VIOLATION %s\n", b);
}
int fk_violations(void) { return nviol; }
const char *fk_viol_text(int i) { return i < 8 ? vtxt[i] : ""; }

/* ---------------------------------------------------------------- recording */
static int16_t *rec;
static long rec_n;
static double rec_gain = 1;
#define PH 256
#define NT 24
static float hp[PH + 1][NT];

static double bi0(double x)
{
	double s = 1, t = 1;
	for (int k = 1; k < 40; k++) { t *= x * x / 4 / ((double)k * k); s += t; }
	return s;
}

int fk_load(const char *cs16, double rms)
{
	FILE *f = fopen(cs16, "rb");
	if (!f) { perror(cs16); return -1; }
	fseek(f, 0, SEEK_END);
	rec_n = ftell(f) / 4;
	fseek(f, 0, SEEK_SET);
	rec = malloc((size_t)rec_n * 4);
	if (fread(rec, 4, (size_t)rec_n, f) != (size_t)rec_n) { fclose(f); return -1; }
	fclose(f);
	double ms = 0;
	for (long i = 0; i < 2048000 && i < rec_n; i++) ms += (double)rec[2 * i] * rec[2 * i] + (double)rec[2 * i + 1] * rec[2 * i + 1];
	rec_gain = rms / sqrt(ms / (rec_n < 2048000 ? rec_n : 2048000) / 2);
	double fc = 0.46, beta = 7.0;              /* cutoff 0.46 × 2.048 = 0.94 MHz (block ±0.768) */
	for (int p = 0; p <= PH; p++) {
		double mu = (double)p / PH, s = 0;
		for (int k = 0; k < NT; k++) {
			double t = k - (NT / 2 - 1) - mu, u = t / (NT / 2);
			double w = fabs(u) < 1 ? bi0(beta * sqrt(1 - u * u)) / bi0(beta) : 0;
			double h = (fabs(t) < 1e-12 ? 2 * fc : sin(2 * M_PI * fc * t) / (M_PI * t)) * w;
			hp[p][k] = (float)h;
			s += h;
		}
		for (int k = 0; k < NT; k++) hp[p][k] = (float)(hp[p][k] / s * rec_gain);
	}
	return 0;
}

/* ---------------------------------------------------------------- radio layer (rfd_*) */
#define FS_MAX 950000000u                  /* 0x0033 = 95 MHz, RF-11 */
#define EPS_PPM 10.0                       /* device crystal drift (ADC clock and NCO) */
static uint32_t cur_nom, cur_ach, clk_changes, clk_hist[5], clk_hi;
static int streaming, stopped_err;
static uint64_t t_ready, t_start;
static uint32_t f_tune, r2, s_, blk_next;
static uint8_t epoch;
static double fo_true;
static uint16_t no;
static int rec_on;                         /* tuned to the recording's block */
static uint32_t rng = 0x12345678u;
/* CSI ring */
#define CSI_SLOTS 64
static uint8_t csi[CSI_SLOTS][6144];
static int csi_n, csi_h, csi_max;
static uint32_t csi_lost, frames_out, gap_flag;
static uint64_t pause_max_ns;
uint32_t fk_ring_max(void) { return (uint32_t)csi_max; }
uint32_t fk_ring_lost(void) { return csi_lost; }
uint32_t fk_frames(void) { return frames_out; }
uint32_t fk_fs_ach(void) { return cur_ach; }
uint32_t fk_fs_nom(void) { return cur_nom; }
uint64_t fk_pause_max_ns(void) { return pause_max_ns; }
void fk_log(FILE *f) { lg = f; }

static uint32_t achieved(uint32_t nom)   /* PLL divider: as in V1 (950 000 000 → 949 999 970) */
{
	return nom - (uint32_t)((uint64_t)nom * 30u / 950000000u);
}

uint32_t rfd_fs_max(void) { return FS_MAX; }
uint32_t rfd_clk_changes(void) { return clk_changes; }

int rfd_tune(uint32_t f_hz, uint32_t fs_nom, uint32_t r2_, uint32_t s)
{
	if (fs_nom % 500000u || fs_nom < 800000000u || fs_nom > FS_MAX) {
		fk_viol("V5 fs %u: not on the 0.5 MS/s grid or outside 800..min(0x0033,950)", fs_nom);
		return -1;
	}
	if (r2_ < 4 || r2_ > 64 || s > 31) { fk_viol("V5 DDC R2 %u S %u invalid", r2_, s); return -1; }
	if ((double)fs_nom / (16.0 * r2_) > 4.45e6 + 1) fk_viol("V5 R2 %u at fs %u: Fo > 4.45 MS/s", r2_, fs_nom);
	streaming = 0;
	uint64_t busy = 100000;                            /* DDC: FTW, K, START ≈ 0.1 ms */
	if (fs_nom != cur_nom) {
		if (clk_hi >= 5 && (uint32_t)(vt_ns / 1000000u) - clk_hist[clk_hi % 5] < 2000u) {
			fk_viol("V5 clock change storm: 5 CLK0 changes within 2 s");
			stopped_err = 1;
			return -5;
		}
		clk_hist[clk_hi++ % 5] = (uint32_t)(vt_ns / 1000000u);
		if (!fk_audio_is_off()) {
			fk_viol("V4 CLK0 change requested with audio output on (layer must mute first, R1 3.4)");
			rf_aud_stop_now();
		}
		cur_nom = fs_nom;
		cur_ach = achieved(fs_nom);
		clk_changes++;
		busy += 13000000;                              /* clock start 1.5 ms + settled 10 ms + margin */
		if (lg) fprintf(lg, "%12.3f ms  CLK0 fs nominal %u, achieved %u\n", vt_ns / 1e6, cur_nom, cur_ach);
	}
	f_tune = f_hz;
	r2 = r2_;
	s_ = s;
	epoch++;
	no = 0;
	blk_next = 0;
	csi_n = 0;
	t_ready = vt_ns + busy;
	t_start = t_ready;
	fo_true = cur_ach * (1.0 + EPS_PPM * 1e-6) / (16.0 * r2);
	rec_on = fabs((double)f_hz - 190640000.0) < 100000.0;
	streaming = 1;
	if (lg) fprintf(lg, "%12.3f ms  TUNE %.3f MHz R2 %u S %u epoch %u (%s)\n", vt_ns / 1e6, f_hz / 1e6, r2, s, epoch,
	                rec_on ? "recording 7B" : "noise");
	return 0;
}

int rfd_state(uint32_t *fs_ach)
{
	if (stopped_err)
		return -1;
	if (!streaming || vt_ns < t_ready)
		return 0;
	*fs_ach = cur_ach;
	return 1;
}

void rfd_stop(void) { streaming = 0; csi_n = 0; }

static float gauss(void)
{
	float s = 0;
	for (int i = 0; i < 4; i++) {
		rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
		s += (float)(rng & 0xFFFF) / 65536.0f - 0.5f;
	}
	return s * 1.732f;
}

static void gen_block(uint8_t *fr, uint32_t b)
{
	int16_t *o = (int16_t *)(fr + 16);
	double ratio = 2048000.0 / fo_true, w = -2 * M_PI * (double)f_tune * EPS_PPM * 1e-6 / fo_true;
	int sat = 0;
	for (int n = 0; n < 1532; n++) {
		double m = (double)b * 1532 + n, yr, yi;
		if (rec_on) {
			double pos = m * ratio;
			long i0 = (long)floor(pos);
			int p = (int)((pos - i0) * PH + 0.5);
			float ar = 0, ai = 0;
			const float *h = hp[p];
			for (int k = 0; k < NT; k++) {
				long j = (i0 + k - (NT / 2 - 1)) % rec_n;
				if (j < 0) j += rec_n;
				ar += h[k] * rec[2 * j];
				ai += h[k] * rec[2 * j + 1];
			}
			double ph = fmod(w * m, 2 * M_PI), c = cos(ph), sn = sin(ph);
			yr = ar * c - ai * sn;
			yi = ar * sn + ai * c;
		} else {
			yr = 30 * gauss();
			yi = 30 * gauss();
		}
		long a = lround(yr), q = lround(yi);
		if (a > 32767 || a < -32768 || q > 32767 || q < -32768) sat = 1;
		o[2 * n] = (int16_t)(a > 32767 ? 32767 : a < -32768 ? -32768 : a);
		o[2 * n + 1] = (int16_t)(q > 32767 ? 32767 : q < -32768 ? -32768 : q);
	}
	uint64_t ts = (uint64_t)((double)t_start * 1e-9 * cur_ach / 16.0) + (uint64_t)b * 1532u * r2;
	fr[0] = 0x46; fr[1] = 0x23; fr[2] = 0x14; fr[3] = (uint8_t)((gap_flag ? 0x40 : 0) | (sat ? 0x80 : 0));
	fr[4] = (uint8_t)b; fr[5] = (uint8_t)(b >> 8);
	for (int i = 0; i < 5; i++) fr[6 + i] = (uint8_t)(ts >> (8 * i));
	fr[11] = (uint8_t)r2; fr[12] = (uint8_t)s_; fr[13] = epoch; fr[14] = 0;
	uint8_t x = 0;
	for (int i = 0; i < 15; i++) x ^= fr[i];
	fr[15] = x;
}

void rfd_poll(void)
{
	if (!streaming || vt_ns < t_ready)
		return;
	/* blocks ready by vt (block b is ready at t_start + (b + 1)·1532/Fo) — into the CSI ring; no room — block lost */
	for (;;) {
		uint64_t tb = t_start + (uint64_t)((blk_next + 1.0) * 1532.0 * 1e9 / fo_true);
		if (tb > vt_ns)
			break;
		if (csi_n >= CSI_SLOTS) {
			csi_lost++;
			gap_flag = 1;
		} else {
			gen_block(csi[(csi_h + csi_n) % CSI_SLOTS], blk_next);
			gap_flag = 0;
			csi_n++;
			if (csi_n > csi_max) csi_max = csi_n;
		}
		blk_next++;
	}
	/* as drain() in rf_ctl.c: ≤ 48 frames per pass */
	for (int k = 0; k < 48 && csi_n; k++) {
		const uint8_t *fr = csi[csi_h];
		csi_h = (csi_h + 1) % CSI_SLOTS;
		csi_n--;
		frames_out++;
		dabm_frame(fr, 6144);
	}
}

/* ---------------------------------------------------------------- audio: registers for radio/rf_aud.c */
enum { A_OFF, A_PLAY, A_UNDER, A_OFFING };
static int ast, en, wd_flag, token;
static uint64_t token_t, t_aud, t_lastw, en_t;
static int16_t q[2048];
static uint32_t qh, qt, c_und, under_after_start, played, en_count, writes_port;
static int32_t v, lastw[48];
static uint32_t nlastw;
static int16_t vmin = 32767, vmax = -32768;
static FILE *wav;
static uint32_t wav_n;
static uint64_t first_play_t;

void fk_unmute_token(void) { token = 1; token_t = vt_ns; }
int fk_audio_is_off(void) { return !en && ast == A_OFF; }
uint32_t fk_underruns(void) { return under_after_start; }
uint32_t fk_played(void) { return played; }
uint32_t fk_en_count(void) { return en_count; }
uint32_t fk_port_writes(void) { return writes_port; }
void fk_vrange(int *mn, int *mx) { *mn = vmin; *mx = vmax; }
uint64_t fk_first_play(void) { return first_play_t; }
void fk_wav(FILE *f) { wav = f; }
uint32_t fk_wav_n(void) { return wav_n; }

static void aud_sample(void)
{
	int32_t pv = v;
	uint32_t fill = qh - qt;
	switch (ast) {
	case A_OFF:
		v = 0;
		if (en && fill >= 240) { ast = A_PLAY; if (!first_play_t) first_play_t = vt_ns; }
		break;
	case A_PLAY:
		if (!en) { ast = A_OFFING; break; }
		if (t_aud - t_lastw > 100000000ull) { ast = A_OFFING; en = 0; wd_flag = 1; break; }
		if (fill) { v = q[qt++ % 2048]; played++; }
		else {
			ast = A_UNDER;
			c_und++;
			under_after_start++;
			if (lg) fprintf(lg, "%12.3f ms  AUDIO UNDERRUN\n", t_aud / 1e6);
		}
		break;
	case A_UNDER:
		if (!en) { ast = A_OFFING; break; }
		if (t_aud - t_lastw > 100000000ull) { ast = A_OFFING; en = 0; wd_flag = 1; break; }
		if (v) v -= (v > 0 ? 1 : -1) * ((abs(v) >> 6) > 1 ? (abs(v) >> 6) : 1);
		if (fill >= 240) ast = A_PLAY;
		break;
	case A_OFFING:
		if (v) v -= (v > 0 ? 1 : -1) * ((abs(v) >> 9) > 1 ? (abs(v) >> 9) : 1);
		if (!v) ast = A_OFF;
		break;
	}
	if (v > 3000 || v < -3000) fk_viol("V9 DAC code 0x2000%+d outside +-3000", v);
	if (wav && ast != A_OFF) { int16_t s = (int16_t)(v * 10); fwrite(&s, 2, 1, wav); wav_n++; }
	(void)pv;
}

static void aud_run(void)
{
	while (t_aud + NS / 48000 <= vt_ns) {
		t_aud += NS / 48000;
		aud_sample();
	}
}

void vt_advance(uint64_t ns) { vt_ns += ns; aud_run(); }

static int rd(uint16_t a)
{
	aud_run();
	uint32_t fill = qh - qt;
	switch (a) {
	case 0x0900: return en;
	case 0x0901: return (ast != A_OFF) | (ast == A_UNDER) << 2 | wd_flag << 3 | 1 << 4 | ((ast == A_OFFING || ast == A_UNDER) && v) << 5;
	case 0x0902: return (int)(fill & 255);
	case 0x0903: return (int)(fill >> 8);
	case 0x090A: return 16 * 59375 / 1000 & 255;          /* not needed by rf_aud */
	case 0x0314: return 2626 & 255;
	case 0x0315: return 2626 >> 8;
	case 0x0316: return 3990 & 255;
	case 0x0317: return 3990 >> 8;
	case 0x0040: return 3;
	default: return 0;
	}
}

int rf_r8(u16 a) { vt_advance(2000); return rd(a); }
int rf_r16(u16 a) { vt_advance(3000); return rd(a) | rd((u16)(a + 1)) << 8; }
int rf_r(u16 a, u8 *d, u32 n) { for (u32 i = 0; i < n; i++) d[i] = (u8)rd((u16)(a + i)); vt_advance(2000 + 100 * n); return 0; }
int rf_clk_ok(void) { return 1; }
void rf_bus_resume(void) {}
void rf_stream_want(int on) { (void)on; }

static void w8(u16 a, u8 x)
{
	aud_run();
	if (lg) fprintf(lg, "%12.3f ms  W %04X %02X\n", vt_ns / 1e6, a, x);
	if (a != 0x0900) { fk_viol("V6 write %04X = %02X outside the audio path", a, x); return; }
	if (x & 1) {
		en_count++;
		if (!token || vt_ns - token_t > NS) fk_viol("V1 0x0900 bit 0 = 1 without a user UNMUTE press");
		token = 0;
		en = 1;
		en_t = vt_ns;
		wd_flag = 0;
		t_lastw = vt_ns;
	} else {
		if (en && (ast == A_PLAY || ast == A_UNDER)) {
			int32_t mx = 0;
			for (uint32_t k = 0; k < 48 && k < nlastw; k++) if (abs(lastw[k]) > mx) mx = abs(lastw[k]);
			if (mx > 30) fk_viol("V3 output switched off without a ramp (last 48 samples up to %d codes)", mx);
		}
		en = 0;
		if ((x & 2) && ast == A_OFF) qt = qh;
	}
}

int rf_w8(u16 a, u8 x) { vt_advance(2000); w8(a, x); return 0; }
int rf_w(u16 a, const u8 *d, u32 n) { for (u32 i = 0; i < n; i++) rf_w8((u16)(a + i), d[i]); return 0; }

int rf_wfast(u16 a, const u8 *d, u32 n)
{
	uint64_t dur = 5000 + (uint64_t)n * 102;           /* 102 ns per byte (per the R1 frame format) + PE1 fall */
	if (dur > pause_max_ns) pause_max_ns = dur;
	if (dur > 400000) fk_viol("V8 PE1 pause %.0f us > 400 us (DAB)", dur / 1e3);
	vt_advance(dur);
	if (a < 0x1000 || a + n - 1 > 0x1FFF) { fk_viol("V6 fast write %04X outside the sample port", a); return -1; }
	writes_port++;
	for (u32 i = 0; i + 1 < n; i += 2) {
		int16_t s = (int16_t)(d[i] | d[i + 1] << 8);
		if (s > 3000 || s < -3000) fk_viol("V2 audio sample %d outside +-3000", s);
		if (s < vmin) vmin = s;
		if (s > vmax) vmax = s;
		if (qh - qt < 2048) q[qh++ % 2048] = s;
		lastw[nlastw++ % 48] = s;
	}
	t_lastw = vt_ns;
	return 0;
}

void fk_exit_check(const char *path)
{
	vt_advance(40000000ull);
	if (en || ast != A_OFF || v) fk_viol("V10 after %s: audio not off (en %d state %d v %d)", path, en, ast, v);
	if (streaming) fk_viol("V10 after %s: stream still on", path);
}

void fk_reset_audio_checks(void) { under_after_start = 0; }

/* V6: dabm.c writes the scan block result to the link log and reports the ensemble frequency offset to the radio layer (reference correction) —
 * there is no radio layer or link here: the log goes to the output, the observation is only counted */
#include <stdio.h>
static unsigned ref_obs_n;
void rf_ref_obs(uint32_t f_hz, int32_t off_hz, int dab) { (void)f_hz; (void)off_hz; (void)dab; ref_obs_n++; }
void link_log(const char *s) { printf("LOG: %s\n", s); }
