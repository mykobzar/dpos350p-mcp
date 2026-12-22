"""Loader 2.6.0 menu screen on the PC: the real src/ldr_mdraw.c (built into host/menumodel.py through host/mdraw_host.c) drawing into a
model frame buffer. The device draws with the fonts of the stock firmware, which are not part of this repository: the model uses
synthetic glyphs (boxes of about the same size), so the frames show the layout, not the letters.
"""
import ctypes
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import menumodel as MM  # noqa: E402

ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
SCREEN_CHARS = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 !%()*+,-./:=?_'   # glyphs of the device fonts
GLYPH = ((7, 14), (8, 17))                      # width, height of the synthetic glyphs of fonts S and L
FW, FH, STRIDE = 1022, 600, 1022
AS_OK, AS_NO_INF, AS_DAMAGED = 0, 1, 2
DS_OK, DS_MISSING, DS_LEN, DS_CRC, DS_IO = 0, 1, 2, 3, 4
AF_STOCK_PATCH = 16
MT_FACTORY, MT_MOD, MT_APP, MT_FPGA, MT_UNKNOWN = 0, 1, 2, 3, 4
NOW = 100000                                   # ms since power-on: past the 30 s ESP module wait

_lib = None


def lib():
    """The menu model library with the glyphs of both fonts loaded."""
    global _lib
    if _lib is not None:
        return _lib
    L = MM.lib()
    u32, i32, cp = ctypes.c_uint32, ctypes.c_int, ctypes.c_char_p
    L.md_set_glyph.argtypes = [u32, u32, u32, u32, cp]
    L.md_add.argtypes = [cp, cp, cp, cp, u32, u32, cp, cp, cp, u32, cp, cp]
    L.md_add.restype = i32
    L.md_set_view.argtypes = [u32, i32, u32]
    L.md_set_env.argtypes = [u32, u32, u32, u32]
    L.md_set_font_ok.argtypes = [u32, u32]
    L.md_set_window.argtypes = [u32]
    L.md_enter_with_font.argtypes = [u32]
    L.md_set_msgs.argtypes = [cp, u32, cp, u32]
    L.md_draw.argtypes = [u32]
    L.md_frame_buf.restype = ctypes.POINTER(ctypes.c_uint16)
    L.md_esp_seen.argtypes = [u32]
    L.md_esp_seen.restype = u32
    L.md_tap.argtypes = [u32, u32, u32]
    L.md_tap.restype = i32
    L.md_gesture.argtypes = [u32, u32, i32, ctypes.POINTER(i32), u32]
    L.md_gesture.restype = i32
    L.md_row_get.argtypes = [u32, u32, cp, u32]
    L.md_row_get.restype = u32
    L.md_get.argtypes = [i32]
    L.md_get.restype = ctypes.c_int64
    L.md_text_width.argtypes = [u32, cp]
    L.md_text_width.restype = i32
    for fi, (w, h) in enumerate(GLYPH):
        for ch in SCREEN_CHARS:
            rows = [''.join('#' if ch != ' ' and 0 < x < w - 1 and 0 < y < h - 1 else '.' for x in range(w)) for y in range(h)]
            L.md_set_glyph(fi, ord(ch), w, h, ''.join(rows).encode())
    _lib = L
    return L


def b(s):
    return s.encode() if isinstance(s, str) else s


class Menu:
    """One menu state on the model: items (built-in "Standard" first), view, environment."""

    def __init__(self):
        self.L = lib()
        self.L.md_reset()

    def add(self, dir, name='', text='', version='', state=AS_OK, flags=0, kinds=(), dst=None, paths=None, dflt=0,
            reason='', icon=None):
        d = bytes(dst) if dst is not None else None
        p = '\n'.join(paths).encode() if paths is not None else None
        r = self.L.md_add(b(dir), b(name), b(text), b(version), state, flags, '\n'.join(kinds).encode(), d, p, dflt,
                          b(reason), icon)
        assert r >= 0
        return r

    def build(self):
        self.L.md_build()

    def view(self, top=0, sel=-1, sel_t=NOW):
        self.L.md_set_view(top, sel, sel_t)

    def env(self, batt=9, usb=1, esp='ok'):
        seen, fails = {'ok': (1, 0), 'wait': (0, 0), 'none': (0, 8)}[esp]
        self.L.md_set_env(batt, usb, seen, fails)

    def msgs(self, bar_a='', a_code=0, bar_b='', b_bad=0):
        self.L.md_set_msgs(b(bar_a), a_code, b(bar_b), b_bad)

    def draw(self, now=NOW):
        self.L.md_draw(now)
        return self.frame()

    def frame(self):
        """-> the back buffer as H x W x 3 uint8, RGB565 expanded as on the panel ((r << 3) | (r >> 2) …, as mkmenu.q565)."""
        a = np.ctypeslib.as_array(self.L.md_frame_buf(), shape=(FH * STRIDE,)).reshape(FH, STRIDE)[:, :FW].astype(np.uint16)
        r, g, bb = (a >> 11) & 31, (a >> 5) & 63, a & 31
        return np.dstack([(r << 3) | (r >> 2), (g << 2) | (g >> 4), (bb << 3) | (bb >> 2)]).astype(np.uint8)

    def get(self, what):
        return self.L.md_get(what)

    def row(self, k, now=NOW):
        buf = ctypes.create_string_buffer(256)
        v = self.L.md_row_get(k, now, buf, 256)
        return v & 0xff, bool(v >> 8), buf.value.decode()

    def tap(self, x, y, now=NOW):
        return self.L.md_tap(now, x, y)

    def gesture(self, x, y0, ys, now=NOW):
        arr = (ctypes.c_int * max(1, len(ys)))(*ys)
        return self.L.md_gesture(now, x, y0, arr, len(ys))
