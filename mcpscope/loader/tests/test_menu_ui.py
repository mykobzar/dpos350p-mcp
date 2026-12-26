"""Menu of loader 3.0.0 on the PC: the real src/ldr_mdraw.c (menu_step, menu_ui_tick), ldr_menu.c, ldr_apps.c, ldr_ui.c
in one loop (host/mdraw_host.c mu_tick), a finger given as "down, x, y" per tick, folders on the disk model.
Safety rules: one touch starts at most one app; a finger that is already on the screen when something appears starts nothing; a blocked
app is not started; a touch while an action waits does nothing."""
import ctypes
import glob
import os
import re
import sys

import pytest

from conftest import M

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'host'))
import menumodel as MM  # noqa: E402
import test_rev_l4r1 as R  # noqa: E402

A, K, LM = MM.A, MM.K, MM.LM
SRC = os.path.join(M.ROOT, 'mcpscope', 'loader', 'src')
(N, PAGE, GO, INFO, LAUNCHES, PRESENTS, STARTING, MODE, PROG, SECS, PANEL, PRESS, ABOUT, PROG_N, TILES, WAITING, LDR_MODE, TICK,
 PRESS_INDEX) = range(19)
NONE, TILE, CORNER, PREV, NEXT, BACK, START, ABOUT_HIT, CLOSE, LEFT, RIGHT, POWER_OFF = range(12)
P_WAIT, P_LOAD, P_GO, P_LOADING, P_BUSY = range(5)
FACTORY = 1                                                              # menu_step: "Standard" was started
DT = 16


class Ui:
    def __init__(self, d):
        self.d, self.L = d, d.L
        self.r = 0

    def g(self, what):
        return self.L.mu_get(what)

    def tick(self, n=1, down=0, x=0, y=0, dt=DT):
        for _ in range(n):
            self.r = self.L.mu_tick((self.g(TICK) + dt) & 0xffffffff, down, x, y)
        return self.r

    def up(self, dt=DT):
        """The finger is lifted: looks without it up to the one that counts as the release (20 ms after the first)."""
        return self.tick(1 + -(-20 // dt), dt=dt)

    def free(self):                                                      # nothing on the screen for long enough
        self.tick(8)

    def at(self, kind, index=0):
        """The middle of the area with this meaning on the screen that is shown."""
        p = [(x, y) for y in range(0, 600, 6) for x in range(0, 1022, 6) if self.L.mu_hit(x, y) == kind | index << 8]
        assert p, (kind, index)
        return p[len(p) // 2]

    def tap(self, kind, index=0, ticks=3):
        p = kind if isinstance(kind, tuple) else self.at(kind, index)
        self.tick(ticks, 1, *p)
        self.up()

    def msg(self):
        return self.L.mu_msg().decode()

    def started(self):
        return self.g(LAUNCHES), self.L.mu_launched().decode()


def disk(folders=('AAA', 'BBB'), designs=(), before=None):
    d = MM.MenuDisk()
    d.new(65536)
    d.mkfs()
    assert d.mount() == 0
    d.mkdir('/apps')
    d.set_now(1000)
    d.mod_reset()
    d.mod_cfg(K.M_V0150, 1)
    d.restart()
    d.set_batt(7)
    for f in folders:
        R.install(d, f, designs=f in designs)
    d.L.mu_enter()
    return Ui(d)


@pytest.fixture
def ui():
    u = disk()
    u.free()
    return u


# ---------------------------------------------------------------- one touch
def test_touch_starts_on_release(ui):
    p = ui.at(TILE, 1)
    ui.tick(5, 1, *p)
    assert ui.started()[0] == 0 and ui.g(GO) == -1 and (ui.g(PRESS), ui.g(PRESS_INDEX)) == (TILE, 1)
    ui.up()
    assert ui.g(GO) == 1 and ui.g(STARTING) == 2                          # the tile shows it before the start begins
    ui.tick(3)
    assert ui.started() == (1, 'AAA') and ui.d.jumped() is not None


def test_standard(ui):
    ui.tap(TILE, 0)
    assert ui.g(GO) == 0
    assert ui.tick(1) == FACTORY and ui.g(LDR_MODE) == LM_FACTORY() and ui.started()[0] == 0


def LM_FACTORY():
    h = open(os.path.join(SRC, 'ldr.h')).read()
    names = re.search(r'enum \{([^}]*LDR_MENU[^}]*)\}', h).group(1)
    return [x.split('=')[0].strip() for x in names.split(',')].index('LDR_FACTORY')


def test_standard_refused_with_lock_or_key(ui):
    ui.L.l3a_design(A.AK_STOCK, 0, 0, -1, 0xFFFFFFFF)                      # the lock cannot be cleared
    ui.L.mh_lock_pending(1)
    ui.tap(TILE, 0)
    assert ui.tick(400) != FACTORY and ui.g(LDR_MODE) != LM_FACTORY() and ui.msg()


def test_finger_on_the_screen_at_entry_starts_nothing():
    u = disk()
    p = (300, 150)                                                       # inside a tile
    u.tick(80, 1, *p)                                                    # long enough for a long press as well
    assert u.L.mu_hit(*p) & 255 == TILE
    u.tick(20)
    assert u.started()[0] == 0 and u.g(GO) == -1 and u.g(PANEL) == 0 and u.g(LDR_MODE) == 0
    u.tap(TILE, 1)
    u.tick(3)
    assert u.started() == (1, 'AAA')


@pytest.mark.parametrize('move', [(20, 0), (0, 20), (-15, 14)])
def test_moved_finger_does_not_start(ui, move):
    x, y = ui.at(TILE, 1)
    ui.tick(2, 1, x, y)
    ui.tick(2, 1, x + move[0], y + move[1])
    ui.tick(2, 1, x, y)                                                  # coming back does not help
    assert ui.g(PRESS) == NONE
    ui.tick(10)
    assert ui.started()[0] == 0 and ui.g(GO) == -1


def test_small_move_starts(ui):
    x, y = ui.at(TILE, 1)
    ui.tick(2, 1, x, y)
    ui.tick(2, 1, x + 13, y - 14)
    ui.up()
    ui.tick(3)
    assert ui.started() == (1, 'AAA')


def test_press_on_one_tile_release_on_another(ui):
    a, b = ui.at(TILE, 1), ui.at(TILE, 2)
    ui.tick(2, 1, *a)
    ui.tick(2, 1, *b)
    ui.tick(10)
    assert ui.started()[0] == 0


def test_release_over_the_edge_of_a_neighbour(ui):
    """Less than 20 px, but on another tile (or between them): no start."""
    xs = [x for x in range(1022) if ui.L.mu_hit(x, 300) == TILE | 1 << 8 or ui.L.mu_hit(x, 150) == TILE | 1 << 8]
    y = 150 if ui.L.mu_hit(xs[0], 150) == TILE | 1 << 8 else 300
    edge = max(xs)
    ui.tick(2, 1, edge, y)
    ui.tick(2, 1, edge + 12, y)
    ui.tick(10)
    assert ui.L.mu_hit(edge + 12, y) != TILE | 1 << 8 and ui.started()[0] == 0


def test_double_touch_starts_once(ui):
    p = ui.at(TILE, 1)
    ui.L.mu_window(1)                                                    # the module may still answer: the start waits
    ui.tick(2, 1, *p)
    ui.up()
    q = ui.at(TILE, 0) if ui.g(STARTING) == 0 else (300, 330)
    for _ in range(4):
        ui.tick(2, 1, *p)
        ui.tick(2)
        ui.tick(2, 1, *q)
        ui.tick(2)
    assert ui.started()[0] == 0 and ui.g(GO) == 1
    for _ in range(300):
        ui.tick(1)
        if ui.started()[0]:
            break
    assert ui.started() == (1, 'AAA') and ui.d.now() - 1000 < 3600        # within the reply window of 3025 ms
    ui.L.mu_mode_menu()
    ui.tick(100)
    assert ui.started() == (1, 'AAA')


@pytest.mark.parametrize('what', ['pc', 'std', 'retry'])
def test_touch_while_an_action_waits(ui, what):
    p = ui.at(TILE, 2)
    if what == 'pc':
        assert R.start(ui.d, 'AAA')[0] == 0
    elif what == 'std':
        ui.L.mh_std_request()
    else:
        ui.L.mh_retry_arm(b'AAA')
    ui.L.mu_window(1)
    ui.tick(2, 1, *p)
    ui.tick(6)
    ui.tick(2, 1, *p)
    ui.tick(2)
    assert ui.g(WAITING) == 1 and ui.g(GO) == -1 and ui.started()[0] == 0
    if what != 'retry':
        assert ui.g(STARTING) == (2 if what == 'pc' else 1)
    for _ in range(400):
        if ui.tick(1) == FACTORY or ui.g(LAUNCHES) or ui.d.jumped() is not None:
            break
    assert what == 'std' or ui.d.jumped() is not None or ui.started() == (1, 'AAA')
    ui.tick(50)
    assert ui.L.mu_launched().decode() != 'BBB' and ui.g(LAUNCHES) <= 1


def test_finger_held_through_a_start(ui):
    """The finger comes down while the app is being started (the loop does not look) and stays: nothing afterwards."""
    ui.L.mu_note(0)
    ui.tap(TILE, 1)
    ui.tick(1)
    ui.L.mu_mode_menu()
    ui.L.mu_note(0)
    ui.tick(1)
    p = ui.at(TILE, 2)
    ui.tick(1, 1, *p, dt=2000)
    ui.tick(4, 1, *p)
    ui.tick(20)
    assert ui.started() == (1, 'AAA') and ui.g(PANEL) == 0


def test_old_finger_state_after_a_gap(ui):
    """A long gap of the loop between "down" and "up": the release is not a tap."""
    p = ui.at(TILE, 1)
    ui.tick(3, 1, *p)
    ui.tick(1, dt=500)
    ui.tick(10)
    assert ui.started()[0] == 0


def test_slow_drawing_is_not_a_gap(ui):
    ui.L.mu_set_draw_ms(150)
    ui.free()
    ui.tap(TILE, 1)
    ui.tick(3)
    assert ui.started() == (1, 'AAA')


def test_message_appears_under_the_finger(ui):
    p = ui.at(TILE, 1)
    ui.tick(3, 1, *p)
    ui.L.mu_note(22)                                                     # any place: a message comes up now
    ui.tick(3, 1, *p)
    ui.tick(10)
    assert ui.started()[0] == 0 and ui.g(GO) == -1
    ui.tap(CLOSE)                                                        # the next touch closes it and does nothing else
    ui.free()
    assert ui.started()[0] == 0 and ui.L.mu_hit(*p) & 255 == TILE
    ui.tap(TILE, 1)
    ui.tick(3)
    assert ui.started() == (1, 'AAA')


def test_list_changes_under_the_finger(ui):
    """A folder that sorts first is installed while the finger is on a tile: the tile is another app now, nothing starts."""
    p = ui.at(TILE, 1)
    ui.tick(3, 1, *p)
    R.install(ui.d, 'A00', designs=False)
    ui.L.l3a_get(b'A00', ctypes.create_string_buffer(64), ctypes.create_string_buffer(64), (ctypes.c_uint32 * 12)())   # a new scan
    ui.tick(3, 1, *p)
    ui.tick(10)
    assert ui.g(N) == 4 and ui.started()[0] == 0


def test_same_list_read_again_does_not_break_a_touch(ui):
    p = ui.at(TILE, 1)
    ui.tick(2, 1, *p)
    ui.L.l3a_get(b'AAA', ctypes.create_string_buffer(64), ctypes.create_string_buffer(64), (ctypes.c_uint32 * 12)())
    ui.tick(2, 1, *p)
    ui.up()
    ui.tick(3)
    assert ui.started() == (1, 'AAA')


# ---------------------------------------------------------------- "i" panel
def test_long_press_and_corner_open_the_panel(ui):
    p = ui.at(TILE, 1)
    ui.tick(1, 1, *p)
    ui.tick(49, 1, *p)
    assert ui.g(PANEL) == 0
    ui.tick(2, 1, *p)
    assert ui.g(PANEL) == 1 and ui.g(INFO) == 1                           # 800 ms, the finger is still down
    b = ui.at(START)
    ui.tick(20, 1, *b)                                                   # the same finger slides over "Start"
    ui.tick(10)
    assert ui.started()[0] == 0 and ui.g(PANEL) == 1
    ui.tap(BACK)
    ui.free()
    assert ui.g(PANEL) == 0
    ui.tap(CORNER, 2)
    ui.free()
    assert ui.g(INFO) == 2 and ui.started()[0] == 0
    ui.tap(START)
    ui.tick(3)
    assert ui.started() == (1, 'BBB')


def test_panel_folder_removed(ui):
    ui.tap(CORNER, 2)
    ui.free()
    R.install(ui.d, 'A00', designs=False)
    ui.L.l3a_get(b'A00', ctypes.create_string_buffer(64), ctypes.create_string_buffer(64), (ctypes.c_uint32 * 12)())
    ui.tick(10)
    assert ui.g(INFO) == 3                                               # the same folder at its new place
    ui.d.unlink('/apps/BBB/APP.INF')
    ui.d.unlink('/apps/BBB/APP.BIN')
    ui.d.unlink('/apps/BBB')
    ui.L.l3a_get(b'A00', ctypes.create_string_buffer(64), ctypes.create_string_buffer(64), (ctypes.c_uint32 * 12)())
    ui.tick(10)
    assert ui.g(PANEL) == 0 and ui.started()[0] == 0


def test_panel_does_not_hold_polls_or_wifi(ui):
    ui.tap(CORNER, 1)
    ui.free()
    k = ui.d.mod(K.S_TX)
    assert ui.g(PANEL) == 1 and ui.g(WAITING) == 0
    ui.tick(200, 1, 5, 5)
    assert ui.d.mod(K.S_TX) > k


def test_about_moves_with_the_finger():
    u = disk(())
    text = b'\n\n'.join(b'Paragraph %d of a long description.' % i for i in range(60))
    u.d.mkdir('/apps/T')
    u.d.put('/apps/T/APP.BIN', R.FW)
    u.d.put('/apps/T/ABOUT.TXT', text)
    u.d.put('/apps/T/APP.INF', ('format=1\nname=T\ntext=t\nversion=1\nfirmware=APP.BIN\nabout=ABOUT.TXT\n' + A.sumline('APP.BIN', R.FW) +
                                A.sumline('ABOUT.TXT', text)).encode())
    u.d.restart()
    u.L.mu_enter()
    u.free()
    u.tap(CORNER, 1)
    u.free()
    x, y = u.at(ABOUT_HIT)
    u.tick(1, 1, x, y)
    seen = []
    for dy in (0, 23, 24, 100, 60, 2000):
        u.tick(1, 1, x, y - dy)
        seen.append(u.g(ABOUT))
    assert seen[:5] == [0, 0, 1, 4, 2] and 20 < seen[5] < 200                 # 2000: the last page, not beyond it
    u.tick(1, 1, x, y + 500)
    assert u.g(ABOUT) == 0
    u.tick(10)
    assert u.g(PANEL) == 1 and u.started()[0] == 0


# ---------------------------------------------------------------- pages
def paged(n=32):
    u = disk(['F%02d' % i for i in range(n)])
    u.free()
    return u


def swipe(u, dx, dy=0):
    x, y = 500, 300
    u.tick(1, 1, x, y)
    for i in range(1, 5):
        u.tick(1, 1, x + dx * i // 4, y + dy * i // 4)
    u.up()
    u.free()


def test_pages():
    u = paged()                                                          # Standard + 32 folders (APPS_MAX): 5 pages
    assert u.g(N) == 33 and u.g(TILES) == 8
    u.tap(NEXT)
    u.free()
    assert u.g(PAGE) == 1
    swipe(u, -200)
    assert u.g(PAGE) == 2
    swipe(u, -200, 150)                                                  # slanted: not a swipe
    swipe(u, -60)                                                        # short
    assert u.g(PAGE) == 2
    swipe(u, -300, 40)
    swipe(u, -300)
    swipe(u, -300)
    assert u.g(PAGE) == 4 and u.g(TILES) == 1                             # stays on the last page
    u.tap(TILE, 0)
    u.tick(3)
    assert u.started() == (1, 'F31')
    u.L.mu_mode_menu()
    u.L.mu_note(0)
    u.free()
    u.tap(PREV)
    u.free()
    assert u.g(PAGE) == 3
    for _ in range(6):
        swipe(u, 300)
    assert u.g(PAGE) == 0 and u.started()[0] == 1


def test_finger_that_turned_the_page_starts_nothing():
    u = paged(9)
    x, y = u.at(NEXT)
    u.tick(2, 1, x, y)
    u.up()
    assert u.g(PAGE) == 1
    u.tick(6, 1, 200, 150)                                               # down again at once, before it was seen up long enough
    u.tick(10)
    assert u.started()[0] == 0 and u.g(PAGE) == 1


def test_start_from_the_pc_turns_to_its_page():
    u = paged(20)
    u.tap(CORNER, 1)
    u.free()
    assert R.start(u.d, 'F18')[0] == 0
    u.L.mu_window(1)
    u.tick(2)
    assert (u.g(PAGE), u.g(STARTING), u.g(PANEL), u.g(MODE)) == (2, 19 % 8 + 1, 0, P_GO)


# ---------------------------------------------------------------- blocked, order of the start
def test_blocked_apps_do_not_start():
    u = disk(('AAA', 'DES'), designs=('DES',))
    d = u.d
    d.put('/apps/AAA/APP.BIN', b'x' * 100)                                # damaged
    u.L.mu_enter()
    u.free()
    u.tap(TILE, 1)
    u.free()
    assert u.started()[0] == 0 and u.g(GO) == -1 and 'damaged' in u.msg()
    u.tap(CLOSE)
    u.free()
    for env, words in (((7, 1, 0, 8), 'module'), ((4, 1, 1, 0), '50 %')):
        d.set_now(40000)                                                 # later than 30 s after power-on
        u.free()
        u.L.mu_env(*env)
        u.tick(8, dt=4)
        u.L.mu_env(*env)
        k = u.at(TILE, 2)
        u.tick(2, 1, *k, dt=4)
        u.up(dt=4)
        assert u.g(GO) == -1 and u.started()[0] == 0 and words in u.msg(), (env, u.msg())
        u.L.mu_note(0)
        u.tick(30, dt=4)
        u.L.mu_env(*env)
        u.tap(CORNER, 2)
        u.tick(20, dt=4)
        assert u.g(PANEL) == 1 and all(u.L.mu_hit(x, y) & 255 != START for x in range(0, 1022, 6) for y in range(0, 600, 6))
        u.tap(BACK)
        u.free()
    u.L.mu_env(7, 1, 1, 0)                                               # the module answers, the battery is charged: it starts
    u.tick(8)
    u.tap(TILE, 2)
    u.tick(3)
    assert u.started() == (1, 'DES')


def test_blocked_while_the_start_waits():
    u = disk(('DES',), designs=('DES',))
    u.free()
    u.L.mu_env(7, 1, 1, 0)
    u.tick(8, dt=4)
    u.L.mu_window(1)
    u.tap(TILE, 1)
    assert u.g(GO) == 1
    u.d.set_batt(3)
    u.tick(400)
    assert u.started()[0] == 0 and u.g(GO) == -1 and '50 %' in u.msg()


def test_module_state_from_the_polls_only(ui):
    for seen, fails, now, want in ((0, 0, 5000, 0), (0, 7, 40000, 0), (0, 8, 29000, 0), (0, 8, 30001, 2), (1, 0, 5000, 1),
                                   (1, 3, 40000, 0), (1, 8, 40000, 2), (1, 0xffff, 40000, 2)):
        ui.L.mu_env(9, 1, seen, fails)
        assert ui.L.mu_seen(now) == want, (seen, fails, now)


def test_progress_of_a_start():
    u = disk(('AAA', 'DES'), designs=('DES',))
    u.free()
    u.L.mu_env(7, 1, 1, 0)
    u.L.l3a_esp_up_at(4000)                                              # the module answers 4 s after power-on
    n0 = u.g(PROG_N)
    u.tap(TILE, 2)
    u.tick(3)
    assert u.started() == (1, 'DES') and u.d.jumped() is not None
    v = [u.L.mu_progress(i) for i in range(n0, u.g(PROG_N))]
    assert all(x >> 28 == 3 for x in v)                                  # always on its own tile
    modes = [x >> 24 & 15 for x in v]
    assert [m for i, m in enumerate(modes) if not i or modes[i - 1] != m] == [P_GO, P_WAIT, P_LOAD, P_LOADING, P_GO]
    secs = [x >> 16 & 255 for x in v if x >> 24 & 15 == P_WAIT]
    assert secs == sorted(secs, reverse=True) and len(secs) == len(set(secs)) and 0 < secs[-1] <= 30
    assert [x & 0xffff for x in v if x >> 24 & 15 == P_LOAD] == list(range(0, 1001, 100))


def test_progress_draws_only_a_new_number(ui):
    ui.L.mu_start_shown(b'AAA')
    n0 = ui.g(PRESENTS)
    for part in (450, 451, 459, 450):
        ui.L.mu_prog(P_LOAD, part, 0)
    assert ui.g(PRESENTS) == n0 + 1 and ui.g(PROG) == 450
    ui.L.mu_prog(P_LOAD, 460, 0)
    assert ui.g(PRESENTS) == n0 + 2
    ui.L.mu_start_shown(None)


# ---------------------------------------------------------------- the sources
def test_the_device_runs_this_loop():
    """loader.c run_menu calls the functions tested here, with the finger as it is now; the stock fonts and text are not touched."""
    src = open(os.path.join(SRC, 'loader.c'), encoding='utf-8').read()
    body = src[src.index('static void run_menu(void)'):src.index('/* ---- protocol ---- */')]
    assert 'menu_ui_tick(now, REG8(FW_TOUCH_DOWN), REG16(FW_TOUCH_CUR_X), REG16(FW_TOUCH_CUR_X + 2));' in body
    assert body.index('menu_ui_enter();') < body.index('for (;;)') < body.index('switch (menu_step(now)) {') < body.index('touch_poll();')
    host = open(os.path.join(HERE, '..', 'host', 'mdraw_host.c')).read()
    assert re.search(r'#define LDR_VERSION (0x\w+)', src).group(1) == re.search(r'#define LDR_VERSION (0x\w+)', host).group(1) == '0x03010000u'
    assert '#define PLUGIN_BUILD "mcpscope-ldr71"' in src and "#define LDR_B3 W4('7', '1', 0, 0)" in src
    code = ''.join(open(p, encoding='utf-8').read() for p in glob.glob(os.path.join(SRC, '*.c')))
    for s in ('FW_GFX_SET_FONT', 'FW_GFX_TEXT', 'FW_GFX_FONT_CUR', 'FW_FONT_', 'FW_GFX_FILL_RECT'):
        assert s not in code, s


def test_only_m_go_holds_the_module(ui):
    """2.6.0: a selected row (3 s) held the module polls and the Wi-Fi channel; now only an accepted start does."""
    p = ui.at(TILE, 1)
    ui.tick(3, 1, *p)
    assert ui.g(WAITING) == 0
    ui.L.mu_window(1)
    ui.up()
    assert ui.g(GO) == 1 and ui.g(WAITING) == 1


# ---------------------------------------------------------------- a failed start from the PC, the module keeps the power on
def pc_failed(ui):
    """APP_START from the PC in the running menu; the FPGA design does not load and the module keeps the key pressed."""
    ui.d.mod_cfg(K.M_PIN6, 1)                                            # a design holds the power: the release does not end the model
    ui.d.esp(A.E_FAIL_KEY)
    assert R.start(ui.d, 'DES')[0] == 0
    ui.tick(20)
    assert ui.started() == (0, '') and ui.d.key()['on'] == 1 and ui.d.key()['origin'] == K.KO_PC


@pytest.fixture
def held_pc():
    u = disk(('AAA', 'DES'), designs=('DES',))
    u.free()
    pc_failed(u)
    return u


def test_pc_start_failed_one_touch_powers_off(held_pc):
    u = held_pc
    assert u.L.mu_held().decode().startswith('The power button does not work') and u.L.mu_held_key() == b'Power off'
    n = u.d.mod(K.S_OP10 + 6)
    p = u.at(POWER_OFF)
    u.tick(3, 1, *p)
    assert u.d.mod(K.S_OP10 + 6) == n                                    # not before the finger is lifted
    u.tick(6)
    assert u.d.mod(K.S_OP10 + 6) == n + 1 and u.d.mod(K.S_KEY) == 0 and u.d.key()['on'] == 0
    u.tick(200)
    assert u.d.mod(K.S_OP10 + 6) == n + 1 and u.started()[0] == 0 and u.L.mu_held() == b''


def test_finger_down_when_the_held_line_appears_does_not_power_off():
    u = disk(('AAA', 'DES'), designs=('DES',))
    u.free()
    u.d.mod_cfg(K.M_PIN6, 1)
    u.d.esp(A.E_FAIL_KEY)
    p = (850, 36)                                                        # the place of the key
    u.tick(1, 1, *p)
    assert R.start(u.d, 'DES')[0] == 0
    n = u.d.mod(K.S_OP10 + 6)
    u.tick(20, 1, *p)
    assert u.L.mu_held_key() == b'Power off' and u.at(POWER_OFF) and u.L.mu_hit(*p) == POWER_OFF
    u.tick(20)
    assert u.d.mod(K.S_OP10 + 6) == n and u.d.key()['on'] == 1


@pytest.mark.parametrize('when', ['before', 'during'])
def test_power_off_touch_does_nothing_once_a_start_is_accepted(held_pc, when):
    """The PC repeats APP_START: accepted before the touch or while the finger is on the key. The start waits for the module window."""
    u = held_pc
    n, p = u.d.mod(K.S_OP10 + 6), u.at(POWER_OFF)
    u.d.esp(A.E_OK)
    if when == 'during':
        u.tick(2, 1, *p)
    assert R.start(u.d, 'DES')[0] == 0
    u.L.mu_window(1)
    u.tick(3, 1, *p)
    assert u.g(WAITING) == 1 and u.g(STARTING) == 3
    u.tick(6)
    assert u.d.mod(K.S_OP10 + 6) == n and u.d.key()['q'] == K.KQ_NONE and u.d.jumped() is None
    u.L.mu_window(0)
    u.tick(20)
    assert u.d.mod(K.S_OP10 + 6) == n and u.d.jumped() is not None


def test_retry_shows_the_tile_and_starts_once():
    """Start by touch fails with the key: the question; Retry held 2 s on the real menu: one more start, the tile shows it before."""
    u = disk(('AAA', 'DES'), designs=('DES',))
    u.free()
    u.d.mod_cfg(K.M_PIN6, 1)
    u.d.esp(A.E_FAIL_KEY)
    u.tap(TILE, 2)
    u.tick(100)                                                          # refused; the first second of the question
    assert u.started() == (1, 'DES') and u.g(PANEL) != 0 and u.d.key()['q'] == K.KQ_ASK
    p = u.at(RIGHT)
    u.d.esp(A.E_OK)
    for _ in range(140):
        u.L.mu_window(1)                                                 # the start waits: the view of that time can be seen
        u.tick(1, 1, *p)
    assert u.d.key()['q'] == K.KQ_RETRY and u.g(STARTING) == 3 and u.g(PANEL) == 0 and u.started()[0] == 1
    u.L.mu_window(0)
    u.tick(30, 1, *p)
    assert u.started() == (2, 'DES') and u.d.jumped() is not None


# ---------------------------------------------------------------- one look without a finger is not a release
def test_missing_look_during_a_long_press(ui):
    """The panel loses a resting finger for one look: no start, the hold goes on and opens the "i" panel at 800 ms."""
    p = ui.at(TILE, 1)
    for at in range(1, 51):                                              # looks 0...50: the last one is at 800 ms
        ui.tick(1, 1 if at not in (5, 20, 49) else 0, *p)
        assert ui.g(GO) == -1 and ui.started()[0] == 0 and ui.g(PANEL) == 0
    ui.tick(2, 1, *p)
    assert ui.g(PANEL) == 1 and ui.g(INFO) == 1
    ui.up()
    ui.free()
    assert ui.started()[0] == 0 and ui.g(PANEL) == 1


def test_missing_look_at_the_end_of_the_hold_opens_nothing(ui):
    """The look at 800 ms is without a finger: the panel opens only when the finger is seen again."""
    p = ui.at(TILE, 1)
    ui.tick(50, 1, *p)
    ui.tick(1)
    assert ui.g(PANEL) == 0 and ui.g(GO) == -1
    ui.tick(1, 1, *p)
    assert ui.g(PANEL) == 1 and ui.started()[0] == 0


def test_two_looks_closer_than_16_ms_are_no_release(ui):
    """Two looks may be one reading of the touch panel."""
    p = ui.at(TILE, 1)
    ui.tick(5, 1, *p)
    for _ in range(3):
        ui.tick(1)
        ui.tick(1, dt=15)
        assert ui.g(GO) == -1
        ui.tick(3, 1, *p)
    ui.tick(1)
    ui.tick(1, dt=19)
    assert ui.g(GO) == -1 and ui.started()[0] == 0
    ui.tick(1, dt=1)                                                     # 20 ms since the first look without a finger
    assert ui.g(GO) == 1
    ui.tick(20)
    assert ui.started() == (1, 'AAA')


@pytest.mark.parametrize('looks', [1, 2, 3])
def test_short_touch_starts_once(ui, looks):
    p = ui.at(TILE, 1)
    ui.tick(looks, 1, *p)
    ui.tick(30)
    assert ui.started() == (1, 'AAA')


def test_missing_look_and_another_place(ui):
    """The place of the last look with a finger counts: it came back on another tile, no start."""
    a, b = ui.at(TILE, 1), ui.at(TILE, 2)
    ui.tick(3, 1, *a)
    ui.tick(1, 0, *b)                                                    # the point of a look without a finger is not used
    ui.tick(1, 1, *a)
    ui.tick(1)
    ui.tick(1, 1, *b)
    ui.tick(30)
    assert ui.started()[0] == 0 and ui.g(PANEL) == 0


def test_missing_look_during_a_swipe():
    u = paged(20)
    for i, x in enumerate((700, 650, 600, 550, 500, 450)):
        u.tick(1, 1, x, 300)
        u.tick(1 if i in (1, 4) else 0)
        assert u.g(PAGE) == 0
    u.up()
    u.tick(20)
    assert u.g(PAGE) == 1 and u.started()[0] == 0                         # one page, although 80 px were passed before the gap


def test_missing_look_while_the_text_moves():
    u = disk(())
    text = b'\n\n'.join(b'Paragraph %d of a long description.' % i for i in range(60))
    u.d.mkdir('/apps/T')
    u.d.put('/apps/T/APP.BIN', R.FW)
    u.d.put('/apps/T/ABOUT.TXT', text)
    u.d.put('/apps/T/APP.INF', ('format=1\nname=T\ntext=t\nversion=1\nfirmware=APP.BIN\nabout=ABOUT.TXT\n' + A.sumline('APP.BIN', R.FW) +
                                A.sumline('ABOUT.TXT', text)).encode())
    u.d.restart()
    u.L.mu_enter()
    u.free()
    u.tap(CORNER, 1)
    u.free()
    x, y = u.at(ABOUT_HIT)
    u.tick(1, 1, x, y)
    u.tick(1, 1, x, y - 48)
    u.tick(1)
    assert u.g(ABOUT) == 2
    u.tick(1, 1, x, y - 96)
    assert u.g(ABOUT) == 4 and u.g(PANEL) == 1


def test_missing_look_on_power_off(held_pc):
    u = held_pc
    n, p = u.d.mod(K.S_OP10 + 6), u.at(POWER_OFF)
    for _ in range(3):
        u.tick(4, 1, *p)
        u.tick(1)
        assert u.d.key()['q'] == K.KQ_NONE
    u.tick(4, 1, *p)
    assert u.d.mod(K.S_OP10 + 6) == n and u.d.key()['on'] == 1
    u.tick(1, 1, p[0] - 200, p[1] + 200)                                  # left the key: no power off
    u.tick(20)
    assert u.d.mod(K.S_OP10 + 6) == n and u.d.key()['on'] == 1
    u.tap(POWER_OFF)
    u.tick(6)
    assert u.d.mod(K.S_OP10 + 6) == n + 1 and u.d.key()['on'] == 0
