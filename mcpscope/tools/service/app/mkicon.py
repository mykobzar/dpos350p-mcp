#!/usr/bin/env python3
"""ICON.565 of "Service": a wrench, 48 x 48, RGB565 low byte first, no header; colours of tools/icons/mkicons.py.

    python3 mkicon.py [OUTDIR]      writes ICON.565 (and icon_x5.png as a preview) into OUTDIR, default: this folder
"""
import math
import os
import sys

from PIL import Image, ImageDraw

BG, WH, GR = (8, 8, 8), (238, 234, 238), (139, 141, 139)
S = 8                                   # drawn S times larger, then taken down to flat pixels


def draw():
    img = Image.new('RGB', (48 * S, 48 * S), BG)
    d = ImageDraw.Draw(img)

    def at(u, v):                       # u along the handle (from the lower left to the upper right), v across
        c, s = math.cos(math.radians(-45)), math.sin(math.radians(-45))
        return ((24 + u * c - v * s) * S, (24 + u * s + v * c) * S)

    def poly(pts, col):
        d.polygon([at(u, v) for u, v in pts], fill=col)

    def disc(u, v, r, col):
        x, y = at(u, v)
        d.ellipse((x - r * S, y - r * S, x + r * S, y + r * S), fill=col)

    poly([(-16, -4), (10, -4), (10, 4), (-16, 4)], WH)      # handle
    disc(12, 0, 11, WH)                                     # open jaw
    poly([(11, -4.5), (26, -4.5), (26, 4.5), (11, 4.5)], BG)
    disc(11, 0, 4.5, BG)
    disc(-17, 0, 7, WH)                                     # ring end
    disc(-17, 0, 3, BG)
    poly([(-8, -1), (3, -1), (3, 1), (-8, 1)], GR)          # groove of the handle
    return img.resize((48, 48), Image.BOX)


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.dirname(os.path.abspath(__file__))
    img = draw()
    data = bytearray()
    rgb = img.tobytes()
    for r, g, b in zip(rgb[0::3], rgb[1::3], rgb[2::3]):
        v = (r >> 3) << 11 | (g >> 2) << 5 | b >> 3
        data += bytes((v & 255, v >> 8))
    open(os.path.join(out, 'ICON.565'), 'wb').write(data)
    if len(sys.argv) > 1:
        img.resize((240, 240), Image.NEAREST).save(os.path.join(out, 'icon_x5.png'))


if __name__ == '__main__':
    main()
