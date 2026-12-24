"""Screens of loader 3.0.0 (src/ldr_ui.c) on the PC: the partial update equals a whole frame, nothing is written outside the frame
buffer, the display lists are large enough, the touch areas."""
import os
import random
import shutil
import subprocess
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "host"))
import fnui_shot as F  # noqa: E402

@pytest.fixture(scope="module")
def exe(tmp_path_factory):
    return F.build(str(tmp_path_factory.mktemp("ui")))


# ---------------------------------------------------------------- states of its own
def menu(n=7, page=0, pages=1, icon=-1, bat=80, module=0, pc=1, text="Some words about it", name="App %d", reason=None):
    c = [("clear",), ("head", "3.0.0", bat, module, pc, n, page, pages)]
    for i in range(n):
        c.append(("tile", i, icon, i, 15 if i & 1 else 1, name % i if "%" in name else name, text,
                  reason if i == 2 else None))
    return c


ITEM = ("item", 1, -1, 4, "An item", "Its description, 100 Hz-1 MHz")


def info(about, first=0, block=None):
    return menu() + [ITEM, ("panel", 1), ("info", "App", "1.0", "Factory", "Tables", block, 2), ("about", about, first)]


def ask(held=0, secs=47, dead=0):
    return menu() + [("panel", 2), ("ask", "Delete it?", "Asked from the PC over USB. This file is removed:", "a.cal",
                                    "Now", "1.0", "New", "1.1", "It cannot be restored.", 1, "Cancel", "Delete: hold 2 s",
                                    secs, dead, held)]


def states(work):
    a, b = os.path.join(work, "about"), os.path.join(work, "icon")
    with open(a, "w") as f:
        f.write("First paragraph of the text. " * 20 + "\r\n\r\nSecond one. " * 3)
    with open(b, "wb") as f:
        f.write(bytes(range(256)) * 18)
    return [
        menu(), menu(bat=9, module=1, pc=0), menu(module=2), menu() + [("press", 1, 0)], menu(reason="Damaged"),
        menu(reason="Damaged") + [("press", 1, 2)], menu() + [("prog", 2, 0, 300, 18)], menu() + [("prog", 2, 0, 310, 17)],
        menu() + [("prog", 2, 1, 450, 0)], menu() + [("prog", 2, 1, 460, 0)], menu() + [("prog", 2, 2, 1000, 0)],
        menu(), menu(8, 0, 2), menu(8, 0, 2) + [("press", 4, 0)], menu(3, 1, 2), menu(3, 1, 2) + [("press", 3, 0)],
        menu(), menu() + [("msg", 1, "A sentence that the person reads.")], menu() + [("msg", 2, "Another one.")],
        menu() + [("held", "The module keeps the power on.", "Power off")],
        menu() + [("held", "The module keeps the power on.", None)], menu(),
        info(a), info(a, 4), info(a, 999), info("-"), info(a, block="It cannot start."), menu(),
        info(a) + [("press", 5, 0)], menu(), ask(), ask(held=1), ask(held=600), ask(held=600, secs=46), ask(dead=1),
        ask(secs=None), menu(), [("clear",), ("icon", 0, b)] + menu(icon=0)[1:],
    ]


def frames_of(exe, work, seq):
    """Draws the states one after the other by partial update and each also as a whole frame; -> the bad indices."""
    cmds = list(seq[0]) + [("full",)]
    for i, s in enumerate(seq[1:], 1):
        cmds += list(s) + [("draw",), ("save", os.path.join(work, "u%d" % i)), ("full",),
                           ("save", os.path.join(work, "f%d" % i)), ("guard",)]
    out = F.run(exe, cmds)
    assert all(o[3] == "0" and o[5] == "0" for o in out if o[0] == "draw"), "overflow or a missing colour pair"
    assert all(o[1] == "0" for o in out if o[0] == "guard"), "written outside the frame"
    bad = []
    for i in range(1, len(seq)):
        u, f = (os.path.join(work, k + str(i)) for k in "uf")
        with open(u, "rb") as x, open(f, "rb") as y:
            if x.read() != y.read():
                bad.append(i)
        os.remove(u), os.remove(f)
    return bad


def test_update_equals_frame(exe, tmp_path):
    s = states(str(tmp_path))
    back = s[::-1]
    mixed = s[:]
    random.Random(1).shuffle(mixed)
    assert frames_of(exe, str(tmp_path), s + back[1:] + mixed) == []


def test_new_content_in_the_same_buffer_is_redrawn(exe, tmp_path):
    """Icon slots and strings keep their addresses in the host program."""
    w = str(tmp_path)
    one, two = os.path.join(w, "1"), os.path.join(w, "2")
    for p, v in ((one, 0x0f), (two, 0xf0)):
        with open(p, "wb") as f:
            f.write(bytes([v]) * 4608)
    cmds = [("icon", 0, one)] + menu(icon=0) + [("full",), ("draw",), ("icon", 0, two), ("draw",),
                                                  ("save", os.path.join(w, "u")), ("full",), ("save", os.path.join(w, "f"))]
    cmds += menu(icon=0, name="Other %d") + [("draw",)]
    px = [int(o[1]) for o in F.run(exe, cmds) if o[0] == "draw"]
    assert px[1] == 0 and 0 < px[2] < 1022 * 600 and 0 < px[4] < 1022 * 600
    assert F.read_ppm(os.path.join(w, "u")) == F.read_ppm(os.path.join(w, "f"))


def worst_states(work):
    """The most letters the module can be asked to show at once: the narrowest glyphs everywhere."""
    out = []
    for n, text in enumerate(("i " * 2048, "l" * 4096, ". " * 2048, "a\n\n" * 1365)):
        p = os.path.join(work, "w%d" % n)
        with open(p, "w") as f:
            f.write(text)
        tiles = [("clear",), ("head", "i" * 60, 100, 2, 1, 8, 1, 200)]
        tiles += [("tile", i, -1, i, 15, "i" * 80, "i " * 100, None) for i in range(8)]
        out.append(tiles + [("item", 0, -1, 1, "i" * 80, "i " * 200), ("panel", 1),
                            ("info", "i" * 200, "i" * 200, "i" * 200, "i" * 200, None, 1), ("about", p, 3),
                            ("msg", 1, "i " * 200), ("held", "i " * 200, "i" * 100)])
        out.append(tiles + [("panel", 2), ("ask", "i" * 200, "i " * 200, "i" * 300, "Now", "i" * 200, "New", "i" * 200,
                                           "i " * 200, 2, "i" * 100, "i" * 100, 99, 0, 1000), ("msg", 1, "i " * 200)])
    return out


def test_fullest_screens_fit_the_display_lists(exe, tmp_path):
    cmds = []
    for s in worst_states(str(tmp_path)):
        cmds += s + [("full",), ("guard",)]
    out = F.run(exe, cmds)
    ops = [int(o[7]) for o in out if o[0] == "draw"]
    assert all(o[3] == "0" for o in out if o[0] == "draw") and all(o[1] == "0" for o in out if o[0] == "guard")
    # each of the two lists has half of LDR_UI_OPS (7200): a third stays as reserve
    assert max(ops) <= 2400, max(ops)


def test_strange_input_stays_inside_memory(tmp_path):
    """Sanitizer build: over-long words, a text without spaces, bytes outside ASCII, numbers out of range."""
    cc = shutil.which("gcc")
    try:
        exe = F.build(str(tmp_path), cc=cc, extra=("-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-g"))
    except subprocess.CalledProcessError:
        pytest.skip("no sanitizer runtime")
    w = str(tmp_path)
    cmds = []
    for s in worst_states(w) + states(w):
        cmds += s + [("draw",), ("about?",), ("guard",)]
    p = os.path.join(w, "bytes")
    r = random.Random(2)
    for n in (1, 2, 3, 100, 4096, 8000):
        with open(p + str(n), "wb") as f:
            f.write(bytes(r.choice(b"ab 1\n\r\t\xc3\x80\xff\x00.-") for _ in range(n)))
        cmds += info(p + str(n), n) + [("draw",), ("about?",)]
    utf = "\u0436" * 300 + " \u0436"
    cmds += menu(text=utf, name=utf) + [("head", utf, 255, 9, 1, 255, 9, 3), ("prog", 9, 9, 65535, 255), ("press", 1, 200),
                                        ("msg", 9, utf), ("draw",), ("guard",)]
    assert all(o[1] == "0" for o in F.run(exe, cmds) if o[0] == "guard")


def test_hit_test(exe, tmp_path):
    """Edges and what is not a key while something is over the menu or starting."""
    hits = str(tmp_path / "h")
    a = states(str(tmp_path))  # makes the files
    del a
    about = str(tmp_path / "about")

    def grid(c):
        F.run(exe, c + [("hits", hits)])
        with open(hits, "rb") as f:
            d = f.read()
        return lambda x, y: (d[y * 1022 + x] & 15, d[y * 1022 + x] >> 4)

    g = grid(menu())
    assert g(4, 36) == (F.TILE, 0) and g(3, 36) == (F.NONE, 0) and g(4, 35) == (F.NONE, 0)
    assert g(190, 95) == (F.CORNER, 0) and g(189, 95) == (F.TILE, 0) and g(190, 96) == (F.TILE, 0)
    g = grid(menu() + [("prog", 1, 1, 10, 0)])
    assert {g(x, y)[0] for x in range(0, 1022, 7) for y in range(0, 600, 7)} == {F.NONE}
    g = grid(menu() + [("msg", 1, "x")])
    assert g(100, 71)[0] == F.NONE and g(100, 72)[0] == F.CLOSE and g(1021, 599)[0] == F.CLOSE
    for c, keys in ((ask(), {F.NONE, F.LEFT, F.RIGHT}), (info(about), {F.NONE, F.BACK, F.START, F.ABOUT}),
                    (info(about, block="No."), {F.NONE, F.BACK, F.ABOUT}), (info("-"), {F.NONE, F.BACK, F.START})):
        g = grid(c)
        assert {g(x, y)[0] for x in range(0, 1022, 5) for y in range(0, 600, 5)} == keys
