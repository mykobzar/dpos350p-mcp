#!/usr/bin/env python3
"""R4-z. RDS / DAB character tables -> Unicode and substitutions for the screen fonts.

Run (from any folder):  python3 -I common/app/text/tools/mktab.py
Writes  common/app/text/text_tab.h  and prints the cross-check of the sources (text for CHECK.md).

Sources (folder ../dl, downloaded, not in the repository):
  DAB-A  ETSI TS 101 756 V2.5.1, annex C, table C.2 (code -> U+XXXX + Unicode name) — from the PDF via pdftotext
  DAB-B  welle.io src/backend/charsets.cpp, ebuLatinToUcs2[] (GPL-2; for cross-checking only, not copied into the code)
  RDS-A  redsea src/text/rdsstring.cc, codetable_G0 (MIT/ISC)
  RDS-B  NRSC-4 (U.S. RBDS Standard, April 1998), annex E, figure E.1 (= EN 50067 annex E) — a picture, read
         by eye from page 92 (400 dpi), transcribed below as RDS_FIG_E1
Decisions where sources disagree — DECIDE below, each with its reason.
"""
import os, re, subprocess, sys, unicodedata as ud

HERE = os.path.dirname(os.path.abspath(__file__))
TXT = os.path.dirname(HERE)
DL = os.path.join(TXT, 'dl')
UI = os.path.join(TXT, '..', 'ui')

# ---------- DAB-A: TS 101 756 V2.5.1 table C.2 ----------
def dab_a():
    pdf = os.path.join(DL, 'ts101756', 'ts_101756v020501p.pdf')
    t = subprocess.run(['pdftotext', '-layout', pdf, '-'], capture_output=True, check=True).stdout.decode()
    a = t.index('Table C.2: Complete EBU Latin based repertoire')
    t = t[a:]
    tab, names, reserved = {}, {}, []
    for ln in t.splitlines():
        m = re.match(r'\s*0x([0-9A-F]{2})\s+U\+([0-9A-F]{4,5})\s+(\S+)\s+(.*\S)\s*$', ln)
        if m:
            c = int(m.group(1), 16)
            if c in tab:
                break           # the table has ended (other tables follow)
            tab[c] = int(m.group(2), 16)
            names[c] = m.group(4)
            continue
        m = re.match(r'\s*0x([0-9A-F]{2})\s*$', ln)
        if m:
            reserved.append(int(m.group(1), 16))
        if len(tab) + len(reserved) >= 256:
            break
    return tab, names, sorted(set(reserved))

# ---------- DAB-B: welle.io ----------
def dab_b():
    t = open(os.path.join(DL, 'welleio', 'charsets.cpp'), encoding='utf-8').read()
    a = t.index('ebuLatinToUcs2[] = {')
    b = t.index('};', a)
    body = re.sub(r'/\*.*?\*/', '', t[a:b], flags=re.S).split('{', 1)[1]
    v = [int(x, 0) for x in re.findall(r'0x[0-9a-fA-F]+', body)]
    assert len(v) == 256, len(v)
    return dict(enumerate(v))

# ---------- RDS-A: redsea ----------
def rds_a():
    t = open(os.path.join(DL, 'redsea', 'rdsstring.cc'), encoding='utf-8').read()
    a = t.index('codetable_G0({')
    b = t.index('});', a)
    s = re.findall(r'"((?:[^"\\]|\\.)*)"', t[a:b])
    assert len(s) == 256, len(s)
    out = {}
    for i, x in enumerate(s):
        x = {'\\n': '\n', '\\r': '\r', '\\"': '"', '\\\\': '\\', '\\u00AD': '\u00ad'}.get(x, x)
        assert '\\' not in x or x == '\\', x
        out[i] = x
    return out

# ---------- RDS-B: figure E.1 (NRSC-4 1998, p. 92), columns 2…F, rows 0…F; '' — empty cell ----------
RDS_FIG_E1 = {
    0x2: ' !"#¤%&\'()*+,-./',
    0x3: '0123456789:;<=>?',
    0x4: '@ABCDEFGHIJKLMNO',
    0x5: 'PQRSTUVWXYZ[\\]―_',
    0x6: '‖abcdefghijklmno',
    0x7: 'pqrstuvwxyz{|}¯\0',
    0x8: 'áàéèíìóòúùÑÇŞßĲ',      # 8D is drawn as a "β"-like ß (column 8 — "EBU common-core", German ß), 8E — ¡
    0x9: 'âäêëîïôöûüñçşğıĳ',
    0xA: 'ªα©‰Ğěňőπ₠£$←↑→↓',      # A9 in the 1998 figure is the ECU sign ₠ (later €)
    0xB: 'º¹²³±İńűµ¿÷°¼½¾§',
    0xC: 'ÁÀÉÈÍÌÓÒÚÙŘČŠŽÐĿ',      # CE: the figure shows "D with stroke", identical for Ð (U+00D0) and Đ (U+0110)
    0xD: 'ÂÄÊËÎÏÔÖÛÜřčšžđŀ',
    0xE: 'ÃÅÆŒŷÝÕØÞŊŔĆŚŹŦð',
    0xF: 'ãåæœŵýõøþŋŕćśźŧ\0',
}
# reading correction: in row 0x8, ß is followed by ¡ (8E), then Ĳ (8F)
RDS_FIG_E1[0x8] = 'áàéèíìóòúùÑÇŞß¡Ĳ'

def rds_b():
    out = {}
    for col, s in RDS_FIG_E1.items():
        assert len(s) == 16, (hex(col), len(s))
        for r, ch in enumerate(s):
            out[col << 4 | r] = '' if ch == '\0' else ch
    return out

# ---------- decisions where sources disagree ----------
NAME_OK = {  # typos in names in C.2; the U+ code is correct (figure C.1 of the same document and welle.io give the same glyph)
    0x8D: 'the note "(German)" in the name, same code',
    0xD3: 'name typo in C.2 (Ä is already at 0xD1); code U+00CB Ë = figure C.1 = welle.io = RDS E.1 0xD3',
    0xF1: 'name without "ABOVE" — same U+00E5',
}
DECIDE_RDS = {
    0x8D: (0x00DF, 'ß: figure E.1 — ß (column "EBU common-core", German), TS 101 756 C.2 0x8D = U+00DF; redsea gives β U+03B2 — a misreading of the figure'),
    0x9D: (0x011F, 'ğ (breve, Turkish): TS 101 756 C.2 0x9D = U+011F; redsea gives ǧ U+01E7 (caron)'),
    0xA4: (0x011E, 'Ğ (breve): TS 101 756 C.2 0xA4 = U+011E; redsea gives Ǧ U+01E6'),
    0xA9: (0x20AC, '€: 1998 figure — ₠ (ECU, before the euro); redsea and TS 101 756 (0xA9) — € U+20AC; stations send € '),
}
RDS_CTRL = {  # 0x00–0x1F, 0x7F, 0xFF — not displayed; meaning for string parsing
    0x0A: 'line feed in RT -> space',
    0x0B: 'end of headline (IEC 62106, per redsea 🟡) -> space',
    0x0D: 'end of RT -> end of string',
    0x0E: 'SO (pair 0E 0E — table E.2) — not supported, further characters are shown per E.1 🟡',
    0x0F: 'SI (pair 0F 0F — table E.1)',
    0x1B: 'LS2 (1B 6E — table E.3) — not supported 🟡',
    0x1F: 'soft hyphen (redsea U+00AD 🟡) -> not shown',
}

def font_set(name):
    t = open(os.path.join(UI, name), encoding='utf-8').read()
    m = re.search(r'_ucs\[\d+\] = \{(.*?)\};', t, re.S)
    return set(int(x, 0) for x in re.findall(r'0x[0-9a-fA-F]+|\b\d+\b', m.group(1)))

MANUAL = {  # no glyph and no decomposition into font glyphs
    0x2030: '%.', 0x20A0: 'CE', 0x2015: '-', 0x2016: '|', 0x00AF: '-', 0x0132: 'IJ', 0x0133: 'ij',
    0x013F: 'L', 0x0140: 'l', 0x0166: 'T', 0x0167: 't', 0x0138: 'k', 0x2044: '/', 0x00AD: '',
    0x2190: '<', 0x2191: '^', 0x2192: '>', 0x2193: 'v', 0x03C0: 'p', 0x03B1: 'a', 0x00B5: 'u',
    0x2018: "'", 0x2019: "'", 0x201A: ',', 0x201C: '"', 0x201D: '"', 0x201E: '"', 0x2013: '-', 0x2014: '-',
    0x2026: '...', 0x00A0: ' ', 0x2022: '*', 0x00B7: '.', 0x20AC: 'EUR', 0x00A4: '*', 0x2122: 'TM',
    0x00C6: 'AE', 0x00E6: 'ae', 0x0152: 'OE', 0x0153: 'oe', 0x00DF: 'ss', 0x00D0: 'D', 0x0110: 'D', 0x0111: 'd',
    0x00F0: 'd', 0x00DE: 'Th', 0x00FE: 'th', 0x014A: 'N', 0x014B: 'n', 0x0141: 'L', 0x0142: 'l', 0x00D8: 'O',
    0x1E9E: 'SS', 0x00F8: 'o', 0x0126: 'H', 0x0127: 'h', 0x0131: 'i', 0x00BC: '1/4', 0x00BD: '1/2', 0x00BE: '3/4',
}

def fold(cp, font):
    """Substitution for a code without a glyph: first NFD decomposition (base in the font), then NFKD, then MANUAL."""
    if cp in font:
        return None
    for form in ('NFD', 'NFKD'):
        d = ud.normalize(form, chr(cp))
        base = ''.join(ch for ch in d if not ud.combining(ch))
        if base and base != chr(cp) and all(ord(ch) in font for ch in base):
            return base
        if base and base != chr(cp):
            alt = ''.join(MANUAL.get(ord(ch), ch) for ch in base)
            if all(ord(ch) in font for ch in alt):
                return alt
    if cp in MANUAL and all(ord(ch) in font for ch in MANUAL[cp]):
        return MANUAL[cp]
    return '?'

def main():
    A, An, Ares = dab_a()
    B = dab_b()
    log = []
    p = log.append
    # --- DAB ---
    p('## DAB, charset 0b0000: TS 101 756 V2.5.1 table C.2 (DAB-A) ↔ welle.io (DAB-B)\n')
    p(f'DAB-A: {len(A)} codes + reserved {", ".join("0x%02X" % c for c in Ares)}')
    bad_name = [c for c in A if ud.name(chr(A[c]), '').replace('APOSTROPHE', 'APOSTOPHE') != An[c]]
    p(f'Unicode name in C.2 ⟷ name of the U+ code (check that the PDF was read correctly): mismatches {len(bad_name)}')
    for c in bad_name:
        p(f'- 0x{c:02X}: U+{A[c]:04X} «{chr(A[c])}» {ud.name(chr(A[c]), "?")}; name in C.2 «{An[c]}» — {NAME_OK.get(c, "NOT RESOLVED")}')
    assert len(A) + len(Ares) == 256 and all(c in NAME_OK for c in bad_name)
    dab = [0] * 256
    dis = []
    for c in range(256):
        a = A.get(c, 0)
        b = B[c]
        if c in Ares:
            if b not in (0, c):
                dis.append(f'0x{c:02X}: A reserved, B U+{b:04X} — take 0 (not shown)')
            elif b == c and c:
                dis.append(f'0x{c:02X}: A reserved, B keeps control U+{b:04X} — take 0 (not shown)')
            continue
        if a != b:
            dis.append(f'0x{c:02X}: A U+{a:04X} {ud.name(chr(a), "?")}, B U+{b:04X} {ud.name(chr(b), "?")}')
        dab[c] = a
    p(f'A↔B mismatches: {len(dis)}')
    for d in dis:
        p('- ' + d)
    # --- RDS ---
    RA, RB = rds_a(), rds_b()
    p('\n## RDS, table E.1 (G0): redsea (RDS-A) ↔ NRSC-4 1998 figure E.1 = EN 50067 annex E (RDS-B)\n')
    rds = [0] * 256
    rdis = []
    for c in range(0x20, 0x100):
        a, b = RA[c], RB[c]
        if c in DECIDE_RDS:
            u, why = DECIDE_RDS[c]
            rdis.append(f'0x{c:02X}: A «{a}» U+{ord(a):04X}, B «{b}» U+{ord(b):04X} → **U+{u:04X} {chr(u)}** — {why}')
            rds[c] = u
            continue
        if b == '':
            if a != ' ':
                rdis.append(f'0x{c:02X}: B empty, A «{a}»')
            continue
        if a != b:
            rdis.append(f'0x{c:02X}: A «{a}» U+{ord(a):04X}, B «{b}» U+{ord(b):04X} — NOT RESOLVED')
        rds[c] = ord(b)
    p(f'Displayable codes 0x20–0xFF: {sum(1 for c in range(256) if rds[c])}; A↔B mismatches: {len(rdis)}')
    for d in rdis:
        p('- ' + d)
    assert not any('NOT RESOLVED' in d for d in rdis)
    p('\nFor reference (not a source): RDS 0x20–0xFF ↔ DAB charset 0 — codes where the glyphs differ:')
    diff = [c for c in range(0x20, 0x100) if rds[c] != dab[c]]
    p(', '.join(f'0x{c:02X} {chr(rds[c]) if rds[c] else "∅"}/{chr(dab[c]) if dab[c] else "∅"}' for c in diff))
    p(f'({len(diff)} codes: the DAB V2.x table is not equal to RDS E.1 — only the ASCII "core", 0x80–0x9C and 0xC0–0xFE are shared, with caveats)')
    # --- fonts ---
    fm, fs = font_set('font_m.h'), font_set('font_s.h')
    assert fm == fs, 'font_m and font_s cover different codes'
    font = fm
    p(f'\n## Fonts font_m.h / font_s.h: {len(font)} codes (the sets are identical)\n')
    cps = sorted(set(x for x in rds + dab if x))
    miss = [(cp, fold(cp, font)) for cp in cps if cp not in font]
    p(f'Codes in both tables: {len(cps)}; without a glyph in the font: {len(miss)}')
    for cp, f in miss:
        users = [f'RDS 0x{c:02X}' for c in range(256) if rds[c] == cp] + [f'DAB 0x{c:02X}' for c in range(256) if dab[c] == cp]
        p(f'- U+{cp:04X} {chr(cp)} {ud.name(chr(cp), "?")} → «{f}»  ({", ".join(users)})')
    # common substitutions for UTF-8 / UTF-16 (charset 15 / 6): Latin, punctuation
    extra = list(range(0xA0, 0x250)) + list(range(0x1E00, 0x1F00)) + list(range(0x2000, 0x2070)) + [0x20A0, 0x20AC, 0x2122, 0x2190, 0x2191, 0x2192, 0x2193]
    ftab = {}
    for cp in cps + extra:
        if cp in font:
            continue
        f = fold(cp, font)
        if f and f != '?':
            ftab[cp] = f
        elif cp in cps:
            ftab[cp] = f if f is not None else '?'
    maxlen = max(len(v.encode()) for v in ftab.values())
    p(f'\nSubstitution table (also for UTF-8/UTF-16): {len(ftab)} codes, substitution length ≤ {maxlen} bytes; everything else without a glyph — "?"')
    # --- output ---
    def arr(name, v):
        s = [f'static const uint16_t {name}[256] = {{']
        for r in range(16):
            s.append('\t' + ', '.join(f'0x{x:04X}' for x in v[16 * r:16 * r + 16]) + f',  /* {r:X}x */')
        s.append('};')
        return '\n'.join(s)
    def cstr(x):
        return '"' + ''.join(ch if 0x20 <= ord(ch) < 0x7F and ch not in '"\\' else ''.join(f'\\x{b:02x}' for b in ch.encode()) for ch in x) + '"'
    h = ['/* Generated by tools/mktab.py — do not edit by hand. R4-z: RDS / DAB characters -> Unicode, substitutions for the screen fonts.',
         ' * RDS: table E.1 (EN 50067 annex E / IEC 62106), redsea ⟷ NRSC-4 1998 figure E.1; DAB: TS 101 756 V2.5.1 table C.2 ⟷ welle.io.',
         ' * 0 — the code is not displayed (control / reserved). Cross-check and decisions — CHECK.md (written by tools/mktab.py). */',
         '#pragma once', '#include <stdint.h>',
         arr('text_rds_ucs', rds), arr('text_dab_ucs', dab),
         f'/* codes without a glyph in font_m/font_s ({len(font)} codes) -> substitution (UTF-8, ASCII or font glyphs); ascending */',
         f'/* codes with a glyph in font_m.h and font_s.h (the sets are identical), ascending; for text_has_glyph() */',
         f'#define TEXT_FONT_N {len(font)}',
         'static const uint16_t text_font_ucs[TEXT_FONT_N] = {',
         *['\t' + ', '.join(f'0x{x:04X}' for x in sorted(font)[i:i + 12]) + ',' for i in range(0, len(font), 12)],
         '};',
         f'#define TEXT_FOLD_N {len(ftab)}', f'#define TEXT_FOLD_MAX {maxlen}',
         'static const struct { uint16_t cp; const char *s; } text_fold[TEXT_FOLD_N] = {']
    for cp in sorted(ftab):
        h.append(f'\t{{0x{cp:04X}, {cstr(ftab[cp])}}},  /* {chr(cp) if ud.category(chr(cp))[0] != "C" else ""} */')
    h.append('};')
    open(os.path.join(TXT, 'text_tab.h'), 'w', encoding='utf-8').write('\n'.join(h) + '\n')
    open(os.path.join(TXT, 'CHECK.md'), 'w', encoding='utf-8').write(
        '# Cross-check of the character tables (generated by tools/mktab.py)\n\n' + '\n'.join(log) + '\n')
    print('\n'.join(log))

if __name__ == '__main__':
    main()
