#!/usr/bin/env python3
"""Mockups of the FM / DAB+ receiver screens (task R1-D), exact 1022x600, pixel fonts, no anti-aliasing.

Fonts: Terminus Font Bold (Uni2 set, 512 glyphs, SIL OFL 1.1, (c) Dimitar Zhekov), from the Debian package
console-setup: /usr/share/consolefonts/Uni2-TerminusBold32x16.psf.gz (font M, 16x32),
/usr/share/consolefonts/Uni2-TerminusBold24x12.psf.gz (font S, 12x24). Font L (32x64) = font M with every pixel doubled.
Colours go through RGB565 (as on the device) before saving. Every field and box is registered and checked:
inside the screen, on the 16x32 grid, no overlaps, text fits its field. Regions are written to regions.csv.

Run: python3 -I mock_ui.py   (writes PNG + regions.csv next to this file)
Sample content is illustrative (station names real, PI/levels/texts invented).
"""
import gzip, os, struct, sys, textwrap
import numpy as np
from PIL import Image

OUT = os.path.dirname(os.path.abspath(__file__))
W, H = 1022, 600
X0, Y0, CW, CH = 7, 12, 16, 32          # grid: 63 x 18 cells (fw/core/hw.h CON_X0/CON_Y0)
NCOL, NROW = 63, 18

def cx(c): return X0 + CW * c
def cy(r): return Y0 + CH * r

# ---------- palette (hex, meaning in 01_ui.md §4) ----------
PAL = dict(BG=0x080808, VAL=0xEBEBEB, LAB=0x8C8C8C, AMB=0xFFB000, RED=0xFF4040, BLU=0x50A0FF,
           PLATE=0x242424, GRID=0x1C1C1C, BAR=0x5A5A5A, FILL=0x2E2E2E)
def rgb(h): return ((h >> 16) & 255, (h >> 8) & 255, h & 255)

# ---------- fonts ----------
def load_psf2(path):
    d = gzip.open(path).read()
    magic, ver, hs, fl, n, cs, h, w = struct.unpack_from('<8I', d, 0)
    assert magic == 0x864AB572
    bpr = (w + 7) // 8
    gl = [np.unpackbits(np.frombuffer(d[hs + i * cs: hs + (i + 1) * cs], np.uint8).reshape(h, bpr), axis=1)[:, :w]
          .astype(bool) for i in range(n)]
    m = {}
    for g, ent in enumerate(d[hs + n * cs:].split(b'\xff')[:n]):
        for ch in ent.split(b'\xfe')[0].decode('utf-8', 'replace'):
            m.setdefault(ord(ch), g)
    return dict(w=w, h=h, gl=gl, map=m)

FM_ = load_psf2('/usr/share/consolefonts/Uni2-TerminusBold32x16.psf.gz')
FS_ = load_psf2('/usr/share/consolefonts/Uni2-TerminusBold24x12.psf.gz')
FONTS = {'M': FM_, 'S': FS_, 'L': dict(w=32, h=64, base=FM_)}
FALLBACK = {'\u2013': '-', '\u2014': '-', '\u201e': '"', '\u201c': '"', '\u201d': '"', '\u2019': "'", '\u2026': '...'}

def glyph(font, ch):
    f = FONTS[font]
    if font == 'L':
        return np.kron(glyph('M', ch), np.ones((2, 2), bool))
    g = f['map'].get(ord(ch))
    if g is None and ch in FALLBACK:                     # only when the font lacks the glyph
        return np.hstack([glyph(font, c) for c in FALLBACK[ch]])[:, :f['w']]
    if g is None:
        g = f['map'][ord('?')]
    return f['gl'][g]

class Screen:
    def __init__(self, name):
        self.name = name
        self.img = np.zeros((H, W, 3), np.uint8)
        self.img[:] = rgb(PAL['BG'])
        self.regions = []

    def reg(self, name, x, y, w, h, grid=True):
        assert 0 <= x and 0 <= y and x + w <= W and y + h <= H, (self.name, name, x, y, w, h)
        if grid:
            assert (x - X0) % 4 == 0 and (y - Y0) % 4 == 0, (self.name, name, 'off grid', x, y)
            for a in self.regions:
                if a[5] and not (x + w <= a[1] or a[1] + a[3] <= x or y + h <= a[2] or a[2] + a[4] <= y):
                    raise AssertionError('overlap %s / %s: %s %s' % (self.name, name, a, (x, y, w, h)))
        self.regions.append((name, x, y, w, h, grid))

    def fill(self, x, y, w, h, c):
        self.img[y:y + h, x:x + w] = rgb(PAL.get(c, c) if isinstance(c, str) else c)

    def put(self, x, y, s, font='M', fg='VAL', bg=None):
        f = FONTS[font]
        col = rgb(PAL[fg] if isinstance(fg, str) else fg)
        for i, ch in enumerate(s):
            g = glyph(font, ch)
            xx = x + i * f['w']
            if bg:
                self.fill(xx, y, f['w'], f['h'], bg)
            self.img[y:y + f['h'], xx:xx + f['w']][g] = col

    # text field on the grid: col, row, width in cells; runs = [(text, colour), ...]; S font is centred in the row
    def field(self, name, c, r, ncol, runs, font='M', align='left', nrow=1):
        if isinstance(runs, str):
            runs = [(runs, 'VAL')]
        f = FONTS[font]
        x, y, w = cx(c), cy(r), ncol * CW
        self.reg(name, x, y, w, nrow * CH)
        total = sum(len(t) for t, _ in runs)
        cap = w // f['w']
        assert total <= cap, '%s/%s: "%s" %d > %d' % (self.name, name, ''.join(t for t, _ in runs), total, cap)
        xx = x + (cap - total) * f['w'] if align == 'right' else x
        yy = y + (nrow * CH - f['h']) // 2
        for t, colr in runs:
            self.put(xx, yy, t, font, colr)
            xx += len(t) * f['w']

    def box(self, name, c, r, ncol, nrow):
        self.reg(name, cx(c), cy(r), ncol * CW, nrow * CH)
        return cx(c), cy(r), ncol * CW, nrow * CH

    def save(self):
        a = self.img.astype(np.uint16)
        r, g, b = a[..., 0] >> 3, a[..., 1] >> 2, a[..., 2] >> 3            # RGB565
        q = np.stack([(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)], -1).astype(np.uint8)
        Image.fromarray(q, 'RGB').save(os.path.join(OUT, self.name + '.png'))

# ---------- common parts ----------
def status(s, app, state, state_c, clock, out_on, vol, cpu=41, fs='480M', bat=80):
    s.field('st.app', 0, 0, 4, [(app, 'VAL')])
    s.field('st.state', 5, 0, 10, [(state, state_c)])
    s.field('st.clock', 16, 0, 5, [(clock, 'VAL' if clock[0] != '-' else 'LAB')])
    s.field('st.out', 23, 0, 12, [('OUT ', 'LAB'), (('ON %d %%' % vol) if out_on else 'OFF', 'VAL' if out_on else 'AMB')])
    s.field('st.cpu', 36, 0, 8, [('CPU ', 'LAB'), ('%2d %%' % cpu, 'AMB' if cpu > 80 else 'VAL')])
    s.field('st.in', 45, 0, 8, [('CH2 ', 'LAB'), (fs, 'VAL')])
    s.field('st.bat', 55, 0, 8, [('BAT ', 'LAB'), ('%2d %%' % bat, 'VAL' if bat > 20 else 'AMB')])

def message(s, text, colr='LAB'):
    s.field('msg', 0, 14, 63, [(text, colr)])

BTN_PAGES = ['MAIN', 'LIST', 'MEAS', 'DIAG']
def bottom(s, b1, b2, page, out_on=True):
    labels = [b1, b2] + BTN_PAGES + ['VOL -', 'VOL +', 'MUTE' if out_on else 'UNMUTE']
    for i, lab in enumerate(labels):
        x, y = cx(7 * i), cy(16)
        s.reg('btn%d.%s' % (i + 1, lab.strip()), x, y, 7 * CW, 2 * CH)
        s.fill(x + 4, y + 2, 7 * CW - 8, 2 * CH - 4, 'PLATE')
        colr = 'AMB' if lab == page else 'VAL'
        s.put(x + (7 * CW - 16 * len(lab)) // 2, y + 16, lab, 'M', colr)

def bar(s, x, y, w, h, frac, colr='VAL'):
    s.fill(x, y, w, h, 'FILL')
    s.fill(x, y, int(round(w * max(0, min(1, frac)))), h, colr)

def wrap(text, width, lines):
    out = textwrap.wrap(text, width, break_long_words=True)
    return (out + [''] * lines)[:lines], len(out) > lines

rng = np.random.default_rng(7)

# ---------- FM sample data ----------
FM_ST = [  # MHz, PS, PI, PTY, level dBFS, stereo, rds
    (87.9, 'BOB', 'D4B1', 'Rock M', -52, 1, 1), (88.2, 'DASDING', 'D3C3', 'Pop M', -38, 1, 1),
    (89.3, 'hr3', 'D383', 'Pop M', -35, 1, 1), (90.4, 'YOU FM', 'D385', 'Pop M', -41, 1, 1),
    (91.2, 'SWR1 RP', 'D3B1', 'Pop M', -57, 1, 1), (92.0, 'hr-iNFO', 'D386', 'News', -44, 0, 1),
    (93.5, 'FFH', 'D311', 'Pop M', -39, 1, 1), (94.4, 'hr1', 'D381', 'Inform', -33, 1, 1),
    (95.1, 'harmony', 'D4C2', 'Easy M', -60, 1, 0), (96.7, 'hr2', 'D382', 'Classic', -36, 1, 1),
    (97.6, 'planet', 'D312', 'Pop M', -47, 1, 1), (98.6, 'SWR3', 'D3B3', 'Pop M', -49, 1, 1),
    (99.4, 'Antenne', 'D4A1', 'Pop M', -63, 0, 0), (100.4, 'RadioFFM', 'D4F1', 'Varied', -55, 1, 1),
    (101.4, 'hr4', 'D384', 'Varied', -42, 1, 1), (102.0, 'DLF', 'D220', 'Inform', -46, 1, 1),
    (103.0, 'DKultur', 'D210', 'Culture', -58, 1, 1), (104.1, 'Radio X', 'D4D7', 'Rock M', -64, 0, 0),
    (105.4, 'BigFM', 'D4E1', 'Pop M', -54, 1, 1), (106.1, 'SKYRADIO', 'D4E9', 'Pop M', -61, 1, 1),
    (106.7, 'Rockland', 'D4EA', 'Rock M', -59, 1, 1), (107.4, 'ERF Plus', 'D4EB', 'Religion', -66, 0, 0),
    (107.9, 'RadioRhe', 'D4EC', 'Varied', -62, 1, 1)]
FM_ST = [(f, ps[:8], pi, pty, lv, stv, rds) for f, ps, pi, pty, lv, stv, rds in FM_ST]

def fm_scan_levels():
    ch = np.arange(206) * 0.1 + 87.5
    lv = -88 + rng.normal(0, 2.0, ch.size)
    for f, *_r in FM_ST:
        lvl = _r[3]
        lv = np.maximum(lv, lvl - 26 * np.abs(ch - f) / 0.1 - 0.0 * rng.random(ch.size))
    return ch, lv

def fm_main():
    s = Screen('fm_main')
    status(s, 'FM', 'PLAYING', 'VAL', '14:32', True, 12)
    s.field('freq', 0, 2, 12, [(' 88.20', 'VAL')], font='L', nrow=2, align='right')
    s.field('freq.step', 12, 2, 4, [('100k', 'LAB')])
    s.field('freq.unit', 12, 3, 4, [('MHz', 'LAB')])
    s.field('ps', 18, 2, 16, [('DASDING ', 'VAL')], font='L', nrow=2)
    s.field('flags.stereo', 36, 2, 6, [('STEREO', 'VAL')])
    s.field('flags.rds', 44, 2, 6, [('RDS OK', 'VAL')])
    s.field('flags.tp', 52, 2, 4, [('TP', 'VAL')])
    s.field('flags.ta', 57, 2, 6, [('TA --', 'LAB')])
    s.field('pi', 36, 3, 7, [('PI ', 'LAB'), ('D3C3', 'VAL')])
    s.field('pty', 45, 3, 18, [('PTY ', 'LAB'), ('Pop Music', 'VAL')])
    rt = 'DASDING: Nina Chuba – Wildberry Lillet. Grüße an alle Hörer!'
    assert len(rt) <= 64
    lines, more = wrap(rt, 63, 2)
    s.field('rt.1', 0, 5, 63, lines[0]); s.field('rt.2', 0, 6, 63, lines[1])
    s.field('rtp.artist', 0, 7, 31, [('ARTIST ', 'LAB'), ('Nina Chuba', 'VAL')])
    s.field('rtp.title', 32, 7, 31, [('TITLE ', 'LAB'), ('Wildberry Lillet', 'VAL')])
    # band strip: last scan levels (RAM), cursor amber, tap/drag tunes
    x, y, w, h = s.box('band', 0, 9, 63, 2)
    ch, lv = fm_scan_levels()
    for i, (f, l) in enumerate(zip(ch, lv)):
        px = x + 2 + int(round(i * (w - 6) / 205.0))
        bh = int(np.clip((l + 90) / 60 * (h - 4), 1, h - 4))
        found = any(abs(f - st[0]) < 0.05 for st in FM_ST)
        s.fill(px, y + h - bh, 3, bh, 'VAL' if found else 'BAR')
    cur = x + 2 + int(round(7 * (w - 6) / 205.0))
    s.fill(cur - 1 + 1, y, 2, h, 'AMB')
    s.reg('band.scale', cx(0), cy(11), 63 * CW, CH)
    for mhz in range(88, 109, 2):
        px = x + 2 + int(round((mhz - 87.5) / 0.1 * (w - 6) / 205.0)) + 1
        lab = '%d' % mhz
        s.put(min(px - len(lab) * 6, x + w - 12 * len(lab)), cy(11) + 4, lab, 'S', 'LAB')
    # meters row
    s.field('m.level.l', 0, 12, 6, [('LEVEL', 'LAB')])
    bx, by, bw, bh = s.box('m.level.bar', 6, 12, 12, 1)
    bar(s, bx, by + 8, bw, 16, (-38 + 90) / 80)
    s.field('m.level.v', 19, 12, 9, [('-38 dBFS', 'VAL')])
    s.field('m.cn', 29, 12, 10, [('C/N ', 'LAB'), ('32 dB', 'VAL')])
    s.field('m.bler', 40, 12, 10, [('BLER ', 'LAB'), ('0.8 %', 'VAL')])
    s.field('m.adc', 51, 12, 12, [('ADC ', 'LAB'), ('ok', 'VAL')])
    message(s, 'Start volume 12 %. Generator output: check what is connected.', 'AMB')
    bottom(s, '-100k', '+100k', 'MAIN')
    return s

def fm_list():
    s = Screen('fm_list')
    status(s, 'FM', 'PLAYING', 'VAL', '14:32', True, 12)
    for k, (f, ps, pi, pty, lv, stv, rds) in enumerate(FM_ST[:15]):
        col = 21 * (k // 5)
        r = 2 + 2 * (k % 5)
        cur = abs(f - 88.2) < 0.05
        fc = 'AMB' if cur else 'VAL'
        s.reg('item%d' % k, cx(col), cy(r), 20 * CW, 2 * CH)
        s.put(cx(col), cy(r), '%6.2f' % f, 'M', fc)
        s.put(cx(col + 7), cy(r), '%-8s' % ps, 'M', fc)
        s.put(cx(col + 16), cy(r), '%4d' % lv, 'M', 'VAL')
        det = '%-2s %-3s %s  %s' % ('ST' if stv else 'MO', 'RDS' if rds else '---', pi if rds else '----', pty)
        assert len(det) * 12 <= 20 * CW - 64, det
        s.put(cx(col), cy(r + 1) + 4, det, 'S', 'LAB')
        bar(s, cx(col + 16), cy(r + 1) + 8, 4 * CW, 16, (lv + 90) / 80)
    s.field('list.foot', 0, 12, 63, [('PAGE ', 'LAB'), ('1/2', 'VAL'), ('  23 stations, scan 14:30', 'LAB')])
    pass                                                # message row empty: all is well
    bottom(s, 'SCAN', 'PAGE', 'LIST')
    return s

# ---------- DAB sample data ----------
ENS = [('5C', '178.352', 'DR Deutschland', -44, 14), ('5D', '180.064', 'Antenne DE', -47, 15),
       ('7B', '190.640', 'hr Radio', -31, 9), ('11C', '218.640', 'Hessen Digital', -52, 12),
       ('12D', '229.072', 'RheinMain DAB', -58, 8)]
SERV = [('hr1', 'DAB+', 96, 'Inform'), ('hr2', 'DAB+', 128, 'Classics'), ('hr3', 'DAB+', 96, 'Pop Music'),
        ('hr4', 'DAB+', 96, 'Varied'), ('hr-iNFO', 'DAB+', 64, 'News'), ('YOU FM', 'DAB+', 96, 'Pop Music'),
        ('hr2 Kultur Plus', 'DAB+', 72, 'Culture'), ('hr3 Südhessen', 'DAB+', 72, 'Pop Music'),
        ('hr4 Nordhessen', 'DAB+', 72, 'Varied')]

def slideshow(s):
    x, y, w, h = s.box('sls', 42, 2, 21, 8)
    ix, iy = x + 8, y + 8                       # 320 x 240 image, centred
    yy, xx = np.mgrid[0:240, 0:320]
    img = np.zeros((240, 320, 3))
    img[..., 0] = 40 + 120 * (xx / 320); img[..., 1] = 60 + 60 * (yy / 240); img[..., 2] = 120 - 60 * (xx / 320)
    d = np.hypot(xx - 210, yy - 100); img[d < 60] = (200, 170, 90)
    img[(yy > 170)] = (30, 30, 34)
    s.img[iy:iy + 240, ix:ix + 320] = np.clip(img, 0, 255).astype(np.uint8)
    s.put(ix + 12, iy + 180, 'MOT SLIDESHOW', 'M', 'VAL'); s.put(ix + 12, iy + 210, '320x240 sample image', 'S', 'LAB')

def dab_main():
    s = Screen('dab_main')
    status(s, 'DAB+', 'PLAYING', 'VAL', '14:32', True, 12)
    s.field('service', 0, 2, 32, [('hr3', 'VAL')], font='L', nrow=2)
    s.field('ens', 0, 4, 16, [('hr Radio', 'VAL')])
    s.field('chan', 17, 4, 15, [('7B ', 'VAL'), ('190.640 MHz', 'LAB')])
    s.field('codec', 0, 5, 4, [('DAB+', 'VAL')])
    s.field('rate', 5, 5, 9, [('96 kbit/s', 'VAL')])
    s.field('prot', 15, 5, 7, [('EEP 3-A', 'VAL')])
    s.field('pty', 23, 5, 18, [('PTY ', 'LAB'), ('Pop Music', 'VAL')])
    s.field('q.snr', 0, 6, 11, [('SNR ', 'LAB'), ('18.6 dB', 'VAL')])
    s.field('q.aac', 12, 6, 12, [('AAC OK ', 'LAB'), ('100 %', 'VAL')])
    s.field('q.level', 25, 6, 15, [('LEVEL ', 'LAB'), ('-31 dBFS', 'VAL')])
    s.field('dlp.artist', 0, 7, 41, [('ARTIST ', 'LAB'), ('Nina Chuba', 'VAL')])
    s.field('dlp.title', 0, 8, 41, [('TITLE  ', 'LAB'), ('Wildberry Lillet', 'VAL')])
    slideshow(s)
    dls = ('hr3 Verkehr: A661 Bad Homburger Kreuz – Oberursel, 2 km Stau. Danach: Nina Chuba mit '
           '„Wildberry Lillet“. Grüße nach Gießen!')
    assert len(dls) <= 128
    lines, more = wrap(dls, 63, 3)
    for i in range(3):
        s.field('dls.%d' % (i + 1), 0, 10 + i, 63, lines[i])
    message(s, 'Start volume 12 %. Generator output: check what is connected.', 'AMB')
    bottom(s, '< SERV', 'SERV >', 'MAIN')
    return s

def dab_list():
    s = Screen('dab_list')
    status(s, 'DAB+', 'PLAYING', 'VAL', '14:32', True, 12)
    for k, (ch, f, name, lv, n) in enumerate(ENS):
        r = 2 + 2 * k
        sel = ch == '7B'
        s.reg('ens%d' % k, cx(0), cy(r), 22 * CW, 2 * CH)
        s.put(cx(0), cy(r), '%-3s' % ch, 'M', 'AMB' if sel else 'VAL')
        s.put(cx(4), cy(r), '%-16s' % name, 'M', 'AMB' if sel else 'VAL')
        det = '%s MHz %4d dBFS %2d sv' % (f, lv, n)
        assert len(det) * 12 <= 22 * CW, det
        s.put(cx(0), cy(r + 1) + 4, det, 'S', 'LAB')
    for k, (lab, codec, kb, pty) in enumerate(SERV):
        col = 23 if k < 5 else 43
        r = 2 + 2 * (k % 5)
        cur = lab == 'hr3'
        s.reg('srv%d' % k, cx(col), cy(r), 20 * CW, 2 * CH)
        s.put(cx(col), cy(r), lab, 'M', 'AMB' if cur else 'VAL')
        det = '%s %3d k  %s' % (codec, kb, pty)
        assert len(det) * 12 <= 20 * CW and len(lab) <= 16
        s.put(cx(col), cy(r + 1) + 4, det, 'S', 'LAB')
    s.field('list.foot', 0, 12, 63, [('PAGE ', 'LAB'), ('1/1', 'VAL'), ('  scan 14:30: 38 channels, 5 ens, 58 serv', 'LAB')])
    pass                                                # message row empty: all is well
    bottom(s, 'SCAN', 'PAGE', 'LIST')
    return s

# ---------- diagnostics: raw CH2 spectrum + waterfall ----------
def raw_spectrum(n, t=0.0):
    f = np.linspace(0, 240, n)
    p = -104 + rng.normal(0, 1.6, n) + 3 * np.exp(-f / 30)              # noise floor, slight rise at LF
    for st in FM_ST:
        p = np.maximum(p, st[4] - 8 + rng.normal(0, 1.5) - 900 * (f - st[0]) ** 2)
    for ch, fc, *_x in ENS:                                             # DAB blocks, attenuated above 150 MHz
        fcv = float(fc); lvl = -70 - (0 if fcv < 150 else 0) + rng.normal(0, 1)
        p = np.maximum(p, np.where(np.abs(f - fcv) < 0.77, lvl + rng.normal(0, 1.2, n), -200))
    p = np.maximum(p, -60 - 2000 * (f - 25.0) ** 2)                    # a 25 MHz spur
    return f, p

def diag():
    s = Screen('diag_spectrum')
    status(s, 'FM', 'PLAYING', 'VAL', '14:32', True, 12)
    s.field('d.span', 0, 2, 19, [('SPAN ', 'LAB'), ('FULL 0-240 MHz', 'VAL')])
    s.field('d.rbw', 20, 2, 12, [('RBW ', 'LAB'), ('7.3 kHz', 'VAL')])
    s.field('d.avg', 33, 2, 6, [('AVG ', 'LAB'), ('8', 'VAL')])
    s.field('d.fs', 40, 2, 11, [('fs ', 'LAB'), ('480 MS/s', 'VAL')])
    s.field('d.in', 52, 2, 11, [('CH2 ', 'LAB'), ('50 mV', 'VAL')])
    s.reg('d.dbscale', cx(0), cy(3), 4 * CW, 6 * CH)
    x, y, w, h = s.box('d.spec', 4, 3, 58, 6)
    for k in range(7):                                  # 0 .. -120 dBFS, 20 dB per 32 px
        gy = y + k * 32 if k < 6 else y + h - 1
        s.fill(x, gy, w, 1, 'GRID')
        if k < 6:
            s.put(cx(0), gy + 4, '%4d' % (-20 * k), 'S', 'LAB')
    for k in range(7):
        s.fill(x + int(k * (w - 1) / 6), y, 1, h, 'GRID')
    f, p = raw_spectrum(w)
    ys = np.clip(y + (-p) * (h - 1) / 120.0, y, y + h - 1).astype(int)
    for i in range(w):
        a, b = ys[i], ys[i - 1] if i else ys[i]
        lo, hi = min(a, b), max(a, b)
        s.fill(x + i, lo, 1, hi - lo + 1, 'VAL')
    nf = y + int(104.2 * (h - 1) / 120.0)               # measured noise floor, dashed grey
    for i in range(0, w, 8):
        s.fill(x + i, nf, 4, 1, 'LAB')
    mk = x + int(98.6 / 240 * (w - 1))                   # touch marker
    s.fill(mk, y, 2, h, 'AMB')
    s.reg('d.fscale', cx(4), cy(9), 58 * CW, CH)
    for k in range(7):
        lab = '%d' % (40 * k) + (' MHz' if k == 6 else '')
        px = x + int(k * (w - 1) / 6) - (len(lab) * 6 if 0 < k < 6 else 0)
        px = min(px, x + w - 12 * len(lab))
        s.put(px, cy(9) + 4, lab, 'S', 'LAB')
    s.reg('d.tscale', cx(0), cy(10), 4 * CW, 3 * CH)
    s.put(cx(0), cy(10), '  0s', 'S', 'LAB'); s.put(cx(0), cy(13) - 24, '-10s', 'S', 'LAB')
    x2, y2, w2, h2 = s.box('d.wf', 4, 10, 58, 3)
    for line in range(h2):
        _, pl = raw_spectrum(w2)
        v = np.clip((pl + 110) / 70, 0, 1)
        g = (8 + v * (235 - 8)).astype(np.uint8)
        s.img[y2 + line, x2:x2 + w2] = np.stack([g, g, g], -1)
    s.fill(mk, y2, 2, h2, 'AMB')
    message(s, 'NOISE -104.2 dBFS/RBW  MARK 98.60 MHz -57.0 dBFS  ADC peak 18 %', 'VAL')
    bottom(s, 'SPAN', 'HOLD', 'DIAG')
    return s

# ---------- measurements ----------
def row(s, name, c, r, label, value, unit, colr='VAL', lw=10, vw=10, uw=8):
    s.field(name + '.l', c, r, lw, [(label, 'LAB')])
    s.field(name + '.v', c + lw, r, vw, [(value, colr)], align='right')
    if uw:
        s.field(name + '.u', c + lw + vw + 1, r, uw - 1, [(unit, 'LAB')])

def fm_meas():
    s = Screen('fm_meas')
    status(s, 'FM', 'PLAYING', 'VAL', '14:32', True, 12)
    s.field('h.rx', 0, 2, 30, [('RECEPTION  88.20 MHz DASDING', 'LAB')])
    rows = [('LEVEL', '-38.2', 'dBFS'), ('AT INPUT', '42', 'dBµV ~'), ('C/N', '32.4', 'dB'),
            ('MULTIPATH', '8', '%'), ('OFFSET', '+120', 'Hz'), ('PILOT', '9.1', '%'),
            ('DEVIATION', '71.3', 'kHz pk'), ('MPX POWER', '+0.4', 'dBr 60s'), ('RDS BLER', '0.8', '%'),
            ('CLOCK', '18.12 14:32', 'RDS CT')]
    for i, (l, v, u) in enumerate(rows):
        row(s, 'fm%d' % i, 0, 3 + i, l, v, u, lw=10, vw=11, uw=9)
    s.field('h.out', 32, 2, 31, [('AUDIO OUTPUT  (CH1)', 'LAB')])
    rows2 = [('STATE', 'ON', ''), ('VOLUME', '12', '%'), ('LEVEL', '0.21', 'Vrms'), ('DC', '+2', 'mV'),
             ('THD+N', '0.8', '%'), ('CHECK', 'ok', '')]
    for i, (l, v, u) in enumerate(rows2):
        row(s, 'out%d' % i, 32, 3 + i, l, v, u, lw=9, vw=12, uw=9)
    s.field('h.dev', 32, 10, 31, [('DEVICE', 'LAB')])
    rows3 = [('RING MAX', '37', '%'), ('DRAW MAX', '63', 'µs')]
    for i, (l, v, u) in enumerate(rows3):
        row(s, 'dev%d' % i, 32, 11 + i, l, v, u, lw=9, vw=12, uw=9)
    message(s, '~ estimate from V/div scale, not calibrated', 'LAB')
    bottom(s, 'RESET', 'EXIT', 'MEAS')
    return s

def dab_meas():
    s = Screen('dab_meas')
    status(s, 'DAB+', 'PLAYING', 'VAL', '14:32', True, 12)
    s.field('h.rx', 0, 2, 28, [('RECEPTION  7B hr Radio', 'LAB')])
    rows = [('LEVEL', '-31.4', 'dBFS'), ('SNR', '18.6', 'dB'), ('MER', '17.9', 'dB'), ('BER PRE', '2.1e-3', ''),
            ('BER POST', '0', ''), ('RS ERR', '0', '/min'), ('AAC OK', '100.0', '%'), ('FIC CRC', '100.0', '%'),
            ('FREQ OFF', '+1.8', 'ppm'), ('TII', '12-03', 'main-sub')]
    for i, (l, v, u) in enumerate(rows):
        row(s, 'dab%d' % i, 0, 3 + i, l, v, u, lw=9, vw=9, uw=10)
    # constellation 192x192
    x, y, w, h = s.box('const', 29, 2, 12, 6)
    s.fill(x + w // 2, y, 1, h, 'GRID'); s.fill(x, y + h // 2, w, 1, 'GRID')
    for _ in range(1500):
        q = rng.integers(0, 4)
        ang = np.pi / 4 + q * np.pi / 2
        px = int(x + w / 2 + 62 * np.cos(ang) + rng.normal(0, 8)); py = int(y + h / 2 + 62 * np.sin(ang) + rng.normal(0, 8))
        if x <= px < x + w and y <= py < y + h:
            s.fill(px, py, 1, 1, 'VAL')
    s.field('const.l', 29, 8, 12, [('D-QPSK', 'LAB')], font='S')
    # channel response over 1536 carriers
    x, y, w, h = s.box('chresp', 42, 2, 21, 6)
    for k in range(1, 6):
        s.fill(x, y + 32 * k, w, 1, 'GRID')
    kk = np.arange(w)
    resp = -6 * np.cos(kk / w * 2 * np.pi * 3.1) ** 2 + rng.normal(0, 0.4, w)
    ys = np.clip(y + h / 2 - resp * 8, y, y + h - 1).astype(int)
    for i in range(w):
        lo, hi = sorted((ys[i], ys[i - 1] if i else ys[i]))
        s.fill(x + i, lo, 1, hi - lo + 1, 'VAL')
    s.field('chresp.l', 42, 8, 21, [('CHANNEL 1536 carr, 4 dB/div', 'LAB')], font='S')
    # channel impulse response
    x, y, w, h = s.box('cir', 29, 9, 34, 2)
    s.fill(x, y + h - 1, w, 1, 'GRID')
    t = np.arange(w)
    a = np.full(w, 2.0) + rng.random(w) * 2
    for pos, amp in ((20, 90), (20 + 51, 38), (20 + 140, 14)):    # 0, 23.4 us, 64 us (2.17 px/us ~ 0.46 us/px)
        a = np.maximum(a, amp * np.exp(-np.abs(t - pos) / 1.5))
    for i in range(w):
        hh = int(min(a[i], h - 2))
        s.fill(x + i, y + h - 1 - hh, 1, hh, 'VAL')
    s.reg('cir.scale', cx(29), cy(11), 34 * CW, CH)
    for us in (0, 50, 100, 150, 200):
        px = x + 20 + int(us / 0.46)
        lab = '%d' % us + (' µs' if us == 200 else '')
        s.put(px - (6 if us == 0 else 6 * len('%d' % us)), cy(11) + 4, lab, 'S', 'LAB')
    s.field('cir.echo', 29, 12, 34, [('ECHO ', 'LAB'), ('23.4 µs  7.0 km  -7.5 dB', 'VAL')])
    message(s, 'Clock: 2026-12-18 14:32 local (UTC+1)', 'LAB')
    bottom(s, 'RESET', 'EXIT', 'MEAS')
    return s

def main():
    rows = ['screen,region,x,y,w,h']
    for fn in (fm_main, fm_list, dab_main, dab_list, diag, fm_meas, dab_meas):
        s = fn()
        s.save()
        for n, x, y, w, h, g in s.regions:
            rows.append('%s,%s,%d,%d,%d,%d' % (s.name, n, x, y, w, h))
        print('%-14s %3d regions, checked' % (s.name, len(s.regions)))
    open(os.path.join(OUT, 'regions.csv'), 'w').write('\n'.join(rows) + '\n')

if __name__ == '__main__':
    main()
