/* R4-z. RDS and DAB text -> UTF-8 (see text.h). */
#include "text.h"
#include "text_tab.h"

uint16_t rds_char_to_ucs(uint8_t c) { return text_rds_ucs[c]; }

int text_has_glyph(uint32_t cp)
{
	int lo = 0, hi = TEXT_FONT_N - 1;
	if (cp > 0xFFFF)
		return 0;
	while (lo <= hi) {
		int m = (lo + hi) >> 1;
		if (text_font_ucs[m] == cp)
			return 1;
		if (text_font_ucs[m] < cp)
			lo = m + 1;
		else
			hi = m - 1;
	}
	return 0;
}

static const char *fold_of(uint32_t cp)
{
	int lo = 0, hi = TEXT_FOLD_N - 1;
	while (lo <= hi) {
		int m = (lo + hi) >> 1;
		if (text_fold[m].cp == cp)
			return text_fold[m].s;
		if (text_fold[m].cp < cp)
			lo = m + 1;
		else
			hi = m - 1;
	}
	return 0;
}

/* output: o — bytes used; a character is written whole or not at all; room for the 0 always remains */
typedef struct { char *p; int cap, o, full; } sink_t;

static void put_utf8(sink_t *s, uint32_t cp)
{
	char b[4];
	int n;
	if (cp >= 0xD800 && cp < 0xE000)
		cp = 0xFFFD;
	if (cp < 0x80) { b[0] = (char)cp; n = 1; }
	else if (cp < 0x800) { b[0] = (char)(0xC0 | cp >> 6); b[1] = (char)(0x80 | (cp & 63)); n = 2; }
	else if (cp < 0x10000) { b[0] = (char)(0xE0 | cp >> 12); b[1] = (char)(0x80 | (cp >> 6 & 63)); b[2] = (char)(0x80 | (cp & 63)); n = 3; }
	else { b[0] = (char)(0xF0 | cp >> 18); b[1] = (char)(0x80 | (cp >> 12 & 63)); b[2] = (char)(0x80 | (cp >> 6 & 63)); b[3] = (char)(0x80 | (cp & 63)); n = 4; }
	if (s->full || s->o + n > s->cap - 1) {
		s->full = 1;
		return;
	}
	for (int i = 0; i < n; i++)
		s->p[s->o++] = b[i];
}

static void put_cp(sink_t *s, uint32_t cp, int fold)
{
	if (!fold || text_has_glyph(cp)) {
		put_utf8(s, cp);
		return;
	}
	const char *f = fold_of(cp);
	if (!f) {
		put_utf8(s, '?');
		return;
	}
	int n = 0;
	while (f[n])
		n++;
	if (s->full || s->o + n > s->cap - 1) {   /* the substitution is also whole */
		s->full = 1;
		return;
	}
	for (int i = 0; i < n; i++)
		s->p[s->o++] = f[i];
}

static int fin(sink_t *s)
{
	if (s->cap > 0)
		s->p[s->o] = 0;
	return s->o;
}

static int rds_conv(const uint8_t *c, int n, char *out, int outlen, int fold)
{
	sink_t s = {out, outlen, 0, outlen <= 0};
	for (int i = 0; i < n && !s.full; i++) {
		uint8_t k = c[i];
		if (k == 0x0D)
			break;
		uint32_t u = text_rds_ucs[k];
		if (k == 0x0A || k == 0x0B)
			u = ' ';
		if (u)
			put_cp(&s, u, fold);
	}
	return fin(&s);
}

int rds_text_to_utf8(const uint8_t *codes, int n, char *out, int outlen) { return rds_conv(codes, n, out, outlen, 0); }
int rds_text_to_ui(const uint8_t *codes, int n, char *out, int outlen) { return rds_conv(codes, n, out, outlen, 1); }

/* common handling of a DAB code after charset decoding: 0 — end; −1 — skip */
static int32_t dab_ctl(uint32_t u)
{
	if (u == 0)
		return 0;
	if (u == 0x0A || u == 0x0B)
		return ' ';
	if (u == 0x1F || u < 0x20 || (u >= 0x7F && u < 0xA0) || u == 0xFEFF)
		return -1;
	return (int32_t)u;
}

static int dab_conv(int cs, const uint8_t *b, int len, char *out, int outlen, int fold)
{
	sink_t s = {out, outlen, 0, outlen <= 0};
	int i = 0;
	while (i < len && !s.full) {
		uint32_t u;
		if (cs == 15) {                                /* UTF-8 */
			uint8_t c = b[i++];
			int n = c < 0x80 ? 0 : c >= 0xC2 && c < 0xE0 ? 1 : c >= 0xE0 && c < 0xF0 ? 2 : c >= 0xF0 && c < 0xF5 ? 3 : -1;
			u = n == 0 ? c : n == 1 ? c & 0x1Fu : n == 2 ? c & 0x0Fu : c & 0x07u;
			if (n < 0)
				u = 0xFFFD;
			for (int k = 0; k < n; k++) {
				if (i >= len || (b[i] & 0xC0) != 0x80) {
					u = 0xFFFD;
					break;
				}
				u = u << 6 | (b[i++] & 63u);
			}
			if ((n == 2 && u < 0x800) || (n == 3 && (u < 0x10000 || u > 0x10FFFF)) || (u >= 0xD800 && u < 0xE000))
				u = 0xFFFD;                            /* overlong encoding, surrogate */
		} else if (cs == 6) {                          /* UTF-16 BE, BMP only */
			if (i + 1 >= len)
				break;
			u = (uint32_t)b[i] << 8 | b[i + 1];
			i += 2;
			if (u >= 0xD800 && u < 0xE000)
				u = 0xFFFD;
		} else if (cs == 4) {                          /* ISO 8859-1 (not registered in V2.5.1) */
			u = b[i++];
		} else {                                       /* 0 and reserved: EBU Latin */
			uint8_t c = b[i++];
			u = c == 0 || c == 0x0A || c == 0x0B || c == 0x1F ? c : text_dab_ucs[c];
		}
		int32_t v = dab_ctl(u);
		if (v == 0)
			break;
		if (v > 0)
			put_cp(&s, (uint32_t)v, fold);
	}
	return fin(&s);
}

int dab_text_to_utf8(int charset, const uint8_t *bytes, int len, char *out, int outlen) { return dab_conv(charset, bytes, len, out, outlen, 0); }
int dab_text_to_ui(int charset, const uint8_t *bytes, int len, char *out, int outlen) { return dab_conv(charset, bytes, len, out, outlen, 1); }

int text_ui_fold(const char *in, char *out, int outlen)
{
	int n = 0;
	while (in[n])
		n++;
	/* the same UTF-8 parsing, without the special meaning of 0x0A/0x0B: the string is already text */
	sink_t s = {out, outlen, 0, outlen <= 0};
	const uint8_t *b = (const uint8_t *)in;
	for (int i = 0; i < n && !s.full;) {
		uint8_t c = b[i++];
		int m = c < 0x80 ? 0 : c >= 0xC2 && c < 0xE0 ? 1 : c >= 0xE0 && c < 0xF0 ? 2 : c >= 0xF0 && c < 0xF5 ? 3 : -1;
		uint32_t u = m == 0 ? c : m == 1 ? c & 0x1Fu : m == 2 ? c & 0x0Fu : c & 0x07u;
		if (m < 0)
			u = 0xFFFD;
		for (int k = 0; k < m; k++) {
			if (i >= n || (b[i] & 0xC0) != 0x80) {
				u = 0xFFFD;
				break;
			}
			u = u << 6 | (b[i++] & 63u);
		}
		put_cp(&s, u, 1);
	}
	return fin(&s);
}
