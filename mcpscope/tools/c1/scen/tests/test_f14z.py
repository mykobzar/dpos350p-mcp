"""F1.4-Z on the app model (c1model.c: the real rxcal.c, rxcal_calc.c): a corrupted calibration file — "not calibrated",
a new calibration writes a new file without it (2026-12-03: the replacement window is acceptable, the corruption is visible by CRC).
The disk write here is the c1model.c model (m_store); the real path to the card — app/tests/test_caldisk.py. Does not access the device."""
import struct

import pytest

from mcpscope.tools.c1.scen import model as M, scenarios as S
from test_f14e import (BANDS, RXW, boot, cal_file, disk, disk_set, exe, m, parse, run, rx_regs, rxsec, sec,  # noqa: F401
                       status)


def broken_variants(f):
    """A file cut in the middle (as after an interruption in the replacement window), zeroed (length 0 at the loader — no file) and with one
    corrupted byte."""
    b = bytearray(f)
    b[len(b) // 2] ^= 0x40
    return {'cut': f[:len(f) // 2], 'flip': bytes(b), 'header_only': f[:64]}


def test_recalibrate_over_broken_file_writes_fresh(m):
    """The previous file is corrupted → RXCAL writes a new file (without the other sections of the previous one: they cannot be checked) — the way back from the window."""
    good = cal_file([sec(1, 1, bytes(range(32))), sec(8, 2, rxsec(1000000000, [7] * 8, 0x01))])
    bad = broken_variants(good)['flip']
    boot(m, bad)
    disk_set(m, bad)
    for b in BANDS:
        m.ctl(25, *b)
    st, busy = run(m)
    assert not busy and st['state'] == 2 and st['write'] == RXW['OK'] and st['apply'] == 1
    d = disk(m)
    assert d['main'] and not d['new'] and d['log'] == 'write_new;read_new;replace;'
    secs = parse(d['file'])
    assert [x[:2] for x in secs] == [(8, 2)] * 4 + [(1, 2)] * 4   # only fresh sections 8 and 1 (F2-O)
    assert st['id'] == struct.unpack_from('<I', d['file'], 60)[0]
# Replacement failure: .new is removed — test_f14e.py (test_store_failure_keeps_old, test_model_replace_fails_old_stays).
