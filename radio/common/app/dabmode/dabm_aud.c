/* RADIO, R6: DAB+ audio -> THE SAME DAC queue as FM: rf_aud_push() (radio/rf_aud.c). The module does NOT turn the output on and
 * does not write registers (RF-9: only rf_aud_unmute() turns it on, on the user's UNMUTE button); it only feeds audio
 * while rf_aud is in START/ON.
 *   - mono (L+R)/2, 48 kHz — done by dab/pipe (dp_aud); full scale 32 767 -> >> 2 = 8 191 -> 3 000 codes at 100 %
 *     (rf_aud scale: 8 192 = FM deviation 75 kHz -> 3 000), × volume; the 0x2000 ± 3000 window is kept by rf_aud;
 *   - DAB+ arrives in bursts of 120 ms: start after UNMUTE — when the path ring holds ≥ DP_AUD_START (160 ms; when the button is pressed
 *     audio is already accumulating — the last 160 ms are taken, older audio is discarded); after that ≈ 50 ms is kept in the rf_aud ring, the rest
 *     waits in the path ring; audio ppm — from the smoothed (≈ 1 s) reserve "DAC queue + rf_aud ring + path ring" relative to
 *     DP_AUD_TARGET (dab/pipe/dp_aud.h);
 *   - no DAB audio (service change, lock, NO SYNC) while a service is selected — silence (zeros), so that the FPGA watchdog (100 ms)
 *     does not turn the output off; longer than 10 s (3 s without a service) — rf_aud_mute() (smooth ramp-down, output off).
 * How much is in the rf_aud ring: fed − (written to the queue since start); in START/ON rf_aud writes only from the ring. */
#include "dabm_int.h"
#include "radio.h"

#define RF_TGT   2400u                   /* keep in the rf_aud ring (50 ms; the rf_aud ring is 4 096) */
#define RF_LOW   480u
#define CHUNK    960u
#define BRIDGE_MAX_MS 3000u              /* service not selected / not tuned */
#define BRIDGE_EXP_MS 10000u             /* service selected, stream running (dab/c relock after a break — up to ≈ 3–4 s) */

enum { AM_IDLE, AM_WAIT, AM_PLAY };
static u8 am, started;
static u32 t_last, w0, pushed, rebuf, t_bridge;
static s32 tot_avg;                      /* smoothed reserve, samples × 256 */
static s16 buf[CHUNK];

void dabm_aud_reset(void)
{
	am = AM_IDLE;
	started = 0;
	t_last = 0;
	rebuf = 0;
}
u32 dabm_aud_rebuf(void) { return rebuf; }

static void push_zeros(u32 n)
{
	for (u32 i = 0; i < CHUNK; i++)
		buf[i] = 0;
	while (n) {
		u32 k = n > CHUNK ? CHUNK : n;
		rf_aud_push(buf, k);
		pushed += k;
		n -= k;
	}
}

static void move(u32 n)                   /* from the path ring into the rf_aud ring */
{
	while (n) {
		int k = dab_pipe_audio_read(&dabm_P, buf, (int)(n > CHUNK ? CHUNK : n));
		if (k <= 0)
			break;
		for (int i = 0; i < k; i++)
			buf[i] = (s16)(buf[i] >> 2);
		rf_aud_push(buf, (u32)k);
		pushed += (u32)k;
		n -= (u32)k;
	}
}

void dabm_aud_pump(u32 now, int expect)
{
	const struct rf_aud_status *a;
	u32 est, avail, fill;

	if (now - t_last < 5u)
		return;
	t_last = now;
	a = rf_aud_st();
	if (a->state != AS_START && a->state != AS_ON) {
		started = 0;                             /* OFF / ramp-down: feed nothing; the path accumulates (old audio is pushed out) */
		am = AM_IDLE;
		return;
	}
	if (!started) {                              /* UNMUTE just pressed (rf_aud_unmute has cleared its ring) */
		started = 1;
		w0 = a->written;
		pushed = 0;
		avail = dab_pipe_audio_avail(&dabm_P);
		if (avail > DP_AUD_START) {              /* the last 160 ms, discard the older audio */
			u32 d = avail - DP_AUD_START;
			while (d) {
				int k = dab_pipe_audio_read(&dabm_P, buf, (int)(d > CHUNK ? CHUNK : d));
				if (k <= 0) break;
				d -= (u32)k;
			}
		}
		am = AM_WAIT;
		t_bridge = now;
	}
	est = pushed - (a->written - w0);
	if ((s32)est < 0)
		est = 0;
	avail = dab_pipe_audio_avail(&dabm_P);
	fill = a->fill;
	if (am == AM_PLAY && avail == 0 && est < RF_LOW) {
		am = AM_WAIT;                            /* DAB audio has run out: accumulate a reserve again, silence meanwhile */
		rebuf++;
		t_bridge = now;
	}
	if (am == AM_WAIT) {
		if (avail >= DP_AUD_START) {
			am = AM_PLAY;
			tot_avg = (s32)(fill + est + avail) << 8;
		} else {
			if (a->state == AS_ON && now - t_bridge > (expect ? BRIDGE_EXP_MS : BRIDGE_MAX_MS)) {
				rf_aud_mute();                   /* no DAB audio for longer than 10 s (3 s without a service): ramp-down, output off */
				return;
			}
			if ((expect || a->state == AS_ON) && est < RF_TGT)
				push_zeros(RF_TGT - est);        /* silence keeps the queue fed (FPGA watchdog 100 ms), START gets a reserve */
			return;
		}
	}
	/* AM_PLAY */
	if (est < RF_TGT)
		move(RF_TGT - est < avail ? RF_TGT - est : avail);
	{
		s32 tot = (s32)(fill + est + dab_pipe_audio_avail(&dabm_P));
		tot_avg += ((tot << 8) - tot_avg) / 200;    /* ≈ 1 s at a 5 ms step */
		s32 e = (tot_avg >> 8) - (s32)DP_AUD_TARGET, ppm = -e / 10;
		ppm = ppm > 200 ? 200 : ppm < -200 ? -200 : ppm;
		dab_pipe_audio_ppm(&dabm_P, (float)ppm);
	}
}
