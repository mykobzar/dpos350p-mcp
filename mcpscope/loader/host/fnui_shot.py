#!/usr/bin/env python3
"""The loader's screens on the PC: builds host/fnui_host.c (the code of src/ldr_ui.c) and draws states.
Used by the tests; the pictures come out as PPM files.
"""
import glob, os, struct, subprocess, zlib

HERE = os.path.dirname(os.path.abspath(__file__))
LOADER = os.path.dirname(HERE)
KIT = os.path.join(LOADER, "src", "fnui")
W, H = 1022, 600

# the module's numbers (ldr_ui.h)
MARK = dict(MOD=1, APP=2, FPGA=4, DATA=8)
MODULE = dict(ok=0, starting=1, absent=2)
KIND = dict(info=0, warn=1, error=2)
PROG = dict(wait=0, load=1, go=2)
NONE, TILE, CORNER, PREV, NEXT, BACK, START, ABOUT, CLOSE, LEFT, RIGHT, POWER_OFF = range(12)
TYPE = dict(factory="Factory", mod="Factory mod", fpga="FPGA app", app="App")


def build(work, ops=None, cc="gcc", extra=()):
    exe = os.path.join(work, "fnui_host")
    src = [os.path.join(HERE, "fnui_host.c")] + sorted(glob.glob(os.path.join(KIT, "src", "*.c"))
                                                       + glob.glob(os.path.join(KIT, "fonts", "*.c")))
    subprocess.run([cc, "-std=c99", "-O1", "-Wall", "-Wextra", "-Werror", "-DFN_LEVEL=3",
                    "-I" + os.path.join(KIT, "include"), "-I" + os.path.join(KIT, "fonts"), "-I" + os.path.join(KIT, "src")]
                   + (["-DLDR_UI_OPS=%d" % ops] if ops else []) + list(extra) + ["-o", exe] + src, check=True)
    return exe


def run(exe, commands):
    """commands: list of tuples; returns the lines the program printed, split into words."""
    txt = "".join("\t".join("-" if f is None else str(f) for f in c) + "\n" for c in commands)
    r = subprocess.run([exe, "run"], input=txt, capture_output=True, text=True)
    if r.returncode:
        raise RuntimeError("fnui_host: %d %s" % (r.returncode, r.stderr))
    return [line.split() for line in r.stdout.splitlines()]


# ------------------------------------------------------------------------------------------------ pictures
def read_ppm(path):
    data = open(path, "rb").read()
    _, size, _, raw = data.split(b"\n", 3)
    w, h = map(int, size.split())
    return w, h, raw


def read_png(path):
    """8 bit RGB(A) without interlace, the five row filters."""
    d = open(path, "rb").read()
    pos, idat, head = 8, b"", None
    while pos < len(d):
        n, t = struct.unpack(">I4s", d[pos:pos + 8])
        if t == b"IHDR":
            head = struct.unpack(">IIBBBBB", d[pos + 8:pos + 8 + n])
        elif t == b"IDAT":
            idat += d[pos + 8:pos + 8 + n]
        pos += n + 12
    w, h, depth, color, _, _, lace = head
    assert depth == 8 and color in (2, 6) and not lace, path
    bpp = 3 if color == 2 else 4
    raw, line, out, prev = zlib.decompress(idat), w * bpp, bytearray(), bytearray(w * bpp)
    for y in range(h):
        f, cur = raw[y * (line + 1)], bytearray(raw[y * (line + 1) + 1:(y + 1) * (line + 1)])
        for i in range(line) if f else ():
            a = cur[i - bpp] if i >= bpp else 0
            b, c = prev[i], prev[i - bpp] if i >= bpp else 0
            if f == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                v = a if pa <= pb and pa <= pc else b if pb <= pc else c
            else:
                v = a if f == 1 else b if f == 2 else (a + b) // 2
            cur[i] = (cur[i] + v) & 255
        prev = cur
        out += cur if bpp == 3 else bytes(v for i, v in enumerate(cur) if i % 4 != 3)
    return w, h, bytes(out)


def write_png(path, rgb, w=W, h=H):
    rows = b"".join(b"\0" + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))
    chunk = lambda t, d: struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    open(path, "wb").write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
                           + chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b""))


def differ(a, b):
    """-> None, or (number of pixels, x0, y0, x1, y1) of two RGB byte strings of W x H."""
    if a == b:
        return None
    n, xs, ys = 0, [], []
    for y in range(H):
        ra, rb = a[y * W * 3:(y + 1) * W * 3], b[y * W * 3:(y + 1) * W * 3]
        if ra == rb:
            continue
        for x in range(W):
            if ra[x * 3:x * 3 + 3] != rb[x * 3:x * 3 + 3]:
                n += 1
                xs.append(x)
                ys.append(y)
    return n, min(xs), min(ys), max(xs), max(ys)
