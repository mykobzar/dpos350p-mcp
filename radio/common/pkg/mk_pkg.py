#!/usr/bin/env python3
"""RADIO: app folder for the device /apps/RADIO (per the app package spec) — following the base build.py --design-gate
(mcpscope/tools/c1/app/build.py:41-52, 82-133), with the base tools by absolute paths, read-only:
  mkplugin.check (firmware header), mcpscope/tools/l3/appinf.build/parse (APP.INF), mcpscope/tools/c1/firstload/gate.check
  (record of the FPGA design pin gate: design file checksum, "pass", 0 discrepancies for the author check AND the independent re-check, USERCODE → name FPGA/<8 hex>.FPG).
Input: APP.BIN — build of common/app (out/RADIO/APP.BIN, app gate out/gate_radio.txt, review pass);
      FPGA design — ~/dpos-data/scratch/radio_build/F601_best/impl/pnr/s.bin (gates common/fpga/gates/F601_best_*,
      review pass); gate record in the base format — gate_F601_pins.json (in this folder).
Output: common/pkg/RADIO/{APP.BIN, APP.INF, ICON.565, FPGA/0000F601.FPG}, FILES_FOR_DEVICE.sha256, icon_preview.png.
Sends nothing to the device.
    .venv/bin/python -B mk_pkg.py"""
import hashlib, os, struct, sys, zlib

BASE = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../..'))
sys.path.insert(0, os.path.join(BASE, 'tools'))
sys.path.insert(0, BASE)
import mkplugin  # noqa: E402
from mcpscope.tools.l3 import appinf  # noqa: E402
from mcpscope.tools.c1.firstload import gate as G  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
APP = os.path.join(HERE, '..', 'app')
OUT = os.path.join(HERE, 'RADIO')
SBIN = os.path.join(os.path.expanduser(os.environ.get('DPOS_DATA', '~/dpos-data')), 'scratch/radio_build/F603_best/impl/pnr/s.bin')
SBIN_SHA = 'edd6b91dca8ffd068601401bca7a5686540b6abf1c569f3d659ec124944aaf47'   # gates/F603_*, review PASS (CH2 — odd positions)
# 0xF602 — as the third kind RADIO_F602 (not the default; app R4-o rejects it — NO DESIGN): the same reasoning as for F601 below.
SBIN2 = os.path.join(os.path.expanduser(os.environ.get('DPOS_DATA', '~/dpos-data')), 'scratch/radio_build/F602_best/impl/pnr/s.bin')
SBIN2_SHA = '71f838a0f62eedd073bd1f5b7c720fe79747d79a40d23c54d353caed5d96aa2b'   # gates/F602_best_*, review PASS
# The previous FPGA design 0xF601 stays in the folder and in APP.INF (kind RADIO_F601, not the default): the installer l3/installer.py removes on the device
# only *.new — a file that disappeared from the release would stay on the disk outside APP.INF; this way it is an own, accounted file (byte-identical).
SBIN1 = os.path.join(os.path.expanduser(os.environ.get('DPOS_DATA', '~/dpos-data')), 'scratch/radio_build/F601_best/impl/pnr/s.bin')
SBIN1_SHA = '4109432dc97aa725a149b7a484c67560457265181373dcb15f53f95c2b7cbc60'   # gates/F601_best_DESIGN.sha256, review PASS
APP_BIN_SHA = 'f7696dc5d72ffbc6762937af38b94b11bec2a82606f6bb3f91ecc6d272ab355d'  # out/gate_radio.txt item 1 (build R4-r-2: reference, DAB ±64 kHz, FM grid, RT+, no local table; review "R4-r-2" PASS)
KIND = 'RADIO'                                         # design.RADIO, kind 0x0031 = 6
INF = dict(name='RADIO', text='FM/DAB+ receiver (RADIO FPGA design F603)', version='0.1.0', firmware='APP.BIN',
           cal='optional', tmp=0)


def sha(b):
    return hashlib.sha256(b).hexdigest()


def rgb565(r, g, b):
    return ((r & 0xf8) << 8) | ((g & 0xfc) << 3) | (b >> 3)


def icon():
    """48×48 RGB565 little-endian (ICON_SIZE 4 608): a receiver — body, dial, knob, antenna; palette as the receiver UI."""
    BG, VAL, LAB, AMB, PL = rgb565(8, 8, 8), rgb565(235, 235, 235), rgb565(140, 140, 140), rgb565(255, 176, 0), rgb565(36, 36, 36)
    px = [[BG] * 48 for _ in range(48)]

    def box(x, y, w, h, c):
        for j in range(y, y + h):
            for i in range(x, x + w):
                px[j][i] = c
    for k in range(18):                                # antenna: slanted line 2 pixels wide
        x, y = 30 + k * 12 // 18, 3 + k
        box(x, y, 2, 1, VAL)
    box(29, 20, 4, 2, VAL)                             # antenna base
    box(5, 21, 38, 23, VAL)                            # body: frame 2 pixels
    box(7, 23, 34, 19, PL)
    box(9, 25, 18, 7, BG)                              # dial
    for i in range(10, 26, 3):
        box(i, 29, 1, 2, LAB)
    box(17, 26, 2, 5, AMB)                             # tuning needle — amber (selected)
    for j in range(25, 40):                            # speaker: grille
        for i in range(29, 39):
            if (i + j) % 3 == 0:
                px[j][i] = LAB
    for j in range(34, 41):                            # knob
        for i in range(11, 18):
            if (i - 14) ** 2 + (j - 37) ** 2 <= 10:
                px[j][i] = VAL
    return b''.join(struct.pack('<H', v) for row in px for v in row), px


def png(path, px, k=4):
    """Icon preview on PC (×4), without PIL."""
    rows = []
    for row in px:
        line = b''.join(bytes((((v >> 11) & 31) << 3, ((v >> 5) & 63) << 2, (v & 31) << 3)) * k for v in row)
        rows += [b'\0' + line] * k

    def ch(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    w = len(px[0]) * k
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + ch(b'IHDR', struct.pack('>IIBBBBB', w, len(px) * k, 8, 2, 0, 0, 0)) +
                           ch(b'IDAT', zlib.compress(b''.join(rows), 9)) + ch(b'IEND', b''))


def main():
    fw = open(os.path.join(APP, 'out/RADIO/APP.BIN'), 'rb').read()
    if sha(fw) != APP_BIN_SHA:
        sys.exit('APP.BIN %s ≠ the build that passed the gates and review (%s)' % (sha(fw)[:16], APP_BIN_SHA[:16]))
    errs = mkplugin.check(fw)
    if errs:
        sys.exit('APP.BIN: header invalid: %s' % errs)
    design = open(SBIN, 'rb').read()
    if sha(design) != SBIN_SHA:
        sys.exit('s.bin %s ≠ build F603_best (%s)' % (sha(design)[:16], SBIN_SHA[:16]))
    e = G.check(G.load(os.path.join(HERE, 'gate_F603_pins.json')), sha(design), stage='full')   # as build.py design_from_gate
    uc = int(e['usercode'], 16)
    if uc != 0x0000F603:
        sys.exit('USERCODE %08X ≠ 0000F603' % uc)
    rel = 'FPGA/%08X.FPG' % uc
    d2 = open(SBIN2, 'rb').read()
    if sha(d2) != SBIN2_SHA:
        sys.exit('s.bin F602 %s ≠ %s' % (sha(d2)[:16], SBIN2_SHA[:16]))
    e2 = G.check(G.load(os.path.join(HERE, 'gate_F602_pins.json')), sha(d2), stage='full')
    rel2 = 'FPGA/%08X.FPG' % int(e2['usercode'], 16)
    d1 = open(SBIN1, 'rb').read()
    if sha(d1) != SBIN1_SHA:
        sys.exit('s.bin F601 %s ≠ %s' % (sha(d1)[:16], SBIN1_SHA[:16]))
    e1 = G.check(G.load(os.path.join(HERE, 'gate_F601_pins.json')), sha(d1), stage='full')
    rel1 = 'FPGA/%08X.FPG' % int(e1['usercode'], 16)
    ic, px = icon()
    assert len(ic) == appinf.ICON_SIZE
    files = {'APP.BIN': fw, 'ICON.565': ic, rel: design, rel2: d2, rel1: d1}
    inf = appinf.build(files=files, icon='ICON.565', designs={KIND: rel, KIND + '_F602': rel2, KIND + '_F601': rel1}, default=KIND, **INF)   # parse() inside
    os.makedirs(os.path.join(OUT, 'FPGA'), exist_ok=True)
    for p, d in list(files.items()) + [('APP.INF', inf)]:
        open(os.path.join(OUT, p), 'wb').write(d)
    lines = ['%s  RADIO/%s' % (sha(d), p) for p, d in sorted(list(files.items()) + [('APP.INF', inf)])]
    open(os.path.join(HERE, 'FILES_FOR_DEVICE.sha256'), 'w').write('\n'.join(lines) + '\n')
    png(os.path.join(HERE, 'icon_preview.png'), px)
    print(inf.decode())
    print('\n'.join(lines))


if __name__ == '__main__':
    main()
