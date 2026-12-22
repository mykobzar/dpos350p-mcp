/* R4-v. RDS: data-link layer and group parsing — one-to-one port of ../model/rds.py (RdsDecoder). */
#include "fm_rds.h"

#define POLY 0x5B9u
static const uint16_t OFF_A = 0x0FC, OFF_B = 0x198, OFF_C = 0x168, OFF_CP = 0x350, OFF_D = 0x1B4;

static uint32_t mod_g(uint32_t r, int nbits)
{
	for (int i = nbits - 1; i > 9; i--)
		if (r >> i & 1)
			r ^= POLY << (i - 10);
	return r;
}

uint16_t fm_rds_syndrome(uint32_t r26) { return (uint16_t)mod_g(r26, 26); }

static void build_tab(fm_rds_t *d, int max_burst)
{
	static uint8_t bad[1024];
	for (int i = 0; i < 1024; i++) {
		d->tab[i] = 0;
		bad[i] = 0;
	}
	for (int L = 1; L <= max_burst; L++) {
		int nmid = L == 1 ? 1 : 1 << (L - 2);
		for (int mid = 0; mid < nmid; mid++) {
			uint32_t p = L == 1 ? 1u : (1u << (L - 1)) | ((uint32_t)mid << 1) | 1u;
			for (int sh = 0; sh < 27 - L; sh++) {
				uint32_t e = p << sh, s = mod_g(e, 26);
				if (d->tab[s] && d->tab[s] != e)
					bad[s] = 1;
				d->tab[s] = e;
			}
		}
	}
	for (int i = 0; i < 1024; i++)
		if (bad[i])
			d->tab[i] = 0;
}

void fm_rds_init(fm_rds_t *d, int max_burst)
{
	uint8_t *p = (uint8_t *)d;
	for (size_t i = 0; i < sizeof *d; i++)
		p[i] = 0;
	build_tab(d, max_burst);
	d->pi = d->pi_cand = -1;
	d->pty = d->tp = d->ta = d->ms = -1;
	d->rt_ab_cur = -1;
	d->rt_ab = -1;
	for (int i = 0; i < 64; i++)
		d->rt_c[i] = d->rt_cand[i] = -1;
	for (int i = 0; i < 8; i++)
		d->ps_c[i] = 0xFF;   /* "none" (code 0xFF never appears as a character in comparison: counter 0) */
}

/* ---------- characters (table E.1, partly — as the model) ---------- */
static const struct { uint8_t c; const char *u; } E1[] = {
	{0x91, "ä"}, {0x97, "ö"}, {0x99, "ü"}, {0x8D, "ß"}, {0xD1, "Ä"}, {0xD7, "Ö"}, {0xD9, "Ü"},
	{0x81, "à"}, {0x82, "é"}, {0x83, "è"}, {0x80, "á"},
};

int fm_rds_utf8(char *out, int cap, const uint8_t *codes, int n)
{
	int k = 0;
	for (int i = 0; i < n; i++) {
		uint8_t c = codes[i];
		const char *s = "?";
		char one[2] = {0, 0};
		if (c >= 0x20 && c <= 0x7D) {
			one[0] = (char)c;
			s = one;
		} else
			for (unsigned j = 0; j < sizeof E1 / sizeof E1[0]; j++)
				if (E1[j].c == c)
					s = E1[j].u;
		while (*s && k < cap - 1)
			out[k++] = *s++;
	}
	if (cap > 0)
		out[k] = 0;
	return k;
}

const char *fm_rds_rtp_name(int t)
{
	switch (t) {
	case 1: return "ITEM.TITLE";
	case 2: return "ITEM.ALBUM";
	case 4: return "ITEM.ARTIST";
	case 31: return "PROGRAMME.HOMEPAGE";
	default: return 0;
	}
}

const uint8_t *fm_rds_rtp(const fm_rds_t *d, int type, int *len)
{
	for (int i = 0; i < d->rtp_n; i++)
		if (d->rtp_type[i] == type) {
			*len = d->rtp_len[i];
			return d->rtp_txt[i];
		}
	return 0;
}

/* ---------- MJD → date (annex G, "integer operations on floating point", as the model) ---------- */
void fm_rds_date(int mjd, int *y, int *m, int *d)
{
	int yp = (int)((mjd - 15078.2) / 365.25);
	int mp = (int)((mjd - 14956.1 - (int)(yp * 365.25)) / 30.6001);
	*d = mjd - 14956 - (int)(yp * 365.25) - (int)(mp * 30.6001);
	int k = (mp == 14 || mp == 15) ? 1 : 0;
	*y = 1900 + yp + k;
	*m = mp - 1 - k * 12;
}

/* ---------- RT, RT+ ----------
 * V6 (device, RADIO BOB): with RT "RADIO BOB! - DEUTSCHLANDS ROCKRADIO" it showed ARTIST "OB! - D", TITLE "SCHLANDS" — the RT+ tags
 * of the previous text (the song) were applied to the new one. A tag is (type, start, length) in THE text it was sent with, therefore:
 *   1. a text change (A/B flag or a confirmed character replacement) clears the tags and the shown fields — tags received after the change are needed;
 *   2. tags are not applied until the text has been received completely anew (rt_pend) and while there is a candidate replacement character (the text may
 *      already be changing while the old one is still shown) — they are applied once the text settles (rt_complete);
 *   3. plausibility check: a tag does not run past the text and does not cut a word (before the start and after the end — no letter/digit next to
 *      a letter/digit); if even one tag of the group fails — the fields are cleared (the tags are not from this text). */
static int rtp_alnum(int c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c >= 0x80; }
static void rtp_drop(fm_rds_t *d)
{
	d->rtp_have = 0;
	d->rtp_n = 0;
}
static void rtp_apply(fm_rds_t *d)
{
	if (!d->rtp_have || !d->rt_ok || d->rt_pend)
		return;
	for (int i = 0; i < 64; i++)
		if (d->rt_cand[i] >= 0)
			return;
	for (int k = 0; k < 2; k++) {
		int t = d->rtp_raw[k][0], s = d->rtp_raw[k][1], n = d->rtp_raw[k][2];
		if (!t)
			continue;
		int e = s + n > d->rt_len ? d->rt_len : s + n;
		if (s + n > d->rt_len + 1 || e <= s || (s > 0 && rtp_alnum(d->rt[s - 1]) && rtp_alnum(d->rt[s])) ||
		    (e < d->rt_len && rtp_alnum(d->rt[e - 1]) && rtp_alnum(d->rt[e]))) {
			d->rtp_n = 0;                               /* tags are not from this text */
			return;
		}
	}
	for (int k = 0; k < 2; k++) {
		int t = d->rtp_raw[k][0], s = d->rtp_raw[k][1], n = d->rtp_raw[k][2];
		if (!t || s + n > d->rt_len + 1)
			continue;
		int i;
		for (i = 0; i < d->rtp_n; i++)
			if (d->rtp_type[i] == t)
				break;
		if (i == d->rtp_n) {
			if (d->rtp_n == FM_RTP_N)
				continue;
			d->rtp_n++;
			d->rtp_type[i] = (uint8_t)t;
		}
		int e = s + n > d->rt_len ? d->rt_len : s + n, L = e > s ? e - s : 0;   /* Python slice rt[s:s+n] */
		for (int j = 0; j < L; j++)
			d->rtp_txt[i][j] = d->rt[s + j];
		d->rtp_txt[i][L] = 0;
		d->rtp_len[i] = (uint8_t)L;
	}
}

static void rt_complete(fm_rds_t *d)
{
	int n = 0;
	for (int i = 0; i < 64; i++) {
		if (d->rt_c[i] < 0 || d->rt_seen[i] < d->rt_chg)
			return;                                     /* after a character replacement — the whole text up to the end received anew */
		if (d->rt_c[i] == 0x0D)
			break;
		n++;
	}
	while (n > 0 && d->rt_c[n - 1] == 0x20)          /* rstrip: among RDS codes the only space character is 0x20 */
		n--;
	for (int i = 0; i < n; i++)
		d->rt[i] = (uint8_t)d->rt_c[i];
	d->rt[n] = 0;
	d->rt_len = n;
	d->rt_ok = 1;
	d->rt_ab = d->rt_ab_cur;
	d->rt_ver++;
	d->rt_pend = 0;
	rtp_apply(d);
}

/* ---------- group ---------- */
static void group(fm_rds_t *d)
{
	d->n_groups++;
	if (d->blk_ok[0]) {
		int32_t pi = d->blk[0];
		if (pi == d->pi_cand)
			d->pi = pi;
		d->pi_cand = pi;
	}
	if (!d->blk_ok[1])
		return;
	uint16_t B = d->blk[1];
	int gt = B >> 12, ver = (B >> 11) & 1, low = B & 0x1F;
	d->groups_seen[gt][ver]++;
	d->tp = (B >> 10) & 1;
	d->pty = (B >> 5) & 0x1F;
	int hc = d->blk_ok[2], hd = d->blk_ok[3];
	uint16_t C = d->blk[2], D = d->blk[3];
	if (gt == 0) {
		d->ta = (low >> 4) & 1;
		d->ms = (low >> 3) & 1;
		int seg = low & 3;
		if (hd) {
			uint8_t cc[2] = {(uint8_t)(D >> 8), (uint8_t)D};
			for (int i = 0; i < 2; i++) {
				int k = 2 * seg + i;
				if (d->ps_n[k] && cc[i] == d->ps_c[k])
					d->ps_n[k]++;
				else {
					d->ps_c[k] = cc[i];
					d->ps_n[k] = 1;
				}
				if (d->ps_n[k] > 100)
					d->ps_n[k] = 100;
			}
			int all = 1;
			for (int k = 0; k < 8; k++)
				all &= d->ps_n[k] >= 2;
			if (all) {
				for (int k = 0; k < 8; k++)
					d->ps[k] = d->ps_c[k];
				d->ps[8] = 0;
				d->ps_ok = 1;
			}
		}
		if (ver == 0 && hc) {
			uint8_t cc[2] = {(uint8_t)(C >> 8), (uint8_t)C};
			for (int i = 0; i < 2; i++)
				if (cc[i] >= 1 && cc[i] <= 204)
					d->af[cc[i] >> 3] |= (uint8_t)(1u << (cc[i] & 7));
		}
	} else if (gt == 2) {
		int ab = (low >> 4) & 1, seg = low & 0xF;
		int k0 = -1, nk = 0;
		uint8_t ch[4] = { (uint8_t)(C >> 8), (uint8_t)C, (uint8_t)(D >> 8), (uint8_t)D };
		if (d->rt_ab_cur >= 0 && ab != d->rt_ab_cur) {
			for (int i = 0; i < 64; i++)
				d->rt_c[i] = d->rt_cand[i] = -1;
			d->rt_chg = 0;
			rtp_drop(d);                                /* V6: new text — RT+ tags of the previous one are invalid */
			d->rt_pend = 1;
		}
		d->rt_ab_cur = ab;
		d->rt_tick++;
		if (ver == 0 && hc && hd)
			k0 = 4 * seg, nk = 4;
		else if (ver == 1 && hd)
			k0 = 2 * seg, nk = 2, ch[0] = ch[2], ch[1] = ch[3];
		/* R4 (text/: intermediate RT "…Ã@", codes E0 40): the station changes the text without the A/B flag, and a character with an undetected
		 * block error replaced a known one at once — a mix of old and new text or garbage was shown. Now: a known character is replaced
		 * only if the new one arrived twice in a row; after a replacement the text is output once all its characters have been received anew. */
		for (int j = 0; j < nk; j++) {
			int k = k0 + j, c = ch[j];
			if (d->rt_c[k] < 0)
				d->rt_c[k] = (int16_t)c;
			else if (d->rt_c[k] == c)
				d->rt_cand[k] = -1;
			else if (d->rt_cand[k] == c) {
				d->rt_c[k] = (int16_t)c;
				d->rt_cand[k] = -1;
				d->rt_chg = d->rt_tick;
				rtp_drop(d);                            /* V6: the text changed without the A/B flag */
				d->rt_pend = 1;
			} else
				d->rt_cand[k] = (int16_t)c;
			d->rt_seen[k] = d->rt_tick;
		}
		rt_complete(d);
	} else if (gt == 4 && ver == 0 && hc && hd) {
		int mjd = ((low & 3) << 15) | (C >> 1);
		int hour = ((C & 1) << 4) | (D >> 12), minute = (D >> 6) & 0x3F;
		int off = (D & 0x1F) * (((D >> 5) & 1) ? -1 : 1);
		if (hour < 24 && minute < 60 && mjd > 15079) {
			fm_rds_ct_t *t = &d->ct;
			fm_rds_date(mjd, &t->y, &t->mo, &t->d);
			t->h = hour;
			t->mi = minute;
			t->off_halfh = off;
			int32_t m = hour * 60 + minute + off * 30, lm = mjd;
			while (m < 0) { m += 1440; lm--; }
			while (m >= 1440) { m -= 1440; lm++; }
			fm_rds_date(lm, &t->ly, &t->lmo, &t->ld);
			t->lh = m / 60;
			t->lmi = m % 60;
			t->valid = 1;
		}
	} else if (gt == 3 && ver == 0 && hd)
		d->oda_aid[low >> 1] = D;
	if (d->oda_aid[gt] == 0x4BD7 && ver == 0 && hc && hd) {
		uint64_t bits = ((uint64_t)low << 32) | ((uint32_t)C << 16) | D;
		d->rtp_raw[0][0] = (bits >> 29) & 0x3F;
		d->rtp_raw[0][1] = (bits >> 23) & 0x3F;
		d->rtp_raw[0][2] = ((bits >> 17) & 0x3F) + 1;
		d->rtp_raw[1][0] = (bits >> 11) & 0x3F;
		d->rtp_raw[1][1] = (bits >> 5) & 0x3F;
		d->rtp_raw[1][2] = (bits & 0x1F) + 1;
		d->rtp_have = 1;
		rtp_apply(d);
	}
}

/* ---------- block ---------- */
static void block(fm_rds_t *d, uint32_t r, int p)
{
	d->n_blocks++;
	uint16_t s = fm_rds_syndrome(r);
	uint16_t o1 = p == 0 ? OFF_A : p == 1 ? OFF_B : p == 2 ? OFF_C : OFF_D;
	int no = p == 2 ? 2 : 1, ok = 0;
	uint16_t offs[2] = {o1, OFF_CP};
	uint16_t info = 0;
	for (int i = 0; i < no && !ok; i++)
		if (s == offs[i]) {
			info = (uint16_t)(r >> 10);
			ok = 1;
		}
	if (!ok) {
		d->n_raw_err++;
		for (int i = 0; i < no && !ok; i++) {
			uint32_t e = d->tab[s ^ offs[i]];
			if (e) {
				info = (uint16_t)((r ^ e) >> 10);
				ok = 1;
			}
		}
		if (!ok)
			d->n_uncorr++;
	}
	/* window of the last 50 blocks */
	if (d->hist_n == 50) {
		d->hist_bad -= d->hist[d->hist_i];
	} else
		d->hist_n++;
	d->hist[d->hist_i] = (uint8_t)!ok;
	d->hist_bad += !ok;
	d->hist_i = (d->hist_i + 1) % 50;
	if (d->hist_n >= 20 && d->hist_bad * 10 > 7 * d->hist_n) {   /* > 70 % */
		d->synced = 0;
		d->nhits = 0;
		return;
	}
	if (p == 0)
		d->blk_ok[0] = d->blk_ok[1] = d->blk_ok[2] = d->blk_ok[3] = 0;
	d->blk[p] = info;
	d->blk_ok[p] = (uint8_t)ok;
	if (p == 3)
		group(d);
}

static void bit1(fm_rds_t *d, int b)
{
	d->reg = ((d->reg << 1) | (uint32_t)(b & 1)) & 0x3FFFFFFu;
	d->nbits++;
	if (!d->synced) {
		if (d->nbits < 26)
			return;
		uint16_t s = fm_rds_syndrome(d->reg);
		static const uint16_t on[5] = {0x0FC, 0x198, 0x168, 0x350, 0x1B4};
		static const uint8_t op[5] = {0, 1, 2, 2, 3};
		for (int k = 0; k < 5; k++) {
			if (s != on[k])
				continue;
			int p = op[k];
			for (int i = 0; i < d->nhits; i++) {
				uint32_t dn = d->nbits - d->hit_n[i];
				if (dn % 26 == 0 && dn / 26 > 0 && dn / 26 <= 6 && (d->hit_p[i] + dn / 26) % 4 == (uint32_t)p) {
					d->synced = 1;
					d->pos = p;
					d->cnt = 0;
					d->hist_n = d->hist_i = d->hist_bad = 0;
					d->blk_ok[0] = d->blk_ok[1] = d->blk_ok[2] = d->blk_ok[3] = 0;
					block(d, d->reg, p);
					break;
				}
			}
			int m = 0;                                   /* keep hits not older than 26·7 bits */
			for (int i = 0; i < d->nhits; i++)
				if (d->nbits - d->hit_n[i] < 26 * 7) {
					d->hit_n[m] = d->hit_n[i];
					d->hit_p[m] = d->hit_p[i];
					m++;
				}
			if (m == 16) {                               /* safeguard: in a 182-bit window there are almost always ≤ 3 hits */
				for (int i = 1; i < 16; i++) {
					d->hit_n[i - 1] = d->hit_n[i];
					d->hit_p[i - 1] = d->hit_p[i];
				}
				m = 15;
			}
			d->hit_n[m] = d->nbits;
			d->hit_p[m] = (uint8_t)p;
			d->nhits = m + 1;
			break;
		}
		return;
	}
	if (++d->cnt == 26) {
		d->cnt = 0;
		d->pos = (d->pos + 1) & 3;
		block(d, d->reg, d->pos);
	}
}

void fm_rds_bits(fm_rds_t *d, const uint8_t *bits, int n)
{
	for (int i = 0; i < n; i++)
		bit1(d, bits[i]);
}
