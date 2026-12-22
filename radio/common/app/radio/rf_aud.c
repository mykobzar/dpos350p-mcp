/* RADIO, R4: audio into the generator DAC through the RADIO design queue (RTL rad_audio.v — the RTL has priority).
 * Rules (RF and safety rules):
 *   - RF-9: the output is OFF at start and stays off after a scan and a station selection. Writing 0x0900 bit 0 = 1 —
 *     the only way to turn it on — exists ONLY in rf_aud_unmute(), and that is called only by the UNMUTE button (rf_ui.c).
 *   - RF-3: anything may be connected to the output — the volume at turn-on is low (10 %), ramp-up 50 ms from zero,
 *     ramp-down 20 ms to zero before 0x0900 = 0, samples always within ±3000 (the design limits once more, twice).
 *   - C0: generator PWM 2626/3990 after loading RADIO — the app only READS them (does not write);
 *     other values — audio is not turned on.
 *   - Safety rule 23: every exit path (EXIT, battery, auto power-off, sys_reset → fpga_gen_safe, error) — rf_aud_stop_now():
 *     ramp-down, 0x0900 = 0, wait for 0x0901 bit 0 = 0 (≤ 20 ms).
 * Refill: every ≥ 5 ms read 0x0901 and the fill level 0x0902, keep 15–30 ms (720…1 440 samples), a series
 * ≤ 960 samples with short strobes (≈ 0.2 ms PE1 pause with the FM allowance of 3 ms). FPGA watchdog (100 ms without samples) —
 * the output is off, "audio off", only a new press turns it on.
 * RF-15 (station/programme change — the output stays ON, FM and DAB+):
 *   - the same fs: rf_aud_hold(1) — ramp-down 20 ms to zero, then silence into the queue (zeros: the FPGA watchdog is fed, no noise, no retuning
 *     garbage), DSP audio is discarded; rf_aud_hold(0) — when the new station is good: 22.5 ms reserve and ramp-up 50 ms from zero.
 *     0x0900 is not touched, state AS_ON;
 *   - fs change (ADC clock): the design requires 0x0900 = 0 during a clock change (SCLK disappears: the queue crosses domains,
 *     the generator PWM freezes) — rf_aud_suspend(): ramp-down and OFF, but the user's intent "ON" is kept
 *     (A.resume); rf_aud_resume() after the new station turns on the same way as UNMUTE (checks, reserve, ramp-up).
 *     The intent is cleared by the user's MUTE, rf_aud_stop_now (EXIT, battery, error, scan, mode change) and any off_now with a reason
 *     (FPGA watchdog, failure). The first turn-on is still only UNMUTE on the device (RF-9). */
#include "radio.h"
#include "fpga_bus.h"

#define TGT_HI    1440u                  /* 30 ms at 48 kHz */
#define TGT_MID   1080u
#define PREFILL   1080u                  /* 22.5 ms ≥ RESUME (240): reserve for frame gaps (DIAG snapshot, PE1 pause) */
#define BURST_MAX 960u
#define RAMP_UP   2400u                  /* 50 ms */
#define RAMP_DN   960u                   /* 20 ms */
#define G_ONE     32768u
#define RING      4096u

static int aud_dab;
void rf_aud_dab(int on) { aud_dab = on; }
static struct rf_aud_status A;
static s16 ring[RING];
static u32 rh, rt;                       /* head (write), tail (read), count without wrap */
static u32 g;                            /* ramp-up/ramp-down gain, Q15 */
static u32 t_last, t_state, zeros_after;
static int last_under, rebuf, hold, resume, rel_pend;
static const char *why;
static u8 buf[2 * BURST_MAX];

static void set(int st, u32 now) { A.state = (u8)st; t_state = now; }

void rf_aud_init(void)
{
	for (u32 i = 0; i < sizeof A; i++)
		((u8 *)&A)[i] = 0;
	A.state = AS_OFF;
	A.vol_pct = 10;                      /* RF-3: low volume at start */
	rh = rt = 0;
	g = 0;
	why = 0;
}

int rf_aud_is_off(void) { return A.state == AS_OFF && !resume; }
const struct rf_aud_status *rf_aud_st(void) { return &A; }
const char *rf_aud_why(void) { return why; }

void rf_aud_push(const s16 *pcm, u32 n)
{
	if (A.state == AS_OFF || hold)
		return;                          /* retuning (RF-15): DSP audio goes past, silence goes into the queue */
	for (u32 i = 0; i < n; i++) {
		if (rh - rt >= RING)
			rt++;                        /* overflow — drop the old */
		ring[rh++ % RING] = pcm[i];
	}
}

/* sample → code offset from 0x2000: 8192 (75 kHz deviation) → 3000 codes at 100 % volume, × ramp; window ±3000 */
static s32 map(s32 x, u32 vol, u32 gq)
{
	s32 a = (x * 375) >> 10, b = a * (s32)vol / 100, c = (s32)(((s64)b * (s64)gq) >> 15);
	return c > 3000 ? 3000 : c < -3000 ? -3000 : c;
}

/* n samples into the queue (from the ring; if short — zeros). dir: +1 ramp-up, −1 ramp-down, 0 as is. → written or −1 */
static int put(u32 n, int dir)
{
	u32 i;

	if (n > BURST_MAX)
		n = BURST_MAX;
	for (i = 0; i < n; i++) {
		s32 x = rh != rt && !(dir < 0 && !g) ? ring[rt++ % RING] : 0, v;   /* ramp-down finished — silence, the ring is not consumed */
		if (dir > 0 && g < G_ONE) {
			g += G_ONE / RAMP_UP;
			if (g > G_ONE)
				g = G_ONE;
		} else if (dir < 0) {
			g = g > G_ONE / RAMP_DN ? g - G_ONE / RAMP_DN : 0;
		}
		v = map(x, A.vol_pct, g);
		if (v == 3000 || v == -3000)
			A.clamped++;
		buf[2 * i] = (u8)v;
		buf[2 * i + 1] = (u8)((u32)v >> 8);
	}
	if (!n)
		return 0;
	{
		u32 t0 = time_us();
		if (rf_wfast(R_AUD_PORT, buf, 2 * n))
			return -1;
		t0 = time_us() - t0;
		if (t0 > A.burst_max_us)
			A.burst_max_us = t0;
	}
	A.written += n;
	A.gain = g;
	A.bursts++;
	return (int)n;
}

/* 0x0900 bit 0 = 0 by a read (review R4 N-5) */
static int ctl_is_off(void)
{
	int c = rf_r8(R_AUD_CTL);
	return c >= 0 && !(c & 1);
}

static void off_now(const char *w)       /* 0x0900 = 0 and wait for OFF (≤ 30 ms; the design ramps down itself in ≈ 13 ms, rad_audio k = 11) */
{
	u32 t0 = time_us();

	for (int k = 0; k < 3; k++) {        /* write with a read-back check (up to 3 times) */
		rf_w8(R_AUD_CTL, 0);
		if (ctl_is_off())
			break;
	}
	while (time_us() - t0 < 30000u) {
		int st = rf_r8(R_AUD_ST);
		if (st >= 0 && !(st & 1))
			break;
		wdog_feed();
		rf_bus_resume();                 /* P-6: waiting — without holding the bus (the stream runs, PE1 = 1) */
		delay_us(500);
	}
	A.state = AS_OFF;
	g = 0;
	rh = rt = 0;
	hold = 0;
	if (w) {
		why = w;
		resume = 0;                      /* failure / watchdog: again — only UNMUTE */
	}
	A.hold = 0;
	A.resume = (u8)resume;
}

static int arm(void);
int rf_aud_unmute(void)
{
	if (A.state != AS_OFF)
		return 0;
	why = 0;
	if (arm())
		return -1;
	resume = 1;                          /* the user's intent "ON" (RF-15) */
	A.resume = 1;
	return 0;
}

/* checks and start of AS_START (writing 0x0900 bit 0 = 1 — only in feed AS_START after the reserve) */
static int arm(void)
{
	const struct rf_status *s = rf_st();
	int st, ofs, amp;

	if (s->state != RS_PLAY || !s->f_hz) {
		why = "select a station first";
		return -1;
	}
	if (!s->clk1_ok || batt_guard_state() == RB_STOPPED || !fpga_bus_admitted()) {
		why = "Audio not available now";
		return -1;
	}
	ofs = rf_r16(R_PWM_OFS);
	amp = rf_r16(R_PWM_AMP);
	if (ofs != 2626 || amp != 3990) {
		why = "Audio output not available (generator setup)";
		return -1;
	}
	st = rf_r8(R_AUD_ST);
	if (st < 0 || (st & 1) || !(st & 0x10)) {
		why = "Audio not ready - try again";
		return -1;
	}
	if (!rf_clk_ok()) {
		why = "Receiver not running";
		return -1;
	}
	rf_w8(R_AUD_CTL, 0x02);              /* clear the queue (executed only in OFF; bit 0 = 0 — does not turn the output on) */
	rh = rt = 0;
	g = 0;
	A.wd_fired = 0;
	last_under = rebuf = 0;
	hold = 0;
	A.hold = 0;
	set(AS_START, time_ms());
	rf_bus_resume();
	return 0;
}

void rf_aud_mute(void)
{
	resume = 0;                          /* the user's MUTE clears the intent */
	A.resume = 0;
	hold = 0;
	A.hold = 0;
	if (A.state == AS_START) {
		off_now(0);
		return;
	}
	if (A.state == AS_ON) {
		zeros_after = 0;
		set(AS_RAMP, time_ms());
	}
}

void rf_aud_vol(int dir)
{
	u32 v = A.vol_pct;

	if (dir > 0)
		v += v < 20 ? 2 : 5;
	else
		v -= v <= 20 ? 2 : 5;
	A.vol_pct = (u8)(v < 2 ? 2 : v > 100 ? 100 : v);
}

/* one refill step (every ≥ 5 ms; when stopping — every call) */
static void feed(u32 now, int force)
{
	int st, fl;
	u32 fill, n;

	if (!force && now - t_last < 5)
		return;
	t_last = now;
	st = rf_r8(R_AUD_ST);
	fl = rf_r16(R_AUD_FILL);
	if (st < 0 || fl < 0) {
		off_now("Audio off (FPGA read error)");
		return;
	}
	fill = (u32)fl & 0xFFFu;
	A.fill = (u16)fill;
	A.clk_ok = (st & 0x10) != 0;
	switch (A.state) {
	case AS_START:
		if (rh - rt >= PREFILL) {
			if (put(BURST_MAX, +1) < 0 || put(PREFILL - BURST_MAX, +1) < 0) {
				off_now("Audio off (receiver clock lost)");
				return;
			}
			fl = rf_r16(R_AUD_FILL);
			if (fl < 240) {
				off_now("Audio off (no data)");
				return;
			}
			rf_w8(R_AUD_CTL, 0x01);      /* TURN-ON — only here, only after the user's UNMUTE (RF-9) */
			set(AS_ON, now);
		} else if (now - t_state > 300)
			off_now("Audio off (no sound from receiver)");
		return;
	case AS_ON:
		if (st & 0x08) {                 /* FPGA watchdog: the output was turned off by the design */
			A.wd_fired = 1;
			off_now("Audio off (timeout) - press UNMUTE");
			return;
		}
		if (!(st & 1) && now - t_state > 50) {
			off_now("Audio output went off - press UNMUTE");
			return;
		}
		if ((st & 4) && !last_under) {
			A.under++;
			g = 0;                       /* after running empty — again from the ramp-up */
			rebuf = 1;
		}
		last_under = (st & 4) != 0;
		if (hold || (rebuf && rh - rt < PREFILL)) {
			/* RF-15: retuning or the reserve after it — audio ramp-down to zero, then silence (zeros), fill ≈ 22 ms */
			n = fill < TGT_MID ? TGT_MID - fill : 0;
			if (n && put(n, -1) < 0)
				off_now("Audio off (receiver clock lost)");
			if (hold && rel_pend && !g)
				rf_aud_hold(0);              /* the ramp-down reached zero — now lift the silence */
			if (!hold && rh - rt >= PREFILL)
				rebuf = 0;
			return;
		}
		rebuf = 0;
		n = fill < TGT_HI ? TGT_HI - fill : 0;
		if (n > rh - rt)
			n = rh - rt;
		while (n) {
			int w = put(n, +1);
			if (w < 0) {
				off_now("Audio off (receiver clock lost)");
				return;
			}
			n -= (u32)w;
		}
		{
			s32 e = (s32)fill - (s32)TGT_MID;   /* 48 kHz rate under the DAC: −1 ppm per sample of deviation, ≤ ±500 ppm */
			if (!aud_dab)                /* R6: in DAB mode the rate is adjusted by the module (dabm_aud) */
				fmg_ppm(e > 500 ? -500 : e < -500 ? 500 : -e);
		}
		return;
	case AS_RAMP:
		if (g) {                         /* ramp-down 20 ms as room in the queue allows (do not overfill: 2 048) */
			n = fill < TGT_HI ? TGT_HI - fill : 0;
			if (n && put(n, -1) < 0)
				off_now("Audio off (receiver clock lost)");
		} else if (zeros_after < 480) {      /* 10 ms of zeros after the ramp-down */
			put(480, -1);
			zeros_after += 480;
		} else if (fill < 300 || now - t_state > 120) {   /* only zeros in the queue: turn off before it runs empty */
			rf_w8(R_AUD_CTL, 0);         /* output: the design ramps down k = 11, then OFF */
			set(AS_OFFING, now);
		}
		return;
	case AS_OFFING:
		if (!(st & 1)) {
			if (ctl_is_off()) {          /* review R4 N-5: OFF — only with 0x0900 bit 0 = 0 checked by a read */
				A.state = AS_OFF;
				g = 0;
				rh = rt = 0;
			} else
				rf_w8(R_AUD_CTL, 0);
		} else if (now - t_state > 50) {
			rf_w8(R_AUD_CTL, 0);         /* the design did not confirm OFF within 50 ms: write 0x0900 = 0 once more and check */
			if (ctl_is_off() && now - t_state > 100) {
				A.state = AS_OFF;        /* 0x0900 = 0 confirmed; the design ramp-down (k = 11) and the FPGA watchdog finish turning the output off */
				g = 0;
				rh = rt = 0;
				why = "Audio off not confirmed - check output";
			}
		}
		return;
	}
}

/* RF-15: retuning within the same fs — output ON, silence with a smooth ramp-down/ramp-up */
void rf_aud_hold(int on)
{
	if (A.state == AS_START && on) {
		rh = rt;                         /* not turned on yet: the reserve — anew, from the new station */
		t_state = time_ms();
		return;
	}
	if (A.state != AS_ON)
		return;
	if (on && !hold) {
		hold = 1;
		rebuf = 0;
	} else if (!on && hold) {
		if (g) {                         /* the ramp-down is still running — first to zero (otherwise a jump), lift the silence later (feed) */
			rel_pend = 1;
			return;
		}
		hold = 0;
		rel_pend = 0;
		rt = rh;                         /* the old — past; the new station from the reserve and a ramp-up from zero */
		rebuf = 1;
	} else if (on)
		rel_pend = 0;
	A.hold = (u8)hold;
}
int rf_aud_silent(void) { return A.state == AS_OFF || (hold && !g); }

/* RF-15: ADC clock change — 0x0900 = 0, the intent "ON" is kept */
void rf_aud_suspend(void)               /* without waiting: ramp-down over main-loop steps (the stream runs — do not hold PE1) */
{
	hold = 0;
	A.hold = 0;
	if (A.state == AS_START)
		off_now(0);
	else if (A.state == AS_ON) {
		zeros_after = 0;
		set(AS_RAMP, time_ms());
	}
}
void rf_aud_suspend_now(void)           /* fallback: the ramp-down did not finish within 300 ms — with waiting */
{
	int keep = resume;
	rf_aud_stop_now();
	resume = keep;
	A.resume = (u8)keep;
}
/* the new station is good: if the user left "ON" — turn on again (the same path as UNMUTE); lift the silence */
void rf_aud_resume(void)
{
	if (A.state == AS_OFF && resume) {
		if (arm()) {
			resume = 0;                  /* cannot turn on (battery, design, no clk_dac) — again only UNMUTE */
			A.resume = 0;
		}
	} else
		rf_aud_hold(0);
}

void rf_aud_step(u32 now)
{
	if (A.state == AS_OFF)
		return;
	feed(now, 0);
	rf_bus_resume();
}

void rf_aud_stop_now(void)
{
	u32 t0 = time_ms();

	resume = 0;                          /* exit paths / scan / mode change — the intent is cleared (rf_aud_suspend would bring it back) */
	A.resume = 0;
	hold = 0;
	A.hold = 0;
	if (!fpga_bus_admitted())
		return;
	if (A.state == AS_OFF) {
		int c = rf_r8(R_AUD_CTL);        /* just-in-case protection: the output is on without us — turn it off */
		if (c > 0 && (c & 1))
			off_now(0);
		return;
	}
	if (A.state == AS_START) {
		off_now(0);
		return;
	}
	if (A.state == AS_ON) {
		zeros_after = 0;
		set(AS_RAMP, t0);
	}
	while (A.state != AS_OFF && time_ms() - t0 < 200) {
		feed(time_ms(), 1);
		wdog_feed();
		rf_bus_resume();                 /* P-6: between ramp-down steps the bus is released (PE1 pause ≤ 3 ms) */
		delay_us(1000);
	}
	if (A.state != AS_OFF)
		off_now(0);
}

/* Core hook (hooks.c — weak empty one; wdog.c sys_reset calls fpga_gen_safe(1)): before a restart — turn the audio output off,
 * stop the stream (safety rule 23). Also fires from crash_handler → sys_reset. */
void fpga_gen_safe(int at_exit)
{
	(void)at_exit;
	if (fpga_bus_admitted())
		radio_stop_all();
}
