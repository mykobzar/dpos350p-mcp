/* R4-a. MSC + DAB+, port of dab_plus.py (subch/time_deinterleave/msc_decode/rs_correct/parse_superframe) and
   decode_service() from dab_run.py — in streaming form. */
#include "dab_msc.h"
#include "dab_vit.h"
#include "dab_rs.h"

static const uint8_t TI_MAP[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};   /* EN §12 */

int dab_msc_config(dab_msc_t *m, int start, int size, int opt, int level, dab_au_cb cb, void *ctx)
{
	uint8_t *p = (uint8_t *)m;
	for (size_t i = 0; i < sizeof *m; i++)
		p[i] = 0;
	int rate = dab_eep_profile(opt, level, size, m->prof);
	if (!rate || start + size > 864)
		return -1;
	m->start = (uint16_t)start;
	m->size = (uint16_t)size;
	m->rate = (uint16_t)rate;
	m->nsoft = 64 * size;
	m->nbits = 24 * rate;
	m->nbytes = 3 * rate;
	m->s = rate / 8;
	m->sym0 = start / 48;
	m->sym1 = (start + size - 1) / 48;
	if (dab_punct_len(m->prof, 2) != m->nsoft)
		return -1;
	m->cif_next = -1;
	m->on_au = cb;
	m->ctx = ctx;
	m->active = 1;
	return 0;
}

void dab_msc_symbols(const dab_msc_t *m, uint8_t *sel)
{
	for (int l = 0; l <= DAB_L; l++)
		sel[l] = l >= 2 && l <= 4;
	if (m->active)
		for (int c = 0; c < 4; c++)
			for (int j = m->sym0; j <= m->sym1; j++)
				sel[5 + 18 * c + j] = 1;
}

/* RS over s interleaved codewords: word k = bytes k, k+s, … (TS §6) */
static void rs_correct(dab_msc_t *m, uint8_t *sf)
{
	uint8_t cw[120];
	for (int k = 0; k < m->s; k++) {
		for (int j = 0; j < 120; j++)
			cw[j] = sf[k + m->s * j];
		int r = dab_rs_decode(cw);
		m->st.rs_cw++;
		if (r < 0)
			m->st.rs_fail_cw++;
		else if (r > 0) {
			m->st.rs_corr_bytes += (uint32_t)r;
			for (int j = 0; j < 120; j++)
				sf[k + m->s * j] = cw[j];
		}
	}
}

int dab_sf_parse(const uint8_t *sf, int s, dab_sf_hdr_t *h, int *starts, int *ends)
{
	uint8_t b = sf[2];
	h->dac_rate = (b >> 6) & 1; h->sbr = (b >> 5) & 1; h->chan = (b >> 4) & 1; h->ps = (b >> 3) & 1; h->mps = b & 7;
	int num = h->dac_rate ? (h->sbr ? 3 : 6) : (h->sbr ? 2 : 4);
	h->num_au = (uint8_t)num;
	starts[0] = num == 2 ? 5 : num == 3 ? 6 : num == 4 ? 8 : 11;
	int bitpos = 24;
	for (int i = 1; i < num; i++) {
		int v = sf[bitpos / 8] << 8 | sf[bitpos / 8 + 1];
		starts[i] = (v >> (4 - bitpos % 8)) & 0xFFF;
		bitpos += 12;
	}
	for (int i = 0; i < num; i++)
		ends[i] = i + 1 < num ? starts[i + 1] : 110 * s;
	/* AudioSpecificConfig (ISO/IEC 14496-3 §1.6.2.1), frame 960 — for the AAC decoder */
	int rate = h->dac_rate ? 48000 : 32000, core = h->sbr ? rate / 2 : rate;
	int sfi_core = core == 48000 ? 3 : core == 32000 ? 5 : core == 24000 ? 6 : 8, sfi = rate == 48000 ? 3 : 5;
	uint32_t v = 0;
	int nb = 0;
#define PUT(x, n) do { v = (v << (n)) | (uint32_t)(x); nb += (n); } while (0)
	if (h->sbr) {
		PUT(h->ps ? 29 : 5, 5); PUT(sfi_core, 4); PUT(h->chan ? 2 : 1, 4); PUT(sfi, 4); PUT(2, 5);
	} else {
		PUT(2, 5); PUT(sfi_core, 4); PUT(h->chan ? 2 : 1, 4);
	}
	PUT(4, 3);                                       /* frameLengthFlag = 1, dependsOnCoreCoder 0, extension 0 */
#undef PUT
	int pad = (8 - nb % 8) % 8;
	v <<= pad;
	nb += pad;
	h->asc_len = nb / 8;
	for (int i = 0; i < h->asc_len; i++)
		h->asc[i] = (uint8_t)(v >> (nb - 8 * (i + 1)));
	return num;
}

static void superframe(dab_msc_t *m, uint8_t *sf, int rs_done)
{
	int starts[6], ends[6];
	m->st.sf_total++;
	if (!rs_done)
		rs_correct(m, sf);
	if (!dab_firecode_ok(sf)) {
		m->st.au_total += m->have_hdr ? m->hdr.num_au : 3;
		if (++m->sf_bad >= 10) {                     /* 10 superframes in a row — search for sync again */
			m->sf_sync = 0;
			m->lf_cnt = 0;
		}
		return;
	}
	m->sf_bad = 0;
	m->st.sf_ok++;
	int num = dab_sf_parse(sf, m->s, &m->hdr, starts, ends);
	m->have_hdr = 1;
	for (int i = 0; i < num; i++) {
		int a = starts[i], b = ends[i];
		int good = b > a && b - a <= 110 * m->s && dab_crc_ok(sf + a, b - a);
		m->st.au_total++;
		if (good) {
			m->st.au_crc_ok++;
			if (m->on_au)
				m->on_au(m->ctx, sf + a, b - a - 2);
		}
	}
}

static void lf_done(dab_msc_t *m, const uint8_t *lf)
{
	uint8_t *dst = m->lf[m->st.lf % 5];
	for (int i = 0; i < m->nbytes; i++)
		dst[i] = lf[i];
	m->st.lf++;
	if (m->on_lf)
		m->on_lf(m->ctx, lf, m->nbytes);
	if (m->lf_cnt < 5)
		m->lf_cnt++;
	if (m->lf_cnt < 5)
		return;
	int n = m->nbytes;
	for (int k = 0; k < 5; k++) {                    /* window of the last 5 LFs in order */
		const uint8_t *src = m->lf[(m->st.lf - 5 + (uint32_t)k) % 5];
		for (int i = 0; i < n; i++)
			m->sf[k * n + i] = src[i];
	}
	if (m->sf_sync) {
		m->lf_cnt = 0;
		superframe(m, m->sf, 0);
		return;
	}
	if (dab_firecode_ok(m->sf)) {                    /* search for the superframe start (as the model's decode_service) */
		m->sf_sync = 1;
		m->lf_cnt = 0;
		superframe(m, m->sf, 0);
		return;
	}
	for (int i = 0; i < 5 * n; i++)
		m->tmp[i] = m->sf[i];
	uint32_t c0 = m->st.rs_cw, c1 = m->st.rs_corr_bytes, c2 = m->st.rs_fail_cw;
	rs_correct(m, m->tmp);
	m->st.rs_cw = c0; m->st.rs_corr_bytes = c1; m->st.rs_fail_cw = c2;
	if (dab_firecode_ok(m->tmp)) {
		m->sf_sync = 1;
		m->lf_cnt = 0;
		superframe(m, m->sf, 0);
	}
}

void dab_msc_lf_soft(dab_msc_t *m, const int8_t *lf_soft)
{
	int ns = m->nbits + 6;
	dab_depuncture(lf_soft, m->mother, m->prof, 2);
	uint8_t lf[DAB_MAX_LF_BITS / 8];
	DAB_VITERBI(m->mother, ns, m->dec, lf);
	m->st.previt_err += (uint32_t)dab_previt_errors(m->mother, ns, lf, m->enc);
	m->st.previt_bits += (uint32_t)m->nsoft;
	for (int i = 0; i < m->nbytes; i++)
		lf[i] ^= dab_prbs_bytes[i];
	lf_done(m, lf);
}

static void cif_done(dab_msc_t *m)
{
	m->st.cif++;
	if (++m->cif_run < 16)
		return;
	int64_t base = m->cif_abs - 15;                  /* LF n = CIF n + Π(i mod 16) */
	for (int i = 0; i < m->nsoft; i++)
		m->lf_soft[i] = m->cif[(base + TI_MAP[i & 15]) & 15][i];
	dab_msc_lf_soft(m, m->lf_soft);
}

void dab_msc_symbol(dab_msc_t *m, uint32_t frame, int l, const int8_t *soft)
{
	if (!m->active || l < 5)
		return;
	int c = (l - 5) / 18, j = (l - 5) % 18;
	if (j < m->sym0 || j > m->sym1)
		return;
	int64_t abs = (int64_t)frame * 4 + c;
	if (j == m->sym0) {
		if (abs != m->cif_next) {                    /* CIF skipped — restart deinterleaving and the superframe */
			if (m->cif_next >= 0)
				m->st.gaps++;
			m->cif_run = 0;
			m->sf_sync = 0;
			m->lf_cnt = 0;
		}
		m->cif_abs = abs;
		m->cif_next = abs + 1;
	} else if (abs != m->cif_abs)
		return;
	int8_t *dst = m->cif[abs & 15];
	int b0 = 64 * m->start, b1 = 64 * (m->start + m->size);   /* subchannel bits in the CIF */
	int s0 = 3072 * j, s1 = s0 + 3072;
	int lo = b0 > s0 ? b0 : s0, hi = b1 < s1 ? b1 : s1;
	for (int b = lo; b < hi; b++)
		dst[b - b0] = soft[b - s0];
	if (j == m->sym1)
		cif_done(m);
}
