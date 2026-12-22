"""Fixes from the L1-A review (return 1): N-1 bus handover to the stock firmware, N-4 free space, N-5 entry point."""
import struct

import pytest
from conftest import M

NEW = M.make_image(30000, version=0x02000001, build='mcpscope-ldr1b')


# ------------------------------------------------------------------ N-1: after any session the stock firmware writes correctly
@pytest.mark.parametrize('initial', [0, 1, 2], ids=['after-power-on', 'after-write', 'after-read'])
@pytest.mark.parametrize('session', [0, 1, 2], ids=['identify', 'flag-S9', 'power-off-0xA5'])
def test_handover_to_stock_firmware(initial, session):
    r = M.ho_run(M.handover_lib(True), initial, session)
    assert r['consistent'] == 1                         # the stock firmware memory of D = the lines
    assert r['float_writes'] == 0 and r['next_write_ok'] == 1   # its next write is received by the FPGA design as sent
    assert r['conflicts'] == 0                          # no output contention during the loader session
    assert r['others_kept'] == 1                        # PE4…PE7, PE16…PE31, CFG2/3, PUL1 — untouched


def test_handover_model_catches_missing_handover():
    """Model control: without PE_HANDOVER (the first L1-A build) — the review N-1 defect is visible."""
    r = M.ho_run(M.handover_lib(False), 1, 0)
    assert r['float_writes'] > 0 and r['consistent'] == 0 and r['next_write_ok'] == 0


# ------------------------------------------------------------------ N-4: free space
def test_no_space_refused(dev):
    old = dev.loader()
    for st, _, text, _ in dev.write_file(M.LDR_NEW, NEW):
        assert st == M.OK, text
    fc, cs = dev.d.disk_free()
    need = (len(NEW) + cs - 1) // cs + 1 - (len(old) + cs - 1) // cs
    dev.d.set_free_limit(need - 1)
    st, _, _, det = dev.update()
    assert st == M.E_STATE and det == M.UR['NO_SPACE'] and dev.loader() == old
    dev.d.set_free_limit(need)
    assert dev.update()[0] == M.OK
    dev.d.set_free_limit(need - 1)                      # space ran out during the question
    dev.run(1200)
    assert dev.run(2100, 1, M.OK_XY) == 1
    dev.run(32)
    s = dev.stat()
    assert s['state'] == M.UPD_FAIL_COND and s['cond'] == M.UR['NO_SPACE'] and dev.loader() == old


# ------------------------------------------------------------------ N-5: entry point
@pytest.mark.parametrize('entry,ok', [(0, 1), (4, 1), (1, 0), (2, 0), (3, 0), (0x101, 0)])
def test_entry_alignment(dev, entry, ok):
    data = M.mkplugin.pack(NEW[32:], 0)
    b = bytearray(data)
    struct.pack_into('<I', b, 16, entry)
    for st, _, text, _ in dev.write_file(M.LDR_NEW, bytes(b)):
        assert st == M.OK, text
    st, _, _, det = dev.update()
    assert (st == M.OK) == bool(ok), (entry, det)
