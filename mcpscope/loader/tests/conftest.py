"""PC tests of the mcpscope loader logic (stage L1) — loader without the device.
Run (only with --basetemp, a task rule):
    .venv/bin/python -m pytest mcpscope/loader/tests -q --basetemp ~/dpos-data/scratch/mcpscope/L1/pytest-a
"""
import os
import struct
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'host'))
import ldrmodel as M  # noqa: E402

sys.path.insert(0, M.L0)
import scenarios as SC  # noqa: E402

MAX_REQ = 4096                                           # loader.c MAX_REQ (same as r7j)


@pytest.fixture(scope='session')
def base_image(tmp_path_factory):
    """The "clean" L0-B disk (scenarios.make_disk): /DPOSMCP.BIN = r7j plus the files of the previous system; the image goes to a file."""
    if not os.path.exists(SC.OLD_FILE):
        pytest.skip('no ' + os.path.basename(SC.OLD_FILE) + ' (an earlier program, not in this repository)')
    d = M.LdrDisk()
    SC.make_disk(d, SC.CLEAN)
    p = tmp_path_factory.mktemp('img') / 'base.img'
    with open(p, 'wb') as f:
        f.write(d.raw(0, d.sectors()))
    return str(p)


class Dev:
    """Loader on the disk model: commands, menu ticks over time, touch."""

    def __init__(self, d):
        self.d = d
        self.now = 1000

    # ---- time and touch
    def run(self, ms, down=0, xy=(0, 0), step=16):
        """ms milliseconds of menu ticks; -> whether a confirmation happened (after it, one more tick: the replacement)."""
        conf = 0
        end = self.now + ms
        while self.now < end:
            self.now += step
            r = self.d.tick(self.now, down, xy)
            conf |= r
            if r:
                self.now += step
                self.d.tick(self.now, down, xy)       # replacement tick (on the device, the next menu frame)
        self.d.set_now(self.now)
        return conf

    def tap(self, xy, hold_ms=100):
        c = self.run(hold_ms, 1, xy)
        c |= self.run(32, 0, xy)
        return c

    # ---- commands
    def cmd(self, code, payload=b''):
        self.d.set_now(self.now)
        return self.d.ucmd(code, payload)

    def write_file(self, path, data, chunks=None):
        """Like the PC (host/dposlib/client.py file_write): chunks of MAX_REQ - 5 - len(path); chunks = how many to send."""
        pl = M.fsmodel.file_write_payloads(path, data, MAX_REQ)
        res = []
        for p in pl[:chunks] if chunks is not None else pl:
            res.append(self.cmd(M.C_FILE_WRITE, p))
        return res

    def update(self):
        return self.cmd(M.C_LOADER_UPDATE)

    def stat(self):
        self.d.set_now(self.now)
        return self.d.stat()

    def loader(self):
        return self.d.get(M.LDR_FILE)[1]

    def exists(self, path):
        return self.d.get(path)[0] == 0


@pytest.fixture
def dev(base_image):
    d = M.LdrDisk()
    d.load_image(base_image)
    assert d.mount() == 0
    d.reset()
    d.set_batt(7)
    d.set_self(0x02000000, 'mcpscope-ldr1')
    v = Dev(d)
    d.set_now(v.now)
    return v


def path(p):
    return p.encode() + b'\0'


def rename_payload(src, dst):
    return path(src) + path(dst)


def read_payload(p, off=0, n=4096):
    return struct.pack('<II', off, n) + path(p)


import pytest as _pytest


@_pytest.hookimpl(trylast=True)                  # after tmpdir: config._tmp_path_factory already exists
def pytest_configure(config):
    """Follow-up 1 of L2-S (review N-6): the loader models are built inside --basetemp (not in the shared ~/dpos-data/scratch/mcpscope/ldr-build-…)
    unless LDR_BUILD is set explicitly. The --basetemp folder is created right away (pytest cleans it on first access)."""
    import os as _os
    if _os.environ.get('LDR_BUILD') or not config.option.basetemp:
        return
    f = getattr(config, '_tmp_path_factory', None)
    base = str(f.getbasetemp()) if f is not None else _os.path.abspath(_os.path.expanduser(str(config.option.basetemp)))
    _os.environ['LDR_BUILD'] = _os.path.join(base, 'ldr-build')
