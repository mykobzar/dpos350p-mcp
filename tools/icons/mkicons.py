#!/usr/bin/env python3
"""48x48 pixel-art icons for the mcpscope loader menu, drawn in the style of the RADIO app icon.

Outputs, into OUTDIR:
  standard.565, c1test.565, mcp10.565, lcr.565
                             - raw icon files: 48 x 48 pixels, RGB565, low byte first, no header (4608 bytes),
                               the format of ICON.565 in an app folder (mcpscope/loader/src/ldr_apps.h APP_ICON_*)
  <name>_x1.png, <name>_x5.png - previews at 1:1 and 5x (nearest neighbour)
mcp10 and lcr are the icons of the stock-patch variants "factory firmware + MCP10" and "factory firmware + LCR meter"
(mcpscope/tools/stockpatch/mkfolders.sh).
With --c-header PATH also writes the "Standard" icon as a C constant (.rodata) for the loader
(mcpscope/loader/src/ldr_std_icon.h, drawn by draw_menu for the built-in "Standard" entry).

  python3 tools/icons/mkicons.py OUTDIR [--c-header mcpscope/loader/src/ldr_std_icon.h]
"""
import math
import numpy as np
from PIL import Image

BG = (8, 8, 8)
WH = (238, 234, 238)
DK = (32, 36, 32)
GR = (139, 141, 139)
AM = (255, 178, 0)
N = 48


def canvas():
    a = np.zeros((N, N, 3), np.uint8)
    a[:] = BG
    return a


def rect(a, x0, y0, x1, y1, c):          # inclusive, filled
    a[y0:y1 + 1, x0:x1 + 1] = c


def frame(a, x0, y0, x1, y1, c, t=2):
    rect(a, x0, y0, x1, y0 + t - 1, c); rect(a, x0, y1 - t + 1, x1, y1, c)
    rect(a, x0, y0, x0 + t - 1, y1, c); rect(a, x1 - t + 1, y0, x1, y1, c)


def px(a, x, y, c):
    if 0 <= x < N and 0 <= y < N:
        a[y, x] = c


def line(a, x0, y0, x1, y1, c):
    n = max(abs(x1 - x0), abs(y1 - y0)) + 1
    for i in range(n):
        t = i / max(n - 1, 1)
        px(a, round(x0 + (x1 - x0) * t), round(y0 + (y1 - y0) * t), c)


def disc(a, cx, cy, r, c):
    for y in range(N):
        for x in range(N):
            if (x - cx) ** 2 + (y - cy) ** 2 <= r * r:
                a[y, x] = c


def standard():
    a = canvas()
    # scope body
    rect(a, 3, 9, 44, 40, DK); frame(a, 3, 9, 44, 40, WH)
    # screen
    rect(a, 7, 13, 31, 36, BG); frame(a, 7, 13, 31, 36, GR, 1)
    for gx in range(11, 31, 4):           # grid dots
        for gy in range(16, 36, 4):
            px(a, gx, gy, (60, 64, 60))
    # sine trace (amber), 2 px thick
    prev = None
    for x in range(9, 30):
        y = round(24.5 - 7 * math.sin((x - 9) / 21 * 2 * math.pi))
        if prev:
            line(a, prev[0], prev[1], x, y, AM); line(a, prev[0], prev[1] + 1, x, y + 1, AM)
        prev = (x, y)
    # knobs and buttons on the right
    disc(a, 38, 18, 3, GR); px(a, 38, 16, WH)
    disc(a, 38, 28, 3, GR); px(a, 40, 28, WH)
    rect(a, 35, 34, 36, 36, WH); rect(a, 39, 34, 40, 36, WH)
    # feet
    rect(a, 7, 41, 10, 42, WH); rect(a, 37, 41, 40, 42, WH)
    return a


def scope_body(a):
    """The scope of standard(), drawn smaller (body 2..37 x 5..35) to leave the lower right corner free; grey trace."""
    rect(a, 2, 5, 37, 35, DK); frame(a, 2, 5, 37, 35, WH)
    rect(a, 5, 8, 26, 32, BG); frame(a, 5, 8, 26, 32, GR, 1)
    for gx in range(9, 26, 4):
        for gy in range(11, 32, 4):
            px(a, gx, gy, (60, 64, 60))
    prev = None
    for x in range(7, 25):
        y = round(20 - 6 * math.sin((x - 7) / 18 * 2 * math.pi))
        if prev:
            line(a, prev[0], prev[1], x, y, GR); line(a, prev[0], prev[1] + 1, x, y + 1, GR)
        prev = (x, y)
    disc(a, 32, 13, 2, GR); px(a, 32, 12, WH)
    disc(a, 32, 21, 2, GR); px(a, 33, 21, WH)
    rect(a, 30, 27, 31, 29, WH); rect(a, 33, 27, 34, 29, WH)
    rect(a, 6, 36, 9, 37, WH); rect(a, 30, 36, 33, 37, WH)


def mcp10():
    """Factory firmware + MCP10: the scope with an amber cable and USB plug leaving the lower right corner (link to the PC)."""
    a = canvas()
    scope_body(a)
    rect(a, 38, 24, 40, 26, AM)                       # socket on the right side
    for (x0, y0, x1, y1) in [(40, 25, 42, 25), (42, 25, 42, 33)]:   # cable: out, then down (2 px)
        line(a, x0, y0, x1, y1, AM); line(a, x0, y0 + 1, x1 + 1, y1, AM)
        line(a, x0 + (1 if x0 == x1 else 0), y0 + (0 if x0 == x1 else 1), x1 + (1 if x0 == x1 else 0), y1, AM)
    rect(a, 39, 34, 46, 40, AM); frame(a, 39, 34, 46, 40, WH, 1)   # plug body
    rect(a, 40, 41, 45, 46, GR); frame(a, 40, 41, 45, 46, WH, 1)   # metal shell
    rect(a, 42, 43, 43, 44, BG)                                    # contact slot
    return a


def stroke(a, x0, y0, x1, y1, w, c):
    """Straight stroke of width w (pixel centres within w/2 of the segment)."""
    dx, dy = x1 - x0, y1 - y0
    L2 = dx * dx + dy * dy
    for y in range(N):
        for x in range(N):
            t = min(1, max(0, ((x - x0) * dx + (y - y0) * dy) / L2))
            if (x - x0 - t * dx) ** 2 + (y - y0 - t * dy) ** 2 <= (w / 2) ** 2:
                a[y, x] = c


def lcr():
    """Factory firmware + LCR meter: tweezers (white arms, grey edge) gripping an amber component between their tips."""
    a = canvas()
    for (x1, y1) in ((22, 42), (42, 22)):            # two arms from the joined end (upper left) to the tips
        stroke(a, 5, 5, x1, y1, 5.2, GR)
        stroke(a, 5, 5, x1, y1, 3.2, WH)
    disc(a, 5, 5, 4, WH); disc(a, 5, 5, 2, GR)        # joined end
    disc(a, 32, 32, 9, BG); disc(a, 32, 32, 8, AM)    # the part (amber), held between the two tips
    for k in (-4, 0, 4):                              # three dark bands across it (a resistor-like part)
        stroke(a, 28 + k, 36 + k, 36 + k, 28 + k, 1.6, DK)
    return a


def c1test():
    a = canvas()
    # chip body with pins
    rect(a, 10, 10, 37, 37, DK); frame(a, 10, 10, 37, 37, WH)
    for i in range(14, 35, 4):
        rect(a, i, 5, i + 1, 8, GR); rect(a, i, 39, i + 1, 42, GR)
        rect(a, 5, i, 8, i + 1, GR); rect(a, 39, i, 42, i + 1, GR)
    px(a, 13, 13, WH); px(a, 14, 13, WH); px(a, 13, 14, WH)      # pin-1 mark
    # square pulse inside (amber)
    pts = [(14, 30), (18, 30), (18, 20), (24, 20), (24, 30), (28, 30), (28, 20), (33, 20)]
    for (x0, y0), (x1, y1) in zip(pts, pts[1:]):
        line(a, x0, y0, x1, y1, AM); line(a, x0 + (1 if x0 == x1 else 0), y0 + (0 if x0 == x1 else 1),
                                         x1 + (1 if x0 == x1 else 0), y1 + (0 if x0 == x1 else 1), AM)
    # check mark badge (white on amber disc) at lower right
    disc(a, 37, 37, 8, BG); disc(a, 37, 37, 7, WH); disc(a, 37, 37, 6, AM)
    for (x0, y0, x1, y1) in [(33, 37, 36, 40), (36, 40, 41, 34)]:
        line(a, x0, y0, x1, y1, BG); line(a, x0, y0 - 1, x1, y1 - 1, BG)
    return a


def rgb565(a):
    r = a[..., 0].astype(np.uint16) >> 3
    g = a[..., 1].astype(np.uint16) >> 2
    b = a[..., 2].astype(np.uint16) >> 3
    return ((r << 11) | (g << 5) | b).astype("<u2").tobytes()


def save(a, name, outdir):
    Image.fromarray(a).save(f"{outdir}/{name}_x1.png")
    Image.fromarray(a).resize((N * 5, N * 5), Image.NEAREST).save(f"{outdir}/{name}_x5.png")
    with open(f"{outdir}/{name}.565", "wb") as f:
        f.write(rgb565(a))


def c_header(data, path):
    """The icon bytes as a const array (.rodata) for the loader; generated, not edited by hand."""
    import hashlib
    assert len(data) == N * N * 2
    rows = [", ".join(f"0x{b:02x}" for b in data[i:i + 16]) for i in range(0, len(data), 16)]
    with open(path, "w") as f:
        f.write("/* Icon of the built-in \"Standard\" menu entry: 48 x 48, RGB565 low byte first, no header (as ICON.565).\n"
                " * GENERATED by tools/icons/mkicons.py --c-header, do not edit; sha256 of the bytes:\n"
                f" * {hashlib.sha256(data).hexdigest()} */\n"
                "static const u8 ldr_std_icon[APP_ICON_BYTES] __attribute__((aligned(4))) = {\n")
        f.write("".join(f"\t{r},\n" for r in rows))
        f.write("};\n")


if __name__ == "__main__":
    import argparse
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("outdir")
    ap.add_argument("--c-header")
    o = ap.parse_args()
    save(standard(), "standard", o.outdir)
    save(c1test(), "c1test", o.outdir)
    save(mcp10(), "mcp10", o.outdir)
    save(lcr(), "lcr", o.outdir)
    if o.c_header:
        c_header(rgb565(standard()), o.c_header)
    print("ok")
