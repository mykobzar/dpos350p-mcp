"""Screen texts and questions of loader 3.0.0: src/ldr_text.c and the panels of ldr_espq.c, ldr_appdel.c, ldr_key.c
on the real layout (src/ldr_ui.c). The touch rules themselves: test_update.py, test_l2b.py, test_rev3_ask.py, test_l4b_key.py."""
import ctypes
import os
import re
import sys

import pytest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fnui_shot as F  # noqa: E402
from conftest import M, base_image, dev, path  # noqa: F401,E402
from test_l2b import A, KINDS, acted, ask_del, ask_esp, esp_ready, put_cal, q, qstate, show, start  # noqa: F401,E402
from test_update import NEW, accept, put_new  # noqa: E402

SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'src')
LONG = 'WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW'                              # 31 of the widest letter
LONG_REAL = 'Universal Protocol Analyzer Pro'                         # the longest name of the design


def places():
    """LN_* of ldr_text.h and LQ_* of ldr_text.c, by number."""
    names = []
    for f, first in (('ldr_text.h', 'LN_NONE'), ('ldr_text.c', 'LQ_UPD_DONE')):
        t = open(os.path.join(SRC, f), encoding='utf-8').read()
        body = re.search(r'enum \{\s*' + first + r'.*?\};', re.sub(r'/\*.*?\*/', '', t, flags=re.S), re.S).group(0)
        names += [n for n in re.findall(r'\b(L[NQ]_\w+)', re.sub(r'=[^,]*', '', body)) if n not in ('LN_PLACES', 'LQ_COUNT')]
    return {n: i for i, n in enumerate(names)}


P = places()


def note(d, place, name='RADIO', design='FAST', a=0, b=0):
    d.L.hq_note(P[place], name.encode(), design.encode(), a, b)
    u = d.ui(1000)
    return u.get('msg'), u.get('kind')


# ------------------------------------------------------------------ sentences
def test_every_place_has_a_text_that_fits(dev):
    d = dev.d
    assert d.L.hq_places() == len(P)
    for n in P:
        s, kind = note(d, n, LONG_REAL, 'ABCDEFGHIJKLMNO', 50, 40)
        if n == 'LN_NONE':
            assert s is None
            continue
        assert s and kind in (0, 1, 2) and s[-1] in '.:' or n == 'LQ_DEL_DONE', n
        assert d.L.ui_unit_lines(0, s.encode()) <= 2, (n, s)
        assert all(32 <= ord(c) < 127 for c in s)
    d.L.hq_note_close()
    assert 'msg' not in d.ui(1000)


def test_factory_design_sentence_only_when_the_module_says_so(dev):
    assert note(dev.d, 'LN_FPGA_FAILED', a=1)[0] == 'RADIO did not start: the FPGA design FAST did not load. The factory design is back.'
    assert note(dev.d, 'LN_FPGA_FAILED', a=0)[0] == 'RADIO did not start: the FPGA design FAST did not load.'
    assert note(dev.d, 'LN_FPGA_FAILED', design='')[0] == 'RADIO did not start: the FPGA design did not load.'


def test_advice_off_and_on_only_with_a_working_power_button(dev):
    """ "_NB" places (the button does not work now) and the unknown design never send the person to the power button."""
    for n in P:
        s, _ = note(dev.d, n)
        if n.endswith('_NB') or n in ('LN_FPGA_UNKNOWN', 'LN_LOCK_NOT_CLEARED', 'LN_LOCK_PENDING', 'LN_KEY_HELD', 'LQ_UPD_DAMAGED'):
            assert 'off and on' not in s, n
        if n.endswith('_NB') or n == 'LN_LOCK_NOT_CLEARED':
            assert 'power button does not work' in s, n


def test_update_again_after_a_damaged_loader(dev):
    """The advice "send the update again" is true: the damaged loader file is replaced by a second update of the running loader."""
    put_new(dev)
    accept(dev)
    show(dev)
    dev.run(100)
    other = M.make_image(30000, seed=9)
    dev.d.put(M.LDR_NEW, other[:-4] + b'\0\0\0\0')               # behind the loader: what is copied is not what was shown
    assert dev.run(2100, 1, M.OK_XY) == 1
    dev.run(32)
    assert dev.stat()['state'] == M.UPD_FAIL_COPY and dev.loader() != NEW
    assert dev.d.ui(dev.now)['msg'] == ('Loader update failed, the loader is damaged. Do not power off: send the update again from the PC.')
    put_new(dev)
    accept(dev)                                                   # at once: no 60 s pause after a failure
    show(dev)
    dev.run(100)
    assert dev.run(2100, 1, M.OK_XY) == 1
    dev.run(32)
    assert dev.stat()['state'] == M.UPD_DONE and dev.loader() == NEW
    assert dev.d.ui(dev.now)['msg'] == 'Loader updated. Turn the instrument off and on to use it.'


# ------------------------------------------------------------------ keys on the real layout
def every_question(q, kind):
    if kind == 'key':
        q.d.L.l4b_key_set(2, b'MCP', b'FAST', b'x', 1)
    elif kind == 'upd':
        put_new(q)
        accept(q)
    else:
        start(q, kind)
    show(q)


ALL = ['upd', 'esp', 'del', 'key']


@pytest.mark.parametrize('kind', ALL)
def test_only_two_keys_answer(q, kind):
    """Every second point of the screen: the hold key is one rectangle at the right, the safe key one at the left, nothing else answers."""
    every_question(q, kind)
    d, t = q.d, q.now
    l, r = d.key_box(t, M.K_LEFT), d.key_box(t, M.K_RIGHT)
    assert l[2] < r[0] and l[1::2] == r[1::2] and l[3] - l[1] == r[3] - r[1] == 64
    for y in range(0, 600, 4):
        for x in range(0, 1022, 6):
            k = d.hit(t, x, y)
            want = M.K_LEFT if l[0] <= x < l[2] and l[1] <= y < l[3] else M.K_RIGHT if r[0] <= x < r[2] and r[1] <= y < r[3] else 0
            assert k == want, (x, y)


@pytest.mark.parametrize('kind', ALL)
def test_missing_key_report_never_answers(q, kind):
    """ldr_q_tick without ldr_q_key before it (or a key given once and not again): the finger counts as outside the keys."""
    every_question(q, kind)
    n0 = q.d.ui(q.now)
    for given in (0, 1):
        for _ in range(200):
            q.now += 16
            assert q.d.L.hq_raw_tick(q.now, 1, given and _ == 0) == 0
        q.now += 16
        q.d.L.hq_raw_tick(q.now, 0, 0)
    u = q.d.ui(q.now)
    assert u['title'] == n0['title'] and u['hold'] == 0


@pytest.mark.parametrize('kind', ALL)
def test_hold_and_safe_touch_shown(q, kind):
    every_question(q, kind)
    assert q.d.ui(q.now)['dead'] == 0 and q.d.ui(q.now)['hold'] == 0
    q.run(1000, 1, M.OK_XY)
    assert 450 <= q.d.ui(q.now)['hold'] <= 500
    q.run(32)
    assert q.d.ui(q.now)['hold'] == 0
    q.tap(M.OK_XY, 300)                                           # a short touch of the action does nothing
    assert q.d.ui(q.now)['q'] == 1 and 'right' in q.d.ui(q.now)


# ------------------------------------------------------------------ versions, held line, battery
def test_build_string_only_with_equal_numbers(dev):
    dev.d.set_self(0x03000000, 'mcpscope-ldr70')
    for ver, build, now, new in ((0x03000001, 'mcpscope-ldr71', 'Now: 3.0.0', 'New: 3.0.1'),
                                 (0x03000000, 'mcpscope-ldr7x', 'Now: 3.0.0   mcpscope-ldr70', 'New: 3.0.0   mcpscope-ldr7x'),
                                 (None, None, 'Now: 3.0.0', 'New: Not known, an old loader')):
        put_new(dev, M.make_image(20000, ver, build, seed=3, desc=ver is not None))
        accept(dev)
        show(dev)
        u = dev.d.ui(dev.now)
        assert (u['row0'], u['row1']) == (now, new)
        dev.tap(M.NO_XY)
        dev.run(61000)


def test_held_line_and_empty_battery(q):
    d = q.d
    d.L.l4b_key_set(1, b'MCP', b'', b'x', 1)
    lines = [d.ui(q.now)['held']]
    d.L.hq_lowbatt_key(1)
    lines.append(d.ui(q.now)['held'])
    assert lines[1].startswith('Battery empty. ') and d.ui(q.now)['heldkey'] == 'Power off'
    d.L.hq_lowbatt_key(0)
    for s in lines:
        assert d.L.ui_unit_lines(1, s.encode()) <= 2, s
    start(q, 'del')                                               # beside a question the line has no key
    show(q)
    u = d.ui(q.now)
    assert u['held'] == lines[0] and 'heldkey' not in u and u['left'] == 'Cancel'


def test_failed_start_sentence_not_beside_its_question(q):
    """The question or the line says it: the refusal text of the same start is not shown with them; a later message is."""
    q.d.L.hq_note(P['LN_FPGA_FAILED'], b'MCP', b'FAST', 0, 0)
    q.d.L.l4b_key_set(1, b'MCP', b'', b'x', 1)
    assert 'msg' not in q.d.ui(q.now)
    q.d.L.hq_note(P['LN_KEY_HELD'], b'Standard', b'', 0, 0)
    assert q.d.ui(q.now)['msg'].startswith('Standard did not start: the module keeps the power on.')


# ------------------------------------------------------------------ tiles
def blocked(d, state=0, flags=0, designs=0, st=0, name='RADIO', absent=0, batt=8):
    b = ctypes.create_string_buffer(400)
    d.L.hq_blocked(state, flags, designs, st, name.encode(), b'DIR', absent, batt, b, 400)
    r = b.value.decode().split('\n')
    return (r[0], r[1], int(r[2])) if len(r) == 3 else None


def test_blocked_tiles(dev):
    d = dev.d
    I = 'Install the app again from the PC.'
    for kw, want in (
            (dict(), None), (dict(batt=0), None), (dict(designs=1), None), (dict(designs=1, batt=5), None), (dict(flags=16, batt=2), None),
            (dict(designs=1, batt=0xFF), None),                    # not measured: the start itself decides
            (dict(state=2), ('Damaged', 'RADIO is damaged. Install it again from the PC.', 2)),
            (dict(state=1, name=''), ('Not fully installed', 'DIR is not fully installed. Install it again from the PC.', 2)),
            (dict(designs=2, st=1), ('FPGA design missing', 'The FPGA design of RADIO is missing. ' + I, 2)),
            (dict(designs=1, st=3), ('FPGA design damaged', 'The FPGA design of RADIO is damaged. ' + I, 2)),
            (dict(designs=1, absent=1, batt=1), ('Needs the module', 'RADIO needs the module, and the module does not answer.', 1)),
            (dict(absent=1), None),
            (dict(designs=1, batt=4), ('Battery under 50 %', 'RADIO needs battery 50 %, it is at 40 %. Charge the instrument.', 1)),
            (dict(flags=16, batt=1), ('Battery under 20 %', 'RADIO needs battery 20 %, it is at 10 %. Charge the instrument.', 1))):
        assert blocked(d, **kw) == want, kw
        assert want is None or d.L.ui_unit_lines(4, want[0].encode()) == 1
