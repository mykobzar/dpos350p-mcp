"""PC tests of the app "Service": screens and their buttons, failures, USB commands.

Taps are given at the places the pictures of the screens show (key row from y 536, seven keys, pitch 144; six keys, pitch 168, without Recovery), not taken
from the code under test.  Levels 2, 3 and 4 run the same tests; what Restore
and Recovery add is in test_level4.py.  The library is built here: sv_app.c, sv_cmd.c, service_ui.c, calfile.c, the style kit and the
core's proto.c and lib.c (as build.py takes them) over the fake flash, disk and checks of stub.c."""
import ctypes as C
import glob
import hashlib
import json
import os
import struct
import subprocess
import sys
import zlib

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
APP = os.path.dirname(HERE)
REPO = os.path.abspath(os.path.join(APP, '../../../..'))
sys.path.insert(0, os.path.join(REPO, 'host'))
sys.path[:0] = [HERE, APP]
import build as B  # noqa: E402
from dposlib import client, proto as P  # noqa: E402
from svlib import once  # noqa: E402

INFO, CHECK, TEST, BACKUP, CAL, RECOVERY, EXIT = range(7)
BK_HOME, BK_SAVE, BK_SAVED, BK_NOSPACE, BK_WAIT, BK_COPY, BK_OK, BK_WARN, BK_LOWBATT, BK_SAME, BK_SAVED_BAD, BK_FAILED, BK_LOST = range(13)
CL_HOME, CL_SAVED, CL_SAME, CL_ERROR = 0, 1, 2, 12
TS_INTRO, TS_COLOUR, TS_TOUCH, TS_DONE = range(4)
RS_NONE, RS_RUN, RS_OK, RS_FAIL, RS_ABSENT = range(5)
SVE_DISK, SVE_FILE, SVE_FULL, SVE_CHIP, SVE_SPACE, SVE_SMALL, SVE_UNSTABLE = range(1, 8)
CK_DISK, CK_WIFI = 2, 5
SV_INFO, SV_REPORT, SV_RESULT = 0x0F30, 0x0F31, 0x0F32
AREA, AREA_LEN = 0x1EB000, 0x15000                             # the calibration area of the fake flash

SAVE_DEV, COPY_PC, CAL_SAVE, CAL_RESTORE = (256, 196), (765, 196), (256, 196), (765, 196)
START, TEST_SCREEN, TEST_TOUCH, REPEAT, DONE = (877, 450), (256, 258), (765, 258), (877, 418), (877, 482)


def key_at(level, page):
    if level < 4:
        return (4 + 168 * (page - (page > RECOVERY)) + 70, 566) if level > 1 else (4 + 200 * [0, 1, 1, 2, 3, 0, 4][page] + 70, 566)
    return (4 + 144 * page + 66, 566)


class Knobs(C.Structure):
    _fields_ = [(n, C.c_int) for n in ('nor_open_rc', 'nor_bytes', 'silent', 'flaky_addr', 'bad_addr', 'same', 'begin_rc',
                                       'step_rc', 'steps', 'check_steps', 'stock')] + \
               [('ck_res', C.c_int * 6), ('fw_found', C.c_int), ('fw_sum', C.c_uint32 * 9), ('wifi', C.c_char * 33)]


class Seen(C.Structure):
    _fields_ = [('saves', C.c_int), ('aborts', C.c_int), ('ck_aborts', C.c_int), ('last_kind', C.c_int), ('part_n', C.c_uint32),
                ('note', C.c_char * 640), ('head', C.c_uint8 * 512)]


def lib(level, tmp_path_factory):
    return once(tmp_path_factory, 'level%d' % level, lambda d: build_lib(level, d))


def build_lib(level, d):
    """The library of one level"""
    core = d / 'core'
    core.mkdir()
    for f in ('hw.h', 'proto.h', 'proto.c', 'lib.c', 'bootinfo.h', 'bootinfo_abi.h', 'font.h'):
        (core / f).write_bytes(B.core_file('core/' + f))
    src = [os.path.join(APP, 'src', f) for f in ('sv_app.c', 'sv_cmd.c', 'service_ui.c', 'calfile.c')]
    src += [str(core / 'proto.c'), str(core / 'lib.c'), os.path.join(HERE, 'stub.c')]
    src += sorted(glob.glob(os.path.join(APP, 'fnui/src/*.c')) + glob.glob(os.path.join(APP, 'fnui/fonts/*.c')))
    so = d / 'sv.so'
    cmd = ['gcc', '-shared', '-fPIC', '-O1', '-std=gnu11', '-fno-builtin', '-w', '-Wl,-Bsymbolic', '-Wl,-z,defs', '-DFN_LEVEL=3',
           '-DSV_LEVEL=%d' % level, '-I', str(core), '-I', os.path.join(APP, 'src'), '-I', os.path.join(APP, 'fnui/include'),
           '-I', os.path.join(APP, 'fnui/fonts'), '-o', str(so)] + src
    subprocess.run(cmd, check=True)
    return so


class App:
    def __init__(self, path, tmp, level):
        self.level = level
        copy = tmp / 'sv.so'                                   # static state: one copy of the library per test
        copy.write_bytes(open(path, 'rb').read())
        self.l = C.CDLL(str(copy))
        self.l.t_knobs.restype = C.POINTER(Knobs)
        self.l.t_seen.restype = C.POINTER(Seen)
        self.l.t_flash.restype = C.POINTER(C.c_uint8)
        for n in ('t_info', 't_check_value', 't_last_full', 't_last_cal', 't_note', 't_why'):
            getattr(self.l, n).restype = C.c_char_p
        self.l.t_send.restype = C.c_uint32
        self.l.t_reset()
        self.k = self.l.t_knobs().contents
        self.seen = self.l.t_seen().contents
        self.draw_problems = set()

    def start(self):
        self.l.t_start()
        self.run(60)
        return self

    def run(self, n=40, ms=20):
        for _ in range(n):
            self.l.t_step(ms)

    def draw(self):
        r = self.l.t_draw()
        if r:
            self.draw_problems.add((self.page, self.step, r))

    def tap(self, xy, settle=60):
        self.l.t_touch(1, *xy)
        self.run(3)
        self.draw()
        self.l.t_touch(0, *xy)
        self.run(1)
        self.draw()
        self.run(settle)
        self.draw()

    page = property(lambda s: s.l.t_page())
    step = property(lambda s: s.l.t_state())
    err = property(lambda s: s.l.t_err())

    def key(self, page):
        return key_at(self.level, page)

    def flash(self, n=0x200000):
        return C.string_at(self.l.t_flash(), n)

    def info(self, i):
        return self.l.t_info(i).decode()

    def goto(self, page):
        self.tap(self.key(page))
        assert self.page == page

    def send(self, cmd, payload=b'', seq=1):
        """One request through proto.c -> (status, payload)"""
        req = P.encode(cmd, seq, payload, ver=2)
        buf = C.create_string_buffer(70000)
        n = self.l.t_send(req, len(req), buf)
        f = P.Parser().feed(buf.raw[:n])
        assert len(f) == 1 and f[0].crc_ok, f
        return f[0].status, f[0].payload


@pytest.fixture(params=[2, 3, 4])
def app(request, tmp_path_factory, tmp_path):
    a = App(lib(request.param, tmp_path_factory), tmp_path, request.param)
    yield a
    assert not a.draw_problems, 'update differs from frame / overflow / fallback: %r' % a.draw_problems


# ---- screens and buttons ----

def test_start_shows_device_info(app):
    app.start()
    app.draw()
    assert app.page == INFO
    assert [app.info(i) for i in range(7)] == ['Unknown version', 'OK', '2.6.0', 'Winbond W25Q16JV (EF 40 15)', '2 MB',
                                               'No', '0.15.0']


def test_known_firmware_and_no_module(app):
    app.k.fw_sum[:] = (0x0402a718, 0x8dadad9d, 0x94663b37, 0xd0b124e8, 0xf83ef422, 0xf3a90d99, 0xb08595bf, 0x59c15a71, 0xc259b954)
    app.k.ck_res[CK_WIFI] = RS_ABSENT
    app.k.wifi = b''
    app.start()
    assert app.info(0) == '2025-06-19' and app.info(6) == 'Not installed'


@pytest.mark.parametrize('page', [INFO, CHECK, TEST, BACKUP, CAL])
def test_every_key_from_every_page(app, page):
    app.start()
    for other in (INFO, CHECK, TEST, BACKUP, CAL):
        app.goto(page)
        app.goto(other)
        assert app.step == 0


# ids of service_ui.h; what each level may light on the start pages
SVB_KEY0, SVB_CAL_RESTORE, SVB_HOLD_RECOVERY = 1, 12, 28


@pytest.mark.parametrize('level', [1, 2, 3, 4])
def test_what_a_level_does_not_have_cannot_be_pressed(level, tmp_path_factory, tmp_path):
    """No place of any start page lights the button of a function that this level does not have; the others are all there."""
    a = App(lib(level, tmp_path_factory), tmp_path, level)
    if level >= 3:
        a.l.t_file(0, b'CAL001.BIN', 0, 0, 0, 0)
    a.start()
    pages = [INFO, CHECK] + [TEST] * (level >= 2) + [BACKUP, CAL] + [RECOVERY] * (level >= 4)
    seen = set()
    for page in pages:
        a.goto(page)
        lit = set()
        for y in range(70, 600, 58):
            for x in range(8, 1020, 40):
                a.l.t_touch(1, x, y)
                a.run(2)
                lit.add(a.l.t_press())
                a.l.t_touch(1, 10, 10)                           # slide off: nothing is started
                a.run(1)
                a.l.t_touch(0, 10, 10)
                a.run(1)
        assert {b - SVB_KEY0 for b in lit if SVB_KEY0 <= b < SVB_KEY0 + 7} == {*pages, EXIT}
        assert (a.page, a.step) == (page, 0)
        seen |= lit
    assert (SVB_CAL_RESTORE in seen) == (level >= 3) and (SVB_HOLD_RECOVERY in seen) == (level >= 4)
    assert not a.l.t_recoveries() and not a.draw_problems


def test_button_fires_on_release_inside_only(app):
    app.start()
    app.l.t_touch(1, *app.key(CHECK))
    app.run(3)
    assert app.page == INFO and app.l.t_press()                  # lit, not yet acted
    app.l.t_touch(1, *app.key(BACKUP))                               # slid off
    app.run(3)
    app.l.t_touch(0, *app.key(BACKUP))
    app.run(3)
    assert app.page == INFO
    app.l.t_touch(1, *app.key(CHECK))
    app.run(3)
    app.l.t_touch(0, *app.key(CHECK))
    app.run(3)
    assert app.page == CHECK


def test_exit_stock_restarts(app):
    app.start()
    app.tap(app.key(EXIT))
    assert app.l.t_restarts() == 1


def test_exit_other_design_asks_to_switch_off(app):
    app.k.stock = 0
    app.start()
    app.tap(app.key(EXIT))
    assert app.l.t_restarts() == 0 and app.page == EXIT


# ---- check all ----

def test_check_all_start_stop_repeat(app):
    app.k.check_steps = 30
    app.start()
    app.goto(CHECK)
    app.tap(START, settle=5)
    assert app.l.t_check_rs(0) == RS_RUN
    app.tap(START)                                               # Stop
    assert app.l.t_done_checks() == 0 and app.l.t_check_rs(0) == RS_NONE and app.seen.ck_aborts
    app.tap(START, settle=600)
    assert app.l.t_done_checks() == 7
    assert [app.l.t_check_rs(i) for i in range(7)] == [RS_OK] * 7
    assert app.l.t_check_value(5) == b'3.92 V'
    app.tap(START, settle=600)                                   # Repeat
    assert app.l.t_done_checks() == 7


@pytest.mark.parametrize('mv,res', [(2999, 'fail'), (3000, 'ok'), (4383, 'ok'), (4500, 'ok'), (4501, 'fail')])
def test_battery_limits(app, mv, res):                        # 4383 mV: the full battery of the test unit
    app.start()
    app.l.t_batt(100, mv)
    app.goto(CHECK)
    app.tap(START, settle=300)
    app.l.t_link()
    st, p = app.send(SV_REPORT)
    assert st == 0
    assert [c['result'] for c in json.loads(p)['checks'] if c['name'] == 'Battery'] == [res]


def test_check_all_failures_and_leaving(app):
    app.k.ck_res[CK_DISK] = RS_FAIL
    app.k.ck_res[CK_WIFI] = RS_ABSENT
    app.k.wifi = b''
    app.start()
    app.goto(CHECK)
    app.l.t_batt(10, 2800)
    app.tap(START, settle=300)
    assert [app.l.t_check_rs(i) for i in range(7)] == [RS_OK, RS_OK, RS_FAIL, RS_OK, RS_OK, RS_FAIL, RS_ABSENT]
    app.k.check_steps = 30
    app.tap(START, settle=5)
    app.goto(INFO)                                               # leaving drops the running check
    assert app.l.t_done_checks() == 0 and app.seen.ck_aborts


# ---- backup to the disk ----

def test_save_to_device(app):
    app.start()
    app.goto(BACKUP)
    app.tap(SAVE_DEV, settle=300)
    assert app.step == BK_SAVED, (app.step, app.err)
    assert app.seen.saves == 1 and app.seen.part_n == 0x200000 and app.seen.last_kind == 0
    assert app.l.t_last_full() == b'FLASH003.BIN'
    assert b'Winbond W25Q16JV' in app.seen.note and b'WARNING' not in app.seen.note
    app.goto(BACKUP)                                             # the key returns to the page's start
    assert app.step == BK_HOME


def test_keys_do_not_act_while_saving(app):
    app.k.steps = 200
    app.start()
    app.goto(BACKUP)
    app.tap(SAVE_DEV, settle=40)
    assert app.step == BK_SAVE
    app.tap(app.key(INFO), settle=1)
    assert (app.page, app.step) == (BACKUP, BK_SAVE)


@pytest.mark.parametrize('field,rc,step,err', [('begin_rc', -3, BK_NOSPACE, SVE_SPACE), ('begin_rc', -1, BK_FAILED, SVE_DISK),
                                               ('step_rc', -5, BK_FAILED, SVE_FILE), ('begin_rc', -6, BK_FAILED, SVE_FULL),
                                               ('step_rc', -2, BK_FAILED, SVE_DISK)])
def test_save_failures(app, field, rc, step, err):
    setattr(app.k, field, rc)
    app.start()
    app.goto(BACKUP)
    app.tap(SAVE_DEV, settle=300)
    assert (app.step, app.err) == (step, err)
    assert app.seen.saves == 0 and app.seen.aborts
    app.goto(INFO)                                               # the app stays usable


def test_same_copy_is_not_saved_again(app):
    app.k.same = 1
    app.start()
    app.goto(BACKUP)
    app.tap(SAVE_DEV, settle=300)
    assert app.step == BK_SAME and app.seen.saves == 0


@pytest.mark.parametrize('knob', ['flaky_addr', 'bad_addr'])
def test_doubtful_reads_are_kept_and_marked(app, knob):
    setattr(app.k, knob, 0x12345)
    app.start()
    app.goto(BACKUP)
    app.tap(SAVE_DEV, settle=300)
    assert app.step == BK_SAVED_BAD and app.seen.saves == 1
    assert b'WARNING' in app.seen.note


def test_silent_chip(app):
    app.k.silent = 1
    app.start()
    assert app.info(3) == 'No answer'
    app.goto(BACKUP)
    app.tap(SAVE_DEV, settle=300)
    assert (app.step, app.err) == (BK_FAILED, SVE_CHIP) and app.seen.saves == 0


def test_flash_bus_never_free(app):
    app.k.nor_open_rc = -2
    app.start()
    app.goto(BACKUP)
    app.tap(SAVE_DEV)
    app.run(400, ms=100)
    assert (app.step, app.err) == (BK_FAILED, SVE_CHIP)


# ---- calibration ----

def test_calibration_save(app):
    app.start()
    app.goto(CAL)
    app.tap(CAL_SAVE, settle=300)
    assert app.step == CL_SAVED and app.seen.last_kind == 1 and app.seen.part_n == 512 + AREA_LEN
    head = bytes(app.seen.head)
    assert head[:8] == b'DPOSCAL1' and struct.unpack_from('<4I', head, 16) == (1, 2, 3, 4)
    assert head[32:35] == bytes((0xef, 0x40, 0x15))
    assert head[80:112] == hashlib.sha256(app.flash()[AREA:AREA + AREA_LEN]).digest()
    assert struct.unpack_from('<I', head, 508)[0] == zlib.crc32(head[:508])
    assert app.l.t_last_cal() == b'CAL003.BIN'


@pytest.mark.parametrize('knob,value,err', [('flaky_addr', 0x1F0000, SVE_UNSTABLE), ('nor_bytes', 0x100000, SVE_SMALL),
                                            ('begin_rc', -3, SVE_SPACE), ('silent', 1, SVE_CHIP)])
def test_calibration_failures(app, knob, value, err):
    setattr(app.k, knob, value)
    app.start()
    app.goto(CAL)
    app.tap(CAL_SAVE, settle=300)
    assert (app.step, app.err) == (CL_ERROR, err) and app.seen.saves == 0


def test_calibration_same(app):
    app.k.same = 1
    app.start()
    app.goto(CAL)
    app.tap(CAL_SAVE, settle=300)
    assert app.step == CL_SAME and app.seen.saves == 0


# ---- screen test ----

def test_colour_test_cycles_and_returns(app):
    app.start()
    app.goto(TEST)
    app.tap(TEST_SCREEN)
    seen = []
    while app.step == TS_COLOUR and len(seen) < 10:
        seen.append(app.l.t_colour())
        app.tap((500, 300))
    assert seen == [0xF800, 0x07E0, 0x001F, 0xFFFF, 0x0000] and app.step == TS_INTRO


def test_touch_test_idle_end_repeat_done(app):
    app.start()
    app.goto(TEST)
    app.tap(TEST_TOUCH, settle=0)
    assert app.step == TS_TOUCH
    app.l.t_touch(1, 10, 10)
    app.run(5)
    app.l.t_touch(0, 10, 10)
    app.run(98, ms=100)
    assert app.step == TS_TOUCH                                  # 9.8 s without a touch
    app.run(3, ms=100)
    assert app.step == TS_DONE and app.l.t_touched(0, 0) and not app.l.t_touched(9, 16)
    app.tap(REPEAT, settle=0)
    assert app.step == TS_TOUCH and not app.l.t_touched(0, 0)
    app.run(120, ms=100)
    app.tap(DONE)
    assert app.step == TS_INTRO


def test_touch_test_ends_when_all_cells_are_filled(app):
    app.start()
    app.goto(TEST)
    app.tap(TEST_TOUCH, settle=0)
    for r in range(10):
        for q in range(17):
            app.l.t_touch(1, 30 + 60 * q if q < 16 else 1000, min(30 + 60 * r, 590))
            app.run(1)
    assert app.step == TS_DONE
    app.l.t_touch(0, 500, 590)                                   # the lifting finger presses nothing
    app.run(3)
    assert (app.page, app.step) == (TEST, TS_DONE)


# ---- copy to the PC ----

def read_all(app, size=0x200000, chunk=65536):
    out = bytearray()
    for a in range(0, size, chunk):
        st, p = app.send(P.NOR_READ, struct.pack('<II', a, min(chunk, size - a)), seq=a // chunk + 1)
        assert st == 0, st
        out += p
    return bytes(out)


def start_copy(app):
    app.start()
    app.goto(BACKUP)
    assert not app.l.t_usb_wanted()
    app.tap(COPY_PC)
    assert app.step == BK_WAIT and app.l.t_usb_wanted()
    app.l.t_link()
    app.l.t_usb(1)
    app.run(3)


def test_copy_to_pc(app):
    start_copy(app)
    assert read_all(app) == app.flash()
    app.run(3)
    app.draw()
    assert app.step == BK_COPY and app.l.t_pass() == 1 and app.l.t_copied() == 2048 and app.l.t_usb_chip()
    assert read_all(app) == app.flash()
    assert app.l.t_pass() == 2
    assert app.send(SV_RESULT, b'\0', seq=500) == (0, b'')
    app.run(3)
    app.draw()
    assert app.step == BK_OK and app.l.t_usb_wanted()
    app.goto(INFO)
    assert not app.l.t_usb_wanted()                              # off after leaving


def test_result_with_errors(app):
    start_copy(app)
    read_all(app, 65536)
    assert app.send(SV_RESULT, b'\1', seq=2)[0] == 0
    app.run(2)
    assert app.step == BK_WARN


def test_usb_disconnected_in_the_middle_and_back(app):
    start_copy(app)
    read_all(app, 0x80000)
    app.l.t_usb(0)
    app.run(3)
    app.draw()
    assert app.step == BK_LOST
    app.l.t_usb(1)
    read_all(app, 0x10000)
    assert app.step == BK_COPY


@pytest.mark.parametrize('pct', [19, 0])
def test_low_battery_keeps_usb_off(app, pct):
    app.start()
    app.goto(BACKUP)
    app.l.t_batt(pct, 3300)
    app.tap(COPY_PC)
    assert app.step == BK_LOWBATT and not app.l.t_usb_wanted()


def test_battery_falls_during_copy(app):
    start_copy(app)
    read_all(app, 0x20000)
    app.l.t_batt(19, 3500)
    app.run(3)
    app.draw()
    assert app.step == BK_LOWBATT and not app.l.t_usb_wanted()
    assert app.send(P.NOR_READ, struct.pack('<II', 0, 16), seq=900)[0] == P.E_STATE


def test_client_library_reads_the_flash(app):
    """host/dposlib client.nor_read, as the PC side uses it, against this code."""
    start_copy(app)

    class Link:
        def __init__(s):
            s.q = bytearray()

        def write(s, b):
            buf = C.create_string_buffer(70000)
            n = app.l.t_send(bytes(b), len(b), buf)
            s.q += buf.raw[:n]

        def read(s, timeout):
            r, s.q = bytes(s.q), bytearray()
            return r

        def close(s):
            pass
    d = client.Dpos(Link())
    info = d.get_info()
    assert info.caps == 1 << 15 and info.max_resp_payload == 65536 and info.plugin_build.startswith(b'SERVICE')
    assert d.nor_read(0x1000, 200000) == app.flash()[0x1000:0x1000 + 200000]


def test_commands_only_these(app):
    start_copy(app)
    for seq, cmd in enumerate((P.MEM_READ, P.MEM_WRITE, P.FILE_READ, P.FILE_WRITE, P.REBOOT, P.USB_MODE, P.GET_STATUS, 0x0F50)):
        assert app.send(cmd, b'\0' * 8, seq=seq + 10)[0] == P.E_UNKNOWN_CMD, hex(cmd)
    assert app.send(P.PING, b'abc') == (0, b'abc')


@pytest.mark.parametrize('payload,status', [(struct.pack('<II', 0, 0), P.E_RANGE), (struct.pack('<II', 0, 65537), P.E_RANGE),
                                            (struct.pack('<II', 0x200000, 1), P.E_RANGE),
                                            (struct.pack('<II', 0x1FFFFF, 2), P.E_RANGE),
                                            (struct.pack('<II', 0xFFFFFFFF, 16), P.E_RANGE), (b'\0' * 4, P.E_BAD_LEN)])
def test_nor_read_limits(app, payload, status):
    start_copy(app)
    assert app.send(P.NOR_READ, payload)[0] == status


def test_nor_read_and_result_only_on_the_copy_screen(app):
    app.start()
    app.l.t_link()
    assert app.send(P.NOR_READ, struct.pack('<II', 0, 16))[0] == P.E_STATE
    assert app.send(SV_RESULT, b'\0', seq=2)[0] == P.E_STATE
    assert app.send(SV_RESULT, b'\2', seq=3)[0] == P.E_BAD_ARG


def test_info_and_report_have_no_serial_number(app):
    app.start()
    app.goto(CHECK)
    app.tap(START, settle=300)
    app.l.t_link()
    st, p = app.send(SV_INFO)
    info = json.loads(p)
    assert st == 0 and info['flash']['jedec'] == 'ef4015' and info['flash']['bytes'] == 0x200000 and info['wifi'] == '0.15.0'
    st, p = app.send(SV_REPORT, seq=2)
    rep = json.loads(p)
    assert [c['name'] for c in rep['checks']] == ['Firmware', 'Calibration', 'Internal disk', 'Memory', 'FPGA', 'Battery',
                                                  'Wi-Fi module']
    assert {c['result'] for c in rep['checks']} == {'ok'}
    assert rep['checks'][0]['detail'] == 'why ?x?'                # quotes are filtered out of free text
    for text in (json.dumps(info), json.dumps(rep)):
        for sid in ('00000001', '00000003', 'sid', 'serial'):
            assert sid not in text.lower()


def test_report_before_any_check(app):
    app.start()
    app.l.t_link()
    rep = json.loads(app.send(SV_REPORT)[1])
    assert {c['result'] for c in rep['checks']} == {'not_run'}


# ---- the real PC program against the real command code ----

def pc_link(app):
    class Link:
        def __init__(s):
            s.q = bytearray()

        def write(s, b):
            buf = C.create_string_buffer(70000)
            n = app.l.t_send(bytes(b), len(b), buf)
            s.q += buf.raw[:n]
            app.run(1)

        def read(s, timeout):
            r, s.q = bytes(s.q), bytearray()
            return r

        def close(s):
            pass
    return client.Dpos(Link())


def test_pc_program_save_and_report(app, tmp_path):
    sys.path.insert(0, os.path.join(APP, '..', 'pc'))
    import service_backup as SB
    app.k.fw_sum[:] = (0x0402a718, 0x8dadad9d, 0x94663b37, 0xd0b124e8, 0xf83ef422, 0xf3a90d99, 0xb08595bf, 0x59c15a71, 0xc259b954)
    start_copy(app)
    d = pc_link(app)
    rc, path = SB.save(d, str(tmp_path / 'out'))
    assert rc == 0
    with open(path, 'rb') as f:
        assert f.read() == app.flash()
    text = open(path[:-4] + '.txt').read()
    assert 'Winbond W25Q16JV (EF 40 15)' in text and 'Firmware: 2025-06-19, check OK' in text
    app.run(3)
    app.draw()
    assert app.step == BK_OK and app.l.t_pass() == 2
    report = open(SB.report(d, str(tmp_path / 'report.txt'))).read()
    assert 'Loader: 2.6.0' in report and 'Wi-Fi module: 0.15.0' in report and report.count(': not run') == 7


# ---- the first read of the flash (seen on the test unit: "Not readable" although the flash reads well) ----

@pytest.mark.parametrize('late', [0, 1])
@pytest.mark.parametrize('dt', [0, 1])
def test_a_taken_bus_is_waited_for(app, late, dt):
    """At the start the bus is held for the Wi-Fi module; several steps fall into one millisecond, even or odd."""
    app.k.nor_open_rc = -2
    app.l.t_start()
    app.l.t_step(late)
    for _ in range(60):
        app.l.t_step(dt)
    assert app.info(3) == 'Checking'
    app.k.nor_open_rc = 0
    for _ in range(3):
        app.l.t_step(1)
    assert app.info(3) == 'Winbond W25Q16JV (EF 40 15)'


def test_a_failed_first_read_is_repeated(app):
    app.k.nor_open_rc = -1
    app.l.t_start()
    for _ in range(120):
        app.l.t_step(100)
    assert app.info(3) == 'Not readable'
    app.k.nor_open_rc = 0
    app.goto(CHECK)
    app.goto(INFO)
    for _ in range(3):
        app.l.t_step(1)
    assert app.info(3) == 'Winbond W25Q16JV (EF 40 15)'


@pytest.mark.parametrize('page,key,done', [(BACKUP, SAVE_DEV, BK_SAVED), (CAL, CAL_SAVE, CL_SAVED)])
def test_a_save_after_a_failed_first_read(app, page, key, done):
    app.k.nor_open_rc = -1
    app.l.t_start()
    app.goto(page)
    app.run(120, ms=100)
    app.k.nor_open_rc = 0
    app.tap(key, settle=300)
    assert app.step == done and app.seen.saves == 1


def test_a_wait_dropped_by_check_all_does_not_count(app):
    app.k.nor_open_rc = -2
    app.l.t_start()
    app.goto(CHECK)
    app.run(5)
    app.k.check_steps = 200
    app.tap(START, settle=5)                                     # "Check all" drops the first read of the flash
    for _ in range(3000):                                        # longer than the 10 s of one wait
        app.l.t_step(20)
        if app.l.t_done_checks() == 7:
            break
    assert app.l.t_done_checks() == 7
    for _ in range(5):
        app.l.t_step(20)
    assert app.info(3) == 'Checking'
    app.k.nor_open_rc = 0
    app.run(3)
    assert app.info(3) == 'Winbond W25Q16JV (EF 40 15)'
