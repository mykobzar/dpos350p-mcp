"""P-8 B3 (F3): DESIGN_GET / DESIGN_LIST / DESIGN_SWITCH and GET_CAPS for the running FPGA design on the model (the real design.c, fpga_cmds.c, c1_cmds.c).
Samples — Ch-034; DESIGN_LIST of source 3 — bytes recorded BEFORE the code was written."""
import json
import struct

import pytest

from mcpscope.tools.c1.scen import model as M
from mcpscope.tools.l1 import link as L
from host.dpos2.mcp2 import caps as C

FAST_UC = 0xF2FA
DESIGN_GET, DESIGN_LIST, DESIGN_SWITCH = 0x0040, 0x0041, 0x0042
ARM, REGR16, TB_SET = 0x0F50, 0x0F5A, 0x0110

# Ch-034: answer data (64 bytes) FAST 0xF2FA, no calibration files, 1000 MS/s; bytes 24, 25 — the live FPGA design state 0x0040/41
GET_EXAMPLE = bytes.fromhex('02021001FAF20000' '010201641D01000C01010B010100007D' '5301' '0000' + '00' * 32 + '40420F00')
GET_REQ_FRAME = bytes.fromhex('A5 35 02 00 40 00 01 00 00 00 00 00 00 00 2E AD')
GET_RESP_FRAME = bytes.fromhex('A5 35 02 01 40 00 01 00 00 00 40 00 00 00 FB 1B') + GET_EXAMPLE + bytes.fromhex('36 06 A9 25')
# DESIGN_LIST, source 3, recorded before the code: (a) the FPGA design was loaded at this start — length 444426, CRC 0x2DF3657B; (b) not loaded
LIST_LOADED = bytes.fromhex('01200300' '02050000' 'FAF20000' '0AC80600' '7B65F32D' '46415354' + '00' * 8 + '00000000')
LIST_NOT_LOADED = bytes.fromhex('01200300' '02010000' 'FAF20000' '00000000' '00000000' '46415354' + '00' * 8 + '00000000')


@pytest.fixture(scope='module')
def exe():
    return M.build(family_build=FAST_UC)


@pytest.fixture
def m(exe):
    x = M.ModelLink(exe=exe, build_no=FAST_UC, caps=M.CAPS_FAST)
    yield x
    x.close()


def status(f, *a):
    try:
        f(*a)
    except L.DeviceError as e:
        return e.status, e.detail
    return 0, 0


def test_get_matches_example(m):
    m.request(ARM, struct.pack('<I', FAST_UC))
    m.set_charge(1)
    m.request(TB_SET, struct.pack('<IBBBBI', 1000000, 0xFF, 0, 0, 0, 0))
    got = m.request(DESIGN_GET)
    assert len(got) == 64 and got[:24] == GET_EXAMPLE[:24] and got[26:] == GET_EXAMPLE[26:]
    assert got[24] & 3 == 3 and got[25] >= 1                      # clocks locked and start done; the state is live
    # sample frames: request and answer (with the sample state) — the same bytes the model builds per the protocol spec
    assert M.frame(DESIGN_GET, 1) == GET_REQ_FRAME
    assert M.frame(DESIGN_GET, 1, GET_EXAMPLE, flags=1) == GET_RESP_FRAME


def test_list_source3_loaded_and_not_loaded(m):
    assert m.request(DESIGN_LIST) == LIST_NOT_LOADED               # no loader block
    m.set_image(True, 444426, 0x2DF3657B, usercode=FAST_UC)
    assert m.request(DESIGN_LIST) == LIST_LOADED
    m.set_image(False, 444426, 0x2DF3657B, usercode=FAST_UC)       # loaded not at this start: length and checksum are not given
    assert m.request(DESIGN_LIST) == LIST_NOT_LOADED
    m.set_image(True, 444426, 0x2DF3657B, usercode=0xC401)         # a block about another build — not ours
    assert m.request(DESIGN_LIST) == LIST_NOT_LOADED


def test_list_with_calibration_file(m):
    m.set_design_env(cal=((1, 1, 0xAABBCCDD, 0x104, 0x100), (0,) * 5))
    r = m.request(DESIGN_LIST)
    assert r[5] == 0x31 and r[4 + 28:4 + 32] == struct.pack('<I', 0xAABBCCDD)    # bit 0 running, bit 4, bit 5
    m.set_design_env(cal=((3, 0, 0, 0, 0), (0,) * 5))                # the file exists but is invalid: bit 4 without bit 5, no number
    r = m.request(DESIGN_LIST)
    assert r[5] == 0x11 and r[4 + 28:4 + 32] == bytes(4)


def test_switch_only_refuses_and_writes_nothing(m):
    m.request(ARM, struct.pack('<I', FAST_UC))
    w0 = m.counters()
    for payload in (b'', b'\x03\xa5\0\0\0\0\0\0', b'\x09' * 40):
        st, detail = status(m.request, DESIGN_SWITCH, payload)
        assert (st, detail) == (5, 0x0100)
    with pytest.raises(L.DeviceError) as e:
        m.request(DESIGN_SWITCH, b'\x03\xa5\0\0\0\0\0\0')
    assert e.value.text == 'switching: power off, then choose the design in the loader menu' and len(e.value.text) <= 64
    assert m.counters() == w0 and m.counters()['power_off'] == 0 and m.counters()['reboot'] == 0


@pytest.mark.parametrize('kw, want', [
    (dict(design=M.D_NONE), 0),                                    # no "our" ID
    (dict(design=M.D_STOCK), 1),
    (dict(mapv=0x01), 5),                                          # common map version not from the list
    (dict(bad_caps_sum=True), 6),                                  # the table is invalid
])
def test_get_never_refuses_and_never_writes(exe, kw, want):
    x = M.ModelLink(exe=exe, build_no=FAST_UC, caps=M.CAPS_FAST)
    x.set_design(**dict(dict(design=M.D_FAMILY, build_no=FAST_UC, mapv=0x10, caps=M.CAPS_FAST), **kw))
    try:
        got = x.request(DESIGN_GET)
        assert len(got) == 64 and got[0] == want and got[3] & 1
        assert got[1] == 0                                          # kind — only with result 2
        assert (got[8:24] == bytes(16)) == (want != 6)             # table — with results 2 and 6
        assert got[24:26] == bytes(2)                               # state — only with result 2
        c = x.counters()
        assert c['writes'] == 0 and c['stock_writes'] == 0 and c['family_bad_writes'] == 0 and c['power_off'] == 0
        assert x.request(DESIGN_LIST)[0] == 0                       # no family FPGA design — the list is empty
    finally:
        x.close()


def test_get_bad_length_and_admission_unchanged(m):
    assert status(m.request, DESIGN_GET, b'\0')[0] == 2 and status(m.request, DESIGN_LIST, b'\0')[0] == 2
    assert m.request(DESIGN_GET)[0] == 2                             # FPGA design identified but not admitted
    assert status(m.request, REGR16, struct.pack('<HB', 0x0030, 1))[0] == 8   # admission did not appear from DESIGN_GET
    m.request(ARM, struct.pack('<I', FAST_UC))
    m.request(DESIGN_GET)
    assert len(m.request(REGR16, struct.pack('<HB', 0x0030, 16))) >= 16        # the admitted one stayed admitted


def test_proto_minor_and_commands_in_caps(m):
    assert m.request(0x0002)[1] == 4                                 # P-10 Z1: 2.4 (TRIG_SET/TRIG_GET, Ch-037)
    c = json.loads(m.request(0x0010))
    assert c['proto'] == '2.4'
    assert {c['commands'][n]['cmd'] for n in ('DESIGN_GET', 'DESIGN_LIST', 'DESIGN_SWITCH')} == {0x40, 0x41, 0x42}
    assert 'designs_available' not in c                              # Ch-034


def test_caps_parsed_by_pc_and_describe_commands(m):
    m.request(ARM, struct.pack('<I', FAST_UC))
    caps = C.parse_caps(m.request(0x0010))                           # no errors: field types, command numbers
    assert caps['design']['kind_name'] == 'FAST' and caps['design']['caps']['frame_depth_words'] == 3072
    assert caps['design']['caps']['blocks']['ch2'] is False
    got = C.unpack_reply(C.command(caps, 'DESIGN_GET'), m.request(DESIGN_GET))
    assert got['result'] == 'family' and got['kind'] == 'FAST' and got['build'] == FAST_UC and got['r31'] == 2
    assert got['rate_ksps'] == 0 and '_short' not in got and '_tail_hex' not in got
    sw = C.command(caps, 'DESIGN_SWITCH')
    assert C.pack_params(sw, {'kind': 2, 'consent': 0xA5}) == bytes([2, 0xA5, 0, 0, 0, 0, 0, 0])
    with pytest.raises(C.CapsError):
        C.pack_params(sw, {'kind': 2, 'consent': 1})
    lst = C.command(caps, 'DESIGN_LIST')
    r = C.unpack_reply(lst, m.request(DESIGN_LIST))
    assert (r['n'], r['rec_len'], r['source']) == (1, 32, 3) and len(bytes.fromhex(r['_tail_hex'])) == 32


def test_modes_ch2_follows_table_bit5(exe):
    fast = M.ModelLink(exe=exe, build_no=FAST_UC, caps=M.CAPS_FAST)
    two = M.ModelLink(exe=exe, build_no=FAST_UC, caps=bytes(M.CAPS_FAST[:4]) + bytes([M.CAPS_FAST[4] | 0x20]) + bytes(M.CAPS_FAST[5:]))
    try:
        for x in (fast, two):
            x.request(ARM, struct.pack('<I', FAST_UC))
        mo = C.parse_caps(fast.request(0x0010))['modes']
        assert mo['one_channel']['available'] is True and mo['two_channel']['available'] is False
        assert 'bit 5' in mo['two_channel']['reason'] and mo['two_channel']['need_design'] and mo['two_channel']['detail'] == 0x0200
        mo = C.parse_caps(two.request(0x0010))['modes']
        assert mo['two_channel']['available'] is True
        assert C.parse_caps(two.request(0x0010))['design']['caps']['blocks']['ch2'] is True
    finally:
        fast.close()
        two.close()


def test_modes_without_admitted_design(m):
    mo = C.parse_caps(m.request(0x0010))['modes']
    assert mo['one_channel']['available'] is False and mo['two_channel']['available'] is False and 'reason' in mo['two_channel']


def test_sample_rates_calibration_only_from_good_file(m):
    m.request(ARM, struct.pack('<I', FAST_UC))
    sr = C.parse_caps(m.request(0x0010))['sample_rates']
    assert (sr['min'], sr['max'], sr['step']) == (800000, 1000000, 1) and 'calibrated' not in sr   # no file — no info
    m.set_design_env(cal=((3, 0, 0, 0, 0), (0,) * 5), rx_ksps=(850000,))                          # the file is invalid — no guessing
    assert 'calibrated' not in C.parse_caps(m.request(0x0010))['sample_rates']
    m.set_design_env(cal=((1, 1, 7, 0x100, 0x100), (0,) * 5), rx_ksps=(850000, 950000, 1000000))
    sr = C.parse_caps(m.request(0x0010))['sample_rates']
    assert sr['calibrated']['rx_delay'] == {'any': False, 'exact': [850000, 950000, 1000000]}
