/* R4-a. Assembly of the receiver blocks (see dab_rx.h). */
#include "dab_rx.h"
#include "dab_tab.h"
#include "dab_rs.h"

static void rx_au(void *ctx, const uint8_t *au, int len)
{
	dab_rx_t *rx = ctx;
	dab_pad_au(&rx->pad, au, len);
	if (rx->cb.on_au)
		rx->cb.on_au(rx->cb.ctx, au, len);
}

void dab_rx_init(dab_rx_t *rx, const dab_rx_cb_t *cb)
{
	uint8_t *p = (uint8_t *)rx;
	for (size_t i = 0; i < sizeof *rx; i++)
		p[i] = 0;
	dab_tab_init();
	dab_rs_init();
	if (cb)
		rx->cb = *cb;
	dab_ofdm_init(&rx->ofdm);
	dab_pad_init(&rx->pad, &rx->cb.pad);
	uint8_t sel[DAB_L + 1];
	dab_msc_symbols(&rx->msc, sel);                 /* FIC only */
	dab_ofdm_select(&rx->ofdm, sel);
}

size_t dab_rx_feed(dab_rx_t *rx, const int16_t *iq, size_t n) { return dab_ofdm_feed(&rx->ofdm, iq, n); }

static int start_msc(dab_rx_t *rx, int start, int size, int opt, int level)
{
	if (dab_msc_config(&rx->msc, start, size, opt, level, rx_au, rx) < 0)
		return -1;
	dab_pad_init(&rx->pad, &rx->cb.pad);
	uint8_t sel[DAB_L + 1];
	dab_msc_symbols(&rx->msc, sel);
	dab_ofdm_select(&rx->ofdm, sel);
	return 1;
}

static int try_select(dab_rx_t *rx)
{
	dab_service_t *s = dab_ens_find(&rx->ens, rx->want_sid);
	if (!s || !s->has_comp)
		return 0;
	for (int i = 0; i < s->ncomp; i++) {
		const dab_comp_t *c = &s->comp[i];
		if (c->tmid != 0 || c->ty != 63 || !c->ps)
			continue;                               /* a primary DAB+ audio component is required (ASCTy 63) */
		const dab_subch_t *sc = &rx->ens.subch[c->subch];
		if (!sc->used)
			return 0;
		if (!sc->eep)
			return -1;
		return start_msc(rx, sc->start, sc->size, sc->opt, sc->level);
	}
	return -1;
}

int dab_rx_select(dab_rx_t *rx, uint32_t sid)
{
	rx->want_sid = sid;
	rx->msc.active = 0;
	uint8_t sel[DAB_L + 1];
	dab_msc_symbols(&rx->msc, sel);
	dab_ofdm_select(&rx->ofdm, sel);
	return try_select(rx);
}

int dab_rx_select_subch(dab_rx_t *rx, int start, int size, int opt, int level)
{
	rx->want_sid = 0;
	return start_msc(rx, start, size, opt, level);
}

int dab_rx_run(dab_rx_t *rx)
{
	dab_sym_t ev;
	int n = 0;
	while (dab_ofdm_step(&rx->ofdm, &ev)) {
		n++;
		if (ev.l >= 2 && ev.l <= 4) {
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
				if (rx->want_sid && !rx->msc.active)    /* the symbols of this same frame are still ahead */
					if (try_select(rx) < 0)
						rx->want_sid = 0;
			}
		} else if (ev.l >= 5)
			dab_msc_symbol(&rx->msc, ev.frame, ev.l, ev.soft);
	}
	return n;
}
