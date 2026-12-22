"""Loader 2.5.0: scrolling the menu list with a finger — the real ldr_menu.c menu_touch on the PC
(host/menumodel.py), driven with the touch samples the stock gt911_read_point leaves per tick: press (event 1, press y), finger
down (current y), release (event 2, release y = last position while down; current y is 0 then)."""
import ctypes
import os
import sys

import pytest

from conftest import M  # noqa: F401

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'host'))
import menumodel as MM  # noqa: E402

A = MM.A
MT_NONE, MT_TAP = 0, 1
ROWS, STEP = 5, 88


@pytest.fixture(scope='module')
def L():
    lib = MM.lib()
    lib.mh_touch.argtypes = [ctypes.c_uint32, ctypes.c_uint32, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                             ctypes.POINTER(ctypes.c_uint32), ctypes.c_uint32]
    lib.mh_touch.restype = ctypes.c_int
    return lib


def gesture(L, top, n, y0, path):
    """Press at y0, finger through `path` (one sample per tick), release at the last point. -> (results, tops, final top)."""
    L.mh_touch_drop()
    t = ctypes.c_uint32(top)
    res, tops = [], []
    res.append(L.mh_touch(1, 1, y0, y0, 0, ctypes.byref(t), n))
    tops.append(t.value)
    last = y0
    for y in path:
        res.append(L.mh_touch(0, 1, y0, y, 0, ctypes.byref(t), n))
        tops.append(t.value)
        last = y
    res.append(L.mh_touch(2, 0, y0, 0, last, ctypes.byref(t), n))
    return res, tops, t.value


def test_tap_and_small_move_are_taps(L):
    res, tops, top = gesture(L, 3, 10, 300, [])
    assert res[-1] == MT_TAP and top == 3
    res, tops, top = gesture(L, 3, 10, 300, [305, 315, 320, 310])            # never more than 20 dots away
    assert res[-1] == MT_TAP and top == 3 and set(tops) == {3}


def test_drag_up_shows_later_items_one_per_item_height(L):
    res, tops, top = gesture(L, 0, 33, 500, [480, 470, 500 - STEP, 500 - 2 * STEP - 10])
    assert tops == [0, 0, 0, 1, 2] and top == 2 and res[-1] == MT_NONE    # a drag is not a tap


def test_drag_down_shows_earlier_items(L):
    res, tops, top = gesture(L, 10, 33, 100, [130, 100 + STEP, 100 + 3 * STEP])
    assert tops[-1] == 7 and top == 7 and res[-1] == MT_NONE


def test_drag_limits(L):
    _, _, top = gesture(L, 1, 33, 100, [100 + 5 * STEP])                     # past the top
    assert top == 0
    _, _, top = gesture(L, 25, 33, 590, [590 - 9 * STEP])                    # past the bottom: 33 items, 4 rows → 29
    assert top == 33 - ROWS
    _, _, top = gesture(L, 0, 3, 500, [100])                                # fewer items than rows: nothing to scroll
    assert top == 0


def test_drag_back_to_start_is_still_not_a_tap(L):
    res, tops, top = gesture(L, 5, 33, 300, [300 - STEP, 300])               # away and back: was a drag
    assert res[-1] == MT_NONE and top == 5


def test_quick_flick_release_far_away_is_not_a_tap(L):
    """Press and release in consecutive ticks with no "down" sample far away: the release point decides."""
    L.mh_touch_drop()
    t = ctypes.c_uint32(4)
    assert L.mh_touch(1, 1, 400, 400, 0, ctypes.byref(t), 33) == MT_NONE
    assert L.mh_touch(2, 0, 400, 0, 300, ctypes.byref(t), 33) == MT_NONE


def test_32_folders_scroll_to_the_last(L, tmp_path):
    """33 items (Standard + 32 folders, APPS_MAX): all 32 folders are listed and the list scrolls to the last four."""
    d = A.AppsDisk()
    d.new(65536)
    d.mkfs()
    assert d.mount() == 0
    d.mkdir('/apps')
    d.reset()
    fw = A.make_fw(256, load=0x43800000)
    t = 'format=1\nname=X\ntext=x\nversion=1\nfirmware=APP.BIN\n' + A.sumline('APP.BIN', fw)
    for i in range(32):
        d.mkdir('/apps/A%02d' % i)
        d.put('/apps/A%02d/APP.BIN' % i, fw)
        d.put('/apps/A%02d/APP.INF' % i, t.encode())
    assert len(d.menu()) == 32
    n = 1 + 32
    _, _, top = gesture(L, 0, n, 590, [590 - 40 * STEP // 8 * 8])
    assert top == n - ROWS


def test_run_menu_uses_menu_touch_for_taps():
    """loader.c run_menu: a release hit-tests only when menu_touch says it was a tap (2.6.0: the decision — ldr_mdraw.c
    menu_on_tap, tests/test_menu_draw.py); a drag drops the selection; a question drops the touch."""
    src = open(os.path.join(HERE, '..', 'src', 'loader.c'), encoding='utf-8').read()
    body = src[src.index('static void run_menu(void)'):src.index('/* ---- protocol ---- */')]
    assert 'int g = menu_touch(&m_touch, ev, down, (int)py, (int)cy, (int)ry, &m_top, m_n, M_ROWS);' in body
    assert 'int h = g == MT_TAP ? menu_on_tap(now, menu_hit(px, py)) : -1;' in body
    assert 'if (m_touch.drag)\n\t\t\t\t\tm_sel = -1;' in body
    assert 'menu_touch_drop(&m_touch);' in body and 'armed' not in body
