/* R4-e. DAB/DAB+ chain: RADIO frames → dab/c → faad2 → mono 48 kHz (see dab_pipe.h). */
#include "dab_pipe.h"
#include "aac_dab.h"

#define SCO_G 0.1                /* clock loop: fraction of the measured drift per frame */
#define SCO_LIM 300.0            /* ppm */

/* ---------------------------------------------------------------- AU queue: [len lo, len hi, asc_len, asc×8, bytes] */
#define QHDR 11

static uint32_t q_used(const dab_pipe_t *p) { return p->qh - p->qt; }
static void q_put(dab_pipe_t *p, const uint8_t *b, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++)
		p->auq[p->qh++ % DP_AUQ] = b[i];
}
static void q_get(dab_pipe_t *p, uint8_t *b, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++)
		b[i] = p->auq[p->qt++ % DP_AUQ];
}
static uint32_t q_peek_len(const dab_pipe_t *p)
{
	return (uint32_t)p->auq[p->qt % DP_AUQ] | (uint32_t)p->auq[(p->qt + 1) % DP_AUQ] << 8;
}

static void on_au(void *ctx, const uint8_t *au, int len)
{
	dab_pipe_t *p = ctx;
	const dab_sf_hdr_t *h = &p->rx.msc.hdr;
	p->st.au_in++;
	if (p->cfg.on_au)
		p->cfg.on_au(p->cfg.ctx, au, len);
	if (len <= 0 || len > DP_AU_MAX || DP_AUQ - q_used(p) < (uint32_t)len + QHDR) {
		p->st.au_drop++;                 /* queue full: AAC cannot keep up (should not happen) */
		return;
	}
	uint8_t hd[QHDR] = { (uint8_t)len, (uint8_t)(len >> 8), (uint8_t)h->asc_len };
	for (int i = 0; i < 8; i++)
		hd[3 + i] = h->asc[i];
	q_put(p, hd, QHDR);
	q_put(p, au, (uint32_t)len);
}

static void on_ens(void *ctx, const dab_ens_t *e)
{
	dab_pipe_t *p = ctx;
	if (p->cfg.on_ens)
		p->cfg.on_ens(p->cfg.ctx, e);
}

static void rx_init(dab_pipe_t *p)
{
	dab_rx_cb_t cb = { p, on_au, on_ens, p->cfg.pad };
	dab_rx_init(&p->rx, &cb);
}

static void audio_stop(dab_pipe_t *p)  /* programme change / retune: AUs, decoder, audio — from scratch */
{
	p->qh = p->qt = 0;
	p->need_open = 1;
	p->aac_ok = 0;
	p->last_n = 0;
	p->st.audio = 0;
	dp_aud_flush(&p->aud);
}

void dab_pipe_init(dab_pipe_t *p, const dab_pipe_cfg_t *c)
{
	uint8_t *b = (uint8_t *)p;
	for (size_t i = 0; i < sizeof *p; i++)
		b[i] = 0;
	p->cfg = *c;
	if (!p->cfg.r2)
		p->cfg.r2 = dp_r2_for_fs(p->cfg.fs_hz);
	rx_init(p);
	dp_rs_init(&p->rs, p->cfg.fs_hz, p->cfg.r2);
	dp_aud_init(&p->aud);
	audio_stop(p);
}

void dab_pipe_retune(dab_pipe_t *p)
{
	p->reset_pending = 1;
}

static void aud_ppm(dab_pipe_t *p)
{
	dp_aud_ppm(&p->aud, p->app_ppm + (p->cfg.aud_ff ? (float)p->sco_ppm : 0.0f));
}

void dab_pipe_audio_ppm(dab_pipe_t *p, float ppm)
{
	p->app_ppm = ppm;
	aud_ppm(p);
}

void dab_pipe_audio_flush(dab_pipe_t *p)
{
	p->aud.rt = p->aud.rh;
}

int dab_pipe_select(dab_pipe_t *p, uint32_t sid)
{
	audio_stop(p);
	p->rx.msc.active = 0;
	return dab_rx_select(&p->rx, sid);
}

int dab_pipe_select_subch(dab_pipe_t *p, int start, int size, int opt, int level)
{
	audio_stop(p);
	return dab_rx_select_subch(&p->rx, start, size, opt, level);
}

/* ---------------------------------------------------------------- input */
/* resampling directly into the dab_ofdm_t ring (same as dab_ofdm_feed, without an extra copy of 2.048 MS/s):
   if there is no room (processing fell behind) — outputs go to a scratch buffer and losses are counted, dab/c timing shifts → reacquisition */
static void feed(dab_pipe_t *p, const int16_t *iq)
{
	dab_ofdm_t *o = &p->rx.ofdm;
	int64_t room = (int64_t)DAB_RING - (o->n_in - o->tail);
	if (room >= DP_RS_OUT_MAX) {
		int m = dp_rs_run(&p->rs, iq, DP_NSMP, o->ring, DAB_RING - 1, (uint32_t)o->n_in);
		o->n_in += m;
	} else
		p->st.ring_drop += (uint32_t)dp_rs_run(&p->rs, iq, DP_NSMP, p->out, 0xFFFFFFFFu, 0);
}

int dab_pipe_frame(dab_pipe_t *p, const uint8_t *frame, uint32_t len)
{
	dp_frame_t f;
	int r = dp_frame_parse(frame, len, &f);
	if (r == DPF_OK && f.r2 != p->cfg.r2)
		r = DPF_R2;
	if (r != DPF_OK) {
		p->st.bad[r]++;
		return r;
	}
	if (p->reset_pending)
		return DPF_OK;                   /* input not needed until the reset */
	if (p->have_no && f.epoch != p->epoch) {
		p->st.epoch_changes++;           /* START in the design (retune): everything from scratch */
		p->reset_pending = 1;
		p->have_no = 0;
		return DPF_OK;
	}
	if (p->have_no) {
		uint16_t d = (uint16_t)(f.no - p->last_no);
		if (d == 0 || d > 0x8000) {
			p->st.dup++;                 /* repeat (PE1 break) or old — already taken */
			return DPF_OK;
		}
		if (d > 1) {
			p->st.gaps++;
			p->st.lost_blocks += d - 1u;
			if (d - 1u <= DP_GAP_MAX)
				for (int i = 0; i < d - 1; i++)
					feed(p, 0);                  /* gap → zeros of the same length */
			else
				p->st.big_gaps++;        /* timing lost: dab/c reacquires on the null symbol */
		}
	}
	p->have_no = 1;
	p->last_no = f.no;
	p->epoch = f.epoch;
	p->st.frames++;
	if (f.flags & 0x80)
		p->st.sat_frames++;
	/* frame data: I_lo I_hi Q_lo Q_hi in sequence — on ARM/x86 (LE) this is int16 I,Q; 16-byte aligned */
	feed(p, (const int16_t *)(const void *)f.data);
	return DPF_OK;
}

/* ---------------------------------------------------------------- work */
static void sco_update(dab_pipe_t *p, uint32_t frame)
{
	const dab_ofdm_stat_t *s = &p->rx.ofdm.st;
	uint32_t rs = s->resync + s->refold;
	if (p->have_prev && rs == p->rs_prev && frame == p->f_prev + 1) {
		double d = s->t_meas - p->t_prev - DAB_TF, r = d / DAB_TF * 1e6;   /* ppm: > 0 — frame longer (extra outputs) */
		if (r > -400 && r < 400) {
			p->sco_ppm += SCO_G * (p->rs.ppm + r - p->sco_ppm);   /* drift = applied correction + residual */
			if (p->sco_ppm > SCO_LIM) p->sco_ppm = SCO_LIM;
			if (p->sco_ppm < -SCO_LIM) p->sco_ppm = -SCO_LIM;
			if (p->cfg.sco_track)
				dp_rs_set_ppm(&p->rs, p->sco_ppm);
			aud_ppm(p);
		}
	}
	p->have_prev = 1;
	p->rs_prev = rs;
	p->f_prev = frame;
	p->t_prev = s->t_meas;
}

/* one dab_ofdm_step event + what dab_rx_run does with it (dab_rx_run loops until the ring is empty — not suitable) */
static int dab_unit(dab_pipe_t *p)
{
	dab_rx_t *rx = &p->rx;
	dab_sym_t ev;
	if (!dab_ofdm_step(&rx->ofdm, &ev))
		return 0;
	if (ev.l == 1)
		sco_update(p, ev.frame);
	else if (ev.l >= 2 && ev.l <= 4) {
		if (ev.l == 2 || ev.frame != rx->fic_frame) {
			rx->fic_frame = ev.frame;
			rx->fic_have = 0;
		}
		for (int i = 0; i < 3072; i++)
			rx->fic_soft[(ev.l - 2) * 3072 + i] = ev.soft[i];
		rx->fic_have |= (uint8_t)(1u << (ev.l - 2));
		if (ev.l == 4 && rx->fic_have == 7) {
			if (dab_fic_decode(&rx->fic, rx->fic_soft, &rx->ens, 0, 0) && rx->cb.on_ens)
				rx->cb.on_ens(rx->cb.ctx, &rx->ens);
			if (rx->want_sid && !rx->msc.active)     /* the programme appeared in the FIC — this frame's symbols are still ahead */
				if (dab_rx_select(rx, rx->want_sid) < 0)
					rx->want_sid = 0;
		}
	} else if (ev.l >= 5)
		dab_msc_symbol(&rx->msc, ev.frame, ev.l, ev.soft);
	return 1;
}

static int aac_unit(dab_pipe_t *p)
{
	uint8_t hd[QHDR];
	aac_dab_info_t info;
	uint32_t len = q_peek_len(p);
	/* ASC record (2 length bytes + asc_len + asc) — without removal */
	for (int i = 0; i < QHDR; i++)
		hd[i] = p->auq[(p->qt + (uint32_t)i) % DP_AUQ];
	int al = hd[2] > 8 ? 8 : hd[2], same = al == p->asc_len;
	for (int i = 0; same && i < al; i++)
		same = hd[3 + i] == p->asc[i];
	if (p->need_open || !same) {
		p->st.aac_open++;
		int r = aac_dab_open(hd + 3, al, &info);
		p->asc_len = (uint8_t)al;
		for (int i = 0; i < al; i++)
			p->asc[i] = hd[3 + i];
		p->need_open = 0;
		p->aac_ok = r == 0;
		if (r) {
			p->st.aac_fail++;
			p->st.aac_last_err = (uint8_t)(r < 0 ? 255 : r);
		}
		return DP_W_OPEN;                /* opening is a separate unit of work */
	}
	q_get(p, hd, QHDR);
	q_get(p, p->au, len);
	if (!p->aac_ok) {
		p->st.au_err++;                  /* ASC rejected — wait for another (programme change) */
		p->need_open = 1;
		return DP_W_AAC;
	}
	const int16_t *pcm = aac_dab_decode(p->au, (int)len, &info);
	if (!pcm || info.error) {
		if (info.error) {
			p->st.au_err++;
			p->st.aac_last_err = info.error;
			if (info.error >= AAC_DAB_E_ARENA)
				p->need_open = 1;        /* arena/stack: decoder unusable until open */
			if (p->last_n)
				dp_aud_put(&p->aud, 0, p->last_n, 1);   /* silence for the frame length — audio timing is preserved */
		}
		return DP_W_AAC;
	}
	int ch = info.channels ? info.channels : 1, n = (int)info.samples / ch;
	p->st.au_dec++;
	p->st.rate = info.rate;
	p->st.ch = info.channels;
	p->st.sbr = info.sbr;
	p->st.ps = info.ps;
	p->st.audio = 1;
	if (p->cfg.on_pcm)
		p->cfg.on_pcm(p->cfg.ctx, pcm, n, ch, info.rate);
	dp_aud_rate(&p->aud, info.rate);
	dp_aud_put(&p->aud, pcm, n, ch);
	p->last_n = n;
	return DP_W_AAC;
}

int dab_pipe_work(dab_pipe_t *p)
{
	if (p->reset_pending) {
		uint32_t sid = p->rx.want_sid;
		int act = p->rx.msc.active;
		rx_init(p);                      /* ≈ 1.7 MB of zeros + tables: only on retune */
		dp_rs_reset(&p->rs);
		audio_stop(p);
		p->have_prev = 0;
		p->have_no = 0;
		p->reset_pending = 0;
		if (sid || act)
			p->rx.want_sid = sid;        /* same programme, once it appears in the FIC of the new acquisition */
		return DP_W_RESET;
	}
	if (q_used(p))
		return aac_unit(p);
	return dab_unit(p) ? DP_W_DAB : DP_W_IDLE;
}

void dab_pipe_status(dab_pipe_t *p, dab_pipe_status_t *s)
{
	dab_ofdm_t *o = &p->rx.ofdm;
	p->st.sync_frames = o->st.frames;
	p->st.resync = o->st.resync + o->st.refold;
	p->st.cfo_hz = (float)o->st.cfo_hz;
	p->st.sco_ppm = (float)p->sco_ppm;
	p->st.snr_db = o->st.frames ? dab_ofdm_snr_db(o) : -99;
	p->st.avail = dp_aud_avail(&p->aud);
	p->st.overflow = p->aud.overflow;
	p->st.produced = p->aud.produced;
	p->st.level_db10 = dp_aud_level_db10(&p->aud);
	p->st.peak = (int16_t)(p->aud.peak > 32767 ? 32767 : p->aud.peak);
	p->aud.peak = 0;
	p->st.service = (uint8_t)p->rx.msc.active;
	*s = p->st;
}
