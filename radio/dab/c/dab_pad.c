/* R4-a. PAD, port of the model's PadDecoder (dab_plus.py). Difference: the MOT body is assembled directly into the buffer at offset
   segment × segment size (all segments except the last have the same size — EN 301 234 §5.1). */
#include "dab_pad.h"
#include "dab_tab.h"

static const uint8_t XPAD_LEN[8] = {4, 6, 8, 12, 16, 24, 32, 48};

static void zero(void *d, size_t n)
{
	uint8_t *p = d;
	for (size_t i = 0; i < n; i++)
		p[i] = 0;
}

void dab_pad_init(dab_pad_t *p, const dab_pad_cb_t *cb)
{
	zero(p, sizeof *p);
	if (cb)
		p->cb = *cb;
	p->last_app = -1;
}

void dab_pad_au(dab_pad_t *p, const uint8_t *au, int len)
{
	if (len < 3 || au[0] >> 5 != 4)          /* data_stream_element (id 4) at the start of the AU */
		return;
	int cnt = au[1], o = 2;
	if (cnt == 255) {
		cnt += au[2];
		o = 3;
	}
	if (o + cnt > len)
		cnt = len - o;
	dab_pad_feed(p, au + o, cnt);
}

/* ---- DLS / DL Plus ---- */
static void dlplus(dab_pad_t *p, const uint8_t *f, int n)
{
	if (n < 1 || f[0] >> 4 != 0)
		return;
	int nt = (f[0] & 3) + 1, k = 0;
	for (int i = 0; i < nt; i++) {
		if (1 + 3 * i + 3 > n)
			break;
		p->dlp_tags[k][0] = f[1 + 3 * i] & 0x7F;
		p->dlp_tags[k][1] = f[2 + 3 * i] & 0x7F;
		p->dlp_tags[k][2] = f[3 + 3 * i] & 0x7F;
		k++;
	}
	p->dlp_n = k;
	if (p->cb.on_dlplus)
		p->cb.on_dlplus(p->cb.ctx, (const uint8_t (*)[3])p->dlp_tags, k);
}

static void dls_group(dab_pad_t *p, const uint8_t *g, int n)
{
	if (!dab_crc_ok(g, n)) {
		p->dls_crc_bad++;
		return;
	}
	p->dls_crc_ok++;
	int first = (g[0] >> 6) & 1, last = (g[0] >> 5) & 1, cmd = (g[0] >> 4) & 1, seg;
	if (cmd) {
		if ((g[0] & 15) == 2)
			dlplus(p, g + 2, n - 4);
		return;
	}
	if (first) {
		p->dls_have = 0;
		p->dls_charset = g[1] >> 4;
		seg = 0;
	} else
		seg = (g[1] >> 4) & 7;
	int ln = n - 4 > 16 ? 16 : n - 4;
	for (int i = 0; i < ln; i++)
		p->dls_seg[seg][i] = g[2 + i];
	p->dls_seglen[seg] = (uint8_t)ln;
	p->dls_have |= (uint8_t)(1u << seg);
	if (!last || (p->dls_have & ((2u << seg) - 1)) != ((2u << seg) - 1))
		return;
	int t = 0;
	for (int s = 0; s <= seg; s++)
		for (int i = 0; i < p->dls_seglen[s]; i++)
			p->dls_text[t++] = p->dls_seg[s][i];
	p->dls_text_len = t;
	int same = t == p->dls_last_len;
	for (int i = 0; same && i < t; i++)
		same = p->dls_text[i] == p->dls_last[i];
	if (same)
		return;
	for (int i = 0; i < t; i++)
		p->dls_last[i] = p->dls_text[i];
	p->dls_last_len = t;
	if (p->cb.on_dls)
		p->cb.on_dls(p->cb.ctx, p->dls_text, t, p->dls_charset);
}

/* ---- MOT ---- */
static void mot_name(dab_mot_obj_t *o)
{
	const uint8_t *h = o->hdr;
	int n = o->hdr_len, q = 7;
	o->name[0] = 0;
	while (q < n) {
		int pli = h[q] >> 6, pid = h[q] & 63, ln;
		q++;
		if (pli == 0) ln = 0;
		else if (pli == 1) ln = 1;
		else if (pli == 2) ln = 4;
		else {
			if (q >= n) return;
			ln = h[q] & 0x7F;
			if (h[q] & 0x80) {
				if (q + 1 >= n) return;
				ln = (h[q] & 0x7F) << 8 | h[q + 1];
				q++;
			}
			q++;
		}
		if (pid == 0x0C) {                   /* ContentName: 1 charset byte + name */
			int k = 0;
			for (int i = q + 1; i < q + ln && i < n && k < 63; i++)
				o->name[k++] = (char)h[i];
			o->name[k] = 0;
			return;
		}
		q += ln;
	}
}

static dab_mot_obj_t *mot_slot(dab_pad_t *p, int has_tid, uint16_t tid)
{
	dab_mot_obj_t *best = &p->mot[0];
	for (int i = 0; i < DAB_MOT_SLOTS; i++) {
		dab_mot_obj_t *o = &p->mot[i];
		if (o->used && o->has_tid == has_tid && o->tid == tid) {
			o->age = ++p->mot_clock;
			return o;
		}
		if (!o->used || o->age < best->age)
			best = o;
	}
	best->used = 1; best->has_tid = has_tid; best->tid = tid; best->hdr_done = 0; best->blast = -1;
	best->bodysize = 0; best->segsize = 0; best->nseg = 0; best->hdr_len = 0; best->name[0] = 0;
	zero(best->segmap, sizeof best->segmap);
	best->age = ++p->mot_clock;
	return best;
}

static void mot_check(dab_pad_t *p, dab_mot_obj_t *o)
{
	if (!o->hdr_done || o->blast < 0 || !o->bodysize || o->bodysize > DAB_MOT_BODY_MAX)
		return;
	for (int s = 0; s <= o->blast; s++)
		if (!(o->segmap[s >> 3] >> (s & 7) & 1))
			return;
	uint32_t len = (uint32_t)(o->blast * o->segsize + o->nseg);  /* nseg — length of the last segment */
	if (len != o->bodysize)
		return;
	for (int i = 0; i < p->done_n; i++)
		if (p->done_tid[i] == o->tid && p->done_len[i] == len)
			return;
	int k = p->done_n < 4 ? p->done_n++ : 3;
	p->done_tid[k] = o->tid;
	p->done_len[k] = len;
	p->slides++;
	if (p->cb.on_slide)
		p->cb.on_slide(p->cb.ctx, o->name, o->ctype, o->csub, o->body, (int)len);
}

static void mot_group(dab_pad_t *p, const uint8_t *g, int n)
{
	int crcf = (g[0] >> 6) & 1, segf = (g[0] >> 5) & 1, uaf = (g[0] >> 4) & 1, typ = g[0] & 15;
	if (crcf && !dab_crc_ok(g, n)) {
		p->mot_dg_bad++;
		return;
	}
	p->mot_dg_ok++;
	int q = 2 + ((g[0] & 0x80) ? 2 : 0), last = 0, segno = 0, has_tid = 0;
	uint16_t tid = 0;
	if (segf) {
		if (q + 2 > n) return;
		last = g[q] >> 7;
		segno = (g[q] & 0x7F) << 8 | g[q + 1];
		q += 2;
	}
	if (uaf) {
		if (q + 1 > n) return;
		int li = g[q] & 15;
		if ((g[q] & 0x10) && q + 3 <= n) {
			tid = (uint16_t)(g[q + 1] << 8 | g[q + 2]);
			has_tid = 1;
		}
		q += 1 + li;
	}
	int end = n - (crcf ? 2 : 0);
	if (q + 2 > end || (typ != 3 && typ != 4))
		return;
	int sl = (g[q] & 0x1F) << 8 | g[q + 1];
	const uint8_t *seg = g + q + 2;
	if (q + 2 + sl > end)
		sl = end - q - 2;
	dab_mot_obj_t *o = mot_slot(p, has_tid, tid);
	if (typ == 3) {                                   /* header (EN 301 234 §6.1) */
		if (segno == 0)
			o->hdr_len = 0;
		for (int i = 0; i < sl && o->hdr_len < (int)sizeof o->hdr; i++)
			o->hdr[o->hdr_len++] = seg[i];
		if (last && o->hdr_len >= 7) {
			const uint8_t *h = o->hdr;
			o->bodysize = (uint32_t)(h[0] << 24 | h[1] << 16 | h[2] << 8 | h[3]) >> 4;
			o->ctype = (h[5] >> 1) & 63;
			o->csub = (h[5] & 1) << 8 | h[6];
			mot_name(o);
			o->hdr_done = 1;
		}
	} else {                                          /* body */
		if (!last) {
			if (!o->segsize)
				o->segsize = sl;
			else if (sl != o->segsize)
				return;
		} else if (segno > 0 && !o->segsize)
			return;                                   /* segment size not known yet — wait for a repetition */
		uint32_t off = (uint32_t)segno * (uint32_t)o->segsize;
		if (off + (uint32_t)sl > DAB_MOT_BODY_MAX || segno >= (int)(8 * sizeof o->segmap))
			return;
		for (int i = 0; i < sl; i++)
			o->body[off + i] = seg[i];
		o->segmap[segno >> 3] |= (uint8_t)(1u << (segno & 7));
		if (last) {
			o->blast = segno;
			o->nseg = sl;
		}
	}
	mot_check(p, o);
}

/* ---- X-PAD ---- */
static void try_dg(dab_pad_t *p, int app)
{
	if (app == 2) {
		const uint8_t *b = p->dg_dls;
		if (p->dls_len < 2)
			return;
		int need;
		if (b[0] & 0x10)
			need = (b[0] & 15) == 1 ? 4 : 2 + (b[1] & 15) + 1 + 2;
		else
			need = 2 + (b[0] & 15) + 1 + 2;
		if (p->dls_len >= need) {
			p->dls_on = 0;
			dls_group(p, b, need);
		}
	} else if (p->dgli && p->mot_len >= p->dgli) {
		p->mot_on = 0;
		mot_group(p, p->dg_mot, p->dgli);
	}
}

static void subfield(dab_pad_t *p, int app, const uint8_t *d, int n)
{
	p->last_app = (app == 2 || app == 3) ? 3 : (app == 12 || app == 13) ? 13 : app;
	if (app == 1) {                                   /* data group length (DGLI) */
		if (n >= 4 && dab_crc_ok(d, 4))
			p->dgli = (d[0] & 0x3F) << 8 | d[1];
	} else if (app == 2 || app == 3) {
		if (app == 2) {
			p->dls_len = 0;
			p->dls_on = 1;
		} else if (!p->dls_on)
			return;
		for (int i = 0; i < n && p->dls_len < (int)sizeof p->dg_dls; i++)
			p->dg_dls[p->dls_len++] = d[i];
		try_dg(p, 2);
	} else if (app == 12 || app == 13) {
		if (app == 12) {
			p->mot_len = 0;
			p->mot_on = 1;
		} else if (!p->mot_on)
			return;
		for (int i = 0; i < n && p->mot_len < DAB_MOT_DG_MAX; i++)
			p->dg_mot[p->mot_len++] = d[i];
		try_dg(p, 12);
	}
}

void dab_pad_feed(dab_pad_t *p, const uint8_t *pad, int len)
{
	if (len < 2)
		return;
	int f0 = pad[len - 2], f1 = pad[len - 1];
	int xind = (f0 >> 4) & 3, ci = (f1 >> 1) & 1, nx = len - 2;
	if (xind == 0 || nx <= 0)
		return;
	uint8_t x[256];
	if (nx > 256)
		nx = 256;
	for (int i = 0; i < nx; i++)                      /* X-PAD is transmitted in reverse byte order (EN §7.4.2) */
		x[i] = pad[len - 3 - i];
	if (ci) {
		int j = 0, nci = 0, apps[4], lens[4];
		while (j < nx && nci < (xind == 1 ? 1 : 4)) {
			int app = x[j] & 31, ln = xind == 1 ? 3 : XPAD_LEN[x[j] >> 5];
			j++;
			if (app == 0)
				break;
			apps[nci] = app;
			lens[nci++] = ln;
		}
		for (int k = 0; k < nci; k++) {
			int ln = lens[k];
			if (j + ln > nx)
				ln = nx - j;
			if (ln < 0)
				ln = 0;
			subfield(p, apps[k], x + j, ln);
			j += lens[k];
		}
	} else if (p->last_app >= 0)
		subfield(p, p->last_app, x, nx);
}
