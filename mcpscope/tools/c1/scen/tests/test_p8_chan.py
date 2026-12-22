"""P-8 B1: channel inputs (chan.c) on the bench model — the app protocol commands 0x0100…0x0105 write exactly the S1 A7 registers; CH2 admission by
the capability table (0x0034 bit 5, M-4); anything not allowed — E_BAD_ARG without a write; relay window per safety rule item 11; return to the coarsest
range of both channels when the client leaves / on battery (fpga_gen_safe); 0x0308/0x0309 are still forbidden; the parameter
description for GET_CAPS is parsed by host/dpos2/mcp2/caps.py and packs the same layout as the previous core."""
import importlib.util
import json
import os
import struct

import pytest

from mcpscope.tools.c1.scen import model as M, scenarios as S
from mcpscope.tools.l1 import link as L

CH_SET, CH_GET, AUTOZERO, AUTOZERO_STAT, ZERO_GET, SETTINGS_GET = range(0x0100, 0x0106)
E_BAD_LEN, E_CONFLICT = 2, 14
F_ON, F_VDIV, F_PROBE, F_AC, F_BW, F_OFFSET, F_DUTY, F_OFFSET_UV = (1 << i for i in range(8))
CAPS_CH2 = bytes([1, 2, 1, 100, 0x1D | 0x20, 0x01, 0x00, 0x0C, 1, 0x01, 11, 1, 1, 0, 0])   # FAST + bit 5 "second channel"
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..', '..', '..', '..'))


def status(fn):
    try:
        fn()
    except L.DeviceError as x:
        return x.status, x.text
    return 0, ''


def arm(m):
    assert struct.unpack_from('<I', m.request(S.FPGA_ARM, struct.pack('<I', M.MODEL_BUILD)))[0] == 1


def ch_set(m, ch, mask, vdiv=0, probe=0, ac=0, bw=0, duty=0, on=0, pad=0, offset=0, offset_uv=0, seq=None):
    """Layout of the previous core: fw/core/cmds_v2.c:72-74, host/dpos2/calproc.py:418-420 ('<BBBBBBBBiIi' [+ u32 seq])."""
    p = struct.pack('<BBBBBBBBiIi', ch, mask, on, vdiv, probe, ac, bw, pad, offset, duty, offset_uv)
    return m.request(CH_SET, p + (struct.pack('<I', seq) if seq is not None else b''))


def ch_get(m, ch):
    o = m.request(CH_GET, bytes([ch]))
    assert len(o) == 28
    return dict(zip(('ch', 'on', 'vdiv', 'probe', 'ac', 'bw', 'bw_eff', 'flags'), o[:8]),
                duty=struct.unpack_from('<I', o, 8)[0], seq=struct.unpack_from('<I', o, 16)[0])


def relay(m):
    b = m.ctl(17)
    return struct.unpack_from('<II', b) + (b[9:29],)


@pytest.fixture
def fam():
    m = M.ModelLink(caps=M.CAPS_FAST)                # 0xF2FA: 0x0034 = 0x1D, no second channel
    arm(m)
    yield m
    m.close()


@pytest.fixture
def fam2():
    m = M.ModelLink(caps=CAPS_CH2)
    arm(m)
    yield m
    m.close()


# Command → writes (address, byte) per S1 A7. Cross-checked with fpga_map.c:260-323.
CASES = [
    (dict(mask=F_VDIV, vdiv=7), {0: [(0x0300, 7)], 1: [(0x0304, 7)]}),
    (dict(mask=F_BW, bw=2), {0: [(0x0301, 2)], 1: [(0x0305, 2)]}),
    (dict(mask=F_AC, ac=1), {0: [(0x0302, 1)], 1: [(0x0306, 1)]}),
    (dict(mask=F_DUTY, duty=0x0ABC), {0: [(0x0310, 0xBC), (0x0311, 0x0A)], 1: [(0x0312, 0xBC), (0x0313, 0x0A)]}),
    (dict(mask=F_VDIV | F_BW | F_AC | F_DUTY | F_PROBE, vdiv=11, bw=1, ac=1, duty=3900, probe=10),
     {0: [(0x0300, 11), (0x0301, 1), (0x0302, 1), (0x0310, 0x3C), (0x0311, 0x0F)],
      1: [(0x0304, 11), (0x0305, 1), (0x0306, 1), (0x0312, 0x3C), (0x0313, 0x0F)]}),
    (dict(mask=F_PROBE, probe=100), {0: [], 1: []}),
]


@pytest.mark.parametrize('ch', (0, 1))
@pytest.mark.parametrize('kw,want', CASES)
def test_ch_set_writes_exactly_s1_a7(fam2, ch, kw, want):
    n0 = len(fam2.writes())
    ch_set(fam2, ch, **kw)
    assert fam2.writes()[n0:] == want[ch]
    g = ch_get(fam2, ch)
    for k in ('vdiv', 'bw', 'ac', 'probe', 'duty'):
        if k in kw:
            assert g[k] == kw[k], (k, g)
    c = fam2.counters()
    assert c['family_bad_writes'] == 0 and relay(fam2)[1] == 0


def test_same_value_no_relay_write_and_seq(fam2):
    s0 = ch_get(fam2, 0)['seq']
    ch_set(fam2, 0, F_VDIV, vdiv=0)                                   # already 0 after loading (S1 A11): relays are not touched
    assert not [w for w in fam2.writes() if 0x0300 <= w[0] <= 0x0313] and ch_get(fam2, 0)['seq'] == s0
    ch_set(fam2, 0, F_VDIV, vdiv=5, seq=s0)
    assert status(lambda: ch_set(fam2, 0, F_VDIV, vdiv=6, seq=s0))[0] == E_CONFLICT
    assert ch_get(fam2, 0)['vdiv'] == 5


def test_relay_window_across_channels(fam2):
    """Safety rule item 11 — one window per device: relays CH1, CH2, CH1 in a row without violations (the model counts < 200 ms between changes)."""
    for ch, v in ((0, 3), (1, 4), (0, 9), (1, 1)):
        ch_set(fam2, ch, F_VDIV | F_AC | F_BW, vdiv=v, ac=v & 1, bw=v % 3)
    n, bad, _ = relay(fam2)
    assert n == 7 and bad == 0                                          # 7 changes: equal values are not written


def test_ch2_refused_without_bit5(fam):
    """0xF2FA: 0x0034 bit 5 = 0 — CH2 refused (CH_SET E_UNSUPPORTED, a direct write E_BAD_ARG per M-4), nothing is written."""
    n0 = len(fam.writes())
    st, txt = status(lambda: ch_set(fam, 1, F_VDIV, vdiv=5))
    assert st == S.E_UNSUPPORTED and 'bit 5' in txt
    for a, d in ((0x0304, [5]), (0x0305, [1]), (0x0306, [1]), (0x0312, [0x78, 0x05])):
        assert status(lambda: S.w16(fam, a, d))[0] == S.E_BAD_ARG, hex(a)
    assert fam.writes()[n0:] == [] and fam.counters()['family_bad_writes'] == 0
    ch_set(fam, 0, F_VDIV | F_BW | F_AC, vdiv=8, bw=1, ac=1)          # CH1 — works
    assert ch_get(fam, 0)['vdiv'] == 8 and ch_get(fam, 1)['on'] == 0


@pytest.mark.parametrize('kw,word', [
    (dict(mask=F_VDIV, vdiv=12), '0..11'), (dict(mask=F_BW, bw=3), '20 MHz'), (dict(mask=F_AC, ac=2), 'AC'),
    (dict(mask=F_PROBE, probe=2), '100'), (dict(mask=F_DUTY, duty=199), '200..3900'),
    (dict(mask=F_DUTY, duty=3901), '200..3900'), (dict(mask=F_VDIV, vdiv=5, pad=1), 'byte 7'),
])
def test_bad_values_refused_nothing_written(fam2, kw, word):
    n0 = len(fam2.writes())
    st, txt = status(lambda: ch_set(fam2, 0, **kw))
    assert st == S.E_BAD_ARG and word in txt, txt
    assert fam2.writes()[n0:] == []


def test_unsupported_parts(fam2):
    for mask in (F_ON, F_OFFSET, F_OFFSET_UV):
        assert status(lambda: ch_set(fam2, 0, mask | F_VDIV, vdiv=3, on=1))[0] == S.E_UNSUPPORTED
    for cmd, p in ((AUTOZERO, bytes(8)), (AUTOZERO_STAT, b''), (ZERO_GET, b'\0')):
        st, txt = status(lambda: fam2.request(cmd, p))
        assert st == S.E_UNSUPPORTED and 'B4' in txt
    assert status(lambda: ch_set(fam2, 2, F_VDIV, vdiv=3))[0] == S.E_BAD_ARG
    assert status(lambda: fam2.request(CH_SET, bytes(19)))[0] == E_BAD_LEN
    assert not [w for w in fam2.writes() if 0x0300 <= w[0] <= 0x03FF]


def test_mode_pin41_generator_pwm_still_refused(fam2):
    for a, d in ((0x0308, [0]), (0x0309, [0]), (0x0303, [0]), (0x0307, [0]), (0x0314, [0, 8]), (0x0316, [0, 8]),
                 (0x0300, [1, 1]), (0x0311, [5]), (0x0310, [0x78])):
        assert status(lambda: S.w16(fam2, a, d))[0] == S.E_BAD_ARG, hex(a)
    assert fam2.counters()['family_bad_writes'] == 0


def test_any_path_keeps_module_in_step_and_safe_returns_both(fam2):
    """A direct write (like RXCAL/LANECAL: FPGA_REGW16) is visible to the module; the client leaving (fpga_cmds_reset — the same fpga_gen_safe
    as at battery 10 % and on exit) returns V/div of both channels to 0 with the relay window."""
    S.w16(fam2, 0x0300, [9])
    assert ch_get(fam2, 0)['vdiv'] == 9
    ch_set(fam2, 1, F_VDIV | F_AC, vdiv=6, ac=1)
    fam2.ctl(40)                                                       # fpga_cmds_reset
    _, bad, regs = relay(fam2)
    assert regs[0] == 0 and regs[4] == 0 and regs[6] == 1 and bad == 0   # V/div — 0; CH2 coupling is not touched (as before)
    arm(fam2)
    assert ch_get(fam2, 0)['vdiv'] == 0 and ch_get(fam2, 1)['vdiv'] == 0


def test_settings_get_json(fam2):
    ch_set(fam2, 1, F_VDIV | F_BW, vdiv=10, bw=2)
    j = json.loads(fam2.request(SETTINGS_GET))
    assert j['channels'][1]['vdiv_mV'] == 10 and j['channels'][1]['bw_MHz'] == 20 and j['channels'][1]['writable']


def test_caps_description_parses_and_packs_old_layout(fam):
    spec = importlib.util.spec_from_file_location('mcp2caps', os.path.join(ROOT, 'host/dpos2/mcp2/caps.py'))
    C = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(C)
    caps = C.parse_caps(b'{"commands":{' + bytes(fam.ctl(69)) + b'}}')
    d = C.command(caps, 'CH_SET')
    got = C.pack_params(d, dict(ch=2, vdiv_mV=50, coupling='ac', bw_MHz=20, probe=10, duty=1500))
    assert got == struct.pack('<BBBBBBBBiIi', 1, F_VDIV | F_PROBE | F_AC | F_BW | F_DUTY, 0, 8, 10, 1, 2, 0, 0, 1500, 0)
    with pytest.raises(C.CapsError):
        C.pack_params(d, dict(ch=1, vdiv_mV=2))                        # 2 mV — not in the list
    ch_set(fam, 0, F_VDIV, vdiv=8)
    r = C.unpack_reply(C.command(caps, 'CH_GET'), fam.request(CH_GET, b'\0'))
    assert r['vdiv_mV'] == 50 and r['ch'] == 1


@pytest.mark.parametrize('to', [M.D_STOCK, 'other'])
def test_design_swapped_during_relay_wait_refused(fam2, to):
    """Review return (finding 1): the FPGA design changed while the command waited for the relay window (the ESP module loaded another one) → E_STATE, nothing
    written to 0x03xx, admission cleared."""
    ch_set(fam2, 0, F_VDIV, vdiv=5)                                    # the relay window is open — the next change waits 200 ms
    d, b = (M.D_STOCK, M.MODEL_BUILD) if to == M.D_STOCK else (M.D_FAMILY, M.MODEL_BUILD ^ 1)
    fam2.ctl(72, d, b & 0xFF, b >> 8)                                  # change the FPGA design at the first wait of the app
    n0 = len(fam2.writes())
    st, txt = status(lambda: ch_set(fam2, 0, F_VDIV, vdiv=6))
    assert st == S.E_STATE and 'changed' in txt
    assert not [w for w in fam2.writes()[n0:] if 0x0300 <= w[0] <= 0x03FF]
    assert fam2.counters()['stock_writes'] == 0                        # nothing went to the stock FPGA design
    assert status(lambda: S.w16(fam2, 0x0300, [7]))[0] == S.E_STATE    # admission cleared


def test_safe_return_not_by_mirror(fam2):
    """Review return (finding 2): the reset returns V/div of both channels even if the mirror does not know them (the read at FPGA_ARM did not
    succeed — here the relays are set bypassing the app after admission, mirror = 0)."""
    fam2.ctl(73, 0x00, 0x03, 9)
    fam2.ctl(73, 0x04, 0x03, 4)
    fam2.ctl(40)                                                       # fpga_cmds_reset → fpga_gen_safe
    _, bad, regs = relay(fam2)
    assert regs[0] == 0 and regs[4] == 0 and bad == 0
