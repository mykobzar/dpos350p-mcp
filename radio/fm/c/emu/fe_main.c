/* R4-v/R4-g. Entry points of the fm_rx chain for the A7 emulator (fm_emu.py, unicorn) and for the PC (fe_host.c): not for the device.
   fe_init → fe_run (the whole input in chunks of 1532, as fm_host/t_rx) → audio, MPX of each frame (on_mpx) and RDS/measurement results. */
#include "fm_rx.h"

static fm_rx_t rx;
static int16_t *mpx_out;
static uint32_t mpx_n, mpx_cap;

typedef struct {                   /* result for comparison (identical on PC and A7: only int32/float) */
	int32_t pi, ps_ok, rt_ok, rt_len, pty, n_blocks, n_raw_err, n_uncorr, frames, aud_drop, stereo, rds_sync;
	uint8_t ps[8], rt[64];
	float cn_m2m4, cn_mpx, f_off, pilot_hz, blend, rds_phase, rds_snr, dev_peak;
} fe_res_t;

int fe_init(uint32_t fs_in_hz, int nhb, int stereo);
uint32_t fe_run(const int16_t *iq, uint32_t n, int16_t *aud, uint32_t aud_cap, int16_t *mpx, uint32_t mcap, uint32_t *mpx_got);
void fe_result(fe_res_t *r);
uint32_t fe_rx_size(void);

static void on_mpx(void *ctx, const int16_t *m, int n)
{
	(void)ctx;
	for (int i = 0; i < n && mpx_n < mpx_cap; i++)
		mpx_out[mpx_n++] = m[i];
}

int fe_init(uint32_t fs_in_hz, int nhb, int stereo)
{
	fm_rx_cfg_t c;
	fm_rx_default(&c, (double)fs_in_hz, nhb);
	c.stereo_out = stereo;
	int r = fm_rx_init(&rx, &c);
	rx.on_mpx = on_mpx;
	return r;
}

/* → audio samples per channel; *mpx_got — MPX samples */
uint32_t fe_run(const int16_t *iq, uint32_t n, int16_t *aud, uint32_t aud_cap, int16_t *mpx, uint32_t mcap, uint32_t *mpx_got)
{
	const uint32_t CH = 1532;
	int nch = rx.cfg.stereo_out ? 2 : 1;
	uint32_t na = 0;
	mpx_out = mpx;
	mpx_cap = mcap;
	mpx_n = 0;
	for (uint32_t i = 0; i < n; i += CH) {
		int k = (int)(n - i < CH ? n - i : CH);
		fm_rx_feed(&rx, iq + 2 * i, k);
		int m;
		while (na < aud_cap && (m = fm_rx_audio(&rx, aud + nch * na, (int)(aud_cap - na))) > 0)
			na += (uint32_t)m;
	}
	*mpx_got = mpx_n;
	return na;
}

void fe_result(fe_res_t *r)
{
	fm_status_t st;
	fm_rx_status(&rx, &st);
	r->pi = rx.rds.pi; r->ps_ok = rx.rds.ps_ok; r->rt_ok = rx.rds.rt_ok; r->rt_len = rx.rds.rt_len; r->pty = rx.rds.pty;
	r->n_blocks = (int32_t)rx.rds.n_blocks; r->n_raw_err = (int32_t)rx.rds.n_raw_err; r->n_uncorr = (int32_t)rx.rds.n_uncorr;
	r->frames = (int32_t)st.frames; r->aud_drop = (int32_t)st.aud_drop; r->stereo = st.stereo; r->rds_sync = st.rds_sync;
	for (int i = 0; i < 8; i++) r->ps[i] = rx.rds.ps[i];
	for (int i = 0; i < 64; i++) r->rt[i] = rx.rds.rt[i];
	r->cn_m2m4 = st.m.cn_m2m4_db; r->cn_mpx = st.m.cn_mpx_db; r->f_off = st.m.f_off_hz; r->pilot_hz = st.pilot_hz;
	r->blend = st.blend; r->rds_phase = st.rds_phase_deg; r->rds_snr = st.rds_snr_db; r->dev_peak = st.m.dev_peak_khz;
}

uint32_t fe_rx_size(void)
{
	return sizeof rx;
}
