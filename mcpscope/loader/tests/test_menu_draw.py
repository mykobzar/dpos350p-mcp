"""Loader 2.6.0 menu screen — the real src/ldr_mdraw.c on the PC (host/mdraw_host.c, host/mdrawmodel.py, synthetic glyphs): every
frame stays inside the frame buffer (the stock fill and pixel routines do not clip); the list with 0…33 items, scrolling, selection
and start; states that block a start; the ESP module field; the font L fallback."""
import os
import re
import sys

import pytest

from conftest import M

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'host'))
import mdrawmodel as MD  # noqa: E402

SRC = os.path.join(M.ROOT, 'mcpscope', 'loader', 'src')
BG = (8, 8, 8)
ROW0, ROW_H, ROWS = 44, 88, 5
ROW_X = 500                                     # a point inside every row (x 7…1014)


def q565(c):
    """0xRRGGBB as the panel shows it (RGB565 expanded back to 8 bits)."""
    r, g, b = c >> 19, (c >> 10) & 63, (c >> 3) & 31
    return (r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)


def row_y(i):
    return ROW0 + i * ROW_H + 40


def menu(n_apps, **env):
    m = MD.Menu()
    for k in range(n_apps):
        m.add('APP%02d' % k, name='App %d' % (k + 1), text='Example app %d' % (k + 1), version='0.%d.1' % k)
    m.build()
    m.env(**env)
    return m


def test_host_constants_are_the_device_ones():
    fw2 = open(os.path.join(SRC, 'fw2.h')).read()
    host = open(os.path.join(HERE, '..', 'host', 'mdraw_host.c')).read()
    for k in ('FB_W', 'FB_H', 'FB_STRIDE', 'FW_FONT_S', 'FW_FONT_S_STRIP', 'FW_FONT_L', 'FW_FONT_L_STRIP', 'FW_FONT_STRIP_OFF'):
        v = re.search(r'#define %s\s+(\S+)' % k, fw2).group(1)
        assert re.search(r'#define %s\s+%s\b' % (k, re.escape(v)), host), k
    ldr = open(os.path.join(SRC, 'loader.c')).read()
    for k in ('LDR_VERSION', 'PLUGIN_BUILD'):
        v = re.search(r'#define %s\s+(\S+)' % k, ldr).group(1)
        assert re.search(r'#define %s\s+%s' % (k, re.escape(v)), host), k


def test_badges_header_matches_the_generator():
    sys.path.insert(0, os.path.join(M.ROOT, 'tools', 'icons'))
    import mkbadges
    raw = mkbadges.all_raw()
    h = open(os.path.join(SRC, 'ldr_badges.h')).read()
    body = h[h.index('ldr_badge[4]'):]
    assert bytes(int(x, 16) for x in re.findall(r'0x([0-9a-f]{2})\b', body)) == b''.join(raw[k] for k in mkbadges.ORDER)


@pytest.mark.parametrize('n_apps', [0, 1, 3, 5, 6, 33])
def test_list_sizes_and_scroll_marks(n_apps):
    """Items = Standard + apps (the menu keeps APPS_MAX = 32 folders: 33 items at most). Marks only with more than 5 items;
    the list scrolls to the last 5 and back; every frame stays inside the buffer."""
    m = menu(min(n_apps, 32))
    n = m.get(0)
    assert n == min(n_apps, 32) + 1
    f = m.draw()
    assert m.get(4) == 0
    more = n > ROWS
    assert (f[487:495, 495:527] != BG).any() == more                      # lower chevron
    assert not (f[32:40, 495:527] != BG).any()                      # upper: at the top never
    assert (f[44:484, 1017:1020] != BG).any() == more                     # thumb
    assert (f[572:582, 800:1016] != BG).any() == more                     # "ITEMS a-b OF n"
    rows_drawn = sum((f[ROW0 + i * ROW_H + 20:ROW0 + i * ROW_H + 68, 23:71] != BG).any() for i in range(ROWS))
    assert rows_drawn == min(n, ROWS)
    if more:
        m.gesture(ROW_X, 460, [460 - ROW_H * k for k in range(1, n + 2)])  # finger up: later items, stops at n − 5
        assert m.get(1) == n - ROWS
        f = m.draw()
        assert m.get(4) == 0
        assert (f[32:40, 495:527] != BG).any() and not (f[487:495, 495:527] != BG).any()
        m.gesture(ROW_X, 60, [60 + ROW_H * k for k in range(1, n + 2)])
        assert m.get(1) == 0


def test_tap_select_second_tap_start_and_drops():
    m = menu(6)
    assert m.tap(ROW_X, row_y(2), 1000) == -1 and m.get(2) == 2           # first tap: selected
    f = m.draw(1000)
    assert tuple(f[ROW0 + 2 * ROW_H + 2, 300]) == (255, 178, 0)            # amber frame
    assert m.tap(ROW_X, row_y(3), 1500) == -1 and m.get(2) == 3           # another row: the selection moves
    assert m.tap(ROW_X, row_y(3), 2000) == 3 and m.get(2) == -1           # second tap within 3 s: start item 3
    assert m.tap(ROW_X, row_y(1), 3000) == -1 and m.get(2) == 1
    assert m.tap(ROW_X, 520, 3100) == -1 and m.get(2) == -1                # outside the list: dropped
    m.tap(ROW_X, row_y(1), 4000)
    assert m.tap(ROW_X, row_y(1), 4000 + 3001) == -1 and m.get(2) == 1     # too late: selected again, not started
    assert m.gesture(ROW_X, row_y(1), [row_y(1) - 30, row_y(1) - 100]) == -1
    assert m.get(2) == -1 and m.get(1) == 1                                # a drag drops the selection and scrolls
    m.gesture(ROW_X, row_y(0), [])                                         # tap through menu_touch: selects
    assert m.get(2) == 1 and m.gesture(ROW_X, row_y(0), [row_y(0) + 5], now=MD.NOW + 10) == 1


def test_start_waits_while_the_esp_window_is_open():
    """Second tap while the ESP module reply window is open: no start now, the item waits in m_go (run_menu starts it when the
    window closes — ldr_menu.c menu_nor_action, test_rev_l4r1.py)."""
    m = menu(2)
    m.tap(ROW_X, row_y(1), 1000)
    MD.lib().md_set_window(1)
    assert m.tap(ROW_X, row_y(1), 1200) == -1 and m.get(3) == 1 and m.get(2) == -1
    MD.lib().md_set_window(0)


def states_menu(esp='ok', batt=9):
    m = MD.Menu()
    m.add('DMG', name='Damaged app', text='t', state=MD.AS_DAMAGED, reason='firmware checksum', kinds=['FAST'], paths=['F.FPG'])
    m.add('NEWAPP', state=MD.AS_NO_INF)
    for st in (MD.DS_MISSING, MD.DS_LEN, MD.DS_CRC, MD.DS_IO):
        m.add('D%d' % st, name='Design %d' % st, text='t', kinds=['FAST', 'SLOW'], paths=['FPGA/0000F60%d.FPG' % st, 'x'],
              dst=[st, MD.DS_OK])
    m.add('FPGAOK', name='Fpga ok', text='fpga text', kinds=['FAST'], paths=['F.FPG'])
    m.add('MOD', name='Factory + X', text='mod text', flags=MD.AF_STOCK_PATCH, version='x1')
    m.add('PLAIN', name='Plain app', text='plain text')
    m.add('BADINF', state=MD.AS_DAMAGED, reason='APP.INF: format is not 1')
    m.build()
    m.env(batt=batt, esp=esp)
    return m


def test_row_states_and_blocked_rows_do_not_start():
    m = states_menu()
    want = {
        0: (MD.MT_FACTORY, False, ''),
        1: (MD.MT_FPGA, True, 'Damaged: firmware checksum'),
        2: (MD.MT_UNKNOWN, True, 'Not fully installed. Install it again from the PC.'),
        3: (MD.MT_FPGA, True, 'FPGA design file missing: FPGA/0000F601.FPG'),
        4: (MD.MT_FPGA, True, 'FPGA design file does not match: FPGA/0000F602.FPG'),
        5: (MD.MT_FPGA, True, 'FPGA design file does not match: FPGA/0000F603.FPG'),
        6: (MD.MT_FPGA, True, 'FPGA design file cannot be read: FPGA/0000F604.FPG'),
        7: (MD.MT_FPGA, False, ''),
        8: (MD.MT_MOD, False, ''),
        9: (MD.MT_APP, False, ''),
        10: (MD.MT_UNKNOWN, True, 'Damaged: APP.INF: format is not 1'),
    }
    assert m.get(0) == 11
    for k, w in want.items():
        assert m.row(k) == w, k
    for k, (_, blocked, _) in want.items():                               # second tap: a blocked row does not start
        m.view(top=min(k, 11 - ROWS))
        y = row_y(k - m.get(1))
        m.tap(ROW_X, y, 1000)
        assert m.get(2) == k
        r = m.tap(ROW_X, y, 1500)
        assert r == (-1 if blocked else k) and m.get(3) == -1, k
        if blocked:
            f = m.draw(1500)
            assert tuple(f[ROW0 + (k - m.get(1)) * ROW_H + 10, 900]) == q565(0x802020)   # CANNOT START plate
            assert m.get(4) == 0
        m.view(top=0)


def test_no_esp_blocks_fpga_apps_battery_lines_allow_the_start():
    """an FPGA app with NO ESP is blocked on the screen (CANNOT START, no start, no m_go); it starts again once the
    module answers. Battery lines stay "allowed" (the start's own checks answer); factory, mod and plain apps are not affected."""
    T = MD.NOW                                                             # past the 30 s ESP wait after power-on
    m = states_menu(esp='none', batt=1)
    assert m.row(7) == (MD.MT_FPGA, True, 'Needs the ESP module, and it does not answer.')
    assert m.row(8) == (MD.MT_MOD, False, 'Battery below 20 %: not started.')
    assert m.row(9) == (MD.MT_APP, False, '') and m.row(0) == (MD.MT_FACTORY, False, '')
    assert m.row(3)[2].startswith('FPGA design file missing')            # a fact of the files comes first
    m.view(top=7 - 2)
    m.tap(ROW_X, row_y(2), T + 1000)
    assert m.tap(ROW_X, row_y(2), T + 1200) == -1 and m.get(3) == -1 and m.get(2) == 7
    f = m.draw(T + 1200)
    assert tuple(f[ROW0 + 2 * ROW_H + 10, 900]) == q565(0x802020)   # CANNOT START plate
    m.tap(ROW_X, row_y(3), T + 1300)
    assert m.tap(ROW_X, row_y(3), T + 1400) == 8                              # FACTORY MOD with a low battery: allowed
    m.env(batt=4, esp='ok')
    assert m.row(7) == (MD.MT_FPGA, False, 'Battery below 50 %: the FPGA design is not loaded.')
    assert m.row(8) == (MD.MT_MOD, False, '')
    m.tap(ROW_X, row_y(2), T + 2000)
    assert m.tap(ROW_X, row_y(2), T + 2100) == 7                              # module answers: allowed again
    m.env(batt=5, esp='ok')
    assert m.row(7) == (MD.MT_FPGA, False, '')


def test_stock_font_pointer_put_back():
    """whatever font the firmware had selected at menu entry is selected again after every frame and after the
    progress line before a start (ah_note is device-only; it ends with the same md_font_restore as draw_menu)."""
    UI_FONT = 0x42e64a98                                                   # GUI_Init's font (fw2.h FW_GFX_SET_FONT note)
    m = menu(6)
    lib = MD.lib()
    lib.md_enter_with_font(UI_FONT)
    for top, sel in ((0, -1), (1, 3)):
        m.view(top=top, sel=sel)
        m.draw()
        assert m.get(11) == UI_FONT and m.get(4) == 0
    assert m.get(7) > 2                                                    # fonts S and L were selected inside the frame
    src = open(os.path.join(SRC, 'loader.c')).read()
    note = src[src.index('static void ah_note(const char *s)'):]
    assert note.index('md_font_restore();') < note.index('gfx_present();') < note.index('\n}')
    run = src[src.index('static void run_menu(void)'):]
    assert run.index('md_font_save();') < run.index('for (;;)')


def test_esp_field_from_the_poll_only():
    lib = MD.lib()
    m = MD.Menu()
    for seen, fails, now, want in ((0, 0, 5000, 0), (0, 7, 40000, 0), (0, 8, 29000, 0), (0, 8, 30001, 2), (1, 0, 5000, 1),
                                   (1, 3, 40000, 0), (1, 8, 40000, 2), (1, 0xffff, 40000, 2)):
        lib.md_set_env(9, 1, seen, fails)
        assert lib.md_esp_seen(now) == want, (seen, fails, now)
    m.build()
    texts = {}
    for esp in ('ok', 'wait', 'none'):
        m.env(esp=esp)
        texts[esp] = m.draw()[12:26, 695:760].copy()
    assert not (texts['ok'] == texts['wait']).all() and not (texts['ok'] == texts['none']).all()
    assert not (texts['wait'] == texts['none']).all()


def test_font_l_fallback_and_s_kept_at_the_end():
    lib = MD.lib()
    m = menu(3)
    m.draw()
    assert m.get(10) == 1 and m.get(9) == 0                               # L used for names, S selected at the end
    full = m.draw()
    lib.md_set_font_ok(1, 0)                                               # L structure not as expected: names in S
    f = m.draw()
    assert m.get(10) == 0 and m.get(4) == 0 and m.get(9) == 0
    assert not (f[60:90, 87:400] == full[60:90, 87:400]).all()            # names differ …
    assert (f[400:600] == full[400:600]).all() and (f[0:40] == full[0:40]).all()   # … the rest of the screen does not
    lib.md_set_font_ok(0, 1)                                               # S not as expected: no font is ever selected
    n0 = m.get(7)
    m.draw()
    assert m.get(7) == n0 and m.get(4) == 0


def test_text_characters_and_own_one():
    lib = MD.lib()
    MD.Menu()
    w = lambda f, s: lib.md_text_width(f, s.encode())                     # noqa: E731
    assert w(0, '1') == 4 and w(1, '1') == 5
    assert w(0, '11') == 4 + 1 + 4 and w(0, 'A1A') == 2 * w(0, 'A') + 4 + 2
    assert w(0, 'a;b') == w(0, 'a,b') and w(0, '[x]') == w(0, '(x)') and w(0, '<@>') == w(0, '???')
    assert lib.md_text_width(0, 'café'.encode()) == w(0, 'caf??')         # UTF-8: every byte without a glyph -> ?


def test_long_texts_are_cut_inside_their_columns():
    m = MD.Menu()
    m.add('LONG', name='W' * 31, text='M' * 60, version='V' * 16, kinds=['K' * 15, 'B'], paths=['a', 'b'])
    m.add('LONG2', name='Q' * 31, text='m' * 60, flags=MD.AF_STOCK_PATCH, version='W' * 16)
    m.build()
    m.msgs(bar_a='A' * 95, a_code=1, bar_b=' '.join(['WORD'] * 40), b_bad=1)  # bar B: two wrapped lines, no build line
    f = m.draw()
    assert m.get(4) == 0
    for i in (1, 2):
        y0 = ROW0 + i * ROW_H
        assert (f[y0 + 4:y0 + 84, 664:679] == BG).all(), i                # name and line 2 end at <= 663
        assert (f[y0 + 4:y0 + 84, 856:1015] == BG).all(), i               # type column ends at <= 855
    bar = q565(0x802020)
    assert (f[530:594, 7:1015] == bar).all(axis=2).mean() > 0.9 and (f[594:600] == BG).all()   # bar B two lines high
    white = (f == 255).all(axis=2)
    assert white[539:549, 23:1000].any() and white[571:581, 23:1000].any()                 # two lines of text
    assert not (f[530:594] == q565(0x606060)).all(axis=2).any()               # no build line


def test_drag_step_is_one_row():
    src = open(os.path.join(SRC, 'ldr_menu.c')).read() + open(os.path.join(SRC, 'ldr_mdraw.c')).read()
    assert re.search(r'#define MT_STEP\s+88\b', src) and re.search(r'#define M_H\s+88\b', src)
    assert re.search(r'#define M_ROWS\s+5u\b', src)
