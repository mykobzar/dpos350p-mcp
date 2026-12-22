/* ---- LCR meter view (dpos350p/docs/29_lcr_meter.md, step L2): own layout in the scope area over the firmware, like the protocol
 * analyzer (decview.c). Circuit: GEN → Rref → part → GND; A = CH1 (generator output), B = CH2 (between Rref and the part); both
 * probes 10X. The view sets the instrument up itself (sine, both channels DC 10X, a timebase of ≥ 10 periods, V/div by the signal)
 * and on every new record computes the phasors of A and B (integer DFT at the generator frequency, refined from A, over a whole
 * number of periods), Z = Rref · B / (A − B) and what follows: R, X, C or L, ESR / Rp, D, Q. Text in English.
 * Built as /apps/LCR.BIN: mcp10.c with -DAPP_LCR. */
#define VIEW_LABEL "LCR"
#include "viewcore.c"

#define C_BIG    0xffffff
#define C_HOLD   0xffd040
#define LS_Y     48                      /* status strip */
#define LS_H     20
#define BIG_Y    76                      /* big reading */
#define BIG_H    86
#define SEC_X    560                     /* secondary values */
#define MG_Y     262                     /* mini graph */
#define MG_H     80
#define BTN_ROW1 350                     /* kind / model / hold / LCR */
#define BTN_ROW2 384                     /* frequency / Rref */
#define TAB_Y    420
#define HINT_Y   454

static u8 lcr_view, lcr_kind, lcr_model, lcr_fi = 1, lcr_ri = 2, lcr_hold, lcr_tab;
static u32 lcr_seq = 1, lcr_meas, lcr_fed, lcr_setup_ms, lcr_need_setup = 1, lcr_custom_mohm;
static const u32 lcr_freq[5] = { 100, 1000, 10000, 100000, 1000000 };
static const u32 lcr_rref[5] = { 10, 100, 1000, 10000, 100000 };
static const char *const kind_name[5] = { "Auto", "R", "C", "L", "Z" };
static const char *const tab_name_l[4] = { "Meter", "Sweep", "Cal", "Wiring" };

/* last result (double: soft-float, a few operations per record); z_re / z_im — raw, sm_* — calibrated and smoothed */
static double z_re, z_im, a_amp, b_amp, f_meas, err_rel, sm_re, sm_im;
static u8 res_valid, res_clip;
static u32 act_f = 1000;                         /* the frequency the instrument is set up for */

/* open / short calibration per Rref slot (0..4 the series, 5 a custom value) and standard frequency; in RAM only (no disk
 * writes): the PC can read and load it (LCR_DATA / LCR_CAL_SET) */
struct cal { u8 have;                            /* bit 0 open, bit 1 short, bit 2 open too high to measure (not needed) */
             double or_, oi, sr, si; };
static struct cal cal_tab[6][5];

/* jobs: frequency sweep, open / short calibration — a run over frequencies, one point per few stable records */
enum { J_NONE, J_SWEEP, J_OPEN, J_SHORT };
#define SW_N 25                                  /* 100 Hz … 1 MHz, 6 points per decade */
static u8 job, job_i, job_n, job_stable, job_got, job_seq_done = 1;
static u32 job_f[SW_N], job_t0;
static double job_re, job_im;
static u32 sw_f[SW_N];
static double sw_re[SW_N], sw_im[SW_N];
static u8 sw_ok[SW_N], sw_n, sw_mark = 0xff;

/* ---- maths without libm ---- */
static double d_sqrt(double x)
{
	double r = x > 1 ? x : 1;
	int i;
	if (x <= 0)
		return 0;
	for (i = 0; i < 60; i++)
		r = 0.5 * (r + x / r);
	return r;
}

static double d_atan2(double y, double x)        /* degrees; series with range reduction, ~1e-6 rad */
{
	double ax = x < 0 ? -x : x, ay = y < 0 ? -y : y, a, t, t2, s;
	int k, swap = ay > ax;
	if (ax == 0 && ay == 0)
		return 0;
	t = swap ? ax / ay : ay / ax;                /* 0..1 */
	a = 0;
	if (t > 0.4142135624) {                      /* atan t = π/4 + atan((t−1)/(t+1)) */
		a = 0.7853981634;
		t = (t - 1) / (t + 1);
	}
	t2 = t * t;
	s = t;
	for (k = 1; k < 30; k++) {
		t *= -t2;
		s += t / (2 * k + 1);
	}
	a += s;
	if (swap)
		a = 1.5707963268 - a;
	if (x < 0)
		a = 3.1415926536 - a;
	if (y < 0)
		a = -a;
	return a * 57.295779513;
}

static s16 sin_tab[1024];                        /* Q14 */

static void make_sin_tab(void)
{
	double c1 = 1, x = 6.283185307179586 / 1024, t = 1, s0 = 0, s1, cs;
	int k;
	for (k = 1; k < 12; k++) {                   /* cos(2π/1024) by its series */
		t *= -x * x / ((2 * k - 1) * (2 * k));
		c1 += t;
	}
	s1 = x - x * x * x / 6 + x * x * x * x * x / 120;
	sin_tab[0] = 0;
	cs = 2 * c1;
	for (k = 1; k < 1024; k++) {                 /* s[k+1] = 2 cos(x) s[k] − s[k−1] */
		double sn;
		sin_tab[k] = (s16)(s1 * 16384 + (s1 < 0 ? -0.5 : 0.5));
		sn = cs * s1 - s0;
		s0 = s1;
		s1 = sn;
	}
}

/* ---- the measurement ---- */
static u32 cur_freq(void) { return lcr_freq[lcr_fi]; }
static u32 cal_slot(void) { return lcr_custom_mohm ? 5 : lcr_ri; }
static double cur_rref(void) { return lcr_custom_mohm ? lcr_custom_mohm / 1000.0 : (double)lcr_rref[lcr_ri]; }

/* µV per sample unit (screen y × 64) of channel c */
static double uv_per_code(u32 c)
{
	return (double)(code_uv(c, 64 * 1000) - code_uv(c, 0)) / (64.0 * 1000);
}

/* frequency of A by its rising crossings of the mean (fractional positions) */
static double est_freq(const volatile u16 *v, u32 n, double fs, double f0, s32 mean)
{
	u32 i, cnt = 0;
	double first = 0, last = 0;
	for (i = 1; i < n; i++) {
		s32 a = (s32)v[i - 1] - mean, b = (s32)v[i] - mean;
		if (a < 0 && b >= 0) {
			double t = (i - 1) + (double)(-a) / (double)(b - a);
			if (!cnt)
				first = t;
			last = t;
			cnt++;
		}
	}
	if (cnt < 3)
		return f0;
	{
		double f = (cnt - 1) * fs / (last - first);
		return f > f0 * 0.95 && f < f0 * 1.05 ? f : f0;
	}
}

/* phasor (re, im) of samples at f over m samples, in sample units; peak amplitude */
static void dft(const volatile u16 *v, u32 m, double fs, double f, s32 mean, double *re, double *im)
{
	u32 i, acc = 0, inc = (u32)(f / fs * 4294967296.0);
	s64 sc = 0, ss = 0;
	for (i = 0; i < m; i++) {
		s32 x = (s32)v[i] - mean;
		u32 k = acc >> 22;
		sc += (s64)x * sin_tab[(k + 256) & 1023];
		ss += (s64)x * sin_tab[k];
		acc += inc;
	}
	*re = 2.0 * (double)sc / 16384.0 / m;
	*im = -2.0 * (double)ss / 16384.0 / m;
}

static s32 mean_of(const volatile u16 *v, u32 n, u32 *mn, u32 *mx)
{
	u32 i, lo = 0xffff, hi = 0;
	u64 s = 0;
	for (i = 0; i < n; i++) {
		u32 x = v[i];
		s += x;
		if (x < lo) lo = x;
		if (x > hi) hi = x;
	}
	*mn = lo;
	*mx = hi;
	return n ? (s32)(s / n) : 0;
}

/* Z = (Zm − Zs) / (1 − (Zm − Zs) / (Zo − Zs)); open and short taken at the nearest calibrated standard frequency and moved to f
 * by their physics: open ≈ a capacitance (its admittance's imaginary part ∝ f), short ≈ R + jωL (imaginary part ∝ f) */
static void cal_apply(double mr, double mi, double f, double *cr, double *ci)
{
	const struct cal *t = cal_tab[cal_slot()];
	u32 k, best = 5;
	double bd = 1e30, sr = 0, si = 0, orr, oii, ar, ai;

	*cr = mr;
	*ci = mi;
	for (k = 0; k < 5; k++)
		if (t[k].have) {
			double q = f / lcr_freq[k];
			if (q < 1) q = 1 / q;
			if (q < bd) { bd = q; best = k; }
		}
	if (best == 5)
		return;
	t += best;
	if (t->have & 2) {
		sr = t->sr;
		si = t->si * f / lcr_freq[best];
	}
	mr -= sr;
	mi -= si;
	if (!(t->have & 1)) {
		*cr = mr;
		*ci = mi;
		return;
	}
	{                                            /* open: admittance scaled, back to impedance */
		double den = t->or_ * t->or_ + t->oi * t->oi, gr = t->or_ / den, gi = -t->oi / den;
		gi *= f / lcr_freq[best];
		den = gr * gr + gi * gi;
		orr = gr / den - sr;
		oii = -gi / den - si;
	}
	/* a = (Zm − Zs) / (Zo − Zs);  Z = (Zm − Zs) / (1 − a) */
	{
		double den = orr * orr + oii * oii, dr2, di2, d2;
		ar = (mr * orr + mi * oii) / den;
		ai = (mi * orr - mr * oii) / den;
		dr2 = 1 - ar;
		di2 = -ai;
		d2 = dr2 * dr2 + di2 * di2;
		*cr = (mr * dr2 + mi * di2) / d2;
		*ci = (mi * dr2 - mr * di2) / d2;
	}
}

static void lcr_measure(void)
{
	u32 n = REG32(FW_POINTS), m, k, mn1, mx1, mn2, mx2;
	u64 fsm = ((u64)REG32(FW_SRATE_MSA + 4) << 32) | REG32(FW_SRATE_MSA);
	double fs = (double)fsm / 1000.0, f, ar, ai, br, bi, s1, s2, dr, di, den, q1, q2;
	const volatile u16 *A = (const volatile u16 *)FW_CH1_SAMPLES, *B = (const volatile u16 *)FW_CH2_SAMPLES;
	s32 ma, mb;

	if (n < 100 || fs <= 0 || !REG8(FW_CH1_BASE) || !REG8(FW_CH2_BASE)) {
		res_valid = 0;
		return;
	}
	ma = mean_of(A, n, &mn1, &mx1);
	mb = mean_of(B, n, &mn2, &mx2);
	res_clip = mn1 < 64 || mx1 >= TOP64 - 64 || mn2 < 64 || mx2 >= TOP64 - 64;
	f = est_freq(A, n, fs, (double)act_f, ma);
	k = (u32)(n * f / fs);                       /* whole periods */
	if (k < 1) {
		res_valid = 0;
		return;
	}
	m = (u32)(k * fs / f + 0.5);
	if (m > n)
		m = n;
	dft(A, m, fs, f, ma, &ar, &ai);
	dft(B, m, fs, f, mb, &br, &bi);
	s1 = uv_per_code(0) * 1e-6;
	s2 = uv_per_code(1) * 1e-6;
	ar *= s1; ai *= s1; br *= s2; bi *= s2;      /* volts */
	dr = ar - br;
	di = ai - bi;
	den = dr * dr + di * di;
	if (den <= 0) {
		res_valid = 0;
		return;
	}
	/* Z = Rref · B / (A − B) */
	z_re = cur_rref() * (br * dr + bi * di) / den;
	z_im = cur_rref() * (bi * dr - br * di) / den;
	{
		double cr, ci;
		cal_apply(z_re, z_im, f, &cr, &ci);
		if (!res_valid) {
			sm_re = cr;
			sm_im = ci;
		} else {                                  /* light smoothing: 1/4 of the new record */
			sm_re += (cr - sm_re) / 4;
			sm_im += (ci - sm_im) / 4;
		}
	}
	a_amp = d_sqrt(ar * ar + ai * ai);
	b_amp = d_sqrt(br * br + bi * bi);
	f_meas = f;
	/* error estimate: 8-bit quantisation (V/div / 25 per step) over m samples in B and in A − B */
	q1 = (s1 * 64 * 63 / 25) / 3.4641 * d_sqrt(2.0 / m);
	q2 = (s2 * 64 * 63 / 25) / 3.4641 * d_sqrt(2.0 / m);
	{
		double eb = q2 / (b_amp > 1e-12 ? b_amp : 1e-12), dab = d_sqrt(den), eab = d_sqrt(q1 * q1 + q2 * q2) / (dab > 1e-12 ? dab : 1e-12);
		err_rel = d_sqrt(eb * eb + eab * eab);
	}
	res_valid = 1;
	lcr_meas++;
}

/* ---- setting the instrument up for the measurement ---- */
static void lcr_setup_f(u32 f)
{
	u32 c, idx;
	double t_div = 1.0 / f;                      /* ≥ 10 periods in the 10-division window */

	REG8(GEN_WAVE) = 0;                          /* sine */
	REG32(GEN_FREQ) = f;
	REG32(GEN_AMPL) = cur_rref() < 100 ? 1000 : 2000;   /* small Rref: the generator works almost into a short (current ❓) */
	REG32(GEN_OFFSET) = 0;
	gen_apply();
	for (idx = TB_MIN; idx < TB_MAX; idx++) {   /* 5 ns · (1, 2, 5) · 10^k */
		u32 j = idx - TB_MIN, p = j / 3;
		double s = (j % 3 == 0 ? 5.0 : j % 3 == 1 ? 10.0 : 20.0) * 1e-9;
		while (p--)
			s *= 10;
		if (s >= t_div)
			break;
	}
	set_timebase(idx);
	for (c = 0; c < 2; c++) {
		REG8(ch_base[c]) = 1;
		REG8(ch_base[c] + CH_OFF_COUPLING) = 0;  /* DC */
		REG8(ch_base[c] + CH_OFF_PROBE) = 1;     /* 10X */
		REG32(ch_pos[c]) = 251;
	}
	REG8(FW_TRIG_MODE) = 0;                      /* Auto, CH1 */
	REG8(FW_TRIG_SOURCE) = 0;
	apply_settings();
	lcr_need_setup = 0;
	lcr_setup_ms = REG32(FW_TICK_MS);
	res_valid = 0;
	act_f = f;
	job_stable = 0;
}

static void lcr_setup(void) { lcr_setup_f(cur_freq()); }

/* V/div: the signal on 3..7 of the 8 divisions; one step at a time, not more often than every 300 ms (relays) */
static int lcr_autorange(void)                   /* 1 changed, 0 checked and fine, -1 not checked yet */
{
	static const volatile u16 *const S[2] = { (const volatile u16 *)FW_CH1_SAMPLES, (const volatile u16 *)FW_CH2_SAMPLES };
	u32 c, n = REG32(FW_POINTS), changed = 0;

	if (REG32(FW_TICK_MS) - lcr_setup_ms < 300 || n < 100)
		return -1;
	for (c = 0; c < 2; c++) {
		u32 mn, mx, idx = REG8(ch_base[c] + CH_OFF_VDIV), span;
		mean_of(S[c], n, &mn, &mx);
		span = (mx - mn) / 64;                       /* px; 63 px per division */
		if ((mn < 64 || mx >= TOP64 - 64 || span > 7 * 63) && idx > 0)
			REG8(ch_base[c] + CH_OFF_VDIV) = (u8)(idx - 1);   /* larger V/div */
		else if (span < 3 * 63 && idx < 12)
			REG8(ch_base[c] + CH_OFF_VDIV) = (u8)(idx + 1);   /* smaller V/div */
		else
			continue;
		changed = 1;
	}
	if (changed) {
		apply_settings();
		lcr_setup_ms = REG32(FW_TICK_MS);
		res_valid = 0;
		return 1;
	}
	return 0;
}

/* ---- jobs ---- */
static void job_start(u8 kind)
{
	u32 k;
	job = kind;
	job_i = 0;
	job_got = 0;
	job_re = job_im = 0;
	if (kind == J_SWEEP) {
		double f = 100;
		for (k = 0; k < SW_N; k++, f *= 1.4677992676) {   /* 10^(1/6) */
			job_f[k] = (u32)(f + 0.5);
			sw_f[k] = job_f[k];
			sw_ok[k] = 0;
		}
		job_n = SW_N;
		sw_n = 0;
		sw_mark = 0xff;
	} else {
		for (k = 0; k < 5; k++)
			job_f[k] = lcr_freq[k];
		job_n = 5;
	}
	job_t0 = REG32(FW_TICK_MS);
	lcr_setup_f(job_f[0]);
	lcr_seq++;
}

static void job_stop(void)
{
	job = J_NONE;
	job_seq_done++;
	lcr_need_setup = 1;                          /* back to the chosen frequency */
	lcr_seq++;
}

/* one new record during a job: wait for a stable range (2 records without a V/div change), then average N raw Z */
static void job_record(int ar)
{
	u32 need = job == J_SWEEP ? 2 : 4;
	int timeout = REG32(FW_TICK_MS) - job_t0 > 6000;

	if (ar != 0) {
		job_stable = 0;
	} else if (job_stable < 2) {
		job_stable++;
	} else if (res_valid && !res_clip) {
		job_re += z_re;
		job_im += z_im;
		job_got++;
	}
	if (job_got < need && !timeout)
		return;
	if (job_got) {
		job_re /= job_got;
		job_im /= job_got;
	}
	if (job == J_SWEEP) {
		sw_re[job_i] = job_re;
		sw_im[job_i] = job_im;
		sw_ok[job_i] = job_got > 0;
		sw_n = (u8)(job_i + 1);
	} else if (job_got) {
		struct cal *c = &cal_tab[cal_slot()][job_i];
		if (job == J_OPEN) {
			double r = job_re + cur_rref(), m2 = job_re * job_re + job_im * job_im, d2 = r * r + job_im * job_im;
			c->or_ = job_re;
			c->oi = job_im;
			/* B/A above 0.97: the open is far above Rref — what we see is noise, a correction by it would do harm */
			c->have = (u8)((c->have & 2) | (m2 > 0.9409 * d2 ? 4 : 1));
		} else {
			c->sr = job_re;
			c->si = job_im;
			c->have |= 2;
		}
	}
	job_i++;
	job_got = 0;
	job_re = job_im = 0;
	if (job_i >= job_n) {
		job_stop();
		return;
	}
	job_t0 = REG32(FW_TICK_MS);
	lcr_setup_f(job_f[job_i]);
}

/* ---- what to show ---- */
struct reading { u8 kind; double main; const char *unit; double r, x, mag, ph, esr, rp, d, q, c, l; u8 parallel; };

static void describe_z(struct reading *o, double r, double x, double f)
{
	double w = 6.283185307179586 * f, mag2 = r * r + x * x;
	o->r = r;
	o->x = x;
	o->mag = d_sqrt(mag2);
	o->ph = d_atan2(x, r);
	o->kind = lcr_kind ? lcr_kind : (o->ph > -10 && o->ph < 10 ? 1 : o->ph < 0 ? 2 : 3);
	o->parallel = lcr_model ? lcr_model == 2 : o->mag > 1e4;
	o->c = o->l = o->esr = o->rp = 0;
	if (!o->parallel) {
		if (x < 0) o->c = -1 / (w * x);
		if (x > 0) o->l = x / w;
		o->esr = r;
		o->d = x ? (r < 0 ? -r : r) / (x < 0 ? -x : x) : 0;
	} else {
		double g = r / mag2, b = -x / mag2;      /* Y = 1/Z */
		if (b > 0) o->c = b / w;
		if (b < 0) o->l = -1 / (w * b);
		o->rp = g ? 1 / g : 0;
		o->d = b ? (g < 0 ? -g : g) / (b < 0 ? -b : b) : 0;
	}
	o->q = o->d ? 1 / o->d : 0;
	switch (o->kind) {
	case 1: o->main = r; o->unit = "Ohm"; break;
	case 2: o->main = o->c; o->unit = "F"; break;
	case 3: o->main = o->l; o->unit = "H"; break;
	default: o->main = o->mag; o->unit = "Ohm"; break;
	}
}

static void describe(struct reading *o) { describe_z(o, sm_re, sm_im, f_meas > 0 ? f_meas : cur_freq()); }

static double d_log10(double x)
{
	double k = 0, y, y2, s = 0, t;
	u32 i;
	if (x <= 0)
		return -30;
	while (x >= 2) { x /= 2; k++; }
	while (x < 1) { x *= 2; k--; }
	y = (x - 1) / (x + 1);                       /* ln x = 2 atanh y, |y| ≤ 1/3 */
	y2 = y * y;
	for (i = 1, t = y; i < 30; i += 2, t *= y2)
		s += t / i;
	return (k * 0.6931471805599453 + 2 * s) * 0.4342944819032518;
}

/* value → "102.3" and prefix (p n u m k M), 4 significant digits */
static char *eng(char *p, double v, const char **prefix)
{
	static const char *const pre[] = { "p", "n", "u", "m", "", "k", "M", "G" };
	int e = 4, neg = v < 0, dig;
	u32 iv, intdig, frac, k;
	if (neg) v = -v;
	if (v == 0) {
		*prefix = "";
		*p++ = '0';
		return p;
	}
	while (v >= 1000 && e < 7) { v /= 1000; e++; }
	while (v < 1 && e > 0) { v *= 1000; e--; }
	*prefix = pre[e];
	if (neg) *p++ = '-';
	dig = v >= 100 ? 1 : v >= 10 ? 2 : 3;        /* decimals for 4 significant digits */
	for (k = 0, iv = 1; k < (u32)dig; k++) iv *= 10;
	{
		u32 all = (u32)(v * iv + 0.5);
		intdig = all / iv;
		frac = all % iv;
	}
	p = dec_dec(p, intdig);
	*p++ = '.';
	for (k = iv / 10; k; k /= 10)
		*p++ = (char)('0' + frac / k % 10);
	return p;
}

/* seven-segment digits drawn with rectangles (the firmware's largest font is 21 px): h = digit height */
static u32 seg_char(u32 x, u32 y, u32 h, char ch, u32 color)
{
	static const u8 segs[10] = { 0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f };   /* gfedcba */
	u32 w = h / 2, t = h / 9 ? h / 9 : 1, mid = y + h / 2 - t / 2, s = 0;
	gfx_set_color(color);
	if (ch == '.') {
		gfx_fill_rect(x, y + h - t, t + 1, t);
		return t + 6;
	}
	if (ch == '-') {
		gfx_fill_rect(x, mid, w, t);
		return w + 8;
	}
	if (ch >= '0' && ch <= '9')
		s = segs[ch - '0'];
	if (s & 1) gfx_fill_rect(x, y, w, t);                         /* a */
	if (s & 2) gfx_fill_rect(x + w - t, y, t, h / 2);             /* b */
	if (s & 4) gfx_fill_rect(x + w - t, y + h / 2, t, h / 2);     /* c */
	if (s & 8) gfx_fill_rect(x, y + h - t, w, t);                 /* d */
	if (s & 16) gfx_fill_rect(x, y + h / 2, t, h / 2);            /* e */
	if (s & 32) gfx_fill_rect(x, y, t, h / 2);                    /* f */
	if (s & 64) gfx_fill_rect(x, mid, w, t);                      /* g */
	return w + 10;
}

static void line_text(u32 x, u32 y, u32 color, const char *a, double v, const char *unit)
{
	char buf[48], *p = put_s(buf, a);
	const char *pre;
	p = eng(p, v, &pre);
	*p++ = ' ';
	p = put_s(p, pre);
	p = put_s(p, unit);
	*p = 0;
	text(x, y, color, buf);
}

static void lcr_status_bar(void)
{
	char line[96], *p;
	const char *pre;
	gfx_set_color(C_BAR);
	gfx_fill_rect(0, LS_Y, SCOPE_W, LS_H);
	p = put_s(line, "A(CH1) ");
	p = put_volts(p, (s64)(a_amp * 2e6));
	p = put_s(p, "pp   B(CH2) ");
	p = put_volts(p, (s64)(b_amp * 2e6));
	p = put_s(p, "pp   f ");
	p = put_freq(p, (u64)(f_meas * 1000));
	p = put_s(p, "   Rref ");
	p = eng(p, cur_rref(), &pre);
	p = put_s(p, " ");
	p = put_s(p, pre);
	p = put_s(p, "Ohm   probes 10X");
	*p = 0;
	text(6, LS_Y + 2, res_clip ? C_CLIP : C_TEXT, line);
}

static void draw_reading(void)
{
	struct reading r;
	char num[24], *p, line[64];
	const char *pre, *const kl[5] = { "", "R", "C", "L", "Z" };
	u32 x = 70, i, col;

	gfx_set_font((const void *)fonts[0]);
	if (!res_valid || lcr_meas < 2) {
		text(70, BIG_Y + 30, C_DIM, lcr_need_setup ? "setting up..." : "waiting for the signal on CH1 and CH2...");
		return;
	}
	describe(&r);
	col = lcr_hold ? C_HOLD : C_BIG;
	text(16, BIG_Y + 30, C_DIM, kl[r.kind]);
	if ((r.kind == 2 && !r.c) || (r.kind == 3 && !r.l)) {
		text(x, BIG_Y + 30, C_CLIP, r.kind == 2 ? "not a capacitor here (inductive)" : "not an inductor here (capacitive)");
	} else {
		p = eng(num, r.main, &pre);
		*p = 0;
		for (i = 0; num[i]; i++)
			x += seg_char(x, BIG_Y, BIG_H, num[i], col);
		p = put_s(line, pre);
		p = put_s(p, r.unit);
		*p = 0;
		text(x + 10, BIG_Y + BIG_H - 20, col, line);
	}
	/* model and accuracy */
	p = put_s(line, r.parallel ? "parallel model   +-" : "series model   +-");
	{
		u32 e = (u32)(err_rel * 1000 + 0.5);            /* 0.1 % */
		p = dec_dec(p, e / 10);
		*p++ = '.';
		*p++ = (char)('0' + e % 10);
	}
	p = put_s(p, " %");
	*p = 0;
	text(70, BIG_Y + BIG_H + 16, C_DIM, line);
	{                                                 /* quality: |B| / |A| */
		double q = a_amp > 0 ? b_amp / a_amp : 0;
		const char *qs = q >= 0.1 && q <= 0.9 ? "good" : q >= 0.03 && q <= 0.97 ? "fair" : "poor";
		u32 qc = qs[0] == 'g' ? C_OK : qs[0] == 'f' ? C_HOLD : C_CLIP;
		text(330, BIG_Y + BIG_H + 16, qc, qs);
	}
	/* secondary values */
	{
		u32 y = BIG_Y + 4;
		gfx_set_color(C_BAR);
		gfx_fill_rect(SEC_X - 8, BIG_Y - 4, 380, 4 * 22 + 12);
		if (r.kind == 2 || r.kind == 3) {
			if (r.parallel)
				line_text(SEC_X, y, C_TEXT, "Rp   ", r.rp, "Ohm");
			else
				line_text(SEC_X, y, C_TEXT, "ESR  ", r.esr, "Ohm");
			y += 22;
			line_text(SEC_X, y, C_TEXT, r.kind == 2 ? "D    " : "Q    ", r.kind == 2 ? r.d : r.q, "");
		} else {
			line_text(SEC_X, y, C_TEXT, "R    ", r.r, "Ohm");
			y += 22;
			line_text(SEC_X, y, C_TEXT, "X    ", r.x, "Ohm");
		}
		y += 22;
		line_text(SEC_X, y, C_TEXT, "phase ", r.ph, "deg");
		y += 22;
		line_text(SEC_X, y, C_TEXT, "Z    ", r.mag, "Ohm");
	}
}

/* two periods of A and B, min/max per column */
static void draw_mini(void)
{
	static const volatile u16 *const S[2] = { (const volatile u16 *)FW_CH1_SAMPLES, (const volatile u16 *)FW_CH2_SAMPLES };
	u32 n = REG32(FW_POINTS), c, x;
	u64 fsm = ((u64)REG32(FW_SRATE_MSA + 4) << 32) | REG32(FW_SRATE_MSA);
	double fs = (double)fsm / 1000.0, f = f_meas > 0 ? f_meas : cur_freq();
	u32 span = f > 0 ? (u32)(2 * fs / f) : n;

	gfx_set_color(C_FRAME);
	gfx_fill_rect(0, MG_Y - 2, SCOPE_W, 1);
	if (span > n) span = n;
	if (span < 2) return;
	for (c = 0; c < 2; c++) {
		u32 y0 = MG_Y + c * (MG_H / 2), h = MG_H / 2 - 4, mn, mx, i;
		mean_of(S[c], span, &mn, &mx);
		if (mx <= mn) mx = mn + 1;
		text(4, y0 + h / 2 - 8, ch_color[c], c ? "B" : "A");
		for (x = 0; x < SCOPE_W - 40; x++) {
			u32 i0 = (u32)((u64)x * span / (SCOPE_W - 40)), i1 = (u32)((u64)(x + 1) * span / (SCOPE_W - 40)), lo = 0xffff, hi = 0;
			if (i1 <= i0) i1 = i0 + 1;
			for (i = i0; i < i1 && i < n; i++) {
				u32 v = S[c][i];
				if (v < lo) lo = v;
				if (v > hi) hi = v;
			}
			{
				u32 ylo = y0 + h - (u32)((u64)(lo - mn) * h / (mx - mn)), yhi = y0 + h - (u32)((u64)(hi - mn) * h / (mx - mn));
				gfx_set_color(ch_color[c]);
				gfx_fill_rect(30 + x, yhi, 1, ylo - yhi + 1);
			}
		}
	}
}

static void draw_buttons(void)
{
	u32 i;
	char lab[16], *p;
	const char *pre;
	for (i = 0; i < 5; i++)
		button_w(6 + i * 64, BTN_ROW1, 60, kind_name[i], i == lcr_kind);
	button_w(340, BTN_ROW1, 70, "Auto", lcr_model == 0);
	button_w(414, BTN_ROW1, 70, "Series", lcr_model == 1);
	button_w(488, BTN_ROW1, 80, "Parallel", lcr_model == 2);
	button_w(600, BTN_ROW1, 70, "Hold", lcr_hold);
	button_w(876, BTN_ROW1, BTN_W, "LCR", 1);
	for (i = 0; i < 5; i++) {
		p = eng(lab, lcr_freq[i], &pre);
		while (p > lab && (p[-1] == '0' || p[-1] == '.')) {   /* "1.000" → "1" */
			char last = p[-1];
			p--;
			if (last == '.')
				break;
		}
		p = put_s(p, pre);
		p = put_s(p, "Hz");
		*p = 0;
		button_w(6 + i * 82, BTN_ROW2, 78, lab, i == lcr_fi);
	}
	for (i = 0; i < 5; i++) {
		p = eng(lab, lcr_rref[i], &pre);
		while (p > lab && (p[-1] == '0' || p[-1] == '.')) {
			char last = p[-1];
			p--;
			if (last == '.')
				break;
		}
		p = put_s(p, pre);
		*p = 0;
		button_w(430 + i * 70, BTN_ROW2, 66, lab, !lcr_custom_mohm && i == lcr_ri);
	}
	text(430 + 5 * 70 + 6, BTN_ROW2 + 4, C_DIM, "Rref");
	for (i = 0; i < 4; i++)
		button_w(6 + i * 100, TAB_Y, 96, tab_name_l[i], i == lcr_tab);
	if (lcr_tab == 1)
		button_w(690, BTN_ROW1, 176, job == J_SWEEP ? "Stop" : "Start sweep", job == J_SWEEP);
	if (lcr_tab == 2) {
		button_w(690, BTN_ROW1, 86, "Open", job == J_OPEN);
		button_w(780, BTN_ROW1, 86, "Short", job == J_SHORT);
		button_w(700, TAB_Y, 90, "Clear", 0);
	}
}

static void draw_hints(void)
{
	char line[96], *p;
	const char *pre;
	double q = a_amp > 0 ? b_amp / a_amp : 0;
	u32 y = HINT_Y;

	if (!res_valid || job)
		return;
	if (a_amp < 0.01) {
		text(6, y, C_CLIP, "No generator signal on CH1 (A): connect CH1 to the generator output.");
		return;
	}
	if (q < 0.1 || q > 0.9) {
		struct reading r;
		u32 i, best = 0;
		describe(&r);
		for (i = 1; i < 5; i++) {                       /* nearest Rref to |Z| on the log scale */
			double a = r.mag / lcr_rref[i], b = r.mag / lcr_rref[best];
			if (a < 1) a = 1 / a;
			if (b < 1) b = 1 / b;
			if (a < b) best = i;
		}
		p = put_s(line, q < 0.1 ? "B is small: impedance far below Rref. " : "B is close to A: impedance far above Rref. ");   /* no | < > in the font */
		p = put_s(p, "Use Rref ");
		p = eng(p, lcr_rref[best], &pre);
		p = put_s(p, " ");
		p = put_s(p, pre);
		p = put_s(p, "Ohm or another frequency.");
		*p = 0;
		text(6, y, C_HOLD, line);
		y += 22;
	}
	if (res_clip)
		text(6, y, C_CLIP, "Clipping: adjusting V/div...");
	else if (f_meas > 100000)
		text(6, y, C_DIM, "At high frequency the probes load B: open/short calibration (Cal) will correct it.");
}

static void draw_wiring(void)
{
	u32 y = 120, x = 120;
	gfx_set_color(C_FRAME);
	gfx_fill_rect(x, y + 40, 600, 2);                 /* the wire */
	gfx_set_color(C_BTN);
	gfx_fill_rect(x + 120, y + 26, 120, 30);          /* Rref */
	gfx_fill_rect(x + 360, y + 26, 120, 30);          /* part */
	gfx_set_color(C_TEXT);
	gfx_fill_rect(x + 600, y + 40, 2, 80);            /* to GND */
	gfx_fill_rect(x + 580, y + 120, 42, 3);
	text(x - 60, y + 30, C_TEXT, "GEN");
	text(x + 150, y + 32, C_TEXT, "Rref");
	text(x + 395, y + 32, C_TEXT, "part");
	text(x + 610, y + 112, C_TEXT, "GND");
	gfx_set_color(C_CH1);
	gfx_fill_rect(x + 60, y + 42, 2, 60);
	text(x + 30, y + 108, C_CH1, "CH1 = A");
	gfx_set_color(C_CH2);
	gfx_fill_rect(x + 300, y + 42, 2, 60);
	text(x + 270, y + 108, C_CH2, "CH2 = B");
	text(x - 60, y + 160, C_DIM, "Both probes at 10X, their ground clips at the GND end of the part. Short wires.");
	text(x - 60, y + 184, C_DIM, "Z = Rref * B / (A - B). Best accuracy when Z is near Rref (B between 10 and 90 % of A).");
}

/* ---- sweep tab: |Z| (log) and phase against log f ---- */
#define PL_X 90
#define PL_Y (LS_Y + LS_H + 14)
#define PL_W 720
#define PL_H 190

static u32 pl_x(double f) { return PL_X + (u32)((d_log10(f) - 2) / 4 * PL_W + 0.5); }

static void plot_line(u32 x0, s32 y0, u32 x1, s32 y1, u32 col)
{
	s32 dx = (s32)(x1 - x0), i;
	gfx_set_color(col);
	if (dx < 1)
		dx = 1;
	for (i = 0; i < dx; i++) {
		s32 a = y0 + (y1 - y0) * i / dx, b = y0 + (y1 - y0) * (i + 1) / dx, lo = a < b ? a : b, hi = a < b ? b : a;
		gfx_fill_rect(x0 + (u32)i, (u32)lo, 2, (u32)(hi - lo + 2));
	}
}

static char *put_eng(char *p, double v, const char *unit)
{
	const char *pre;
	p = eng(p, v, &pre);
	*p++ = ' ';
	p = put_s(p, pre);
	p = put_s(p, unit);
	*p = 0;
	return p;
}

static char *put_deg(char *p, double v)        /* "-45.1 deg" */
{
	u32 t;
	if (v < 0) { *p++ = '-'; v = -v; }
	t = (u32)(v * 10 + 0.5);
	p = dec_dec(p, t / 10);
	*p++ = '.';
	*p++ = (char)('0' + t % 10);
	return put_s(p, " deg");
}

static void sweep_point(u32 i, double *mag, double *ph, double *cr, double *ci)
{
	cal_apply(sw_re[i], sw_im[i], sw_f[i], cr, ci);
	*mag = d_sqrt(*cr * *cr + *ci * *ci);
	*ph = d_atan2(*ci, *cr);
}

/* |B| / |A| = |Z| / |Z + Rref| from the raw Z: far from 0.03..0.97 the point is mostly noise */
static int sw_usable(u32 i)
{
	double r = sw_re[i] + cur_rref(), m2 = sw_re[i] * sw_re[i] + sw_im[i] * sw_im[i], d2 = r * r + sw_im[i] * sw_im[i];
	return d2 > 0 && m2 >= 0.0009 * d2 && m2 <= 0.9409 * d2;
}

static void draw_sweep(void)
{
	static const char *const fl[5] = { "100 Hz", "1 kHz", "10 kHz", "100 kHz", "1 MHz" };
	double mag[SW_N], ph[SW_N], cr, ci, lo = 1e30, hi = -1e30;
	char line[120], *p;
	u32 i, k, have = 0, px = 0;
	s32 pz = 0, pp = 0;

	for (i = 0; i < sw_n; i++)
		if (sw_ok[i]) {
			double l;
			sweep_point(i, &mag[i], &ph[i], &cr, &ci);
			l = d_log10(mag[i] > 1e-6 ? mag[i] : 1e-6);
			if (l < lo) lo = l;
			if (l > hi) hi = l;
			have++;
		}
	if (!have) { lo = 0; hi = 6; }
	lo = (double)(s32)(lo < 0 ? lo - 1 : lo);    /* whole decades */
	hi = (double)(s32)(hi < 0 ? hi : hi + 1);
	if (hi - lo < 1) hi = lo + 1;
	/* grid */
	gfx_set_color(C_FRAME);
	gfx_fill_rect(PL_X, PL_Y, PL_W, 1);
	gfx_fill_rect(PL_X, PL_Y + PL_H, PL_W, 1);
	gfx_fill_rect(PL_X, PL_Y + PL_H / 2, PL_W, 1);
	for (k = 0; k <= 4; k++) {
		u32 x = PL_X + k * PL_W / 4;
		gfx_set_color(C_FRAME);
		gfx_fill_rect(x, PL_Y, 1, PL_H);
		text(x - (k ? 24 : 0), PL_Y + PL_H + 4, C_DIM, fl[k]);
	}
	for (k = 0; k <= (u32)(hi - lo); k++) {
		u32 y = PL_Y + PL_H - (u32)(k * PL_H / (hi - lo));
		double v = 1;
		s32 e = (s32)lo + (s32)k;                    /* 10^e, e may be negative */
		for (; e > 0; e--) v *= 10;
		for (; e < 0; e++) v /= 10;
		gfx_set_color(C_FRAME);
		gfx_fill_rect(PL_X, y, PL_W, 1);
		put_eng(line, v, "");
		text(4, y - 8, C_CH1, line);
	}
	text(PL_X + PL_W + 6, PL_Y - 8, C_CH2, "+90");
	text(PL_X + PL_W + 6, PL_Y + PL_H / 2 - 8, C_CH2, "0 deg");
	text(PL_X + PL_W + 6, PL_Y + PL_H - 8, C_CH2, "-90");
	text(PL_X + 4, PL_Y + 2, C_CH1, "Z, Ohm");
	text(PL_X + 90, PL_Y + 2, C_CH2, "phase");
	/* curves */
	for (i = 0; i < sw_n; i++) {
		u32 x;
		s32 yz, yp;
		if (!sw_ok[i]) {
			px = 0;
			continue;
		}
		x = pl_x(sw_f[i]);
		yz = (s32)(PL_Y + PL_H) - (s32)((d_log10(mag[i] > 1e-6 ? mag[i] : 1e-6) - lo) / (hi - lo) * PL_H);
		yp = (s32)(PL_Y + PL_H / 2) - (s32)(ph[i] / 90 * (PL_H / 2));
		if (px) {
			plot_line(px, pz, x, yz, C_CH1);
			plot_line(px, pp, x, yp, C_CH2);
		}
		gfx_set_color(sw_usable(i) ? C_CH1 : C_FLAT);   /* grey: B/A out of 0.03..0.97, mostly noise */
		gfx_fill_rect(x - 2, (u32)yz - 2, 5, 5);
		gfx_set_color(sw_usable(i) ? C_CH2 : C_FLAT);
		gfx_fill_rect(x - 2, (u32)yp - 2, 5, 5);
		px = x; pz = yz; pp = yp;
	}
	/* marker */
	if (sw_mark < sw_n && sw_ok[sw_mark]) {
		struct reading r;
		const char *kl[5] = { "", "R ", "C ", "L ", "Z " };
		gfx_set_color(C_TEXT);
		gfx_fill_rect(pl_x(sw_f[sw_mark]), PL_Y, 1, PL_H);
		sweep_point(sw_mark, &mag[sw_mark], &ph[sw_mark], &cr, &ci);
		describe_z(&r, cr, ci, sw_f[sw_mark]);
		p = put_s(line, "f ");
		p = put_freq(p, (u64)sw_f[sw_mark] * 1000);
		p = put_s(p, "   Z ");
		p = put_eng(p, r.mag, "Ohm");
		p = put_s(p, "   phase ");
		p = put_deg(p, r.ph);
		*p = 0;
		if ((r.kind == 2 && r.c) || (r.kind == 3 && r.l) || r.kind == 1 || r.kind == 4) {
			p = put_s(p, "   ");
			p = put_s(p, kl[r.kind]);
			put_eng(p, r.main, r.unit);
		}
		text(6, PL_Y + PL_H + 28, C_TEXT, line);
	}
	/* resonance: the phase crosses zero between two neighbouring usable points */
	for (i = 0; i + 1 < sw_n; i++)
		if (sw_ok[i] && sw_ok[i + 1] && sw_usable(i) && sw_usable(i + 1) && (ph[i] < 0) != (ph[i + 1] < 0) &&
		    ph[i] - ph[i + 1] != 0) {
			double t = ph[i] / (ph[i] - ph[i + 1]), fr = sw_f[i] + (sw_f[i + 1] - sw_f[i]) * t;
			p = put_s(line, "resonance (phase 0) near ");
			p = put_freq(p, (u64)(fr * 1000));
			*p = 0;
			text(6, PL_Y + PL_H + 52, C_HOLD, line);
			break;
		}
	if (!sw_n && !job)
		text(PL_X + 120, PL_Y + PL_H / 2 - 30, C_DIM, "Start: 25 frequencies 100 Hz ... 1 MHz, about a minute.");
}

/* ---- calibration tab ---- */
static void draw_cal(void)
{
	const struct cal *t = cal_tab[cal_slot()];
	char line[64], *p;
	const char *pre;
	u32 k, y = PL_Y;

	p = put_s(line, "Open / short calibration for Rref ");
	p = eng(p, cur_rref(), &pre);
	p = put_s(p, " ");
	p = put_s(p, pre);
	p = put_s(p, "Ohm (each Rref separately)");
	*p = 0;
	text(6, y, C_TEXT, line);
	y += 24;
	text(6, y, C_DIM, "Open: no part, clips apart. Short: clips together. Kept in memory until power off, the PC can save it.");
	y += 34;
	text(6, y, C_DIM, "freq");
	text(110, y, C_DIM, "open Z");
	text(270, y, C_DIM, "open phase");
	text(440, y, C_DIM, "short Z");
	text(600, y, C_DIM, "short phase");
	for (k = 0; k < 5; k++) {
		y += 24;
		p = put_freq(line, (u64)lcr_freq[k] * 1000);
		*p = 0;
		text(6, y, job && job_i == k ? C_HOLD : C_TEXT, line);
		if (t[k].have & 1) {
			put_eng(line, d_sqrt(t[k].or_ * t[k].or_ + t[k].oi * t[k].oi), "Ohm");
			text(110, y, C_TEXT, line);
			*put_deg(line, d_atan2(t[k].oi, t[k].or_)) = 0;
			text(270, y, C_TEXT, line);
		} else if (t[k].have & 4) {
			text(110, y, C_DIM, "far above Rref, not needed");
		} else {
			text(110, y, C_FLAT, "-");
		}
		if (t[k].have & 2) {
			put_eng(line, d_sqrt(t[k].sr * t[k].sr + t[k].si * t[k].si), "Ohm");
			text(440, y, C_TEXT, line);
			*put_deg(line, d_atan2(t[k].si, t[k].sr)) = 0;
			text(600, y, C_TEXT, line);
		} else {
			text(440, y, C_FLAT, "-");
		}
	}
	y += 34;
	{
		u32 h = 0;
		for (k = 0; k < 5; k++) h |= t[k].have & 3;
		text(6, y, h ? C_OK : C_DIM, h == 3 ? "Correction on: open and short." : h == 2 ? "Correction on: short only." :
		                             h == 1 ? "Correction on: open only." : "No calibration: raw values.");
	}
}

static void draw_job(void)
{
	static const char *const jn[4] = { "", "Sweep", "Open calibration", "Short calibration" };
	char line[80], *p;
	if (!job)
		return;
	p = put_s(line, jn[job]);
	p = put_s(p, ": point ");
	p = dec_dec(p, job_i + 1u);
	p = put_s(p, " of ");
	p = dec_dec(p, job_n);
	p = put_s(p, ", ");
	p = put_freq(p, (u64)job_f[job_i] * 1000);
	p = put_s(p, job_stable < 2 ? "  (settling)" : "  (measuring)");
	*p = 0;
	text(6, HINT_Y, C_HOLD, line);
}

static void draw_lcr(void)
{
	gfx_set_color(C_BG);
	gfx_fill_rect(SCOPE_X, SCOPE_Y, SCOPE_W, SCOPE_H);
	gfx_set_font((const void *)fonts[0]);
	if (lcr_need_setup) {                             /* a new frequency / Rref by hand stops a job */
		job = J_NONE;
		lcr_setup();
	} else if (capture_seq != lcr_fed) {              /* each new record once */
		int ar;
		lcr_fed = capture_seq;
		ar = lcr_autorange();
		if (!lcr_hold || job)
			lcr_measure();
		if (job)
			job_record(ar);
	}
	lcr_status_bar();
	if (lcr_tab == 0) {
		draw_reading();
		draw_mini();
		draw_hints();
	} else if (lcr_tab == 1) {
		draw_sweep();
	} else if (lcr_tab == 2) {
		draw_cal();
	} else {
		draw_wiring();
	}
	draw_buttons();
	draw_job();
}

/* ---- touches ---- */
static u8 lcr_touch_ours;

static void lcr_tap(u32 x, u32 y)
{
	u32 i;
	if (in_rect(x, y, 876, BTN_ROW1, BTN_W, BTN_H)) {
		lcr_view = 0;
		lcr_seq++;
		win_invalidate(1, 0x14);
		return;
	}
	for (i = 0; i < 5; i++)
		if (in_rect(x, y, 6 + i * 64, BTN_ROW1, 60, BTN_H)) { lcr_kind = (u8)i; lcr_seq++; return; }
	if (in_rect(x, y, 340, BTN_ROW1, 70, BTN_H)) { lcr_model = 0; lcr_seq++; return; }
	if (in_rect(x, y, 414, BTN_ROW1, 70, BTN_H)) { lcr_model = 1; lcr_seq++; return; }
	if (in_rect(x, y, 488, BTN_ROW1, 80, BTN_H)) { lcr_model = 2; lcr_seq++; return; }
	if (in_rect(x, y, 600, BTN_ROW1, 70, BTN_H) || (lcr_tab == 0 && in_rect(x, y, 60, BIG_Y, 480, BIG_H))) { lcr_hold ^= 1; lcr_seq++; return; }
	if (lcr_tab == 1 && in_rect(x, y, 690, BTN_ROW1, 176, BTN_H)) {
		if (job) job_stop(); else job_start(J_SWEEP);
		return;
	}
	if (lcr_tab == 1 && in_rect(x, y, PL_X - 10, PL_Y, PL_W + 20, PL_H)) {   /* marker: the nearest point */
		u32 best = 0xff, bd = 1000;
		for (i = 0; i < sw_n; i++)
			if (sw_ok[i]) {
				u32 px = pl_x(sw_f[i]), d = px > x ? px - x : x - px;
				if (d < bd) { bd = d; best = i; }
			}
		sw_mark = (u8)best;
		lcr_seq++;
		return;
	}
	if (lcr_tab == 2 && (in_rect(x, y, 690, BTN_ROW1, 86, BTN_H) || in_rect(x, y, 780, BTN_ROW1, 86, BTN_H))) {
		u8 k = x >= 780 ? J_SHORT : J_OPEN;
		if (job == k) job_stop(); else job_start(k);
		return;
	}
	if (lcr_tab == 2 && in_rect(x, y, 700, TAB_Y, 90, BTN_H)) {
		for (i = 0; i < 5; i++) cal_tab[cal_slot()][i].have = 0;
		res_valid = 0;
		lcr_seq++;
		return;
	}
	for (i = 0; i < 5; i++)
		if (in_rect(x, y, 6 + i * 82, BTN_ROW2, 78, BTN_H)) { lcr_fi = (u8)i; lcr_need_setup = 1; lcr_seq++; return; }
	for (i = 0; i < 5; i++)
		if (in_rect(x, y, 430 + i * 70, BTN_ROW2, 66, BTN_H)) { lcr_ri = (u8)i; lcr_custom_mohm = 0; lcr_need_setup = 1; lcr_seq++; return; }
	for (i = 0; i < 4; i++)
		if (in_rect(x, y, 6 + i * 100, TAB_Y, 96, BTN_H)) { lcr_tab = (u8)i; lcr_seq++; return; }
}

static void lcr_touch(void)
{
	static struct rect pr[8];
	u8 ev = REG8(FW_TOUCH_EVENT);
	u32 x = REG16(FW_TOUCH_PRESS_X), y = REG16(FW_TOUCH_PRESS_X + 2);

	if (ev == 1) {
		lcr_touch_ours = 0;
		if (popups(pr, 8))
			return;
		if (lcr_view ? in_rect(x, y, SCOPE_X, SCOPE_Y, SCOPE_W, SCOPE_H) : in_rect(x, y, BTN_SCOPE_X, BTN_SCOPE_Y, BTN_W, BTN_H))
			lcr_touch_ours = 1;
	}
	if (!lcr_touch_ours)
		return;
	if (ev)
		REG8(FW_TOUCH_EVENT) = 0;
	if (ev == 2) {
		lcr_touch_ours = 0;
		if (!lcr_view) {
			lcr_view = 1;
			lcr_need_setup = 1;
			lcr_seq++;
		} else {
			lcr_tap(x, y);
		}
	}
}

/* ---- MCP (21 §5.7): LCR_GET / LCR_SET / LCR_JOB / LCR_DATA / LCR_CAL_SET ----
 *   LCR_SET  u8 mask, u8 view, u8 kind, u8 model, u8 freq_idx, u8 rref_idx, u8 hold, u8 tab, u32 rref_custom_mΩ (0 = by index)
 *            mask bits: 0 view, 1 kind, 2 model, 3 freq, 4 rref, 5 hold, 6 tab, 7 custom Rref → state as LCR_GET
 *   LCR_GET  → u8 view, kind, model, freq_idx, rref_idx, hold, tab, valid, u32 seq, u32 measurements, u32 rref_mΩ,
 *            u32 freq_set_hz, s64 × 6: Z re (nΩ), Z im (nΩ), |A| peak (nV), |B| peak (nV), f measured (mHz), error (ppm);
 *            u8 clip, u8 job (0 none, 1 sweep, 2 open, 3 short), u8 job point, u8 jobs finished (mod 256) — 76 bytes
 *   LCR_JOB  u8 action: 0 stop, 1 sweep, 2 open calibration, 3 short calibration, 4 clear the calibration of the current Rref
 *            → state as LCR_GET (open with B/A above 0.97 is kept as have bit 2 "too high, not used")
 *   LCR_DATA u8 what: 0 sweep → u8 n, u8 marker, u8 job, u8 0, n × { u32 f_hz, u8 ok, 3 × 0, s64 × 4: raw Z re, im,
 *                       corrected Z re, im (nΩ) } (40 bytes each)
 *                     1 calibration → u8 slot (Rref index, 5 = custom), 3 × 0, 5 × { u8 have (bit 0 open, bit 1 short),
 *                       3 × 0, s64 × 4: open re, im, short re, im (nΩ) } (36 bytes each) — for the standard frequencies
 *   LCR_CAL_SET u8 slot (0..5), u8 freq_idx, u8 have, u8 0, s64 × 4 as above → as LCR_DATA 1 for that slot (the PC restores it) */
#define C_LCR_GET    0x0700
#define C_LCR_SET    0x0701
#define C_LCR_JOB    0x0702
#define C_LCR_DATA   0x0703
#define C_LCR_CAL_SET 0x0704

static void put_s64(uint8_t *o, double v)
{
	s64 q = (s64)(v * 1e9);
	put32(o, (u32)q);
	put32(o + 4, (u32)((u64)q >> 32));
}

static double get_s64(const uint8_t *p) { return (double)(s64)(get32(p) | (u64)get32(p + 4) << 32) / 1e9; }

static u32 lcr_cal_out(uint8_t *o, u32 slot)
{
	u32 k;
	o[0] = (uint8_t)slot;
	o[1] = o[2] = o[3] = 0;
	for (k = 0; k < 5; k++) {
		const struct cal *c = &cal_tab[slot][k];
		uint8_t *q = o + 4 + 36 * k;
		q[0] = c->have;
		q[1] = q[2] = q[3] = 0;
		put_s64(q + 4, c->or_);
		put_s64(q + 12, c->oi);
		put_s64(q + 20, c->sr);
		put_s64(q + 28, c->si);
	}
	return 4 + 36 * 5;
}

static void lcr_state(uint8_t *o)
{
	u32 i;
	o[0] = lcr_view; o[1] = lcr_kind; o[2] = lcr_model; o[3] = lcr_fi; o[4] = lcr_ri; o[5] = lcr_hold; o[6] = lcr_tab;
	o[7] = res_valid;
	put32(o + 8, lcr_seq);
	put32(o + 12, lcr_meas);
	put32(o + 16, (u32)(cur_rref() * 1000 + 0.5));
	put32(o + 20, cur_freq());
	{
		s64 v[6] = { (s64)(sm_re * 1e9), (s64)(sm_im * 1e9), (s64)(a_amp * 1e9), (s64)(b_amp * 1e9), (s64)(f_meas * 1e3),
		             (s64)(err_rel * 1e6) };
		for (i = 0; i < 6; i++) {
			put32(o + 24 + 8 * i, (u32)v[i]);
			put32(o + 28 + 8 * i, (u32)((u64)v[i] >> 32));
		}
	}
	o[72] = res_clip;
	o[73] = job;
	o[74] = job_i;
	o[75] = job_seq_done;
}

static int lcr_cmd(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r)
{
	if (cmd == C_LCR_SET) {
		if (n < 12)
			return E_BAD_LEN;
		if ((p[0] & 2 && p[2] > 4) || (p[0] & 4 && p[3] > 2) || (p[0] & 8 && p[4] > 4) || (p[0] & 16 && p[5] > 4) ||
		    (p[0] & 64 && p[7] > 3)) {
			r->text = "kind 0..4, model 0..2, freq_idx 0..4, rref_idx 0..4, tab 0..3";
			return E_BAD_ARG;
		}
		if (p[0] & 1 && lcr_view != (p[1] != 0)) {
			lcr_view = p[1] != 0;
			if (lcr_view)
				lcr_need_setup = 1;
			else
				win_invalidate(1, 0x14);
		}
		if (p[0] & 2) lcr_kind = p[2];
		if (p[0] & 4) lcr_model = p[3];
		if (p[0] & 8 && lcr_fi != p[4]) { lcr_fi = p[4]; lcr_need_setup = 1; }
		if (p[0] & 16 && (lcr_ri != p[5] || lcr_custom_mohm)) { lcr_ri = p[5]; lcr_custom_mohm = 0; lcr_need_setup = 1; }
		if (p[0] & 32) lcr_hold = p[6] != 0;
		if (p[0] & 64) lcr_tab = p[7];
		if (p[0] & 128) { lcr_custom_mohm = get32(p + 8); lcr_need_setup = 1; }
		lcr_seq++;
	} else if (cmd == C_LCR_JOB) {
		if (n < 1)
			return E_BAD_LEN;
		if (p[0] > 4) {
			r->text = "action 0 stop, 1 sweep, 2 open, 3 short, 4 clear calibration";
			return E_BAD_ARG;
		}
		if (p[0] == 0) {
			if (job) job_stop();
		} else if (p[0] == 4) {
			u32 k;
			for (k = 0; k < 5; k++) cal_tab[cal_slot()][k].have = 0;
			res_valid = 0;
			lcr_seq++;
		} else {
			if (!lcr_view) {                      /* the job runs in the view's drawing */
				lcr_view = 1;
				lcr_need_setup = 0;
			}
			lcr_tab = p[0] == 1 ? 1 : 2;
			job_start(p[0]);
		}
	} else if (cmd == C_LCR_DATA) {
		u32 i;
		if (n < 1)
			return E_BAD_LEN;
		if (p[0] == 1) {
			r->out_len = lcr_cal_out(r->out, cal_slot());
			return OK;
		}
		r->out[0] = sw_n;
		r->out[1] = sw_mark;
		r->out[2] = job;
		r->out[3] = 0;
		for (i = 0; i < sw_n; i++) {
			uint8_t *q = r->out + 4 + 40 * i;
			double cr, ci;
			cal_apply(sw_re[i], sw_im[i], sw_f[i], &cr, &ci);
			put32(q, sw_f[i]);
			q[4] = sw_ok[i];
			q[5] = q[6] = q[7] = 0;
			put_s64(q + 8, sw_re[i]);
			put_s64(q + 16, sw_im[i]);
			put_s64(q + 24, cr);
			put_s64(q + 32, ci);
		}
		r->out_len = 4 + 40 * sw_n;
		return OK;
	} else if (cmd == C_LCR_CAL_SET) {
		struct cal *c;
		if (n < 36)
			return E_BAD_LEN;
		if (p[0] > 5 || p[1] > 4 || p[2] > 7) {
			r->text = "slot 0..5, freq_idx 0..4, have 0..7";
			return E_BAD_ARG;
		}
		c = &cal_tab[p[0]][p[1]];
		c->have = p[2];
		c->or_ = get_s64(p + 4);
		c->oi = get_s64(p + 12);
		c->sr = get_s64(p + 20);
		c->si = get_s64(p + 28);
		res_valid = 0;
		lcr_seq++;
		r->out_len = lcr_cal_out(r->out, p[0]);
		return OK;
	} else if (cmd != C_LCR_GET) {
		return E_UNKNOWN_CMD;
	}
	lcr_state(r->out);
	r->out_len = 76;
	return OK;
}

/* the view interface viewcore.c and mcp10.c use */
static int view_active(void) { return lcr_view; }
static void view_draw(void) { draw_lcr(); }
static void view_touch(void) { lcr_touch(); }
static void view_init(void) { make_sin_tab(); }
static int view_cmd(uint16_t cmd, const uint8_t *p, uint32_t n, struct cmd_result *r) { return lcr_cmd(cmd, p, n, r); }
