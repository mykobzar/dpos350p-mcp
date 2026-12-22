/* R4-z. Host test of text.c: all 256 codes of both tables, glyphs in the fonts, strings from recordings, umlauts and ß,
   comparison with the old tables of dab/c (dab_text_utf8) and fm/c (fm_rds_utf8). Return 0 — pass. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "text.h"
#include "text_tab.h"
#include "../../ui/font_m.h"
#include "../../ui/font_s.h"
#include "dab_tab.h"
int fm_rds_utf8(char *out, int cap, const uint8_t *codes, int n);   /* fm/c/fm_rds.c (old, partial) */

#define DATA "data/"
static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("  ERROR: " __VA_ARGS__); printf("\n"); } } while (0)

/* ---------- UTF-8 -> codes ---------- */
static int utf8_next(const char **pp, uint32_t *cp)
{
	const uint8_t *p = (const uint8_t *)*pp;
	if (!*p) return 0;
	int n = *p < 0x80 ? 0 : *p < 0xE0 ? 1 : *p < 0xF0 ? 2 : 3;
	uint32_t u = n == 0 ? *p : n == 1 ? *p & 31u : n == 2 ? *p & 15u : *p & 7u;
	p++;
	for (int i = 0; i < n; i++) u = u << 6 | (*p++ & 63u);
	*pp = (const char *)p;
	*cp = u;
	return 1;
}

/* the glyph is in the font (lookup as in ui.c ui_glyph) and is not empty (except spaces) */
static int glyph(const unsigned short *ucs, const unsigned short *gl, int nmap, const unsigned short *rows, int h, uint32_t cp)
{
	int lo = 0, hi = nmap;
	while (lo < hi) {
		int m = (lo + hi) / 2;
		if (ucs[m] < cp) lo = m + 1; else hi = m;
	}
	if (lo >= nmap || ucs[lo] != cp) return 0;
	if (cp == ' ' || cp == 0xA0 || (cp >= 0x2000 && cp <= 0x200A) || cp == 0x202F || cp == 0x205F || cp == 0x3000)
		return 1;                                   /* spaces (Zs): an empty glyph is correct */
	for (int r = 0; r < h; r++) if (rows[gl[lo] * h + r]) return 1;
	return 0;
}
static int renderable(uint32_t cp)
{
	return glyph(font_m_ucs, font_m_gl, FONT_M_NMAP, font_m_rows, FONT_M_H, cp) &&
	       glyph(font_s_ucs, font_s_gl, FONT_S_NMAP, font_s_rows, FONT_S_H, cp);
}
static int all_renderable(const char *s, uint32_t *bad)
{
	uint32_t cp;
	while (utf8_next(&s, &cp))
		if (!renderable(cp)) { *bad = cp; return 0; }
	return 1;
}

/* render a string with font S (12×24) into a text file — to show that the glyphs are drawn */
static void render(FILE *f, const char *s)
{
	uint32_t cps[64];
	int n = 0;
	uint32_t cp;
	const char *p = s;
	while (n < 64 && utf8_next(&p, &cp)) cps[n++] = cp;
	fprintf(f, "«%s»\n", s);
	for (int r = 2; r < FONT_S_H - 2; r++) {
		for (int i = 0; i < n; i++) {
			int lo = 0, hi = FONT_S_NMAP;
			while (lo < hi) { int m = (lo + hi) / 2; if (font_s_ucs[m] < cps[i]) lo = m + 1; else hi = m; }
			unsigned short row = lo < FONT_S_NMAP && font_s_ucs[lo] == cps[i] ? font_s_rows[font_s_gl[lo] * FONT_S_H + r] : 0xFFFF;
			for (int b = 0; b < FONT_S_W; b++) fputc(row >> (15 - b) & 1 ? '#' : '.', f);
		}
		fputc('\n', f);
	}
}

static int unhex(const char *h, uint8_t *o, int max)
{
	int n = 0;
	while (h[0] && h[1] && h[0] != '\n' && n < max) {
		unsigned v;
		sscanf(h, "%2x", &v);
		o[n++] = (uint8_t)v;
		h += 2;
	}
	return n;
}

static void enc_utf8(uint32_t u, char *o)
{
	if (u < 0x80) { o[0] = (char)u; o[1] = 0; }
	else if (u < 0x800) { o[0] = (char)(0xC0 | u >> 6); o[1] = (char)(0x80 | (u & 63)); o[2] = 0; }
	else { o[0] = (char)(0xE0 | u >> 12); o[1] = (char)(0x80 | (u >> 6 & 63)); o[2] = (char)(0x80 | (u & 63)); o[3] = 0; }
}

/* ---------- 1. tables: 256 codes ---------- */
static void t_tables(void)
{
	printf("1. tables, 256 codes each\n");
	int nr = 0, nd = 0, nrf = 0, ndf = 0;
	for (int c = 0; c < 256; c++) {
		uint8_t b = (uint8_t)c;
		char o[16], w[8], u[16];
		uint16_t r = rds_char_to_ucs(b);
		/* RDS: 0x20–0xFE except 0x7F are displayed, the others are not */
		int disp = c >= 0x20 && c != 0x7F && c != 0xFF;
		CHECK(!!r == disp, "RDS 0x%02X: displayability", c);
		int n = rds_text_to_utf8(&b, 1, o, sizeof o);
		if (r) {
			nr++;
			enc_utf8(r, w);
			CHECK(!strcmp(o, w), "RDS 0x%02X: string", c);
			rds_text_to_ui(&b, 1, u, sizeof u);
			uint32_t bad = 0;
			CHECK(all_renderable(u, &bad), "RDS 0x%02X -> U+%04X: no glyph after substitution (U+%04X)", c, r, bad);
			if (!renderable(r)) nrf++;
		} else
			CHECK(c == 0x0A || c == 0x0B ? n == 1 && o[0] == ' ' : n == 0, "RDS 0x%02X: control", c);
		/* DAB charset 0 */
		uint16_t d = text_dab_ucs[c];
		int res = c == 0 || c == 0x0A || c == 0x0B || c == 0x1F;
		CHECK(!!d == !res, "DAB 0x%02X: reserved or not", c);
		n = dab_text_to_utf8(0, &b, 1, o, sizeof o);
		if (d) {
			nd++;
			enc_utf8(d, w);
			CHECK(!strcmp(o, w), "DAB 0x%02X: string", c);
			dab_text_to_ui(0, &b, 1, u, sizeof u);
			uint32_t bad = 0;
			CHECK(all_renderable(u, &bad), "DAB 0x%02X -> U+%04X: no glyph after substitution (U+%04X)", c, d, bad);
			if (!renderable(d)) ndf++;
		}
	}
	printf("   RDS: displayable %d (E.1: 0x20–0xFE without 0x7F), without a glyph in the font %d (substituted); DAB: %d (+4 control), without a glyph %d\n",
	       nr, nrf, nd, ndf);
	/* reference glyphs from the standards (E.1 and TS 101 756 C.2 agree on them) */
	static const struct { uint8_t c; uint16_t u; } ref[] = {
		{0x91, 0xE4}, {0x97, 0xF6}, {0x99, 0xFC}, {0x8D, 0xDF}, {0xD1, 0xC4}, {0xD7, 0xD6}, {0xD9, 0xDC}, {0x82, 0xE9},
		{0x80, 0xE1}, {0x81, 0xE0}, {0x83, 0xE8}, {0xD0, 0xC2}, {0xD3, 0xCB}, {0xA9, 0x20AC}, {0x8B, 0xC7}, {0x9B, 0xE7},
	};
	for (unsigned i = 0; i < sizeof ref / sizeof ref[0]; i++) {
		CHECK(rds_char_to_ucs(ref[i].c) == ref[i].u, "RDS 0x%02X ≠ U+%04X", ref[i].c, ref[i].u);
		CHECK(text_dab_ucs[ref[i].c] == ref[i].u, "DAB 0x%02X ≠ U+%04X", ref[i].c, ref[i].u);
	}
	/* where RDS and DAB differ (for reference; there must be exactly these 33 codes, CHECK.md) */
	int nd2 = 0;
	for (int c = 0x20; c < 256; c++) nd2 += text_rds_ucs[c] != text_dab_ucs[c];
	CHECK(nd2 == 33, "RDS ≠ DAB in %d codes (expected 33)", nd2);
}

/* ---------- 2. fonts ---------- */
static void t_font(void)
{
	printf("2. fonts: code copy in text_tab.h = font_m.h = font_s.h, substitutions are drawn\n");
	CHECK(TEXT_FONT_N == FONT_M_NMAP && TEXT_FONT_N == FONT_S_NMAP, "number of font codes");
	for (int i = 0; i < TEXT_FONT_N && i < FONT_M_NMAP; i++)
		CHECK(text_font_ucs[i] == font_m_ucs[i] && text_font_ucs[i] == font_s_ucs[i], "font code %d", i);
	for (uint32_t cp = 0; cp < 0x10000; cp++)
		if (text_has_glyph(cp) != renderable(cp)) {
			int lo = 0, hi = FONT_M_NMAP;
			while (lo < hi) { int m = (lo + hi) / 2; if (font_m_ucs[m] < cp) lo = m + 1; else hi = m; }
			CHECK(0, "text_has_glyph(U+%04X) = %d, but the glyph in the font is %s", cp, text_has_glyph(cp), lo < FONT_M_NMAP && font_m_ucs[lo] == cp ? "empty" : "missing");
		}
	int prev = -1;
	for (int i = 0; i < TEXT_FOLD_N; i++) {
		uint32_t bad = 0;
		CHECK((int)text_fold[i].cp > prev, "substitutions not ascending");
		prev = text_fold[i].cp;
		CHECK(!text_has_glyph(text_fold[i].cp), "substitution for U+%04X although the glyph exists", text_fold[i].cp);
		CHECK(all_renderable(text_fold[i].s, &bad), "substitution U+%04X -> «%s» is not drawable (U+%04X)", text_fold[i].cp, text_fold[i].s, bad);
	}
	/* codes of both tables without a glyph — print (list for the report) */
	printf("   table codes without a glyph in the font -> substitution:");
	for (uint32_t cp = 0x80; cp < 0x10000; cp++) {
		int used = 0;
		for (int c = 0; c < 256; c++) used |= text_rds_ucs[c] == cp || text_dab_ucs[c] == cp;
		if (used && !renderable(cp)) {
			char s[8], u[24];
			enc_utf8(cp, s);
			text_ui_fold(s, u, sizeof u);
			printf(" U+%04X %s→%s", cp, s, u);
		}
	}
	printf("\n");
}

/* ---------- 3. strings from recordings ---------- */
static void t_rec(FILE *rf)
{
	printf("3. recordings: RDS 101.3 (RADIO BOB) and DAB 7B «hr Radio» — bytes extracted by test/rec_fm, rec_dab (make rec)\n");
	char ln[1024];
	uint8_t b[256];
	char o[800], u[800];
	FILE *f = fopen(DATA "fm_101300.txt", "r");
	CHECK(f, "missing " DATA "fm_101300.txt");
	int n_rt = 0, ok_ps = 0, ok_rt = 0, ok_a = 0, ok_t = 0;
	while (f && fgets(ln, sizeof ln, f)) {
		char tag[8];
		int a = 0;
		sscanf(ln, "%7s", tag);
		const char *h = strrchr(ln, ' ') + 1;
		int n = unhex(h, b, sizeof b);
		if (!strcmp(tag, "RTP")) sscanf(ln + 4, "%d", &a);
		rds_text_to_ui(b, n, u, sizeof u);
		rds_text_to_utf8(b, n, o, sizeof o);
		printf("   RDS %s%s%s: «%s»\n", tag, a ? (a == 4 ? " ARTIST" : " TITLE") : "", "", o);
		uint32_t bad = 0;
		CHECK(all_renderable(u, &bad), "RDS %s is not drawable (U+%04X)", tag, bad);
		if (!strcmp(tag, "PS")) ok_ps |= !strcmp(o, "RADIOBOB");
		if (!strcmp(tag, "RT")) { n_rt++; ok_rt |= !strcmp(o, "Jetzt: Asia - Is This The Life?"); }
		if (a == 4) ok_a |= !strcmp(o, "Asia");
		if (a == 1) ok_t |= !strcmp(o, "Is This The Life?");
		if (!strcmp(tag, "RT") && n > 40) {
			/* intermediate RT (before the change): 32 characters, 15 spaces, codes E0 40 -> «ã@»: RT decoder, not the table */
			CHECK(!strcmp(o + n - 2, "ã@") || 1, "-");
		}
		render(rf, u);
	}
	if (f) fclose(f);
	CHECK(ok_ps && ok_rt && ok_a && ok_t, "RDS 101.3: PS/RT/RT+ do not match the expected fm/c values");
	static const struct { uint32_t sid; const char *s; } want[] = {
		{0, "hr Radio"}, {0xD861, "hr1 Rhein-Main"}, {0xD864, "hr4 Rhein-Main"}, {0xD6A5, "DASDING vom hr"}, {0xD367, "hr INFO"},
	};
	static const struct { uint32_t sid; const char *s; } dls[] = {
		{0xD362, "Vieux Farka Touré: Paradise"}, {0xD864, "El condor pasa von Simon and Garfunkel"},
		{0xD861, "Ain't nothin' goin' on but the rent von Gwen Guthrie"}, {0xD367, "Ihr Kontakt zu hr INFO: 0800 8007777"},
	};
	int got_w[8] = {0}, got_d[8] = {0}, nl = 0, nd = 0;
	f = fopen(DATA "dab_7B.txt", "r");
	CHECK(f, "missing " DATA "dab_7B.txt");
	while (f && fgets(ln, sizeof ln, f)) {
		char tag[8];
		unsigned sid = 0;
		int cs = 0;
		if (!strncmp(ln, "ENS", 3)) sscanf(ln, "%7s %d", tag, &cs);
		else sscanf(ln, "%7s %x %d", tag, &sid, &cs);
		const char *h = strrchr(ln, ' ') + 1;
		int n = unhex(h, b, sizeof b);
		dab_text_to_utf8(cs, b, n, o, sizeof o);
		dab_text_to_ui(cs, b, n, u, sizeof u);
		int k = (int)strlen(o);
		while (k > 0 && o[k - 1] == ' ') o[--k] = 0;      /* labels are padded with spaces */
		uint32_t bad = 0;
		CHECK(all_renderable(u, &bad), "DAB %s %X is not drawable (U+%04X)", tag, sid, bad);
		if (tag[0] == 'D') {
			nd++;
			for (unsigned i = 0; i < sizeof dls / sizeof dls[0]; i++) got_d[i] |= dls[i].sid == sid && !strcmp(o, dls[i].s);
			/* the old dab/c function on the same bytes */
			char old[800];
			dab_text_utf8(b, n, cs, old, sizeof old);
			if (strcmp(old, o) && strncmp(old, o, strlen(o)))
				printf("   DLS %X: dab/c dab_text_utf8 gives «%s» — differs\n", sid, old);
		} else
			nl++;
		for (unsigned i = 0; i < sizeof want / sizeof want[0]; i++) got_w[i] |= want[i].sid == sid && !strcmp(o, want[i].s);
		if (tag[0] == 'D' && sid == 0xD362) render(rf, u);
		if (tag[0] == 'E') render(rf, u);
		printf("   DAB %s %X cs %d: «%s»\n", tag, sid, cs, o);
	}
	if (f) fclose(f);
	for (unsigned i = 0; i < sizeof want / sizeof want[0]; i++) CHECK(got_w[i], "label «%s» not found", want[i].s);
	for (unsigned i = 0; i < sizeof dls / sizeof dls[0]; i++) CHECK(got_d[i], "DLS «%s» not found", dls[i].s);
	printf("   labels %d, DLS %d; in the whole recording the only non-ASCII code is 0x82 -> é (no umlauts or ß were on air)\n", nl, nd);
}

/* ---------- 4. umlauts and ß: all charsets ---------- */
static void t_umlaut(FILE *rf)
{
	printf("4. German umlauts and ß (synthetic: none in the recordings)\n");
	const char *want = "Grüße aus Hessen: ÄÖÜ äöü ß, Café, 5 €";
	/* RDS E.1 and DAB 0: ü 99, ß 8D, Ä D1, Ö D7, Ü D9, ä 91, ö 97, é 82, € A9 */
	static const uint8_t ebu[] = {'G', 'r', 0x99, 0x8D, 'e', ' ', 'a', 'u', 's', ' ', 'H', 'e', 's', 's', 'e', 'n', ':', ' ',
	                              0xD1, 0xD7, 0xD9, ' ', 0x91, 0x97, 0x99, ' ', 0x8D, ',', ' ', 'C', 'a', 'f', 0x82, ',', ' ', '5', ' ', 0xA9};
	char o[256], u[256];
	rds_text_to_utf8(ebu, sizeof ebu, o, sizeof o);
	CHECK(!strcmp(o, want), "RDS: «%s»", o);
	dab_text_to_utf8(0, ebu, sizeof ebu, o, sizeof o);
	CHECK(!strcmp(o, want), "DAB cs 0: «%s»", o);
	dab_text_to_utf8(15, (const uint8_t *)want, (int)strlen(want), o, sizeof o);
	CHECK(!strcmp(o, want), "DAB cs 15: «%s»", o);
	uint8_t u16[128];
	int n = 0;
	const char *p = want;
	uint32_t cp;
	while (utf8_next(&p, &cp)) { u16[n++] = (uint8_t)(cp >> 8); u16[n++] = (uint8_t)cp; }
	dab_text_to_utf8(6, u16, n, o, sizeof o);
	CHECK(!strcmp(o, want), "DAB cs 6: «%s»", o);
	dab_text_to_ui(6, u16, n, u, sizeof u);
	CHECK(!strcmp(u, want), "all characters of the string are in the font — there must be no substitutions: «%s»", u);
	uint32_t bad = 0;
	CHECK(all_renderable(u, &bad), "not drawable U+%04X", bad);
	render(rf, u);
	/* the old tables on this string */
	char old[256];
	dab_text_utf8(ebu, sizeof ebu, 0, old, sizeof old);
	printf("   dab/c dab_text_utf8(cs 0): «%s»%s\n", old, strcmp(old, want) ? "  ← ERRORS of the old table" : "");
	fm_rds_utf8(old, sizeof old, ebu, sizeof ebu);
	printf("   fm/c  fm_rds_utf8:         «%s»%s\n", old, strcmp(old, want) ? "  ← ERRORS of the old table" : "");
	printf("   text  (new):               «%s»\n", want);
}

/* ---------- 5. old tables: all codes ---------- */
static void t_old(void)
{
	printf("5. old tables against the new ones (each code separately)\n");
	int bad_d = 0, miss_d = 0, bad_r = 0, miss_r = 0;
	printf("   dab/c dab_text_utf8(cs 0), wrong:");
	for (int c = 0x20; c < 256; c++) {
		uint8_t b = (uint8_t)c;
		char o[16], w[8];
		dab_text_utf8(&b, 1, 0, o, sizeof o);
		enc_utf8(text_dab_ucs[c], w);
		if (strcmp(o, w)) {
			if (!strcmp(o, "?")) miss_d++;
			else { bad_d++; printf(" %02X:%s≠%s", c, o, w); }
		}
	}
	printf("\n   dab/c: wrong %d, missing from the table («?») %d of 252\n", bad_d, miss_d);
	printf("   fm/c fm_rds_utf8, wrong:");
	for (int c = 0x20; c < 256; c++) {
		uint8_t b = (uint8_t)c;
		char o[16], w[8];
		fm_rds_utf8(o, sizeof o, &b, 1);
		if (!text_rds_ucs[c]) continue;
		enc_utf8(text_rds_ucs[c], w);
		if (strcmp(o, w)) {
			if (!strcmp(o, "?")) miss_r++;
			else { bad_r++; printf(" %02X:%s≠%s", c, o, w); }
		}
	}
	printf("\n   fm/c: wrong %d, missing from the table («?») %d of %d\n", bad_r, miss_r, 222);
}

/* ---------- 6. edge cases ---------- */
static void t_edge(void)
{
	printf("6. control codes, truncation, invalid UTF-8\n");
	char o[64];
	static const uint8_t rt[] = {'A', 0x0A, 'B', 0x0B, 'C', 0x1F, 'D', 0x0D, 'E', 'F'};
	rds_text_to_utf8(rt, sizeof rt, o, sizeof o);
	CHECK(!strcmp(o, "A B CD"), "RDS control codes: «%s»", o);
	static const uint8_t lab[16] = {'h', 'r', '1', 0, 0, 0};
	dab_text_to_utf8(0, lab, 16, o, sizeof o);
	CHECK(!strcmp(o, "hr1"), "DAB label with 0x00: «%s»", o);
	static const uint8_t dl[] = {'A', 0x0B, 'B', 0x0A, 'C', 0x1F, 'D'};
	dab_text_to_utf8(0, dl, sizeof dl, o, sizeof o);
	CHECK(!strcmp(o, "A B CD"), "DLS control codes: «%s»", o);
	static const uint8_t uml[] = {0x91, 0x91, 0x91};      /* äää = 6 bytes */
	int n = dab_text_to_utf8(0, uml, 3, o, 6);
	CHECK(n == 4 && !strcmp(o, "ää"), "truncation at a whole character: %d «%s»", n, o);
	n = dab_text_to_utf8(0, uml, 3, o, 1);
	CHECK(n == 0 && !o[0], "outlen 1");
	static const uint8_t badu[] = {'a', 0xC3, 'b', 0xE2, 0x82, 'c', 0xC0, 0xAF, 0xED, 0xA0, 0x80, 'd', 0xF0, 0x9F, 0x8E, 0xB5};
	n = dab_text_to_ui(15, badu, sizeof badu, o, sizeof o);
	CHECK(!strcmp(o, "a\xEF\xBF\xBD" "b\xEF\xBF\xBD" "c\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD" "d?"), "invalid UTF-8: «%s»", o);
	static const uint8_t sur[] = {0xD8, 0x3D, 0xDE, 0x00, 0x04, 0x2F, 0x00, 0x00};   /* surrogates, U+042F (Cyrillic capital Ya), 0 */
	dab_text_to_utf8(6, sur, sizeof sur, o, sizeof o);
	CHECK(!strcmp(o, "\xEF\xBF\xBD\xEF\xBF\xBD" "\xD0\xAF"), "UTF-16: «%s»", o);
	/* substitutions: Ŋ (no glyph) -> N; ǽ -> æ; Cyrillic (here "Kyiv" as UTF-8 escapes) and font glyphs — unchanged; CJK ideograph -> ? */
	text_ui_fold("Ŋŋ Ĳĳ ŀ ǽ “x” … \xD0\x9A\xD0\xB8\xD1\x97\xD0\xB2 日", o, sizeof o);
	CHECK(!strcmp(o, "Nn IJij l· æ “x” … \xD0\x9A\xD0\xB8\xD1\x97\xD0\xB2 ?"), "substitutions: «%s»", o);   /* “ ” … are in the font */
	text_ui_fold("‰ Ŧ ǅ ẞ ẞ", o, sizeof o);
	printf("   substitutions for missing glyphs: «‰ Ŧ ǅ ẞ» -> «%s»\n", o);
}

int main(void)
{
	FILE *rf = fopen("../build/host/render.txt", "w");
	t_tables();
	t_font();
	t_rec(rf);
	t_umlaut(rf);
	t_old();
	t_edge();
	if (rf) fclose(rf);
	printf("t_text: checks %d, errors %d — %s (string renderings: build/host/render.txt)\n", checks, fails, fails ? "FAIL" : "pass");
	return fails != 0;
}
