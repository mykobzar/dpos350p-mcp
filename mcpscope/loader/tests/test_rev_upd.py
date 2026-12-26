"""L2-C additional checks (update/data): independent scenarios, moved without changing
the logic (rework 1). R1 records S-1 — awaiting a decision."""
import struct
import pytest
from conftest import M
from test_l2b import (q, P, wr, CAL1, CAL2, show, confirm, decline, ask_esp, ask_del, esp_ready, fw, dstat,  # noqa: F401
                      apply_pl, IMG_LEN, IMG_CRC, SRC_HTTP, SRC_CPU)


def test_R1_empty_new_renamed_over_calibration(q):
    """An empty CAL/z.new + FILE_RENAME over an existing calibration: the calibration is emptied without a question (allowed by the protocol spec)."""
    assert q.cmd(M.C_FILE_WRITE, wr('/apps/MCP/CAL/z.new', b''))[0] == M.OK
    st, _, text, det = q.cmd(M.C_FILE_RENAME, P('/apps/MCP/CAL/z.new') + P('/apps/MCP/CAL/' + CAL1))
    data = q.d.get('/apps/MCP/CAL/' + CAL1)[1]
    print('rename st', st, det, text, 'len after', len(data) if data is not None else None)
    assert st == M.OK and data == b''        # recording the fact: in effect a bypass of the question (calibration data lost)


def test_R2_rename_new_dir_over_cal(q):
    """Is MKDIR CAL/d.new forbidden by path_ok? (PO_MKDIR only k==3)."""
    st = q.cmd(M.C_MKDIR, P('/apps/MCP/CAL/d.new'))[0]
    assert st != M.OK


@pytest.mark.parametrize('p', ['/apps/MCP/CAL/' + CAL1.lower(), '/apps/MCP/CAL/X_DEVICE.CAL', '/apps/MCP/cAl/' + CAL1])
def test_R3_write_into_cal_case_variants(q, p):
    before = q.d.get('/apps/MCP/CAL/' + CAL1)[1]
    st, _, _, det = q.cmd(M.C_FILE_WRITE, wr(p, b'', 1))
    assert (st, det) in ((M.E_STATE, 22), (M.E_RANGE, 0))
    assert q.d.get('/apps/MCP/CAL/' + CAL1)[1] == before


def test_R4_delete_app_after_removing_appinf(q):
    """APP.INF deleted (not protected), then FILE_DELETE of the whole folder — still protected, 22."""
    assert q.cmd(M.C_FILE_DELETE, P('/apps/MCP/APP.INF'))[0] == M.OK
    st, _, _, det = q.cmd(M.C_FILE_DELETE, P('/apps/MCP') + b'\x01')
    assert (st, det) == (M.E_STATE, 22)
    assert q.d.get('/apps/MCP/CAL/' + CAL1)[1] == b'c' * 3000


def test_R5_delete_cal_without_flag_nonempty(q):
    st, _, _, det = q.cmd(M.C_FILE_DELETE, P('/apps/MCP/CAL'))
    assert st != M.OK
    assert q.d.get('/apps/MCP/CAL/' + CAL1)[1] == b'c' * 3000


def test_R6_app_delete_reboot_midway_nothing_deleted(q):
    assert ask_del(q)[0] == M.OK
    show(q)
    q.run(1500, 1, M.OK_XY)      # hold for 1.5 s
    assert q.cmd(M.C_REBOOT)[0] == M.OK
    q.d.reset()
    assert q.d.listdir('/apps/MCP') is not None
    assert dstat(q)['state'] == 0


def test_R7_app_delete_confirm_then_cal_gone_but_other_kept(q):
    assert ask_del(q)[0] == M.OK
    confirm(q)
    s = dstat(q)
    assert s['state'] == 5
    assert q.d.listdir('/apps/MCP') is None
    assert q.d.get('/apps/OTHER/CAL/' + CAL1)[1] == b'o' * 100


def test_R8_esp_decline_then_same_image_new_begin_detail26(q):
    st = ask_esp(q)[0]
    assert st == M.OK
    decline(q)
    assert fw(q)['state'] == 2
    q.run(61000)
    st, _, _, det = ask_esp(q)
    assert (st, det) == (M.E_STATE, 26)
    # a fifth different image evicts the first from memory (4 images)
    for k in range(4):
        q.run(61000)
        st, _, _, det = ask_esp(q, crc=0x1000 + k)
        assert st == M.OK, det
        decline(q)
    q.run(61000)
    st, _, _, det = ask_esp(q)
    print('after 4 other declines the same first image:', st, det)


def test_R9_files_busy_during_esp_question(q):
    assert ask_esp(q)[0] == M.OK
    show(q)
    for code, pl in ((M.C_FILE_WRITE, wr('/apps/MCP/CAL/a.new', b'x')), (M.C_FILE_DELETE, P('/apps/MCP/TMP') + b'\x01'),
                     (M.C_MKDIR, P('/apps/MCP/FPGA')), (M.C_FILE_RENAME, P('/apps/MCP/APP.INF') + P('/apps/MCP/A.INF')),
                     (M.C_APP_DELETE, P('/apps/MCP') + b'\x01'), (M.C_LOADER_UPDATE, b'')):
        st, _, _, det = q.cmd(code, pl)
        assert st in (M.E_BUSY,), (hex(code), st, det)


def test_R10_free_codes_053D_053F(q):
    for c in range(0x053D, 0x0540):               # L4-B: 0x053A — ESP_KEY_RELEASE; 3.1.0: 0x053B, 0x053C — ESP_FACTORY_RESET, _STAT
        st, _, _, det = q.cmd(c, b'')
        assert st == M.E_UNKNOWN_CMD, (hex(c), st, det)
