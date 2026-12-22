/* R4-a. FIC and FIG, port of the model's dab_fic.py. */
#include "dab_fic.h"
#include "dab_tab.h"
#include "dab_vit.h"

static const dab_punct_t FIC_PROF[2] = {{21, 16}, {3, 15}};   /* EN §11.2 Mode I: 3096 → 2304 */

int dab_fic_decode(dab_fic_t *f, const int8_t *soft, dab_ens_t *e, uint8_t *fibs_out, uint8_t *ok_out)
{
	int nok = 0;
	for (int b = 0; b < 4; b++) {
		dab_depuncture(soft + 2304 * b, f->mother, FIC_PROF, 2);
		DAB_VITERBI(f->mother, 774, f->dec, f->bits);
		f->previt_err += (uint32_t)dab_previt_errors(f->mother, 774, f->bits, f->enc);
		f->previt_bits += 2304;
		for (int i = 0; i < 96; i++)
			f->bits[i] ^= dab_prbs_bytes[i];
		for (int i = 0; i < 3; i++) {
			const uint8_t *fib = f->bits + 32 * i;
			int ok = dab_crc_ok(fib, 32);
			f->fib_total++;
			f->fib_ok += (uint32_t)ok;
			nok += ok;
			if (fibs_out)
				for (int j = 0; j < 32; j++)
					fibs_out[32 * (3 * b + i) + j] = fib[j];
			if (ok_out)
				ok_out[3 * b + i] = (uint8_t)ok;
			if (ok && e)
				dab_fib_parse(e, fib);
		}
	}
	return nok;
}

dab_service_t *dab_ens_find(dab_ens_t *e, uint32_t sid)
{
	for (int i = 0; i < e->nsvc; i++)
		if (e->svc[i].sid == sid)
			return &e->svc[i];
	return 0;
}

static dab_service_t *svc_get(dab_ens_t *e, uint32_t sid)
{
	dab_service_t *s = dab_ens_find(e, sid);
	if (s || e->nsvc >= DAB_MAX_SERVICES)
		return s;
	s = &e->svc[e->nsvc++];
	uint8_t *p = (uint8_t *)s;
	for (size_t i = 0; i < sizeof *s; i++)
		p[i] = 0;
	s->sid = sid;
	s->pty = 0xFF;
	return s;
}

/* days since 1970-01-01 → date (H. Hinnant, civil_from_days) */
static void civil(int32_t z, uint16_t *y, uint8_t *m, uint8_t *d)
{
	z += 719468;
	int32_t era = (z >= 0 ? z : z - 146096) / 146097;
	uint32_t doe = (uint32_t)(z - era * 146097);
	uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
	*d = (uint8_t)(doy - (153 * mp + 2) / 5 + 1);
	*m = (uint8_t)(mp < 10 ? mp + 3 : mp - 9);
	*y = (uint16_t)((int32_t)yoe + era * 400 + (*m <= 2));
}

static void fig0(dab_ens_t *e, const uint8_t *b, int n)
{
	int oe = (b[0] >> 6) & 1, pd = (b[0] >> 5) & 1, ext = b[0] & 31;
	const uint8_t *d = b + 1;
	int len = n - 1;
	e->figs0 |= 1u << ext;
	if (oe)
		return;
	if (ext == 0 && len >= 4) {                      /* EN §6.4 */
		e->eid = (uint16_t)(d[0] << 8 | d[1]);
		e->cif_count = (uint16_t)((d[2] & 31) * 250 + d[3]);
		e->has_eid = 1;
	} else if (ext == 1) {                           /* EN §6.2.1 */
		int j = 0;
		while (j + 3 <= len) {
			int id = d[j] >> 2, sa = (d[j] & 3) << 8 | d[j + 1];
			dab_subch_t *s = &e->subch[id];
			if (!(d[j + 2] & 0x80)) {
				s->used = 1; s->eep = 0; s->start = (uint16_t)sa; s->uep_idx = d[j + 2] & 63;
				j += 3;
			} else {
				if (j + 4 > len)
					break;
				dab_punct_t pr[2];
				s->used = 1; s->eep = 1; s->start = (uint16_t)sa;
				s->opt = (d[j + 2] >> 4) & 7;
				s->level = (d[j + 2] >> 2) & 3;
				s->size = (uint16_t)((d[j + 2] & 3) << 8 | d[j + 3]);
				s->rate = (uint16_t)dab_eep_profile(s->opt, s->level, s->size, pr);
				j += 4;
			}
		}
	} else if (ext == 2) {                           /* EN §6.3.1 */
		int j = 0, w = pd ? 4 : 2;
		while (j < len) {
			if (j + w + 1 > len)
				break;
			uint32_t sid = 0;
			for (int i = 0; i < w; i++)
				sid = sid << 8 | d[j + i];
			j += w;
			int nc = d[j++] & 15;
			dab_service_t *s = svc_get(e, sid);
			int k = 0;
			for (int c = 0; c < nc; c++) {
				if (j + 2 > len)
					break;
				if (s && k < 4) {
					dab_comp_t *cp = &s->comp[k++];
					cp->tmid = d[j] >> 6; cp->ty = d[j] & 63; cp->subch = d[j + 1] >> 2; cp->ps = (d[j + 1] >> 1) & 1;
				}
				j += 2;
			}
			if (s) {
				s->ncomp = (uint8_t)k;
				s->has_comp = 1;
			}
		}
	} else if (ext == 9 && len >= 2) {               /* EN §8.1.3.2 */
		int lto = d[0] & 63;
		e->lto_half = (int8_t)((lto & 32) ? -(lto & 31) : (lto & 31));
		e->ecc = d[1];
		e->has_ecc = 1;
	} else if (ext == 10 && len >= 4) {              /* EN §8.1.3.1 */
		int32_t mjd = (d[0] & 0x7F) << 10 | d[1] << 2 | d[2] >> 6;
		int utc = (d[2] >> 3) & 1;
		e->hour = (uint8_t)((d[2] & 7) << 2 | d[3] >> 6);
		e->minute = d[3] & 63;
		e->second = 0; e->ms = 0;
		if (utc && len >= 6) {
			e->second = d[4] >> 2;
			e->ms = (uint16_t)((d[4] & 3) << 8 | d[5]);
		}
		civil(mjd - 40587, &e->year, &e->month, &e->day);
		e->has_time = 1;
	} else if (ext == 17) {                          /* EN §8.1.5 */
		for (int j = 0; j + 4 <= len; j += 4) {
			dab_service_t *s = svc_get(e, (uint32_t)(d[j] << 8 | d[j + 1]));
			if (s)
				s->pty = d[j + 3] & 31;
		}
	}
}

static void fig1(dab_ens_t *e, const uint8_t *b, int n)
{
	int cs = b[0] >> 4, oe = (b[0] >> 3) & 1, ext = b[0] & 7;
	e->figs1 |= 1u << ext;
	if (oe || n < 19)
		return;
	uint16_t id = (uint16_t)(b[1] << 8 | b[2]);
	if (ext == 0) {                                  /* EN §8.1.13 */
		for (int i = 0; i < 16; i++) e->label[i] = b[3 + i];
		e->label_charset = (uint8_t)cs;
		e->has_label = 1;
		if (!e->has_eid) e->eid = id;
	} else if (ext == 1) {
		dab_service_t *s = svc_get(e, id);
		if (s) {
			for (int i = 0; i < 16; i++) s->label[i] = b[3 + i];
			s->charset = (uint8_t)cs;
			s->has_label = 1;
		}
	}
}

void dab_fib_parse(dab_ens_t *e, const uint8_t *fib)
{
	int i = 0;
	while (i < 30) {
		int h = fib[i];
		if (h == 0xFF)
			break;
		int typ = h >> 5, ln = h & 31;
		if (i + 1 + ln > 30)
			break;
		if (typ == 0 && ln)
			fig0(e, fib + i + 1, ln);
		else if (typ == 1 && ln)
			fig1(e, fib + i + 1, ln);
		i += 1 + ln;
	}
}

const char *const dab_pty_names[32] = {"None", "News", "Current Affairs", "Information", "Sport", "Education", "Drama",
	"Culture", "Science", "Varied", "Pop Music", "Rock Music", "Easy Listening", "Light Classical", "Serious Classical",
	"Other Music", "Weather", "Finance", "Children's", "Social Affairs", "Religion", "Phone In", "Travel", "Leisure",
	"Jazz", "Country", "National Music", "Oldies", "Folk", "Documentary", "?", "?"};
