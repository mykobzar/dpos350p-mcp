"""L2-A: the channel to the ESP module and the ESP_* commands (per the loader spec) — the real loader code (src/proto.c,
src/ldr_esp.c) against the real ESP module code 0.14.2 (mcpscope/esp/main/upd_logic.c, cfg_logic.c — unchanged) behind a model of
the reply window (host/esp_mod.c). Every command, every detail, a cut and silence at every step, the frame 9/10 path with a trial
image (per the ESP module spec), the password does not stay in buffers, NOR is not touched while the window is open (S-7).
The S-7 check is the adapter's H_C7 counter: the ESP module model at every point where the loader could access NOR."""
import random
import struct
import sys
import os
import zlib

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'host'))
import espmodel as E  # noqa: E402
from espmodel import Esp  # noqa: E402

IMG = E.esp_image(20000, ver=b'0.14.3')
IMG_CRC = zlib.crc32(IMG)
PW = b'Secret-Pass#4711xyz'           # password (>= 8 printable)
SSID = b'HomeNet-5G'


@pytest.fixture
def e():
    x = Esp()
    yield x
    assert x.get(E.H_C7) == 0, 'S-7: the ESP module reply window is open where the loader could access NOR (place %d)' % \
        x.get(E.H_C7_WHERE)


def apply_req(img=IMG):
    return struct.pack('<II', len(img), zlib.crc32(img))


def ready(e, img=IMG, ver=b''):
    st, d, det = e.send_image(img, ver=ver)
    assert st == E.OK, det
    assert Esp.fw(d)['dsu']['state'] == E.MS_READY
    return d


# ====================================================================== admission, lengths, free codes
def test_unknown_codes_free():
    for mode in (E.LDR_MENU, E.LDR_FACTORY):
        x = Esp()
        x.env(mode=mode)
        for c in range(0x053D, 0x0540):          # L4-B: 0x053A is ESP_KEY_RELEASE; 3.1.0: 0x053B, 0x053C — ESP_FACTORY_RESET, _STAT
            assert x.cmd(c)[0] == E.E_UNKNOWN_CMD
        assert x.mod(E.S_TX) == 0


@pytest.mark.parametrize('cmd', E.ESP_CMDS)
def test_factory_mode_detail1_no_frames(e, cmd):
    e.env(mode=E.LDR_FACTORY)
    st, _, det, _ = e.cmd(cmd, Esp.net(1, SSID, PW) if cmd == E.C_ESP_NET_SET else b'')
    assert (st, det) == (E.E_STATE, 1) and e.mod(E.S_TX) == 0


@pytest.mark.parametrize('cmd', E.ESP_CMDS)
def test_busy_launch_detail2_no_frames(e, cmd):
    e.env(busy=1)
    st, _, det, _ = e.cmd(cmd)
    assert (st, det) == (E.E_BUSY, 2) and e.mod(E.S_TX) == 0


@pytest.mark.parametrize('cmd', E.ESP_CMDS)
def test_question_on_screen(e, cmd):
    e.env(upd_q=1)                                  # a loader update question (or L2-B) is on screen
    st, d, det, _ = e.cmd(cmd)
    if cmd in (E.C_ESP_STATE, E.C_ESP_FW_STAT):     # they read even during a question
        assert st == E.OK
    else:
        assert (st, det) == (E.E_BUSY, 2) and e.mod(E.S_TX) == 0


@pytest.mark.parametrize('batt,det', [(0xFF, 5), (3, 4), (0, 4)])
def test_battery_gate(e, batt, det):
    e.env(batt=batt)
    assert e.cmd(E.C_ESP_FW_BEGIN, Esp.begin(len(IMG), IMG_CRC))[:3:2] == (E.E_STATE, det)
    assert e.cmd(E.C_ESP_FW_APPLY, apply_req())[:3:2] == (E.E_STATE, det)
    assert e.mod(E.S_TX) == 0
    st, d, _, _ = e.cmd(E.C_ESP_FW_BEGIN, Esp.begin(1000, 1, flags=1))       # trial — no battery check
    assert st == E.OK and Esp.fw(d)['dsu']['state'] == E.MS_PROBE_RX
    assert e.cmd(E.C_ESP_STATE)[0] == E.OK
    assert e.cmd(E.C_ESP_FW_CANCEL)[0] == E.OK


@pytest.mark.parametrize('cmd,payload,status', [
    (E.C_ESP_STATE, b'x', E.E_BAD_LEN), (E.C_ESP_NET_FORGET, b'x', E.E_BAD_LEN), (E.C_ESP_FW_STAT, b'x', E.E_BAD_LEN),
    (E.C_ESP_FW_CONFIRM, b'x', E.E_BAD_LEN), (E.C_ESP_RESTART, b'x', E.E_BAD_LEN), (E.C_ESP_FW_CANCEL, b'x', E.E_BAD_LEN),
    (E.C_ESP_NET_SET, Esp.net(1, SSID, PW)[:107], E.E_BAD_LEN), (E.C_ESP_NET_SET, Esp.net(1, SSID, PW) + b'\0', E.E_BAD_LEN),
    (E.C_ESP_NET_SET, Esp.net(3, SSID, PW), E.E_BAD_ARG), (E.C_ESP_NET_SET, Esp.net(0, SSID, PW), E.E_BAD_ARG),
    (E.C_ESP_NET_SET, Esp.net(1, b'', PW), E.E_BAD_ARG), (E.C_ESP_NET_SET, Esp.net(1, SSID, PW, sl=33), E.E_BAD_ARG),
    (E.C_ESP_NET_SET, Esp.net(1, SSID, b'1234567'), E.E_BAD_ARG), (E.C_ESP_NET_SET, Esp.net(1, SSID, b'a' * 65, pl=65), E.E_BAD_ARG),
    (E.C_ESP_NET_SET, Esp.net(1, b'ab\0cd', PW), E.E_BAD_ARG), (E.C_ESP_NET_SET, Esp.net(1, SSID, b'abc\x01defgh'), E.E_BAD_ARG),
    (E.C_ESP_NET_SET, Esp.net(1, SSID, b'abc\x7fdefgh'), E.E_BAD_ARG), (E.C_ESP_NET_SET, Esp.net(2, b'', b'a' * 64), E.E_BAD_ARG),
    (E.C_ESP_NET_SET, Esp.net(2, b'', b'a' * 7), E.E_BAD_ARG), (E.C_ESP_NET_SET, Esp.net(2, b'', PW, sl=33), E.E_BAD_ARG),
    (E.C_ESP_FW_BEGIN, Esp.begin(len(IMG), IMG_CRC)[:43], E.E_BAD_LEN),
    (E.C_ESP_FW_BEGIN, Esp.begin(len(IMG), IMG_CRC, flags=2), E.E_BAD_ARG),
    (E.C_ESP_FW_BEGIN, Esp.begin(len(IMG), IMG_CRC)[:12] + b'v' * 32, E.E_BAD_ARG),
    (E.C_ESP_FW_DATA, Esp.data_req(IMG, 0, 0), E.E_BAD_LEN), (E.C_ESP_FW_DATA, Esp.data_req(IMG, 0, 4065), E.E_BAD_LEN),
    (E.C_ESP_FW_APPLY, apply_req()[:7], E.E_BAD_LEN), (E.C_ESP_FW_APPLY, apply_req() + b'\0', E.E_BAD_LEN)])
def test_detail17_no_frames(e, cmd, payload, status):
    st, _, det, _ = e.cmd(cmd, payload)
    assert (st, det) == (status, 17)
    assert e.mod(E.S_TX) == 0


def test_get_info_bit19_in_loader_source():
    src = open(os.path.join(E.SRC, 'loader.c')).read()
    assert 'CAPS_LOADER_UPDATE | CAPS_ESP' in src
    assert 'CAPS_ESP         (1u << 19)' in open(os.path.join(E.SRC, 'ldr_esp.h')).read()


# ====================================================================== ESP_STATE
def test_state_all_blocks(e):
    st, d, _, _ = e.cmd(E.C_ESP_STATE)
    assert st == E.OK and len(d) == 292
    mask = struct.unpack_from('<I', d)[0]
    assert mask == 0xF
    u = Esp.dsu(d[8:152])
    assert u['magic'] == 0x31555344 and u['run_ver'] == E.RUN_VER and u['flags'] & (1 << 6)
    assert (u['run_len'], u['run_crc']) == (E.RUN_LEN, E.RUN_CRC)
    c = Esp.dsc(d[152:224])
    assert c['magic'] == 0x31435344
    assert d[224:228] == b'DLN1'
    assert struct.unpack_from('<I', d, 252 + 5 * 4)[0] == 0x901        # word 7 of the model's DSF1
    assert (e.mod(E.S_OP10 + 0), e.mod(E.S_OP11 + 0), e.mod(E.S_K5), e.mod(E.S_K8)) == (1, 1, 1, 1)
    assert PW not in d


def test_state_silent_module_detail16_after_window(e):
    e.mod_cfg(E.M_SILENT, 1)
    t0 = e.now()
    st, _, det, _ = e.cmd(E.C_ESP_STATE)
    assert (st, det) == (E.E_STATE, 16)
    assert e.now() - t0 >= 3025                   # S-7: without a valid reply — 3000 + 25 ms after the last transfer
    assert e.get(E.H_OPEN) == 0


# ====================================================================== network settings (kind 11)
def test_net_set_home_ok_and_password_wiped(e):
    st, d, det, t = e.cmd(E.C_ESP_NET_SET, Esp.net(1, SSID, PW))
    assert st == E.OK, (det, t)
    c = Esp.dsc(d)
    assert c['name'] == SSID and c['flags'] & 1 and c['flags'] & (1 << 5)
    assert e.nv(b'wifi', b'ssid') == SSID and e.nv(b'wifi', b'pass') == PW      # the ESP module received it
    assert e.mod(E.S_OP11 + 1) == 1                                              # frame 11 op 1 — once
    assert e.scan(PW) == 0 and e.scan(PW[:8]) == 0                               # in no buffer
    assert e.get(E.H_WIPES) == 1 and e.L.h_lin_n() == 0


def test_net_set_same_name_detail24_and_ap_pass(e):
    assert e.cmd(E.C_ESP_NET_SET, Esp.net(1, SSID, PW))[0] == E.OK
    st, _, det, _ = e.cmd(E.C_ESP_NET_SET, Esp.net(1, SSID, b'Other-pass-99'))
    assert (st, det) == (E.E_STATE, 24)                                          # only the password changes — not visible
    assert e.nv(b'wifi', b'pass') == b'Other-pass-99'
    st, d, det, _ = e.cmd(E.C_ESP_NET_SET, Esp.net(2, b'', b'ApPass-123'))
    assert st == E.OK and Esp.dsc(d)['flags'] & 2
    st, _, det, _ = e.cmd(E.C_ESP_NET_SET, Esp.net(2, b'', b'ApPass-456'))
    assert (st, det) == (E.E_STATE, 24)
    assert e.scan(b'ApPass-') == 0 and e.scan(b'Other-pass') == 0 and e.get(E.H_WIPES) == 4


def test_net_forget_ok_idempotent(e):
    assert e.cmd(E.C_ESP_NET_SET, Esp.net(1, SSID, PW))[0] == E.OK
    st, d, _, _ = e.cmd(E.C_ESP_NET_FORGET)
    assert st == E.OK and not Esp.dsc(d)['flags'] & 1 and e.nv(b'wifi', b'ssid') is None
    assert e.cmd(E.C_ESP_NET_FORGET)[0] == E.OK


def test_net_set_module_write_fail_detail23(e):
    e.mod_cfg(E.M_NVS_FAIL, 1)
    st, _, det, _ = e.cmd(E.C_ESP_NET_SET, Esp.net(1, SSID, PW))
    assert (st, det) == (E.E_STATE, 23) and e.scan(PW) == 0
    e.mod_cfg(E.M_NVS_FAIL, 0)
    e.L.mod_nv_set(b'wifi', b'ssid', b'x')
    e.mod_cfg(E.M_NVS_FAIL, 1)
    assert e.cmd(E.C_ESP_NET_FORGET)[:3:2] == (E.E_STATE, 23)
    assert e.cmd(E.C_ESP_NET_SET, Esp.net(2, b'', b'ApPass-123'))[:3:2] == (E.E_STATE, 23)


def test_net_set_busy_update_and_fpga(e):
    assert e.cmd(E.C_ESP_FW_BEGIN, Esp.begin(len(IMG), IMG_CRC))[0] == E.OK       # reception in progress
    st, _, det, t = e.cmd(E.C_ESP_NET_SET, Esp.net(1, SSID, PW))
    assert (st, det, t) == (E.E_BUSY, 0x0113, 'BUSY_UPDATE') and e.mod(E.S_OP11 + 1) == 0
    assert e.cmd(E.C_ESP_FW_CANCEL)[0] == E.OK
    e.mod_cfg(E.M_PENDING, 1)                                                     # on trial
    assert e.cmd(E.C_ESP_NET_FORGET)[:3:2] == (E.E_BUSY, 0x0113)
    e.mod_cfg(E.M_PENDING, 0)
    e.mod_cfg(E.M_FPGA, 1)
    assert e.cmd(E.C_ESP_NET_SET, Esp.net(1, SSID, PW))[:3:2] == (E.E_BUSY, 0x0101)
    assert e.mod(E.S_K11) == 0 or e.mod(E.S_OP11 + 1) == 0
    assert e.scan(PW) == 0 and e.get(E.H_WIPES) == 2


def test_net_set_silent_before_detail16_after_write_detail24(e):
    e.mod_cfg(E.M_SILENT, 1)
    assert e.cmd(E.C_ESP_NET_SET, Esp.net(1, SSID, PW))[:3:2] == (E.E_STATE, 16)
    assert e.scan(PW) == 0
    x = Esp()
    x.cmd(E.C_ESP_STATE)
    tx0 = x.mod(E.S_TX)
    # normal path: DSU1 (frame, idle, read) + DSC1 (3) + frame 11 is the 7th transfer; the ESP module is deaf from it on
    x.mod_cfg(E.M_SILENT_FROM_TX, tx0 + 7)
    assert x.cmd(E.C_ESP_NET_SET, Esp.net(1, SSID, PW))[:3:2] == (E.E_STATE, 24)
    assert x.get(E.H_C7) == 0 and x.scan(PW) == 0


@pytest.mark.parametrize('payload', [
    Esp.net(1, SSID, PW), Esp.net(1, SSID, PW)[:100], Esp.net(7, SSID, PW), Esp.net(1, SSID, PW, pl=65)])
@pytest.mark.parametrize('mode,busy,q', [(E.LDR_MENU, 0, 0), (E.LDR_FACTORY, 0, 0), (E.LDR_MENU, 1, 0), (E.LDR_MENU, 0, 1)])
def test_password_wiped_on_every_exit(e, payload, mode, busy, q):
    e.env(mode=mode, busy=busy, upd_q=q)
    e.cmd(E.C_ESP_NET_SET, payload)
    assert e.scan(PW) == 0 and e.scan(PW[4:12]) == 0
    assert e.get(E.H_WIPES) == 1


def test_password_wiped_on_protocol_rejects(e):
    good = E.frame(E.C_ESP_NET_SET, Esp.net(1, SSID, PW), seq=9)
    bad_crc = good[:-1] + bytes([good[-1] ^ 1])                    # E_BAD_CRC before the command
    r = e.feed_raw(bad_crc)
    assert struct.unpack_from('<H', r, 8)[0] == E.E_BAD_CRC
    assert e.scan(PW) == 0 and e.L.h_lin_n() == 0
    assert e.get(E.H_WIPES) == 1                                    # in_buf and the ring too (ldr_esp_dev.c)
    big = Esp.net(1, SSID, PW) * 40                                # length > MAX_REQ: the header is dropped, the tail goes byte by byte
    h = bytes([0xa5, 0x35, 1, 0]) + struct.pack('<HHHI', E.C_ESP_NET_SET, 10, 0, len(big))
    h += struct.pack('<H', E.crc16(h))
    e.feed_raw(h + big)
    assert e.scan(PW) == 0 and e.get(E.H_WIPES) == 2
    half = E.frame(E.C_ESP_NET_SET, Esp.net(1, SSID, PW), seq=11)[:80]   # half a frame and silence
    e.feed_raw(half)
    for _ in range(9):
        e.L.h_proto_tick()
    assert e.scan(PW) == 0 and e.L.h_lin_n() == 0
    assert e.cmd(E.C_ESP_NET_SET, Esp.net(1, SSID, PW), seq=12)[0] == E.OK
    assert e.cmd(E.C_ESP_NET_SET, Esp.net(1, SSID, PW), seq=12)[0] == E.OK   # repeat (code, number): from the reply memory
    assert e.mod(E.S_OP11 + 1) == 1 and e.scan(PW) == 0


# ====================================================================== the full USB path; trial of frames 9/10
def test_usb_update_full_path_with_probe(e):
    ready(e)
    st, d, _, _ = e.cmd(E.C_ESP_FW_APPLY, apply_req())
    f = Esp.fw(d)
    assert st == E.OK and f['state'] == E.EQ_WAIT and f['ch'] == E.CH_USB and (f['len'], f['crc']) == (len(IMG), IMG_CRC)
    assert e.get(E.H_Q_POSTS) == 1 and e.mod(E.S_OP10 + 2) == 0              # applies nothing by itself
    st, d, _, _ = e.cmd(E.C_ESP_FW_STAT)
    f = Esp.fw(d)
    assert st == E.OK and f['state'] == E.EQ_WAIT and f['phase'] == 1 and 0 < f['secs'] <= 60
    for c, p in ((E.C_ESP_FW_APPLY, apply_req()), (E.C_ESP_FW_CANCEL, b''), (E.C_ESP_NET_FORGET, b'')):
        assert e.cmd(c, p)[:3:2] == (E.E_BUSY, 2)                              # during a question — reads only
    assert e.q_confirm() == E.EQ_DONE and e.mod(E.S_OP10 + 2) == 1
    e.wait_ms(1500)                                                            # the ESP module restarts into the trial
    st, d, _, _ = e.cmd(E.C_ESP_STATE)
    u = Esp.dsu(d[8:152])
    assert u['flags'] & 1 and u['run_ver'] == b'0.14.3'
    st, d, _, _ = e.cmd(E.C_ESP_FW_STAT)
    assert Esp.fw(d)['state'] == E.EQ_DONE                                   # state 5 stays
    # trial of the frame 9/10 path (per the ESP module spec): on trial, no battery check, flash is not written
    e.env(batt=2)
    probe = E.esp_image(5000, seed=7)
    st, d, det = e.send_image(probe, flags=1)
    assert st == E.OK and Esp.fw(d)['dsu']['state'] == E.MS_PROBE_OK
    st, d, _, _ = e.cmd(E.C_ESP_FW_CANCEL)
    assert st == E.OK and Esp.fw(d)['dsu']['state'] == E.MS_IDLE
    st, d, det, _ = e.cmd(E.C_ESP_FW_CONFIRM)
    assert st == E.OK and not Esp.fw(d)['dsu']['flags'] & 1
    assert e.mod(E.S_PENDING) == 0


def test_begin_module_refusals(e):
    st, _, det, t = e.cmd(E.C_ESP_FW_BEGIN, Esp.begin(E.RUN_LEN, E.RUN_CRC))
    assert (st, det, t) == (E.E_STATE, 0x0105, 'SAME')
    assert e.cmd(E.C_ESP_FW_BEGIN, Esp.begin(0, 1))[:3:2] == (E.E_BAD_ARG, 0x0104)
    assert e.cmd(E.C_ESP_FW_BEGIN, Esp.begin(0x400000, 1))[:3:2] == (E.E_BAD_ARG, 0x0104)
    e.mod_cfg(E.M_FPGA, 1)
    assert e.cmd(E.C_ESP_FW_BEGIN, Esp.begin(len(IMG), IMG_CRC))[:3:2] == (E.E_BUSY, 0x0101)
    e.mod_cfg(E.M_FPGA, 0)
    e.mod_cfg(E.M_PENDING, 1)
    assert e.cmd(E.C_ESP_FW_BEGIN, Esp.begin(len(IMG), IMG_CRC))[:3:2] == (E.E_STATE, 0x0103)   # TRIAL


def test_begin_repeat_does_not_reset(e):
    assert e.cmd(E.C_ESP_FW_BEGIN, Esp.begin(len(IMG), IMG_CRC, ver=b'0.14.3'))[0] == E.OK
    st, d, _, _ = e.cmd(E.C_ESP_FW_DATA, Esp.data_req(IMG, 0, 4064))
    assert Esp.fw(d)['dsu']['rx_next'] == 4064
    st, d, _, _ = e.cmd(E.C_ESP_FW_BEGIN, Esp.begin(len(IMG), IMG_CRC, ver=b'0.14.3'))
    assert st == E.OK and Esp.fw(d)['dsu']['rx_next'] == 4064


def test_begin_repeat_empty_version_resets(e):
    """Finding (L2-A): after the first chunk the ESP module replaces the reception version with the version from the image header
    (upd_logic.c head_check, copy_str(U.ver, ver)); a repeated BEGIN with an empty version is already a different "session"
    (same_session compares versions) and reception starts over. "BEGIN with the same fields resets nothing" (loader spec) holds
    only if the version in BEGIN is non-empty and equals the image version."""
    assert e.cmd(E.C_ESP_FW_BEGIN, Esp.begin(len(IMG), IMG_CRC))[0] == E.OK
    assert e.cmd(E.C_ESP_FW_DATA, Esp.data_req(IMG, 0, 4064))[0] == E.OK
    st, d, _, _ = e.cmd(E.C_ESP_FW_BEGIN, Esp.begin(len(IMG), IMG_CRC))
    assert st == E.OK and Esp.fw(d)['dsu']['rx_next'] == 0


def test_data_refusals(e):
    assert e.cmd(E.C_ESP_FW_DATA, Esp.data_req(IMG, 0, 4064))[:3:2] == (E.E_STATE, 18)
    bad = b'\0' + IMG[1:]
    assert e.cmd(E.C_ESP_FW_BEGIN, Esp.begin(len(bad), zlib.crc32(bad)))[0] == E.OK
    st, _, det, t = e.cmd(E.C_ESP_FW_DATA, Esp.data_req(bad, 0, 4064))
    assert (st, det, t) == (E.E_STATE, 0x0107, 'IMAGE')
    x = Esp()
    assert x.cmd(E.C_ESP_FW_BEGIN, Esp.begin(len(IMG), IMG_CRC ^ 1))[0] == E.OK
    off = 0
    st = E.OK
    while st == E.OK and off < len(IMG):
        st, d, det, _ = x.cmd(E.C_ESP_FW_DATA, struct.pack('<III', len(IMG), off, IMG_CRC ^ 1) + IMG[off:off + 4064])
        off += 4064
    assert (st, det) == (E.E_STATE, 0x0108)                                  # CRC
    y = Esp()
    y.mod_cfg(E.M_VERIFY_FAIL, 1)
    assert y.send_image(IMG)[::2] == (E.E_STATE, 0x0109)


def test_data_lost_piece_resent_by_rx_next(e):
    assert e.cmd(E.C_ESP_FW_BEGIN, Esp.begin(len(IMG), IMG_CRC))[0] == E.OK
    e.mod_cfg(E.M_DROP_FRAME, e.mod(E.S_FRAMES))                             # frame 9 lost (checksum)
    st, d, _, _ = e.cmd(E.C_ESP_FW_DATA, Esp.data_req(IMG, 0, 4064))
    assert st == E.OK and Esp.fw(d)['dsu']['rx_next'] == 0
    st, d, det = e.send_image(IMG)
    assert st == E.OK and Esp.fw(d)['dsu']['state'] == E.MS_READY


def test_pc_break_then_loader_reboot_continues(e):
    assert e.cmd(E.C_ESP_FW_BEGIN, Esp.begin(len(IMG), IMG_CRC, ver=b'0.14.3'))[0] == E.OK
    for off in (0, 4064):
        assert e.cmd(E.C_ESP_FW_DATA, Esp.data_req(IMG, off, 4064))[0] == E.OK
    e.L.h_reset_loader()                                                     # the PC is gone, the loader restarted
    st, d, _, _ = e.cmd(E.C_ESP_FW_BEGIN, Esp.begin(len(IMG), IMG_CRC, ver=b'0.14.3'))
    off = Esp.fw(d)['dsu']['rx_next']
    assert st == E.OK and off == 8128
    while off < len(IMG):
        st, d, _, _ = e.cmd(E.C_ESP_FW_DATA, Esp.data_req(IMG, off, 4064))
        off = Esp.fw(d)['dsu']['rx_next']
    assert Esp.fw(d)['dsu']['state'] == E.MS_READY


# ====================================================================== ESP_FW_APPLY and "apply"
def test_apply_refusals(e):
    assert e.cmd(E.C_ESP_FW_APPLY, apply_req())[:3:2] == (E.E_STATE, 18)
    ready(e)
    assert e.cmd(E.C_ESP_FW_APPLY, struct.pack('<II', len(IMG) + 1, IMG_CRC))[:3:2] == (E.E_STATE, 19)
    assert e.cmd(E.C_ESP_FW_APPLY, struct.pack('<II', len(IMG), IMG_CRC ^ 1))[:3:2] == (E.E_STATE, 19)
    e.L.h_q_refuse_post(1)                                                   # the screen is busy (L2-B does not post the question)
    assert e.cmd(E.C_ESP_FW_APPLY, apply_req())[:3:2] == (E.E_BUSY, 2)
    assert e.get(E.H_EQ_STATE) == E.EQ_NONE
    e.mod_cfg(E.M_SILENT, 1)
    assert e.cmd(E.C_ESP_FW_APPLY, apply_req())[:3:2] == (E.E_STATE, 16)
    assert e.mod(E.S_OP10 + 2) == 0


def _asked(e):
    ready(e)
    assert e.cmd(E.C_ESP_FW_APPLY, apply_req())[0] == E.OK


@pytest.mark.parametrize('case,state,reason', [
    ('ok', E.EQ_DONE, 0), ('restarted', E.EQ_DONE, 0), ('setboot', E.EQ_FAIL_MODULE, 10),
    ('fpga', E.EQ_FAIL_MODULE, 1), ('batt_low', E.EQ_FAIL_COND, 4), ('batt_unknown', E.EQ_FAIL_COND, 5),
    ('factory', E.EQ_FAIL_COND, 1), ('busy', E.EQ_FAIL_COND, 2), ('replaced', E.EQ_FAIL_COND, 19),
    ('gone', E.EQ_FAIL_COND, 18), ('silent_before', E.EQ_FAIL_COND, 16), ('silent_after', E.EQ_UNVERIFIED, 0)])
def test_apply_send_outcomes(e, case, state, reason):
    _asked(e)
    tx0 = e.mod(E.S_TX)                         # before "apply": the "state" read is transfers tx0…tx0+2, the frame is tx0+3
    if case == 'restarted':                     # replies are lost until the restart: the valid reply already comes from the new firmware
        e.L.mod_deaf_range(tx0 + 4, tx0 + 4 + 3 * 60)
    if case == 'setboot':
        e.mod_cfg(E.M_SETBOOT_FAIL, 1)
    if case == 'fpga':
        e.mod_cfg(E.M_FPGA, 1)
    if case == 'batt_low':
        e.env(batt=3)
    if case == 'batt_unknown':
        e.env(batt=0xFF)
    if case == 'factory':
        e.env(mode=E.LDR_FACTORY)
    if case == 'busy':
        e.env(busy=1)
    if case == 'replaced':
        assert e.http_image(E.esp_image(21000, seed=5)) == 0
    if case == 'gone':
        e.L.mod_cpu_begin(1000, 5, 1, b'')                                  # a trial on top: the image is discarded
    if case == 'silent_before':
        e.mod_cfg(E.M_SILENT, 1)
    if case == 'silent_after':
        e.mod_cfg(E.M_SILENT_FROM_TX, tx0 + 4)
    r = e.q_confirm()
    assert (r, e.get(E.H_EQ_STATE), e.get(E.H_EQ_REASON)) == (state, state, reason)
    assert e.mod(E.S_OP10 + 2) == (1 if state in (E.EQ_DONE, E.EQ_FAIL_MODULE, E.EQ_UNVERIFIED) else 0)
    if case == 'restarted':
        assert e.mod(E.S_RESTARTS) == 1 and e.mod(E.S_PENDING) == 1
    e.mod_cfg(E.M_SILENT, 0)
    e.mod_cfg(E.M_SILENT_FROM_TX, -1)
    e.env()
    st, d, _, _ = e.cmd(E.C_ESP_FW_STAT)
    assert Esp.fw(d)['state'] == state


def test_decline_drops_image_and_remembers(e):
    _asked(e)
    e.q_refused(E.EQ_DECLINED)
    st, d, _, _ = e.cmd(E.C_ESP_FW_STAT)
    f = Esp.fw(d)
    assert (f['state'], f['flags'] & E.EQF_DROPPED) == (E.EQ_DECLINED, E.EQF_DROPPED)
    assert f['dsu']['state'] == E.MS_IDLE and e.mod(E.S_OP10 + 4) == 1 and e.mod(E.S_OP10 + 2) == 0
    ready(e)                                                                 # the same image again — not asked
    assert e.cmd(E.C_ESP_FW_APPLY, apply_req())[:3:2] == (E.E_STATE, 26)
    other = E.esp_image(20010, seed=3)
    ready(e, other)
    assert e.cmd(E.C_ESP_FW_APPLY, apply_req(other))[:3:2] == (E.E_STATE, 3)     # a different one — not earlier than 60 s
    e.wait_ms(60000)
    st, d, _, _ = e.cmd(E.C_ESP_FW_APPLY, apply_req(other))
    assert st == E.OK and e.get(E.H_Q_POSTS) == 2
    e.q_refused(E.EQ_TIMEOUT)
    assert e.get(E.H_EQ_STATE) == E.EQ_TIMEOUT
    e.L.h_reset_loader()                                                     # loader restart: the memory is lost
    ready(e)
    assert e.cmd(E.C_ESP_FW_APPLY, apply_req())[0] == E.OK


def test_decline_with_silent_module_no_dropped_flag(e):
    _asked(e)
    e.mod_cfg(E.M_SILENT, 1)
    e.q_refused(E.EQ_DECLINED)
    assert e.get(E.H_EQ_STATE) == E.EQ_DECLINED and not e.get(E.H_EQ_FLAGS) & E.EQF_DROPPED
    assert e.get(E.H_OPEN) == 0


# ====================================================================== confirmation, cancel, restart
def _on_trial(e):
    _asked(e)
    assert e.q_confirm() == E.EQ_DONE
    e.wait_ms(1500)


def test_confirm_refusals_and_rollback(e):
    st, _, det, t = e.cmd(E.C_ESP_FW_CONFIRM)
    assert (st, det, t) == (E.E_STATE, 0x010E, 'NOTHING')
    _on_trial(e)
    e.mod_cfg(E.M_DROP_FRAME, e.mod(E.S_FRAMES) + 2)          # after the "state" reads (DSU1; 3.1.0: and DSC1) the "confirm" frame is lost
    e.mod_cfg(E.M_ROLLBACK_IN_US, 50000)                      # and the ESP module rolls back to the previous one by itself (before the 100 ms pause)
    st, _, det, _ = e.cmd(E.C_ESP_FW_CONFIRM)
    assert (st, det) == (E.E_STATE, 25)


def test_confirm_not_done_detail24(e):
    _on_trial(e)
    e.mod_cfg(E.M_MARKVALID_FAIL, 1)
    assert e.cmd(E.C_ESP_FW_CONFIRM)[:3:2] == (E.E_STATE, 24)
    x = Esp()
    _on_trial(x)
    x.mod_cfg(E.M_SILENT_FROM_TX, x.mod(E.S_TX) + 4)
    assert x.cmd(E.C_ESP_FW_CONFIRM)[:3:2] == (E.E_STATE, 24)
    assert x.get(E.H_C7) == 0


def test_cancel(e):
    ready(e)
    st, d, _, _ = e.cmd(E.C_ESP_FW_CANCEL)
    assert st == E.OK and Esp.fw(d)['dsu']['state'] == E.MS_IDLE
    _asked(e)
    e.q_confirm()
    st, _, det, t = e.cmd(E.C_ESP_FW_CANCEL)                  # APPLYING: the ESP module refuses with STATE
    assert (st, det) in ((E.E_STATE, 0x010B), (E.OK, 0))


def test_restart_0142_unsupported(e):
    st, _, det, _ = e.cmd(E.C_ESP_RESTART)
    assert (st, det) == (E.E_UNSUPPORTED, 21)
    assert e.mod(E.S_OP10 + 5) == 1 and e.mod(E.S_RESTARTS) == 0


def test_restart_0143(e):
    e.mod_cfg(E.M_V0143, 1)
    st, d, _, _ = e.cmd(E.C_ESP_RESTART)
    assert st == E.OK and len(d) == 144 and Esp.dsu(d)['op'] == 5
    e.wait_ms(400)
    assert e.mod(E.S_RESTARTS) == 0                            # not earlier than 0.5 s after the reply
    e.wait_ms(300)
    assert e.mod(E.S_RESTARTS) == 1
    x = Esp()
    x.mod_cfg(E.M_V0143, 1)
    assert x.cmd(E.C_ESP_FW_BEGIN, Esp.begin(len(IMG), IMG_CRC))[0] == E.OK
    assert x.cmd(E.C_ESP_RESTART)[:3:2] == (E.E_BUSY, 0x0113)
    x.cmd(E.C_ESP_FW_CANCEL)
    x.mod_cfg(E.M_FPGA, 1)
    assert x.cmd(E.C_ESP_RESTART)[:3:2] == (E.E_BUSY, 0x0101)


def test_restart_answer_lost_detail24_one_frame(e):
    e.mod_cfg(E.M_V0143, 1)
    e.mod_cfg(E.M_CORRUPT_READ, 0)
    st, _, det, _ = e.cmd(E.C_ESP_RESTART)
    assert (st, det) == (E.E_STATE, 24)
    assert e.mod(E.S_OP10 + 5) == 1                            # direct read in one attempt: the frame is not repeated


def test_stale_reply_rejected_by_seq(e):
    """A checksum-valid reply to the previous frame (which opened the window) is not accepted: wrong number — the frame is repeated (class A)."""
    assert e.cmd(E.C_ESP_FW_STAT)[0] == E.OK                    # the previous reply is DSU1 with its own number
    n0 = e.mod(E.S_OP10 + 0)
    e.mod_cfg(E.M_STALE_READ, e.mod(E.S_MISO))
    st, d, _, _ = e.cmd(E.C_ESP_FW_STAT)
    assert st == E.OK and e.mod(E.S_OP10 + 0) - n0 == 2


def test_slow_class_a_goes_to_wait_state(e):
    """A prolonged class A (the first "begin" after the ESP module starts, upd_esp.c:89-95): 3 failures — wait for the state, the
    result follows the state; a long erase after a chunk — the same."""
    e.delay(10, 1, 200000)
    st, d, det, _ = e.cmd(E.C_ESP_FW_BEGIN, Esp.begin(len(IMG), IMG_CRC, ver=b'0.14.3'))
    assert st == E.OK and Esp.fw(d)['dsu']['state'] == E.MS_RX and e.mod(E.S_OP10 + 1) == 3
    e.delay(9, 7, 1500000)
    st, d, det, _ = e.cmd(E.C_ESP_FW_DATA, Esp.data_req(IMG, 0, 4064))
    assert st == E.OK and Esp.fw(d)['dsu']['rx_next'] == 4064


# ====================================================================== polling in the menu
def test_poll_period_1s(e):
    e.menu(10000)
    n = e.mod(E.S_OP10 + 0)
    assert 9 <= n <= 11
    assert e.get(E.H_POLL_FAILS) == 0


def test_poll_silent_window_backoff(e):
    """The ESP module is silent: the poll period counts from the closing of the previous one's window (3025 ms, S-7; follow-up 1
    of L2-S, review N-1 — NOR is free between polls): 3025 + 1000 ms, after 8 unanswered — 3025 + 10 000 ms; the first reply —
    once per 1 s again."""
    e.mod_cfg(E.M_SILENT, 1)
    times, tx = [], 0
    for _ in range(900):                                       # 90 s
        e.menu(100)
        if e.mod(E.S_TX) != tx:
            tx = e.mod(E.S_TX)
            times.append(e.now())
            if e.L.h_nor_free():                               # a just-unanswered poll: NOR is busy
                raise AssertionError('nor_free right after an unanswered poll')
    gaps = [b - a for a, b in zip(times, times[1:])]
    assert all(3900 <= g <= 4200 for g in gaps[:7]), gaps
    assert gaps[7:] and all(12900 <= g <= 13200 for g in gaps[7:]), gaps[7:]   # instants — in 100 ms steps
    assert e.get(E.H_POLL_FAILS) >= 8
    e.mod_cfg(E.M_SILENT, 0)
    e.menu(11000)
    assert e.get(E.H_POLL_FAILS) == 0
    tx = e.mod(E.S_TX)
    e.menu(3000)
    assert e.mod(E.S_TX) - tx in (6, 9, 12)


@pytest.mark.parametrize('mode,busy,q', [(E.LDR_FACTORY, 0, 0), (E.LDR_MENU, 1, 0), (E.LDR_MENU, 0, 1)])
def test_poll_stops(e, mode, busy, q):
    e.env(mode=mode, busy=busy, upd_q=q)
    e.menu(5000)
    assert e.mod(E.S_TX) == 0


def test_poll_wifi_image_question(e):
    assert e.http_image(IMG) == 0                              # the image was accepted over HTTP, waiting to be applied
    e.env(batt=3)
    e.menu(3000)
    assert e.get(E.H_Q_POSTS) == 0                            # battery below 40 % — the image waits
    e.env(batt=7)
    e.menu(1100)
    assert e.get(E.H_Q_POSTS) == 1 and e.get(E.H_Q_CH) == E.CH_WIFI
    st, d, _, _ = e.cmd(E.C_ESP_FW_STAT)
    f = Esp.fw(d)
    assert (f['state'], f['ch'], f['flags'] & E.EQF_POLL) == (E.EQ_WAIT, E.CH_WIFI, E.EQF_POLL)
    tx = e.mod(E.S_TX)
    e.menu(3000)
    assert e.mod(E.S_TX) == tx                                # polling stops while the question is up
    e.q_refused(E.EQ_DECLINED)
    assert e.mod(E.S_STATE) == E.MS_IDLE
    assert e.http_image(IMG) == 0                              # the same image again
    e.menu(70000)
    assert e.get(E.H_Q_POSTS) == 1                            # the question is not repeated
    other = E.esp_image(20200, seed=9)
    assert e.http_image(other) == 0
    e.menu(1100)
    assert e.get(E.H_Q_POSTS) == 2
    assert e.q_confirm() == E.EQ_DONE


def test_poll_cpu_image_no_question(e):
    ready(e)                                                   # an image from the processor (source 1)
    e.menu(5000)
    assert e.get(E.H_Q_POSTS) == 0


def test_poll_cooldown_60s(e):
    assert e.http_image(IMG) == 0
    e.menu(1100)
    e.q_refused(E.EQ_TIMEOUT)
    other = E.esp_image(20200, seed=9)
    assert e.http_image(other) == 0
    e.menu(30000)
    assert e.get(E.H_Q_POSTS) == 1
    e.menu(32000)
    assert e.get(E.H_Q_POSTS) == 2


# ====================================================================== S-7: long processing, residual risk
@pytest.mark.parametrize('ms', [5, 45, 150, 400, 2900, 5000, 6000])
def test_c7_long_processing_class_b(ms):
    x = Esp()
    _asked(x)
    x.delay(10, 2, ms * 1000)
    r = x.q_confirm()
    assert r in (E.EQ_DONE, E.EQ_UNVERIFIED)
    assert x.get(E.H_C7) == 0
    if ms <= 2900:
        assert r == E.EQ_DONE


def test_c7_residual_risk_beyond_6s_is_detected():
    """Processing longer than ≈ 6.1 s (3000 ms wait + 100 ms pause + 3025 ms) — a queued window opens after the loader has
    considered the line free: the residual risk named in the loader spec (the threshold there is ≈ 3.1 s — counted from the
    frame; here — from the last transfer). The model sees it."""
    x = Esp()
    _asked(x)
    x.delay(10, 2, 6400000)
    x.q_confirm()
    assert x.get(E.H_C7) > 0


# ====================================================================== a cut and silence at every step
def _nop(x):
    pass


def _prep_begin(x):
    x.cmd(E.C_ESP_FW_BEGIN, Esp.begin(len(IMG), IMG_CRC))


def _prep_net(x):
    x.cmd(E.C_ESP_NET_SET, Esp.net(1, b'Old', PW))


def _decline(x):
    x.q_refused(E.EQ_DECLINED)
    return (x.get(E.H_EQ_STATE),)


def _restart0143(x):
    x.mod_cfg(E.M_V0143, 1)


R16, R23, R24, R18 = (E.E_STATE, 16), (E.E_STATE, 23), (E.E_STATE, 24), (E.E_STATE, 18)
OKR = (E.OK, 0)
# scenario: preparation (no failures), last step (with a failure), allowed outcomes
SCEN = {
    'state': (_nop, lambda x: x.cmd(E.C_ESP_STATE), {OKR, R16}),
    'net': (_prep_net, lambda x: x.cmd(E.C_ESP_NET_SET, Esp.net(1, SSID, PW)), {OKR, R16, R23, R24}),
    'net_ap': (_nop, lambda x: x.cmd(E.C_ESP_NET_SET, Esp.net(2, b'', PW)), {OKR, R16, R23, R24}),
    'forget': (_prep_net, lambda x: x.cmd(E.C_ESP_NET_FORGET), {OKR, R16, R23, R24}),
    'begin': (_nop, lambda x: x.cmd(E.C_ESP_FW_BEGIN, Esp.begin(len(IMG), IMG_CRC)), {OKR, R24}),
    'probe': (_nop, lambda x: x.cmd(E.C_ESP_FW_BEGIN, Esp.begin(5000, 77, flags=1)), {OKR, R24}),
    'data': (_prep_begin, lambda x: x.cmd(E.C_ESP_FW_DATA, Esp.data_req(IMG, 0, 4064)), {OKR, R24, R18}),
    'apply': (ready, lambda x: x.cmd(E.C_ESP_FW_APPLY, apply_req()), {OKR, R16}),
    'stat': (_nop, lambda x: x.cmd(E.C_ESP_FW_STAT), {OKR}),
    'cancel': (ready, lambda x: x.cmd(E.C_ESP_FW_CANCEL), {OKR, R24}),
    'confirm': (lambda x: _on_trial(x), lambda x: x.cmd(E.C_ESP_FW_CONFIRM), {OKR, R16, R24}),
    'restart': (_restart0143, lambda x: x.cmd(E.C_ESP_RESTART), {OKR, R24}),
    'q_apply': (_asked, lambda x: (x.q_confirm(),), {E.EQ_DONE, E.EQ_FAIL_COND, E.EQ_FAIL_MODULE, E.EQ_UNVERIFIED}),
    'q_decline': (_asked, lambda x: _decline(x), {E.EQ_DECLINED}),
}


def _key(r):
    return r[0] if len(r) == 1 else (r[0], r[2])


def _last_step_tx(name):
    prep, last, _ = SCEN[name]
    x = Esp()
    prep(x)
    tx0 = x.mod(E.S_TX)
    last(x)
    return x.mod(E.S_TX) - tx0


@pytest.mark.parametrize('name', list(SCEN))
@pytest.mark.parametrize('fault', ['silent', 'drop', 'corrupt', 'nowin'])
def test_fault_on_every_step(name, fault):
    """An ESP module failure at every transfer of the last step: deaf from transfer k; frame k lost (checksum); read k corrupted;
    frame k processed without a window (flash write, RESET). The outcome is one of the allowed ones, S-7 has no violations, the
    password is nowhere."""
    prep, last, allowed = SCEN[name]
    n = _last_step_tx(name)
    assert n > 0
    for k in range(n + 1):
        x = Esp()
        prep(x)
        op2 = x.mod(E.S_OP10 + 2)
        if fault == 'silent':
            x.mod_cfg(E.M_SILENT_FROM_TX, x.mod(E.S_TX) + k)
        elif fault == 'drop':
            x.mod_cfg(E.M_DROP_FRAME, x.mod(E.S_FRAMES) + k)
        elif fault == 'corrupt':
            x.mod_cfg(E.M_CORRUPT_READ, x.mod(E.S_MISO) + k)
        else:
            x.mod_cfg(E.M_NOWIN_FRAME, x.mod(E.S_FRAMES) + k)
        r = last(x)
        assert _key(r) in allowed, (name, fault, k, r)
        assert x.get(E.H_C7) == 0, (name, fault, k, x.get(E.H_C7_WHERE))
        assert x.get(E.H_OPEN) == 0, (name, fault, k)
        assert x.scan(PW) == 0, (name, fault, k)
        assert x.mod(E.S_OP10 + 2) - op2 <= (1 if name == 'q_apply' else 0)


# ====================================================================== bypassing the question is impossible
def test_no_apply_without_confirmation_fuzz():
    rnd = random.Random(20261127)
    imgs = [E.esp_image(9000 + 500 * i, seed=i) for i in range(3)]
    for run in range(6):
        x = Esp()
        for step in range(120):
            c = rnd.choice(E.ESP_CMDS + [0x053A, 0x053B, 0x053C, 0x053D])   # 0x053A ESP_KEY_RELEASE; 3.1.0: ESP_FACTORY_RESET, _STAT; 0x053D free
            img = rnd.choice(imgs)
            p = {E.C_ESP_FW_BEGIN: Esp.begin(len(img), zlib.crc32(img), rnd.choice([0, 0, 1])),
                 E.C_ESP_FW_DATA: Esp.data_req(img, rnd.choice([0, 0, 4064, 8128]), rnd.choice([112, 4064, 50])),
                 E.C_ESP_FW_APPLY: apply_req(img), E.C_ESP_NET_SET: Esp.net(rnd.choice([1, 2, 4]), SSID, PW)}.get(c, b'')
            if rnd.random() < 0.1:
                p = bytes(rnd.getrandbits(8) for _ in range(rnd.randrange(0, 120)))
            x.cmd(c, p)
            if rnd.random() < 0.15:
                x.http_image(img)
            if rnd.random() < 0.2:
                x.menu(rnd.choice([16, 500, 1200, 3500]))
            if rnd.random() < 0.05:
                x.mod_cfg(E.M_SILENT, rnd.random() < 0.5)
            if rnd.random() < 0.05:
                x.mod_cfg(E.M_V0160, rnd.random() < 0.7)
            if rnd.random() < 0.1:
                x.rst_send_only()                             # the send without the confirmation: nothing may go out
            if x.get(E.H_Q_ACTIVE) and rnd.random() < 0.5:
                x.q_refused(rnd.choice([E.EQ_DECLINED, E.EQ_TIMEOUT]))
                x.rst_refused(rnd.choice([E.RQ_DECLINED, E.RQ_TIMEOUT]))
        assert x.mod(E.S_OP10 + 2) == 0, 'the "apply" frame went out without on-screen confirmation'
        assert x.mod(E.S_OP11X + 5) == 0, 'the "reset" frame went out without on-screen confirmation'
        assert x.get(E.H_C7) == 0
        assert x.scan(PW) == 0
