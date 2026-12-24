"""src/recovery.c with the real nor.c on a model of SPI0 and of a flash chip that can sleep (host/emu_rec.c)."""
import ctypes as C
import os
import subprocess

import pytest

from svlib import once

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(os.path.dirname(HERE), 'src')
OK, DISK, USB, DESIGN, LINK, CHIP, AWAKE, BUS, RESET = 0, -1, -2, -3, -4, -5, -6, -7, -8
GOOD, NEVER_SLEEPS, SILENT, UNSTABLE, LATE, SLOW = range(6)
FLAG = C.CFUNCTYPE(C.c_int)
VOID = C.CFUNCTYPE(None)


class Env(C.Structure):
    _fields_ = [('stock', FLAG), ('link', FLAG), ('disk', FLAG), ('reset', VOID)]


@pytest.fixture(scope='session')
def rec_so(tmp_path_factory):
    return once(tmp_path_factory, 'rec', build_rec)


def build_rec(d):
    so = str(d / 'rec.so')
    subprocess.run(['gcc', '-std=gnu11', '-O1', '-fPIC', '-shared', '-DNOR_HOST', '-Wall', '-Wextra', '-Werror', '-I',
                    os.path.join(HERE, 'host'), '-I', SRC, '-Wl,-Bsymbolic', os.path.join(SRC, 'recovery.c'),
                    os.path.join(SRC, 'nor.c'), os.path.join(HERE, 'host', 'emu_rec.c'), '-o', so], check=True)
    return so


@pytest.fixture()
def lib(rec_so):
    L = C.CDLL(rec_so)
    L.m_events.restype = L.rec_text.restype = C.c_char_p
    L.m_now.restype = C.c_uint32
    L.nor_bus_hold(0)
    return L


def env(L, stock=1, link=0, disk=0):
    """The four calls of the app; every one leaves a letter in the log of the model."""
    def flag(c, v):
        def f():
            L.m_event(ord(c))
            return v() if callable(v) else v
        return FLAG(f)

    def reset():
        L.m_event(ord('R'))
        assert L.m_asleep() and L.m_tcr() == 0xC4             # chip select high, no clocks: the state the reset finds
    return Env(flag('f', stock), flag('l', link), flag('d', disk), VOID(reset))


def enter(L, **kw):
    e = env(L, **kw)
    t0 = L.m_now()
    r = L.rec_enter(C.byref(e))
    assert (L.m_now() - t0) & 0xFFFFFFFF < 5_000_000          # every wait is limited
    assert L.m_viol() == 0
    assert L.m_tcr() == 0xC4
    assert {i for i in range(256) if L.m_op(i)} <= {0x03, 0x05, 0x5A, 0x9F, 0xB9, 0xAB}
    return r, L.m_events().decode()


@pytest.mark.parametrize('miso', [0, 1, 2], ids=['ff', '00', 'noise'])
def test_enter(lib, miso):
    lib.m_start(GOOD, miso, 0, 0)
    r, ev = enter(lib)
    # the model's reset returns, so the code goes on to wake the chip again; on the device it ends at R
    assert r == RESET and ev.endswith('SRW')
    assert ev.index('d') < ev.index('l') < ev.index('f') < ev.index('S')
    assert not lib.m_asleep()


@pytest.mark.parametrize('kw, usb, code', [(dict(disk=1), 0, DISK), ({}, 1, USB), (dict(link=1), 0, LINK), (dict(stock=0), 0, DESIGN)])
def test_conditions(lib, kw, usb, code):
    lib.m_start(GOOD, 0, usb, 0)
    e = env(lib, **kw)
    assert lib.rec_check(C.byref(e)) == code
    r, ev = enter(lib, **kw)
    assert r == code and 'S' not in ev and 'R' not in ev
    assert not any(lib.m_op(i) for i in range(256))           # the flash was not even selected


def test_condition_lost_during_the_wait(lib):
    lib.m_start(GOOD, 0, 0, 0)
    answers = [0, 1]                                          # a disk job starts while the reply window is awaited
    r, ev = enter(lib, disk=lambda: answers.pop(0))
    assert r == DISK and 'S' not in ev and 'R' not in ev


def test_reply_window(lib):
    lib.m_start(GOOD, 0, 0, 0)
    lib.nor_bus_hold(3025)
    t0 = lib.m_now()
    r, ev = enter(lib)
    assert r == RESET and lib.m_now() - t0 > 3_025_000
    lib.m_start(GOOD, 0, 0, 0)
    lib.nor_bus_hold(60000)
    r, ev = enter(lib)
    assert r == LINK and 'S' not in ev and 'R' not in ev


def test_pins_not_spi(lib):
    lib.m_start(GOOD, 0, 0, 0)
    lib.m_pins(0x77773330)
    r, ev = enter(lib)
    assert r == BUS and 'S' not in ev and 'R' not in ev


@pytest.mark.parametrize('how', [SILENT, UNSTABLE])
def test_chip_not_understood(lib, how):
    lib.m_start(how, 0, 0, 0)
    r, ev = enter(lib)
    assert r == CHIP and 'S' not in ev and 'R' not in ev


@pytest.mark.parametrize('miso', [0, 1, 2])
def test_chip_stays_awake(lib, miso):
    lib.m_start(NEVER_SLEEPS, miso, 0, 0)
    r, ev = enter(lib)
    assert r == AWAKE and ev.endswith('SW') and 'R' not in ev


@pytest.mark.parametrize('miso', [0, 1, 2])
def test_chip_falls_asleep_after_the_look(lib, miso):
    lib.m_start(SLOW, miso, 0, 0)
    r, ev = enter(lib)
    assert r == BUS and lib.m_asleep() and 'R' not in ev and lib.rec_must_switch_off(r)      # not "works as before"


def test_transfer_error_after_the_command(lib):
    lib.m_start(GOOD, 0, 0, 1)                                # the controller stops once 0xB9 went out
    r, ev = enter(lib)
    assert r == BUS and 'R' not in ev and ev.count('S') == 1


def test_texts(lib):
    for c in range(-8, 1):
        t = lib.rec_text(c).decode()
        assert 0 < len(t) <= 72 and t.isascii()
        off = c in (BUS, RESET)                                # nobody saw the chip wake up: no promise, no restart
        assert lib.rec_must_switch_off(c) == off and ('Unplug USB, switch the device off' in t) == off
        assert ('works as before' in t) == (c == AWAKE)
