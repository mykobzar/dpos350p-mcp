"""P-10 Z2 (F6): the PC library and MCP tools for C1TEST on the fake device ("PC without a device"): building the tools
from the C1TEST GET_CAPS (a real reply from P-9v3), a refusal naming the FPGA design and auto-switching (R-5), a series over USB and Wi-Fi, marking of doubtful frames,
unknown fields at the end of replies, volts by calibration = calculation, one header parser shared by the PC and the bench."""
import asyncio
import json
import os
import struct

import numpy as np
import pytest

from dpos2 import calfile as CF
from dpos2 import frame_header as FH
from dpos2 import series as SR
from dpos2 import series_rx as RX
from dpos2.fake_device import Impair
from dpos2.mcp2 import caps as C
from dpos2.mcp2.fake2 import CAPS_C1TEST, FakeC1Test
from dpos2.mcp2.fake_usb import FakeUsb
from dposlib.client import Dpos

HERE = os.path.dirname(__file__)
needs_so = pytest.mark.skipif(not os.path.exists(os.path.join(HERE, '..', 'dpos2', '_dps2usb.so')), reason='no _dps2usb.so')


@pytest.fixture
def srv(tmp_path, monkeypatch):
    monkeypatch.setenv('DPOS_SCOPE_DATA', str(tmp_path / 'data'))
    monkeypatch.setenv('DPOS2_UDP_PORT', '0')
    monkeypatch.setenv('DPOS2_PC_IP', '127.0.0.1')
    from dpos2.mcp2 import server
    made = []

    def make(**kw):
        d = FakeC1Test(0, **kw)
        made.append(d)
        monkeypatch.setenv('DPOS2_ESP', '127.0.0.1:%d' % d.http_port)
        server.D.drop()
        server.D.switches = 0
        server.D.spec = 'tcp:127.0.0.1:%d' % d.port
        return server, d
    yield make
    server = __import__('dpos2.mcp2.server', fromlist=['D'])
    server.D.drop()
    for d in made:
        d.close()


def call(m, tool, **args):
    r = asyncio.run(m.mcp.call_tool(tool, args))
    assert not r.is_error, r.content[0].text
    if r.structured_content is not None:
        return r.structured_content.get('result', r.structured_content)
    return json.loads(r.content[0].text)


def call_err(m, tool, **args):
    from mcp.server.mcpserver.exceptions import ToolError
    try:
        r = asyncio.run(m.mcp.call_tool(tool, args))
    except ToolError as e:
        return str(e)
    assert r.is_error
    return r.content[0].text


# ---------- GET_CAPS C1TEST: layouts and sections ----------
def test_caps_c1test_sections_and_layouts():
    caps = C.parse_caps(json.dumps(CAPS_C1TEST).encode())
    s = C.describe(caps)
    assert s['design']['kind_name'] == 'FAST' and s['design']['build'] == CAPS_C1TEST['design']['build'] and s['design']['caps']['frame_words'] == 3072
    assert s['design_modes']['series']['available'] and not s['design_modes']['two_channel']['available']
    assert s['design_modes']['two_channel']['need_design'] and 'second channel' in s['design_modes']['two_channel']['reason']
    assert 'builtin_layouts' not in caps                                    # the PC has no layouts: everything comes from GET_CAPS (c1layouts removed)
    d = C.command(caps, 'SERIES_ARM')
    # example Ch-036: N 500, pre 24 320, post 24 304, normal trigger, limit 10 s — the request byte for byte
    p = C.pack_params(d, dict(n=500, pre=24320, post=24304, limit_ms=10000))
    assert p.hex(' ') == ('f4 01 00 00 00 5f 00 00 f0 5e 00 00 01 00 00 00 00 00 00 00 10 27 00 00 00 00 00 00 00 00 00 00')
    rep = bytes.fromhex('01000000 005f0000 f05e0000 00be0000 aa030000 f4010000 f005 ef05 0800 01 08 00c00000 00000000'.replace(' ', ''))
    r = C.unpack_reply(d, rep)
    assert (r['id'], r['pre'], r['post'], r['frame_samples'], r['fit'], r['n']) == (1, 24320, 24304, 48640, 938, 500)
    assert (r['pre_words'], r['post_words'], r['lines'], r['channels'], r['frame_bits'], r['frame_bytes']) == (1520, 1519, 8, 1, 8, 49152)


def test_stat_real_reply_and_unknown_tail():
    caps = C.parse_caps(json.dumps(CAPS_C1TEST).encode())
    raw = open(os.path.join(HERE, 'data', 'p9_c14_stat.bin'), 'rb').read()       # a real device reply (P-9v3), 160 bytes
    r = C.unpack_reply(C.command(caps, 'SERIES_STAT'), raw)
    assert r['state'] == 'ready' and r['stop_reason'] == 'count' and r['ready'] == 1024 and r.get('_short')     # the old app (160 B) is shorter than the new one (176): read as is
    r = C.unpack_reply(C.command(caps, 'SERIES_STAT'), raw + bytes(16) + b'\xAA' * 8)          # new fields go at the end
    assert r['ready'] == 1024 and r['_tail_hex'] == 'aa' * 8


def test_header_single_parser_with_stand():
    import sys
    sys.path.insert(0, os.path.join(HERE, '..', '..', 'mcpscope', 'tools', 'c1', 'ref'))
    import s1ref
    assert s1ref.parse_header is FH.parse_header and s1ref.Header is FH.Header and s1ref.S1Violation is FH.S1Violation


# ---------- MCP tools ----------
def test_tools_from_c1test_caps(srv):
    m, d = srv()
    s = call(m, 'scope_status')
    assert s['capabilities']['design']['kind_name'] == 'FAST' and s['capabilities']['series']
    assert s['fpga_arm']['armed']
    g = call(m, 'scope_design')
    assert g['kind'] == 'FAST' and g['build'] == '0xF2FA' and g['designs'][0]['kind'] == 'FAST'
    r = call(m, 'scope_channel', ch=1, vdiv_mV=500, probe=10)
    assert r['reply']['vdiv_mV'] == 500 and d.ch[0]['probe'] == 10
    assert call(m, 'scope_timebase', rate_ksps=1000000)['reply']['rate_ksps'] == 1000000 and d.ksps == 1000000
    assert 'outside' in call_err(m, 'scope_timebase', rate_ksps=1100000)
    t = call(m, 'scope_trigger', params=dict(a_slope='fall', a_level=100 * 256, a_hyst=3 * 256))
    assert t['reply']['level_code'] == 100 and t['reply']['hyst_code'] == 3 and t['reply']['reg_0411'] == 2
    assert d.trig['slope'] == 1 and d.trig['level'] == 100


# ---------- refusal "design X needed" and auto-switching (R-5) ----------
def test_need_design_refusal_as_is_when_loader(srv):
    m, d = srv(design_kind=1, switch='loader')
    e = call_err(m, 'scope_series_arm', frames=5)
    assert 'FAST' in e and 'loader menu' in e and d.switches == []


def test_need_design_auto_switch_returns_reply_as_is(srv):
    m, d = srv(design_kind=1, switch='ok')
    r = call(m, 'scope_series_arm', frames=5, pre=64, post=400)
    a = r['armed']
    assert d.switches == [2] and a['design_switch']['to'] == 'FAST' and 'NOT repeated' in a['note']
    assert 'series_id' not in a and d.ser is None                      # the command is not repeated


def test_auto_switch_limited_and_can_be_off(srv, monkeypatch):
    m, d = srv(design_kind=1, switch='ok')
    monkeypatch.setenv('DPOS_SCOPE_AUTOSWITCH', '0')
    assert 'FAST' in call_err(m, 'scope_series_arm', frames=5) and d.switches == []
    monkeypatch.setenv('DPOS_SCOPE_AUTOSWITCH', '1')
    m.D.switches = m.D.MAX_SWITCHES
    assert 'auto-switches' in call_err(m, 'scope_series_arm', frames=5) and d.switches == []


def test_event_source_missing_is_need_design_without_kind(srv, monkeypatch):
    """Ch-037 no. 2: mode 9/10 → E_UNSUPPORTED 0x0200 "design needed", kind unknown: no auto-switching, the refusal as is, nothing is sent."""
    m, d = srv()
    e = call_err(m, 'scope_series_arm', frames=5, event='timed', period_words=100)
    assert 'design' in e.lower() and 'unknown' in e and d.switches == [] and d.ser is None
    e = call_err(m, 'scope_series_arm', frames=5, event='generator')
    assert 'unknown' in e and d.switches == []


def test_arm_refusals(srv):
    m, d = srv()
    assert 'period_words' in call_err(m, 'scope_series_arm', frames=5, event='timed')
    assert 'outside' in call_err(m, 'scope_series_arm', frames=0)                       # checked on the PC
    assert 'answered with an error' in call_err(m, 'scope_series_arm', frames=5, pre=60000, post=0)   # device refusal: the frame is longer than the limit
    d.guard = 2
    assert 'battery' in call_err(m, 'scope_series_arm', frames=5)


# ---------- series: USB ----------
HOOKS = {3: dict(flags=1 << 4), 5: dict(bad_header=1), 7: dict(flags=1 << 3), 10: dict(skip=2), 12: dict(fifo=1), 14: dict(flags=1 << 6)}


@needs_so
def test_series_usb_marks_and_volts(srv):
    m, d = srv(extra_tail=8, series_hooks=HOOKS)
    tr = FakeUsb(d, d.usb_on_cmd)
    dev = Dpos(tr, timeout=1.0)
    m.D.drop()
    m.D.spec = 'usb2'
    m.D.dev, m.D.info, m.D.caps = dev, dev.get_info(), None
    r = call(m, 'scope_series_arm', frames=20, pre=64, post=400)
    assert r['armed']['frame_samples'] == 480 and r['armed']['_tail_hex'] == 'aa' * 8
    st = call(m, 'scope_series_stat')
    assert st['state'] == 'ready' and st['ready'] == 20 and st['bit4'] == 1 and st['bit6'] == 1 and st['bit3'] == 1
    out = call(m, 'scope_series_read', name='u1')
    assert out['transport'] == 'usb' and out['counters']['frames'] == 20 and out['problems'] == []
    # doubtful frames are marked, not dropped: flags 4, 6, corrupted header, FIFO, a gap before the frame; flag 3 — separately
    assert sorted(out['doubtful_frames']) == [3, 5, 10, 12, 14] and out['counters']['bit3_missed'] == 1
    sd = SR.load(out['dps2'])
    assert sd.frames[5]['header'] is None and 'bad_header' in sd.frames[5]['reasons']
    assert 'gap_before' in sd.frames[10]['reasons'] and 'fifo' in sd.frames[12]['reasons']
    assert not sd.frames[7]['doubtful']
    for i in (0, 4, 19):                               # frame bit for bit
        assert sd.codes[i].tobytes() == d.frame(i)[1] and sd.frames[i]['place'] == 64 + EDGE
    chk = SR.check_places(sd)          # Ts-10: the position from the header = recomputed on the PC
    assert chk['mismatched'] == 0 and chk['checked'] == 19 and chk['unsure'] == 0
    assert out['frames_per_s_by_stamps'] == pytest.approx(950e6 / (4000 * 16), rel=1e-6)    # stamps every 4000 words
    # volts: no scale for the V/div → a refusal with a reason, the codes stay
    v = call(m, 'scope_series_view', file='u1', frame=0, units='auto')
    assert v['unit'] == 'volts' and v['trigger_sample'] == 64 + EDGE and v['vpp'] > 0


EDGE = 3


# ---------- series: Wi-Fi ----------
def test_series_wifi_big_frames_bit_exact_with_loss(srv):
    m, d = srv(imp=Impair(drop=0.08, seed=5))
    r = call(m, 'scope_series_arm', frames=3, pre=24320, post=24304)
    assert r['armed']['frame_samples'] == 48640
    out = call(m, 'scope_series_read', transport='wifi', name='w1')
    assert out['transport'] == 'wifi' and out['problems'] == [] and out['counters']['frames'] == 3
    sd = SR.load(out['dps2'])
    assert all(f['parts'] == 35 for f in sd.frames)    # kind 5 (16 + 1412) + 34 blocks of kind 0
    for i in range(3):
        assert sd.codes[i].tobytes() == d.frame(i)[1] and sd.frames[i]['header'].event_word == 1520
    assert out['receive']['missing'] == 0


def test_wifi_unrecoverable_block_is_marked_not_hidden(srv):
    m, d = srv(imp=Impair(force_drop=(4,), resend_drop=1.0), ring_lost=(4,))
    call(m, 'scope_series_arm', frames=2, pre=24320, post=24304)
    out = call(m, 'scope_series_read', transport='wifi', name='w2')
    assert out['problems']                              # the hole is visible: a block is wiped — the file is not passed off as whole
    assert 'file inconsistencies' in ' '.join(out['caveats'])


# ---------- volts by calibration = calculation ----------
def test_volts_by_calibration_equals_calc():
    codes_lvls = [(0.0, 62.0), (1.0, 90.0), (2.0, 118.5), (3.0, 146.0)]
    row, fit = SR.scale_row_from_levels(4, 2048, [v for v, _ in codes_lvls], [c for _, c in codes_lvls])
    f = CF.CalFile('00112233445566778899aabbccddeeff', 0xF2FA, created=1)
    f.add(CF.T_SCALE, dict(channel=0, rows=[row]))
    x = np.arange(256, dtype=np.uint8)
    row2 = CF.CalFile.from_bytes(f.to_bytes()).find(CF.T_SCALE, channel=0)['rows'][0]      # as in the file (with the stored rounding)
    assert row2['codes_per_volt'] == pytest.approx(fit['codes_per_volt'], rel=1e-3) and row2['zero'] == pytest.approx(fit['zero'], abs=0.01)
    for probe in (1, 10):
        v = SR.frame_volts(x, f.to_bytes(), 4, 2048, probe)
        assert np.allclose(v, (x - row2['zero']) / row2['codes_per_volt'] * probe)
    with pytest.raises(SR.SeriesError, match='probe'):
        SR.frame_volts(x, f, 4, 2048, None)
    with pytest.raises(SR.SeriesError, match='no scale'):
        SR.frame_volts(x, f, 7, 2048, 1)
    with pytest.raises(SR.SeriesError, match='calibration'):
        SR.frame_volts(x, None, 4, 2048, 1)


# ---------- acceptance scenario on the fake device ----------
def test_accept_c1test_on_fake(srv, tmp_path, monkeypatch):
    import sys
    sys.path.insert(0, os.path.join(HERE, '..', '..', 'tools'))
    import mcp2_accept as A
    m, d = srv()
    d.live_check = True
    spec = m.D.spec

    class StubSig:                                     # the same as f2frame.Sig, but without the bench FAST_FRAME: requests go over the live MCP connection
        def __init__(self, D, mvs=None):
            self.D, self.g_hex, self.levels_result, self.idx, self.vdiv_mv, self.steps = D, None, None, 7, 100, []

        def start(self):
            self.g_hex = self.D.open().request(0x0F5D, bytes([1])).hex()      # E_STATE "FPGA_ARM first" if the connection is not armed
            self.levels_result = (128, 4)
            self.D.open().request(0x0F59 if False else 0x0101, bytes([0]))
            self.D.dev.request(0x0100, struct.pack('<BBBBBBBBiIi', 0, 2, 0, 7, 0, 0, 0, 0, 0, 0, 0))   # CH1 → 100 mV/div (index 7), as the level search does
            return self

        def again(self):
            self.D.ensure_armed()
            self.D.open().request(0x0F5D, bytes([1]))

        def stop(self):
            self.D.open().request(0x0F5B)
    monkeypatch.setattr(A, 'make_sig', lambda D, mvs=None: StubSig(D, mvs))
    rc = A.main(['--c1test', '--port', spec, '--wifi', spec, '--signal-ready', '--frames', '40', '--no-so-check', '--out', str(tmp_path / 'acc'),
                 '--step-timeout', '0', '--steps', 'status,f_design,f_signal,f_channel,f_timebase,f_trigger,f_series_wifi,f_c6,f_c10'])
    rep = json.load(open(tmp_path / 'acc' / 'mcp2_accept.json'))
    st = {s['step']: s for s in rep['steps']}
    bad = {k: v.get('reason') or [c for c in v.get('checks', []) if c['ok'] is False] for k, v in st.items() if v['status'] not in ('ok',)}
    # f_c6 measures frames/s from the fake device stamps (950e6/64000 = 14 844 ≥ 2151) — green; there must be no empty refusals
    assert not bad, bad
    assert rc == 0 and st['f_c10']['checks'][1]['value'] == 0
    assert st['f_signal']['status'] == 'ok' and not d.gen_on          # the generator is switched on and off over the MCP connection


# ---------- the design arm lives within one client (fpga_cmds_reset) ----------
def test_admission_is_per_client(srv):
    from dposlib.client import Dpos
    m, d = srv()
    s = call(m, 'scope_status')
    assert s['fpga_arm']['armed'] and 'FPGA_ARM' in s['fpga_arm']['how']          # the new connection is armed by the PC itself
    other = Dpos(m.D.spec, timeout=2.0)                                         # another client; the app dropped the arm of ours
    other.get_info()
    d.admitted = {k: False for k in d.admitted}
    assert call(m, 'scope_channel', ch=1, vdiv_mV=1000, probe=1)['reply']['vdiv_mV'] == 1000   # E_STATE → one arm → retry
    assert any(d.admitted.values())
    other.close()
    m.D.drop()                                                                  # reconnect: the arm is again not inherited
    assert call(m, 'scope_timebase', rate_ksps=900000)['reply']['rate_ksps'] == 900000


def test_new_connection_switches_generator_off(srv):
    m, d = srv()
    call(m, 'scope_status')
    m.D.open().request(0x0F5D, bytes([1]))
    assert d.gen_on
    m.D.drop()
    call(m, 'scope_status')                            # new connection, no series — the app switched the generator off
    assert not d.gen_on


@needs_so
def test_accept_usb_control_wifi_readout_keeps_signal(srv, tmp_path, monkeypatch):
    """Control over usb2, readout over Wi-Fi: a client change resets the arm, the generator and the CH1 relay (as the app does) — after it the arm, the channel and
    the signal are set up again, f_c10 gets triggers; GEN_OFF at the end — over the live connection."""
    import sys
    sys.path.insert(0, os.path.join(HERE, '..', '..', 'tools'))
    import mcp2_accept as A
    m, d = srv()
    d.live_check = True
    tcp = m.D.spec
    tr = FakeUsb(d, d.usb_on_cmd)
    dev = Dpos(tr, timeout=1.0)
    m.D.drop()
    m.D.spec, m.D.dev, m.D.info, m.D.caps = 'usb2', dev, dev.get_info(), None

    class StubSig:
        def __init__(self, D, mvs=None):
            self.D, self.g_hex, self.levels_result, self.idx, self.vdiv_mv, self.steps = D, None, None, 7, 100, []

        def start(self):
            self.g_hex = self.D.open().request(0x0F5D, bytes([1])).hex()
            self.levels_result = (128, 4)
            self.D.open().request(0x0100, struct.pack('<BBBBBBBBiIi', 0, 2, 0, 7, 0, 0, 0, 0, 0, 0, 0))
            return self

        def again(self):
            self.D.ensure_armed()
            self.D.open().request(0x0F5D, bytes([1]))

        def stop(self):
            self.D.open().request(0x0F5B)
    monkeypatch.setattr(A, 'make_sig', lambda D, mvs=None: StubSig(D, mvs))
    monkeypatch.setattr(A, '_final_drop', lambda *a, **k: True)
    A.main(['--c1test', '--port', 'usb2', '--wifi', tcp, '--signal-ready', '--frames', '40', '--no-so-check', '--out', str(tmp_path / 'acc2'),
            '--step-timeout', '0', '--series-wait', '8', '--steps', 'status,f_design,f_signal,f_channel,f_timebase,f_trigger,f_series_wifi,f_c10'])
    rep = json.load(open(tmp_path / 'acc2' / 'mcp2_accept.json'))
    st = {s['step']: s for s in rep['steps']}
    bad = {k: v.get('reason') or [c for c in v.get('checks', []) if c['ok'] is False] for k, v in st.items() if v['status'] != 'ok'}
    assert not bad, bad
    assert st['f_c10']['checks'][1]['value'] == 0 and not d.gen_on


# ---------- the series scale comes from the series description (input snapshot at arming), not from CH_GET at readout ----------
def _cal_two_rows():
    f = CF.CalFile('00112233445566778899aabbccddeeff', 0xF2FA, created=1)
    f.add(CF.T_SCALE, dict(channel=0, rows=[dict(vdiv_idx=4, pwm=2048, codes_per_volt=28.0, zero=128.0, probe_used=1),
                                            dict(vdiv_idx=7, pwm=2048, codes_per_volt=280.0, zero=128.0, probe_used=1)]))
    return f.to_bytes()


def test_series_scale_from_description_after_client_change(srv):
    m, d = srv()
    d.cal = _cal_two_rows()
    call(m, 'scope_channel', ch=1, vdiv_mV=100, probe=1)              # idx 7
    call(m, 'scope_series_arm', frames=5, pre=64, post=400)
    m.D.drop()                                                        # new client: the app put CH1 back to 20 V/div (fake: vdiv 0)
    m.D.open()
    assert d.ch[0]['vdiv'] == 0 and call(m, 'scope_channel', ch=1)['reply']['vdiv_mV'] == 20000
    out = call(m, 'scope_series_read', transport='wifi', name='sc1')
    assert out['settings']['vdiv_mV'] == 100 and out['settings']['vdiv_idx'] == 7          # the file has 100 mV, not 20 V
    v = call(m, 'scope_series_view', file='sc1', frame=0)
    assert v['unit'] == 'volts' and v['input']['vdiv_mV'] == 100
    assert v['vpp'] == pytest.approx((200 - 60 + 2) / 280.0, abs=0.01)      # 280 codes/V of row idx 7; at 20 V/div it would differ / no scale
    st = call(m, 'scope_series_stat')
    assert st['input_valid'] == 1 and st['ch1_vdiv_mV'] == 100


def test_series_without_input_snapshot_gives_codes_not_volts(srv):
    m, d = srv()
    d.cal = _cal_two_rows()
    d.input_snapshot = False                                          # old app
    call(m, 'scope_series_arm', frames=3, pre=64, post=400)
    out = call(m, 'scope_series_read', transport='wifi', name='sc2')
    assert 'scale unknown' in ' '.join(out['caveats'])
    v = call(m, 'scope_series_view', file='sc2', frame=0)
    assert v['unit'] == 'codes' and 'scale unknown' in v['volts_unavailable']
    assert 'scale unknown' in call_err(m, 'scope_series_view', file='sc2', frame=0, units='volts')


# ---------- Ts-10: position recompute — the F2 rule, thresholds from the series description ----------
SCOPE_DIR = os.path.join(os.path.expanduser(os.environ.get('DPOS_DATA', '~/dpos-data')), 'dpos350p/scope/20261219')
REAL_C10 = os.path.join(SCOPE_DIR, 'f6_c10_065141.dps2')


@pytest.mark.skipif(not os.path.exists(REAL_C10), reason='no device files (device run P-10, f6_c10_065141)')
def test_place_recompute_on_device_frames_equals_header():
    """Real device frames (1000 frames, trigger by position thresholds from regs): recompute by the F2 rule = the header in every frame."""
    sd = SR.load(REAL_C10)
    chk = SR.check_places(sd)
    assert chk['checked'] == 1000 and chk['mismatched'] == 0 and chk['unsure'] == 0


def test_place_rule_is_the_f2_rule():
    """The rule port = the F2 reference (mcpscope/tools/f2/ref_blk.py): random signals, various position thresholds and edges, both initial states."""
    import random
    import sys
    f2 = os.path.join(HERE, '..', '..', 'mcpscope', 'tools', 'f2')
    if not os.path.exists(os.path.join(f2, 'ref_blk.py')):
        pytest.skip('no mcpscope/tools/f2/ref_blk.py')
    sys.path.insert(0, f2)
    import ref_blk
    rnd = random.Random(7)
    for t in range(60):
        data = bytes(max(0, min(255, int(128 + 60 * np.sin(i / (3 + t % 5)) + rnd.gauss(0, 6) + (i % 8 - 3) * (t % 3)))) for i in range(16 * 12))
        lvl, hy = rnd.randint(100, 160), rnd.randint(0, 30)
        th = ref_blk.thr_regs(lvl, hy)
        regs = bytearray(128)
        regs[0x14], regs[0x16] = lvl, hy                           # without bit 2 in 0x0450: thresholds from the level and hysteresis
        assert SR.place_thresholds(bytes(regs)) == th
        for esel in (0, 1, 2):
            words = ref_blk.to_words(data)
            ra = ref_blk.edge_words([bytes(16)] + words, th, esel)
            rb = ref_blk.edge_words([bytes([255] * 16)] + words, th, esel)
            for w in range(len(words)):
                got = SR.recompute_place(np.frombuffer(data, np.uint8), w, th, esel)
                assert got == (ra.get(w + 1), ra.get(w + 1) == rb.get(w + 1))


def test_series_stop_frees_memory_after_series_step(srv, tmp_path, monkeypatch):
    """The scenario frees the series memory after the step: the next arm does not get E_BUSY."""
    import sys
    sys.path.insert(0, os.path.join(HERE, '..', '..', 'tools'))
    import mcp2_accept as A
    m, d = srv()
    spec = m.D.spec
    monkeypatch.setattr(A, 'make_sig', lambda D, mvs=None: type('S', (), dict(
        start=lambda self: (setattr(self, 'levels_result', (128, 2)), self)[1], stop=lambda self: None, again=lambda self: None,
        g_hex='00', levels_result=None, idx=7, vdiv_mv=500, steps=[]))())
    A.main(['--c1test', '--port', spec, '--wifi', spec, '--signal-ready', '--frames', '10', '--no-so-check', '--out', str(tmp_path / 'acc3'),
            '--step-timeout', '0', '--steps', 'status,f_signal,f_series_wifi,f_c10'])
    rep = json.load(open(tmp_path / 'acc3' / 'mcp2_accept.json'))
    assert {s['step']: s['status'] for s in rep['steps']}['f_c10'] == 'ok' and d.ser is None


# ---------- USB run of the scenario: USB_MODE over the Wi-Fi MCP connection, switch to usb2, switch-off at the end ----------
@needs_so
def test_accept_usb_run_defaults_and_cleanup(srv, tmp_path, monkeypatch):
    import sys
    sys.path.insert(0, os.path.join(HERE, '..', '..', 'tools'))
    import mcp2_accept as A
    import dpos2.mcp2.device as DV
    m, d = srv()
    d.live_check = True
    spec = m.D.spec
    real = DV.Dpos
    def mk(sp, timeout=3.0):
        if sp == 'usb2':
            d.client_reset()                                # for the app the USB client is also a new client: generator off, CH1 coarse
            return real(FakeUsb(d, d.usb_on_cmd), timeout=1.0)
        return real(sp, timeout=timeout)
    monkeypatch.setattr(DV, 'Dpos', mk)
    monkeypatch.setattr(A, 'lsusb', lambda: 'Bus 001 Device 005: ID 8888:2222 FNIRSI')
    monkeypatch.setattr(A, 'usb_acl', lambda log=None: '/dev/bus/usb/001/005')

    class StubSig:
        def __init__(self, D, mvs=None):
            self.D, self.g_hex, self.levels_result, self.idx, self.vdiv_mv, self.steps = D, None, None, 7, 100, []

        def start(self):
            self.g_hex = self.D.open().request(0x0F5D, bytes([1])).hex()
            self.levels_result = (128, 4)
            self.D.open().request(0x0100, struct.pack('<BBBBBBBBiIi', 0, 2, 0, 7, 0, 0, 0, 0, 0, 0, 0))
            return self

        def again(self):
            self.D.open().request(0x0F5D, bytes([1]))

        def stop(self):
            self.D.open().request(0x0F5B)
    monkeypatch.setattr(A, 'make_sig', lambda D, mvs=None: StubSig(D, mvs))
    A.main(['--c1test', '--usb-run', '--port', spec, '--signal-ready', '--no-so-check', '--out', str(tmp_path / 'acc4'), '--step-timeout', '0',
            '--series-wait', '8', '--c6-frames', '6', '--c14-frames', '5', '--c14-repeat', '2', '--frames', '5'])
    rep = json.load(open(tmp_path / 'acc4' / 'mcp2_accept.json'))
    st = {s['step']: s for s in rep['steps']}
    assert list(st) == list(A.USB_RUN_STEPS) and list(st)[1] == 'f_usb_on'     # status, f_usb_on FIRST, f_signal, f_series_usb, f_c6, f_c14
    bad = {k: v.get('reason') or [c for c in v.get('checks', []) if c['ok'] is False] for k, v in st.items() if v['status'] != 'ok'}
    assert not bad, bad
    assert len([c for c in st['f_c14']['checks'] if c['metric'].endswith('USB speed, MB/s')]) == 2     # 2 runs
    assert d.usb_mode == 0 and not d.gen_on and d.ser is None       # USB_MODE 0 and GEN_OFF at the end, the series memory freed


def test_settle_arm_waits_for_late_disarm():
    """After the old connection closes the app may drop the arm once more: arming repeats until it holds."""
    import sys
    sys.path.insert(0, os.path.join(HERE, '..', '..', 'tools'))
    import mcp2_accept as A

    class D:
        polls = [True, False, True, True, True, True, True, True, True, True]
        arms = 0
        arm = caps = None

        def open(self):
            return self

        def ensure_armed(self):
            D.arms += 1
            return dict(armed=True)

        def get_caps(self, refresh=False):
            return dict(design=dict(admitted=D.polls.pop(0) if D.polls else True))
    assert A.settle_arm(D(), hold=0.5, step=0.1) and D.arms == 2          # one repeated arm after a late drop
    with pytest.raises(RuntimeError, match='did not hold'):
        D.polls = [False] * 100
        A.settle_arm(D(), hold=0.3, step=0.1, tries=2)


def test_stop_free_and_generator_off_even_on_exception(srv, tmp_path, monkeypatch):
    """A failure mid-run: SERIES_STOP free is still sent, the generator is off (cleanup in finally)."""
    import sys
    sys.path.insert(0, os.path.join(HERE, '..', '..', 'tools'))
    import mcp2_accept as A
    m, d = srv()
    spec = m.D.spec
    started = []

    class StubSig:
        def __init__(self, D, mvs=None):
            self.D = D

        def start(self):
            self.D.open().request(0x0F5D, bytes([1]))
            self.levels_result, self.g_hex, self.idx, self.vdiv_mv, self.steps = (128, 4), '00', 7, 500, []
            started.append(1)
            return self

        def stop(self):
            self.D.open().request(0x0F5B)
    monkeypatch.setattr(A, 'make_sig', lambda D, mvs=None: StubSig(D, mvs))
    orig = A._one_step

    def boom(a, r, ctx, name, what, fn):
        if name == 'f_series_wifi':
            raise RuntimeError('step failure')
        return orig(a, r, ctx, name, what, fn)
    monkeypatch.setattr(A, '_one_step', boom)
    with pytest.raises(RuntimeError, match='step failure'):
        A.main(['--c1test', '--port', spec, '--wifi', spec, '--signal-ready', '--frames', '5', '--no-so-check', '--out', str(tmp_path / 'acc5'),
                '--step-timeout', '0', '--steps', 'status,f_signal,f_series_wifi'])
    assert started and not d.gen_on                                  # the generator is switched off in finally


def test_arm_frame_pause_default_and_explicit(srv):
    m, d = srv()
    r = call(m, 'scope_series_arm', frames=3, pre=64, post=400)
    assert r['armed']['frame_pause_sclk'] == 32 and d.ser['pause'] == 32                     # not set — the request carries 32, the app sets 32
    r = call(m, 'scope_series_arm', frames=3, pre=64, post=400, frame_pause_sclk=100)
    assert r['armed']['frame_pause_sclk'] == 100
    assert 'outside' in call_err(m, 'scope_series_arm', frames=3, frame_pause_sclk=10)           # limit 32…65535 — from GET_CAPS, checked on the PC
    out = call(m, 'scope_series_read', transport='wifi', name='pz1')
    sd = SR.load(out['dps2'])
    assert sd.desc['frame_pause_sclk'] == 100 and sd.desc['regs']['0A30'] == '6400'


def test_wifi_readout_restores_found_signal_state(srv, tmp_path, monkeypatch):
    """Control over usb2, readout over Wi-Fi: after a client change exactly what f_signal found is restored (100 mV/div, not the default
    --vdiv-mv 500) and a 1-frame series triggers; with the old resignal (default 500) the signal is off scale — the test is red."""
    import sys
    sys.path.insert(0, os.path.join(HERE, '..', '..', 'tools'))
    import mcp2_accept as A
    m, d = srv()
    d.live_check = True
    tcp = m.D.spec
    dev = Dpos(FakeUsb(d, d.usb_on_cmd), timeout=1.0)
    m.D.drop()
    m.D.spec, m.D.dev, m.D.info, m.D.caps = 'usb2', dev, dev.get_info(), None

    class Sig:
        def __init__(self, D, mvs=None):
            self.D, self.g_hex, self.levels_result, self.idx, self.vdiv_mv, self.steps = D, None, None, 7, 100, []

        def start(self):
            self.g_hex = self.D.open().request(0x0F5D, bytes([1])).hex()
            self.levels_result = (128, 4)
            self.D.open().request(0x0100, struct.pack('<BBBBBBBBiIi', 0, 2, 0, 7, 0, 0, 0, 0, 0, 0, 0))
            return self

        def again(self):
            self.D.open().request(0x0F5D, bytes([1]))

        def stop(self):
            self.D.open().request(0x0F5B)
    monkeypatch.setattr(A, 'make_sig', lambda D, mvs=None: Sig(D, mvs))
    monkeypatch.setattr(A, '_final_drop', lambda *a, **k: True)
    A.main(['--c1test', '--port', 'usb2', '--wifi', tcp, '--signal-ready', '--frames', '5', '--no-so-check', '--out', str(tmp_path / 'acc6'),
            '--step-timeout', '0', '--series-wait', '4', '--verify-wait', '1', '--steps', 'status,f_signal,f_series_wifi'])
    rep = json.load(open(tmp_path / 'acc6' / 'mcp2_accept.json'))
    st = {s['step']: s for s in rep['steps']}
    assert st['f_signal']['status'] == 'ok' and st['f_series_wifi']['status'] == 'ok', st['f_series_wifi'].get('reason')


def test_step_sets_usb_run_and_port_usb2(tmp_path, monkeypatch):
    """--usb-run is the only USB run; --port usb2 without it: the normal C1TEST set, f_usb_on first (skipped as "already over USB")."""
    import sys
    sys.path.insert(0, os.path.join(HERE, '..', '..', 'tools'))
    import mcp2_accept as A
    monkeypatch.setattr(A, '_final_drop', lambda *a, **k: True)
    out = {}
    for tag, argv in (('usb', ['--usb-run']), ('p2', ['--port', 'usb2']), ('wifi', [])):
        A.main(['--dry-run', '--c1test', '--no-so-check', '--out', str(tmp_path / tag)] + argv)
        out[tag] = [s['step'] for s in json.load(open(tmp_path / tag / 'mcp2_accept.json'))['steps']]
    assert out['usb'] == list(A.USB_RUN_STEPS) and out['usb'][1] == 'f_usb_on'
    assert out['p2'][2:4] == ['f_usb_on', 'f_design'] and 'f_series_wifi' in out['p2']
    assert 'f_usb_on' not in out['wifi']
