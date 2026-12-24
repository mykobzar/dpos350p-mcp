"""Screens of Restore and Recovery (sv_app.c, service_ui.c) at levels 3 (Restore only) and 4: every button, the held press, the battery, every failure.
calrestore.c is a stub here; the flash is written by the real one in test_calrestore.py and test_join.py."""
import ctypes as C
import re

import pytest

import test_service as T
from test_service import CAL, EXIT, INFO, RECOVERY, RS_ABSENT  # noqa: F401

CL_HOME, CL_LIST, CL_ASK, CL_HOLD, CL_WRITE, CL_DONE, CL_FAIL, CL_NOCHIP, CL_LOWBATT, CL_NOTDONE = 0, 3, 4, 5, 6, 7, 8, 9, 10, 13
RC_WARN, RC_HOLD, RC_ENTER, RC_LOWBATT, RC_FAILED, RC_UNPLUG = range(6)
EX_OFF, EX_RESTART, EX_UNPLUG, EX_CAL = range(4)
SVE = dict(NONE=0, DISK=1, FILE=2, FULL=3, CHIP=4, SPACE=5, UNSTABLE=7, BACKUP=8, SERIAL=9)
CHIP, READ, DISK, FILE, BATT, SAVE, WRITE = range(-2, -9, -1)    # CRE_* of calrestore.h
WR_WRITE, WR_CHECK, WR_SAVE = range(3)
# places of the accepted pictures
RESTORE, NEXT, CANCEL_LIST, HOLD, CANCEL, BIG, HOLD_REC = (765, 196), (877, 130), (877, 482), (510, 322), (510, 482), (510, 258), (510, 450)
KEYS = range(7)


def row(i):
    return (300, 68 + 64 * (i + 1) + 30)


class Crk(C.Structure):
    _fields_ = [(n, C.c_int) for n in ('init_rc', 'begin_rc', 'list_rc', 'start_rc', 'step_rc', 'save_rc', 'changed', 'files', 'steps',
                                       'check_steps', 'save_steps', 'list_steps')]


class Crs(C.Structure):
    _fields_ = [(n, C.c_int) for n in ('inits', 'starts', 'aborts', 'batt', 'work_off', 'work_cap')] + [('name', C.c_char * 13)]


class App(T.App):
    def goto(self, page):
        if page == RECOVERY and self.level < 4:
            pytest.skip('level 3 has no Recovery')
        return super().goto(page)


@pytest.fixture(params=[3, 4])
def app(request, tmp_path_factory, tmp_path):
    a = App(T.lib(request.param, tmp_path_factory), tmp_path, request.param)
    a.l.t_crk.restype, a.l.t_crs.restype = C.POINTER(Crk), C.POINTER(Crs)
    a.crk, a.crs = a.l.t_crk().contents, a.l.t_crs().contents
    a.l.t_file(0, b'CAL004.BIN', 2, 0, 0, 0)                     # other device
    a.l.t_file(1, b'CAL003.BIN', 0, 1, 0, 0)                     # same as current
    a.l.t_file(2, b'CAL002.BIN', 0, 0, 1, 0)                     # other firmware
    yield a
    assert not a.draw_problems, a.draw_problems


def hold(a, xy, ms=1000, tick=20):
    """The finger goes down and stays for ms, then up"""
    a.l.t_touch(1, *xy)
    for i in range(ms // tick + 1):
        a.run(1, tick)
        if i % 10 == 0:
            a.draw()
    a.l.t_touch(0, *xy)
    a.run(1)
    a.draw()


def ask(a):
    a.start()
    a.goto(CAL)
    a.tap(RESTORE)
    assert a.step == CL_LIST
    a.tap(NEXT)
    assert a.step == CL_ASK


# ---- Restore ----

def test_restore_from_the_list_to_the_restart(app):
    app.start()
    assert not app.crs.inits
    app.goto(CAL)
    assert app.crs.inits == 1 and app.crs.work_off == 0x200000 and app.crs.work_cap >= 2 * (512 + 0x15000)
    app.tap(RESTORE)
    assert app.step == CL_LIST and app.l.t_nfiles() == 3 and app.l.t_sel() == 1      # the newest usable one
    assert [app.l.t_note(i) for i in range(3)] == [b'Other device', b'Same as current', b'']
    app.tap(row(0))                                              # not usable: cannot be selected
    assert app.l.t_sel() == 1
    app.tap(row(2))
    assert app.l.t_sel() == 2
    app.tap(NEXT)
    assert app.step == CL_ASK and not app.crs.starts
    app.l.t_touch(1, *HOLD)
    app.run(30)                                                  # 580 ms counted
    app.draw()
    assert app.step == CL_HOLD and 60 <= app.l.t_hold() < 100 and not app.crs.starts
    app.run(12)
    assert app.step == CL_WRITE and app.crs.starts == 1 and app.crs.name == b'CAL002.BIN' and app.l.t_phase() == WR_CHECK
    phases = []
    for _ in range(80):
        app.run(1)
        app.draw()
        if app.step == CL_WRITE:
            phases.append(app.l.t_phase())
            assert app.l.t_may_switch_off() == (phases[-1] != WR_WRITE)
    assert sorted(set(phases), key=phases.index) == [WR_CHECK, WR_SAVE, WR_WRITE] and app.crs.batt == 82
    assert app.step == CL_DONE and app.crs.starts == 1 and app.l.t_may_switch_off()     # the finger is still down
    app.l.t_touch(0, *HOLD)
    app.run(3)
    assert app.step == CL_DONE and not app.l.t_restarts()
    app.tap(BIG)                                                 # Restart
    assert app.l.t_restarts() == 1


def test_restart_follows_the_rule_of_exit(app):
    app.k.stock = 0
    ask(app)
    hold(app, HOLD)
    app.run(60)
    app.tap(BIG)
    assert (app.page, app.step) == (EXIT, EX_OFF) and not app.l.t_restarts()


@pytest.mark.parametrize('where', ['list', 'ask'])
def test_cancel(app, where):
    ask(app)
    if where == 'list':
        app.tap(app.key(CAL))
        app.tap(RESTORE)
        app.tap(CANCEL_LIST)
    else:
        app.tap(CANCEL)
    assert (app.page, app.step) == (CAL, CL_HOME) and not app.crs.starts


def held_app(app, what):
    if what == 'restore':
        ask(app)
        return HOLD, CL_ASK, lambda: app.crs.starts
    app.start()
    app.goto(RECOVERY)
    return HOLD_REC, RC_WARN, app.l.t_recoveries


@pytest.mark.parametrize('what', ['restore', 'recovery'])
def test_only_a_whole_hold_starts(app, what):
    xy, idle, count = held_app(app, what)
    app.tap(xy)                                                  # a short press
    assert app.step == idle and not count() and not app.l.t_hold()
    hold(app, xy, 760)                                           # let go just before the end
    assert app.step == idle and not count()
    hold(app, xy, 760)                                           # two of them do not add up
    assert app.step == idle and not count()
    app.l.t_touch(1, *xy)
    app.run(30)
    app.l.t_touch(1, xy[0], xy[1] + 100)                         # slides off the button ...
    app.run(2)
    app.draw()
    assert app.step == idle and not app.l.t_press()
    app.l.t_touch(1, *xy)                                        # ... and back: this is no new press
    app.run(80)
    assert app.step == idle and not count()
    app.l.t_touch(0, *xy)
    app.run(2)
    app.l.t_touch(1, 10, 10)                                     # comes down elsewhere and slides on
    app.run(2)
    app.l.t_touch(1, *xy)
    app.run(80)
    app.l.t_touch(0, *xy)
    app.run(2)
    assert app.step == idle and not count()


@pytest.mark.parametrize('what', ['restore', 'recovery'])
def test_a_stall_or_a_dead_touch_panel_is_no_hold(app, what):
    xy, idle, count = held_app(app, what)
    app.l.t_touch(1, *xy)
    app.run(1)
    app.run(3, ms=5000)                                          # the loop stood still: the panel was read only three times
    assert not count()
    app.l.t_touch_bad(1)                                         # `down` is an old value
    app.run(200)
    assert not count()
    app.l.t_touch(0, *xy)
    app.l.t_touch_bad(0)
    app.run(1)
    assert app.step == idle


@pytest.mark.parametrize('what', ['restore', 'recovery'])
@pytest.mark.parametrize('pct,mv,ok', [(39, 3600, False), (40, 3700, True), (82, 0, False)])
def test_battery(app, what, pct, mv, ok):
    xy, idle, count = held_app(app, what)
    app.l.t_batt(pct, mv)
    hold(app, xy)
    assert bool(count()) == ok
    if not ok:
        assert app.step == (idle if not mv else CL_LOWBATT if what == 'restore' else RC_LOWBATT)


def test_battery_low_when_the_page_opens(app):
    app.start()
    app.l.t_batt(39, 3600)
    app.goto(RECOVERY)
    assert app.step == RC_LOWBATT
    app.goto(CAL)
    app.tap(RESTORE)
    assert app.step == CL_LOWBATT
    app.l.t_batt(50, 3800)
    app.goto(RECOVERY)
    assert app.step == RC_WARN


def test_no_other_button_acts_while_restoring(app):
    app.crk.steps = 10000
    ask(app)
    hold(app, HOLD)
    app.run(30)
    assert app.l.t_phase() == WR_WRITE
    for xy in [app.key(p) for p in KEYS] + [HOLD, CANCEL, BIG, NEXT, CANCEL_LIST, RESTORE, row(1)]:
        app.tap(xy, settle=1)
        assert (app.page, app.step) == (CAL, CL_WRITE) and not app.l.t_press()
    assert app.crs.starts == 1 and not app.crs.aborts and not app.l.t_restarts() and not app.l.t_recoveries()
    assert not app.l.t_usb_wanted() and not app.l.t_may_switch_off()


@pytest.mark.parametrize('rc,save,step,err', [
    (READ, 0, CL_NOTDONE, 'UNSTABLE'), (DISK, 0, CL_NOTDONE, 'DISK'), (FILE, 0, CL_NOTDONE, 'BACKUP'), (BATT, 0, CL_LOWBATT, 'NONE'),
    (SAVE, -3, CL_NOTDONE, 'SPACE'), (SAVE, -6, CL_NOTDONE, 'FULL'), (SAVE, -5, CL_NOTDONE, 'FILE'), (SAVE, -1, CL_NOTDONE, 'DISK'),
    (WRITE, 0, CL_FAIL, 'NONE')])
@pytest.mark.parametrize('at', ['start_rc', 'step_rc'])
def test_failures_before_any_change(app, at, rc, save, step, err):
    setattr(app.crk, at, rc)
    app.crk.save_rc = save
    ask(app)
    hold(app, HOLD)
    app.run(80)
    app.draw()
    assert (app.step, app.err) == (step, SVE[err]) and not app.l.t_changed()
    app.tap(app.key(EXIT))
    assert app.l.t_restarts() == 1


def test_failure_after_the_first_erase(app):
    app.crk.step_rc, app.crk.changed = WRITE, 1
    ask(app)
    hold(app, HOLD)
    app.run(60)
    assert app.step == CL_FAIL and app.l.t_changed() and app.crs.starts == 1
    app.tap(app.key(EXIT))                                       # no restart with a half written calibration
    assert (app.page, app.step) == (EXIT, EX_CAL) and not app.l.t_restarts()
    app.goto(CAL)
    app.tap(RESTORE)
    app.tap(NEXT)
    hold(app, HOLD)
    app.run(60)
    assert app.step == CL_FAIL and app.crs.starts == 2
    app.tap(BIG)                                                 # Try again asks for the held press again
    assert app.step == CL_ASK and app.crs.starts == 2
    app.crk.step_rc = 0
    hold(app, HOLD)
    app.run(60)
    assert app.step == CL_DONE and app.crs.starts == 3 and app.crs.name == b'CAL003.BIN'
    app.tap(app.key(EXIT))
    assert app.l.t_restarts() == 1


@pytest.mark.parametrize('knob,rc,step,err', [('init_rc', CHIP, CL_NOCHIP, 'NONE'), ('begin_rc', DISK, CL_NOTDONE, 'DISK'),
                                              ('list_rc', DISK, CL_NOTDONE, 'DISK'), ('list_rc', READ, CL_NOTDONE, 'UNSTABLE')])
def test_no_list(app, knob, rc, step, err):
    setattr(app.crk, knob, rc)
    app.start()
    app.goto(CAL)
    app.tap(RESTORE)
    assert (app.step, app.err) == (step, SVE[err]) and not app.crs.starts


def test_no_serial_number(app):
    app.l.t_sid0()
    app.crk.init_rc = CHIP
    app.start()
    app.goto(CAL)
    app.tap(RESTORE)
    assert (app.step, app.err) == (CL_NOCHIP, SVE['SERIAL'])


def test_silent_flash(app):
    app.k.silent = 1
    app.start()
    app.goto(CAL)
    app.tap(RESTORE)
    assert (app.step, app.err) == (CL_NOTDONE, SVE['CHIP']) and not app.crs.inits


@pytest.mark.parametrize('files', [0, 1])
def test_nothing_to_restore(app, files):
    app.crk.files = files                                        # none, or only the one of another device
    app.start()
    app.goto(CAL)
    app.tap(RESTORE)
    if files:
        app.tap(row(0))
        app.tap(NEXT)
    assert app.step == (CL_LIST if files else CL_HOME)


def test_leaving_the_page_stops_the_list(app):
    app.start()
    app.crk.list_steps = 10000
    app.goto(CAL)
    app.tap(RESTORE)                                             # the list is not there yet
    assert app.step == CL_HOME and app.l.t_job() and not app.crs.aborts
    app.goto(INFO)
    assert app.crs.aborts == 1 and app.l.t_job() == 0


def test_empty_battery_stops_a_restore_that_has_not_written(app):
    app.crk.check_steps = 10000
    ask(app)
    hold(app, HOLD)
    assert app.step == CL_WRITE and app.l.t_may_switch_off()
    app.l.t_app_stop()
    assert app.crs.aborts == 1 and app.seen.aborts


# ---- Recovery ----

@pytest.mark.parametrize('jedec,kind', [((0xEF, 0x40, 0x15), 0), ((0x5E, 0x40, 0x15), 1), ((0xC8, 0x40, 0x15), 2)])
def test_recovery(app, jedec, kind):
    app.l.t_jedec(*jedec)
    app.start()
    app.goto(RECOVERY)
    assert app.l.t_chip_class() == kind
    app.l.t_touch(1, *HOLD_REC)
    app.run(42)
    app.draw()
    assert app.step == RC_ENTER and app.l.t_recoveries() == 1 and app.l.t_job() == 0 and not app.l.t_usb_wanted()
    app.l.t_recovery_failed(b'The device works as before.', 0)
    app.run(60)                                                  # the finger is still down
    app.draw()
    assert app.step == RC_FAILED and app.l.t_recoveries() == 1 and app.l.t_why() == b'The device works as before.'
    app.l.t_touch(0, *HOLD_REC)
    app.run(3)
    app.goto(RECOVERY)
    assert app.step == RC_WARN
    app.tap(app.key(EXIT))
    assert app.l.t_restarts() == 1


@pytest.mark.parametrize('jedec,kind', [((0xEF, 0x40, 0x15), 0), ((0x5E, 0x40, 0x15), 1), ((0xC8, 0x40, 0x15), 2)])
def test_recovery_opened_before_the_chip_was_read(app, jedec, kind):
    app.l.t_jedec(*jedec)
    app.k.nor_open_rc = -2                                       # after the start the bus is held for the Wi-Fi module
    app.run(3)
    app.goto(RECOVERY)
    assert app.l.t_chip_class() == 3                             # "Checking the flash chip", not a warning about it
    hold(app, HOLD_REC)
    assert app.step == RC_WARN and not app.l.t_recoveries()
    app.k.nor_open_rc = 0
    app.run(5)
    app.draw()
    assert app.page == RECOVERY and app.l.t_chip_class() == kind
    hold(app, HOLD_REC)
    assert app.l.t_recoveries() == 1


def test_no_recovery_with_a_half_written_calibration(app):
    app.crk.step_rc, app.crk.changed = WRITE, 1
    ask(app)
    hold(app, HOLD)
    app.run(60)
    app.goto(RECOVERY)
    hold(app, HOLD_REC)
    assert (app.page, app.step) == (EXIT, EX_CAL) and not app.l.t_recoveries()


def test_recovery_stops_a_running_check_first(app):
    app.k.check_steps = 100000
    app.start()
    app.goto(RECOVERY)
    assert app.l.t_job()
    hold(app, HOLD_REC)
    assert app.l.t_recoveries() == 1 and app.seen.ck_aborts


def test_the_flash_may_sleep_only_switching_off_is_left(app):
    app.start()
    app.goto(RECOVERY)
    hold(app, HOLD_REC)
    app.l.t_recovery_failed(b'', 1)
    app.run(3)
    app.draw()
    for page in KEYS[:-1]:
        app.tap(app.key(page))
        assert (app.page, app.step) == (RECOVERY, RC_UNPLUG)
    app.tap(app.key(EXIT))
    assert (app.page, app.step) == (EXIT, EX_UNPLUG) and not app.l.t_restarts()
    app.tap(app.key(INFO))
    assert app.page == EXIT and app.l.t_job() == 0


# ---- the PC can start neither ----

def test_no_command_starts_restore_or_recovery(app):
    T.start_copy(app)
    for cmd in range(0x0F00, 0x1000):
        for payload in (b'', b'\1', b'\0' * 8, b'CAL003.BIN'):
            app.send(cmd, payload, seq=cmd * 4 & 0xFFFF)
            app.run(1)
    assert not app.crs.starts and not app.l.t_recoveries() and not app.l.t_restarts()
    text = open(T.os.path.join(T.APP, 'src', 'sv_cmd.c')).read()
    assert not re.search(r'\bcr_|\brec_|recovery|restore', text, re.I)
