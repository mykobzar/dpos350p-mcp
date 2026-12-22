/* RADIO, R4: glue between the app and the FM receiver (fm/ — copy of fm/c, R4-v/R4-g, unchanged). Floating point — only here
 * and in fm/ (rule of dsp/dsp.h: VFP/NEON only in dsp files; radio/ receives integers). One fm_rx_t structure (≈ 255 KB .bss). */
#include "radio.h"
#include "text.h"
#include "dsp.h"
#include "fm_rx.h"

static fm_rx_t rx;
static int on;
static u32 last_fs, last_r2;   /* fs and R2 of the last fm_rx_init (RF-15: fast retune) */

#ifdef FMG_HOST_COST                     /* PC checks only (host/run_host.sh): the time of the full filter design — into virtual time */
void fmg_host_init_cost(void);
#endif
int fmg_init(u32 fs_hz, u32 r2, u32 f_tune_hz)
{
	fm_rx_cfg_t c;

	fm_rx_default(&c, (double)fs_hz / (16.0 * (double)r2), 2);   /* DDC output fs/(16·R2) → ÷4 → 260…309 kS/s */
	c.f_tune = (double)f_tune_hz;
	c.stereo_out = 0;                    /* mono M = (L+R)/2 — the generator has one output */
	on = fm_rx_init(&rx, &c) == 0;
#ifdef FMG_HOST_COST
	fmg_host_init_cost();                /* R4-r-2 (review R4r-1): the former --wrap=fmg_init did not see the call from fmg_retune (same file) */
#endif
	last_fs = fs_hz;
	last_r2 = r2;
	return on ? 0 : -1;
}

/* RF-15: retune at the same fs and R2 — without filter design (fm_rx_init ≈ 0.1–0.2 s on the A7 — during that time the FPGA audio watchdog,
 * 100 ms without samples, would switch the output off): path filters and 48 kHz resampling stay the same; reset — measurements, pilot PLL, RDS (new
 * station: PS/RT/PI/AF), de-emphasis, audio ring. Otherwise — a full fmg_init. */
int fmg_retune(u32 fs_hz, u32 r2, u32 f_tune_hz)
{
	/* R4-r-2 (review R4r-1): "the same fs" — with a 500 ppm tolerance (the filters and resampler do not care about such a difference): otherwise a small
	 * fs correction caused a full 0.1–0.2 s design on the "audio does not drop" path */
	u32 dfs = fs_hz > last_fs ? fs_hz - last_fs : last_fs - fs_hz;
#ifdef RF_HOST_MUT_REFFS                 /* PC only: mutant "as R4-r" — exact fs comparison */
	if (!on || dfs || r2 != last_r2)
#else
	if (!on || dfs > last_fs / 2000u || r2 != last_r2)
#endif
		return fmg_init(fs_hz, r2, f_tune_hz) ? -1 : 1;
	fm_meas_init(&rx.m, rx.fs, rx.fe.h_ch, rx.fe.nch, rx.cfg.deemph_tau);
	rx.m.f_tune = (double)f_tune_hz;
	rx.cfg.f_tune = (double)f_tune_hz;
	fm_pll_init(&rx.pll, rx.fs, rx.cfg.pll_fn);
	fm_rds_init(&rx.rds, rx.cfg.rds_max_burst);
	fm_rdsdem_init(&rx.rd, rx.fs, &rx.rds);
	fm_deemph_init(&rx.de, rx.fs, rx.cfg.deemph_tau);
	rx.ard = rx.awr;
	return 0;
}

void fmg_feed(const s16 *iq, u32 n)
{
	if (on)
		fm_rx_feed(&rx, iq, (int)n);
}

u32 fmg_audio(s16 *out, u32 max)
{
	return on ? (u32)fm_rx_audio(&rx, out, (int)max) : 0u;
}

void fmg_ppm(s32 ppm)
{
	if (on)
		fm_resamp_ppm(&rx.rs, (float)ppm);
}

static s16 x10(float v)
{
	float r = v * 10.0f;
	if (r > 32000.0f)
		r = 32000.0f;
	if (r < -32000.0f)
		r = -32000.0f;
	return (s16)(r < 0 ? r - 0.5f : r + 0.5f);
}


void fmg_status(struct fmg_status *s)
{
	fm_status_t st;

	if (!on) {
		unsigned char *p = (unsigned char *)s;
		for (u32 i = 0; i < sizeof *s; i++)
			p[i] = 0;
		s->rf_db10 = s->cn_db10 = s->cn_mpx_db10 = -1000;
		return;
	}
	fm_rx_status(&rx, &st);
	s->rf_db10 = x10(st.m.rf_dbfs);
	s->cn_db10 = x10(st.m.cn_m2m4_db);
	s->cn_mpx_db10 = x10(st.m.cn_mpx_db);
	s->snr_mono_db10 = x10(st.m.snr_mono_est_db);
	s->f_off_hz = (s32)(st.m.f_off_hz < 0 ? st.m.f_off_hz - 0.5f : st.m.f_off_hz + 0.5f);
	s->pilot_pct10 = x10(st.m.pilot_pct);
	s->dev_khz10 = x10(st.m.dev_peak_khz);
	s->mpx_dbr100 = x10(st.m.mpx_power_dbr * 10.0f);
	s->multipath_pct10 = x10(st.m.multipath_pct);
	s->bler_pct10 = x10(st.rds_bler * 100.0f);
	s->bler_raw_pct10 = x10(st.rds_bler_raw * 100.0f);
	s->carrier = (unsigned char)st.carrier;
	s->stereo = (unsigned char)st.stereo;
	s->rds_sync = (unsigned char)st.rds_sync;
	s->frames = st.frames;
	s->aud_drop = st.aud_drop;
	s->rds_blocks = rx.rds.n_blocks;
}

int fmg_ps(char *out, u32 cap)
{
	if (!on || !rx.rds.ps_ok)
		return 0;
	return rds_text_to_ui(rx.rds.ps, 8, out, (int)cap);   /* text/: EBU Latin (EN 62106 annex E), font characters */
}

int fmg_rt(char *out, u32 cap, u32 *ver)
{
	if (!on || !rx.rds.rt_ok)
		return 0;
	if (ver)
		*ver = rx.rds.rt_ver;
	return rds_text_to_ui(rx.rds.rt, rx.rds.rt_len, out, (int)cap);
}

int fmg_rtp(int type, char *out, u32 cap)
{
	int len;
	const uint8_t *p;

	if (!on || !(p = fm_rds_rtp(&rx.rds, type, &len)))
		return 0;
	return rds_text_to_ui(p, len, out, (int)cap);
}

int fmg_pi(void) { return on && rx.rds.pi >= 0 ? (int)rx.rds.pi : -1; }
int fmg_pty(void) { return on && rx.rds.pi >= 0 ? rx.rds.pty : -1; }
int fmg_tp_ta(void) { return on && rx.rds.pi >= 0 ? (rx.rds.tp ? 1 : 0) | (rx.rds.ta ? 2 : 0) : -1; }

int fmg_ct(u32 *hhmm)
{
	if (!on || !rx.rds.ct.valid)
		return 0;
	*hhmm = (u32)rx.rds.ct.lh * 100u + (u32)rx.rds.ct.lmi;
	return 1;
}

int fmg_ct_ver(u32 *hhmm, u32 *ver)
{
	if (!fmg_ct(hhmm))
		return 0;
	*ver = rx.rds.groups_seen[4][0];
	return 1;
}

/* AF method A (fm_rds.c: bit field of codes 1…204; code k = 87.5 + 0.1·k MHz) */
int fmg_af(u32 *khz, u32 max)
{
	int n = 0;
	if (!on)
		return 0;
	for (int k = 1; k <= 204; k++)
		if (rx.rds.af[k >> 3] >> (k & 7) & 1) {
			if ((u32)n < max)
				khz[n] = 87500u + 100u * (u32)k;
			n++;
		}
	return n;
}
