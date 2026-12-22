/* R4-v. Receiver: assembly of the blocks (model rx.FmRx._frame), B5 AFC, B10 blending. */
#include "fm_rx.h"
#include "fm_math.h"

#if defined(FM_PROF) && FM_PROF
uint64_t fm_prof_now(void);
#define PT() uint64_t pt_ = fm_prof_now(), pt2_
#define PK(k) (pt2_ = fm_prof_now(), rx->prof[k] += pt2_ - pt_, pt_ = pt2_)
#else
#define PT() do { } while (0)
#define PK(k) do { } while (0)
#endif

void fm_rx_default(fm_rx_cfg_t *c, double fs_in, int nhb)
{
	c->fs_in = fs_in;
	c->nhb = nhb;
	c->fs_audio = 48000;
	c->f_tune = 98.3e6;
	c->stereo_out = 0;
	c->stereo_mode = FM_ST_AUTO;
	c->afc = 1;
	c->k_afc = 0.003f;
	c->chan_taps = 31;
	c->cic_comp = 0;
	c->rds_max_burst = 2;
	c->deemph_tau = 50e-6f;
	c->pll_fn = 10.0f;
	c->blend_lo = 15;
	c->blend_hi = 25;
	c->f_if = 0;
}

int fm_rx_init(fm_rx_t *rx, const fm_rx_cfg_t *c)
{
	uint8_t *p = (uint8_t *)rx;
	for (size_t i = 0; i < sizeof *rx; i++)
		p[i] = 0;
	const uint8_t *cs = (const uint8_t *)c;       /* no memcpy (bare-metal) */
	for (size_t i = 0; i < sizeof *c; i++)
		((uint8_t *)&rx->cfg)[i] = cs[i];
	fm_dsp_init();
	if (fm_front_init(&rx->fe, c->fs_in, c->nhb, c->chan_taps, c->cic_comp))
		return -1;
	double fs = rx->fs = rx->fe.fs;
	fm_meas_init(&rx->m, fs, rx->fe.h_ch, rx->fe.nch, c->deemph_tau);
	rx->m.f_tune = c->f_tune;
	fm_pll_init(&rx->pll, fs, c->pll_fn);
	fm_rds_init(&rx->rds, c->rds_max_burst);
	fm_rdsdem_init(&rx->rd, fs, &rx->rds);
	fm_deemph_init(&rx->de, fs, c->deemph_tau);
	if (fm_resamp_init(&rx->rs, fs, c->fs_audio))
		return -1;
	rx->gq = fm_lround(2 / fm_sinc(38e3 / fs) * 16384);
	rx->f_corr = c->f_if;
	return 0;
}

static void aud_put(fm_rx_t *rx, const int16_t *l, const int16_t *r, int n)
{
	int nc = rx->cfg.stereo_out ? 2 : 1;
	for (int i = 0; i < n; i++) {
		if (rx->awr - rx->ard >= FM_AUD_RING) {   /* overflow: drop the old data */
			rx->ard++;
			rx->aud_drop++;
		}
		uint32_t k = rx->awr % FM_AUD_RING;
		rx->aud[nc * k] = l[i];
		if (nc == 2)
			rx->aud[2 * k + 1] = r[i];
		rx->awr++;
	}
}

int fm_rx_audio(fm_rx_t *rx, int16_t *out, int max)
{
	int nc = rx->cfg.stereo_out ? 2 : 1, n = 0;
	while (n < max && rx->ard != rx->awr) {
		uint32_t k = rx->ard % FM_AUD_RING;
		for (int c = 0; c < nc; c++)
			out[nc * n + c] = rx->aud[nc * k + c];
		rx->ard++;
		n++;
	}
	return n;
}

static void frame(fm_rx_t *rx, int16_t *x)
{
	const int n = FM_FRAME;
	const fm_rx_cfg_t *c = &rx->cfg;
	fm_meas_t *m = &rx->m;
	rx->frames++;
	PT();
	fm_meas_rf(m, x, n);
	/* B1 + B2, B3, B4 */
	fm_front_mix_ch(&rx->fe, x, n, rx->f_corr, rx->xc);
	PK(FM_P_B12);
	fm_meas_env(m, rx->xc, n);
	PK(FM_P_B3);
	int64_t sum = fm_front_disc(&rx->fe, rx->xc, n, rx->mpx);
	PK(FM_P_B4);
	if (rx->on_mpx)
		rx->on_mpx(rx->ctx, rx->mpx, n);
	/* B5: AFC (jump acquisition by the mean over 8 frames, then a slow loop) */
	float dc = (float)sum / n / FM_MPX_ONE;
	fm_meas_offset(m, rx->f_corr, dc * (float)FM_DEV);
	if (c->afc && m->nfr > 3 && fm_meas_cn_m2m4(m) > 6) {
		rx->dc_acc += dc;
		if (++rx->dc_n == 8) {
			float m8 = rx->dc_acc / 8 * (float)FM_DEV;
			rx->dc_acc = 0;
			rx->dc_n = 0;
			if (m8 > 1000 || m8 < -1000) {
				rx->f_corr += m8;
				m->have &= ~16;                  /* resid = None */
			}
		}
		rx->f_corr += c->k_afc * dc * (float)FM_DEV;
	}
	fm_meas_mpx(m, rx->mpx, n);
	PK(FM_P_M);
	/* B6, R1–R2 */
	fm_pll_run(&rx->pll, rx->mpx, n, rx->th);
	PK(FM_P_B6);
	fm_rdsdem_run(&rx->rd, rx->mpx, rx->th, n, rx->pll.locked);
	PK(FM_P_R);
	/* B8, B9 (mono — only M) */
	int st = c->stereo_out;
	fm_deemph_run(&rx->de, 0, rx->mpx, n, rx->dm);
	if (st) {
		fm_stereo_run(rx->mpx, rx->th, n, rx->gq, rx->s);
		fm_deemph_run(&rx->de, 1, rx->s, n, rx->ds);
	}
	int16_t *const in[2] = {rx->dm, rx->ds};
	int16_t *const ya[2] = {rx->ya[0], rx->ya[1]};
	PK(FM_P_B78);
	int ny = fm_resamp_run(&rx->rs, st ? 2 : 1, in, n, ya);
	PK(FM_P_B9);
	/* B10: blending by the MPX noise C/N, down at once, up ~0.5 s */
	float bt;
	if (c->stereo_mode == FM_ST_MONO)
		bt = 0;
	else if (c->stereo_mode == FM_ST_FORCE)
		bt = 1;
	else if (rx->pll.locked) {
		bt = (fm_meas_cn_mpx(m) - c->blend_lo) / (c->blend_hi - c->blend_lo);
		bt = bt < 0 ? 0 : bt > 1 ? 1 : bt;
	} else
		bt = 0;
	rx->b += bt > rx->b ? 0.1f * (bt - rx->b) : (bt - rx->b);
	if (st) {
		int32_t bq = fm_lround(rx->b * 32768.0f);
		for (int i = 0; i < ny; i++) {
			int32_t M = ya[0][i], S = (ya[1][i] * bq + (1 << 14)) >> 15;
			ya[0][i] = fm_sat16(M + S);
			ya[1][i] = fm_sat16(M - S);
		}
		fm_dcblk_run(&rx->dcb, 1, ya[1], ny);
	}
	fm_dcblk_run(&rx->dcb, 0, ya[0], ny);
	aud_put(rx, ya[0], ya[1], ny);
	PK(FM_P_B10);
	m->pilot_lvl = fm_pll_level(&rx->pll);
	m->pilot_lock = rx->pll.locked;
}

int fm_rx_feed(fm_rx_t *rx, const int16_t *iq, int n)
{
	int nf = 0;
	while (n > 0) {
		int k = n > FM_IN_BLK ? FM_IN_BLK : n;
		PT();
		rx->nfrm += fm_front_decim(&rx->fe, iq, k, rx->frm + 2 * rx->nfrm);
		PK(FM_P_B0);
		iq += 2 * k;
		n -= k;
		while (rx->nfrm >= FM_FRAME) {
			frame(rx, rx->frm);
			rx->nfrm -= FM_FRAME;
			for (int i = 0; i < 2 * rx->nfrm; i++)
				rx->frm[i] = rx->frm[2 * FM_FRAME + i];
			nf++;
		}
	}
	return nf;
}

void fm_rx_status(const fm_rx_t *rx, fm_status_t *st)
{
	fm_meas_report(&rx->m, &st->m);
	st->carrier = fm_meas_cn_m2m4(&rx->m) > 6;
	st->stereo = rx->pll.locked;
	st->blend = rx->b;
	st->pilot_hz = fm_pll_freq_hz(&rx->pll);
	st->rds_sync = rx->rds.synced;
	float nb = rx->rds.n_blocks ? (float)rx->rds.n_blocks : 1.0f;
	st->rds_bler_raw = rx->rds.n_raw_err / nb;
	st->rds_bler = rx->rds.n_uncorr / nb;
	float deg = rx->rd.ph * 57.29577951f + 90;
	deg -= 180.0f * (float)fm_floor(deg / 180.0f);
	st->rds_phase_deg = deg;
	st->rds_snr_db = fm_db10(rx->rd.re_lp / rx->rd.im_lp);
	st->f_corr = rx->f_corr;
	st->frames = rx->frames;
	st->aud_drop = rx->aud_drop;
}
