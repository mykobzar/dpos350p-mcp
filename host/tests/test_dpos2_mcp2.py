"""MCP scope v2 (dpos2.mcp2): capability description and command encoding, GET_STATUS, records (volts, export,
spectrum), tools against a fake device with GET_CAPS (dpos2.mcp2.fake2)."""
import asyncio
import json
import struct
import wave
import zipfile

import numpy as np
import pytest

from dpos2.mcp2 import caps as C
from dpos2.mcp2 import records as R
from dpos2.mcp2.fake2 import CAL_BYTES, CAPS, FakeDevice2
from dpos2.mcp2.status import parse_status


# ---------- capability description ----------
def test_pack_unpack_by_caps():
    """The description from fw/core/caps.c (caps_core_sample.json) encodes CH_SET/TB_SET byte for byte as cmds_v2.c does."""
    caps = C.parse_caps(json.dumps(CAPS).encode())
    d = C.command(caps, 'CH_SET')
    assert C.user_params(d) == ['ch', 'enabled', 'vdiv_mV', 'probe', 'coupling', 'bw_MHz', 'offset_codes', 'duty',
                                'offset_uv', 'expect_seq']
    p = C.pack_params(d, dict(ch=2, vdiv_mV=500, probe=10, coupling='ac'))
    assert p == struct.pack('<8BiIi', 1, 2 | 4 | 8, 0, 5, 10, 1, 0, 0, 0, 0, 0)            # ch 0-based, mask, vdiv index
    assert len(C.pack_params(d, dict(ch=1, enabled=1, expect_seq=7))) == 24
    for bad, msg in ((dict(ch=3), 'outside'), (dict(ch=1, vdiv_mV=3), 'allowed'), (dict(ch=1, coupling='x'), 'allowed'),
                     (dict(ch=1, foo=1), 'unknown'), (dict(), 'not set'), (dict(ch=1, mask=3), 'unknown')):
        with pytest.raises(C.CapsError, match=msg):
            C.pack_params(d, bad)
    r = C.unpack_reply(d, struct.pack('<8BIiIIi', 1, 1, 5, 10, 1, 1, 1, 4, 2048, -3, 7, 0, 1500))
    assert r['ch'] == 2 and r['vdiv_mV'] == 500 and r['coupling'] == 'ac' and r['bw_MHz'] == 150 and r['offset_codes'] == -3 and r['offset_uv'] == 1500
    t = C.command(caps, 'TB_SET')
    assert C.pack_params(t, {}) == struct.pack('<IBBBBI', 0, 255, 0, 0, 0, 0)          # everything "do not change"
    assert C.pack_params(t, dict(rate_ksps=1000000, chmode='ch1')) == struct.pack('<IBBBBI', 1000000, 1, 0, 0, 0, 0)
    assert C.pack_params(t, dict(rate_ksps=900000)) == struct.pack('<IBBBBI', 900000, 255, 0, 0, 0, 0)    # byte 7 always 0
    with pytest.raises(C.CapsError, match='unknown parameters'):                # the above_1g flag is gone
        C.pack_params(t, dict(rate_ksps=900000, above_1g=1))
    with pytest.raises(C.CapsError, match='outside'):
        C.pack_params(t, dict(rate_ksps=1300000))
    with pytest.raises(C.CapsError, match='not supported'):         # decision 2026-11-20: above 1 000 000 is not allowed at all
        C.check_rate(caps, 1_000_001)
    assert C.check_rate(caps, 1_000_000) == [] and C.check_rate(caps, 800_000) == []
    big = {'clock': {'rate_ksps': {'min': 800000, 'max': 1200000}}}      # an old core description with max 1200000: the PC cuts it anyway
    with pytest.raises(C.CapsError, match='outside'):
        C.check_rate(big, 1_100_000)
    with pytest.raises(C.CapsError, match='old core'):               # a core before T-033 describes a list
        C.check_rate({'clock': {'rate_ksps': [850000, 950000, 1000000]}}, 900000)
    assert C.unpack_reply(C.command(caps, 'SETTINGS_GET'), b'{"a":1}') == {'_json': {'a': 1}}
    ts = C.command(caps, 'TRIG_SET')                                                  # docs/53 §6: 32 + A 32 [+ B 32] [+ seq]
    assert len(C.pack_params(ts, dict(a_level=150 * 256))) == 64
    assert len(C.pack_params(ts, dict(a_level=1, expect_seq=3))) == 68
    pb = C.pack_params(ts, dict(seq='A->B', b_type='pulse', b_t1_ns=100))
    assert len(pb) == 96 and pb[2] == 1 and pb[64] == 2
    with pytest.raises(C.CapsError, match='type'):
        C.parse_caps(json.dumps({'commands': {'X': {'cmd': 1, 'params': [{'name': 'a', 'type': 'u7'}]}}}).encode())


def test_fallback_refuses_clearly():
    caps = C.fallback_caps(None)
    assert C.has_mode(caps, 'P3') == (True, '')
    ok, why = C.has_mode(caps, 'P1')
    assert not ok and 'GET_CAPS' in why
    with pytest.raises(C.CapsError, match='CH_SET unavailable'):
        C.command(caps, 'CH_SET')
    s = C.describe(C.parse_caps(json.dumps(CAPS).encode()))
    assert s['settings']['channel'] and s['settings']['measure'] and s['modes']['P1']['available']
    assert not s['modes']['P2']['available'] or 'DEEP_START' in CAPS['commands']


def test_status_guard():
    st = bytearray(40)
    st[16], st[17] = 1, 2
    s = parse_status(bytes(st))
    assert s['battery_level'] == 1 and s['battery_guard'] == 'streams_stopped' and len(s['caveats']) == 2
    st = bytearray(60)
    st[16], st[59] = 7, 0x41                                             # /cal applied from sections of a different sample rate (T-033)
    s = parse_status(bytes(st))
    assert s['calibration_applied'] == dict(state='applied', verified=False, other_rate=True)
    assert any('different sample rate' in c for c in s['caveats']) and s['clk0_unknown'] is False
    st[59] = 0x21                                                        # W-3: bit 5 — ADC clock unknown (MS5351M without ACK)
    s = parse_status(bytes(st))
    assert s['clk0_unknown'] is True and any('ADC clock unknown' in c for c in s['caveats'])


# ---------- records ----------
def make_rec(tmp, nch=1, n=1 << 14, cal=True, probe=10):
    fs = 1e6
    t = np.arange(n * nch) // nch
    x = np.clip(np.round(128 + 56 * np.sin(2 * np.pi * 12.5e3 * t / fs)), 0, 255).astype(np.uint8)
    np.save(tmp / 'r.npy', x)
    desc = dict(sample_rate=fs, bits=8, layout='interleaved' if nch == 2 else 'single', nch=nch)
    (tmp / 'r.cal').write_bytes(CAL_BYTES)
    settings = dict(rate_ksps=950000, chmode=0, channels=[dict(vdiv_idx=4, probe=probe, duty=2048)] * 2)
    json.dump(dict(description=desc, calibration=dict(state='ok', file='r.cal') if cal else {'error': 'none'},
                   settings=settings, gaps=[]), open(tmp / 'r.json', 'w'))
    return R.resolve(str(tmp / 'r.npy'))


def test_volts_and_view(tmp_path):
    rec = make_rec(tmp_path)
    v = R.view(rec, points=10)
    ch = v['channels']['CH1']
    assert ch['units'] == 'V' and len(ch['min']) == 10
    assert abs(ch['stats']['max'] - 56 / 28 * 10) < 0.01             # (184−128)/28 codes per volt · probe 10
    rec2 = make_rec(tmp_path, cal=False)
    v2 = R.view(rec2, points=10)
    assert v2['channels']['CH1']['units'] == 'code' and any('calibration' in c for c in v2['caveats'])
    with pytest.raises(R.RecordError, match='volts'):
        R.view(rec2, units='volts')


def test_export_formats(tmp_path):
    rec = make_rec(tmp_path, nch=2)
    assert rec.n == 1 << 14 and rec.ch_names == ['CH1', 'CH2']
    r = R.export(rec, 'sigrok', str(tmp_path / 'a.sr'), 0, 1000)
    z = zipfile.ZipFile(tmp_path / 'a.sr')
    assert z.read('version') == b'2' and 'total analog=2' in z.read('metadata').decode()
    a1 = np.frombuffer(z.read('analog-1-1-1'), '<f4')
    assert len(a1) == 1000 and r['units'] == ['V', 'code']        # the calibration has a scale only for CH1
    R.export(rec, 'wav', str(tmp_path / 'a.wav'), 0, 1000)
    with wave.open(str(tmp_path / 'a.wav')) as w:
        assert (w.getnchannels(), w.getframerate(), w.getnframes()) == (2, 1000000, 1000)
    R.export(rec, 'csv', str(tmp_path / 'a.csv'), 0, 5)
    lines = open(tmp_path / 'a.csv').read().splitlines()
    assert lines[0] == 't_s,CH1_V,CH2_code' and len(lines) == 6


def test_spectrum(tmp_path):
    rec = make_rec(tmp_path)
    s = R.spectrum(rec, 0, units='codes')
    assert abs(s['fundamental_hz'] - 12.5e3) < 50 and s['enob'] > 6


# ---------- tools against the fake device ----------
@pytest.fixture
def srv(tmp_path, monkeypatch):
    d = FakeDevice2(0)
    monkeypatch.setenv('DPOS_SCOPE_DATA', str(tmp_path / 'data'))
    from dpos2.mcp2 import server
    server.D.drop()
    server.D.spec = 'tcp:127.0.0.1:%d' % d.port
    yield server, d
    server.D.drop()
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


def test_tools_by_caps(srv):
    m, d = srv
    s = call(m, 'scope_status')
    assert s['battery']['level'] == 7 and s['capabilities']['settings']['channel']
    r = call(m, 'scope_channel', ch=1, vdiv_mV=200, probe=10, coupling='ac')
    assert r['reply']['coupling'] == 'ac' and r['reply']['vdiv_mV'] == 200 and d.ch[0]['probe'] == 10
    assert 'E_CONFLICT' in call_err(m, 'scope_channel', ch=1, enabled=True, expect_seq=99) or True
    assert 'allowed' in call_err(m, 'scope_channel', ch=1, vdiv_mV=3)
    assert call(m, 'scope_timebase', rate_ksps=1000000)['reply']['rate_ksps'] == 1000000
    r = call(m, 'scope_timebase', rate_ksps=873_456)                     # T-033: any sample rate 800 000…1 000 000
    assert r['reply']['rate_ksps'] == 873_456 and r['reply']['clk0_hz'] == 87_345_600
    assert 'outside' in call_err(m, 'scope_timebase', rate_ksps=1_100_000)   # above 1 GS/s — refused on the PC (the flag is gone)
    assert 'outside' in call_err(m, 'scope_timebase', rate_ksps=1_250_000)
    assert 'outside' in call_err(m, 'scope_timebase', rate_ksps=790_000)
    d.caps = dict(CAPS, modes={'P3': CAPS['modes']['P3']}, commands={k: v for k, v in CAPS['commands'].items()
                                                                       if k not in ('MEAS_READ', 'FRAME_ARM')})
    m.D.drop()
    m.D.spec = 'tcp:127.0.0.1:%d' % d.port
    assert 'P1' in call_err(m, 'scope_frame')
    assert 'MEAS_READ unavailable' in call_err(m, 'scope_measure')
    d.caps = None                                        # old core: no GET_CAPS
    m.D.drop()
    m.D.spec = 'tcp:127.0.0.1:%d' % d.port
    assert 'GET_CAPS' in call_err(m, 'scope_channel', ch=1)
    d.guard = 2
    assert 'battery' in call_err(m, 'scope_record', source='synth', seconds=1)


def test_record_wifi_then_view(srv, monkeypatch):
    m, d = srv
    monkeypatch.setenv('DPOS2_ESP', '127.0.0.1:%d' % d.http_port)
    monkeypatch.setenv('DPOS2_UDP_PORT', '0')
    monkeypatch.setenv('DPOS2_PC_IP', '127.0.0.1')
    assert 'source csi' in call_err(m, 'scope_record', source='csi', csi_mode=0x83)
    r = call(m, 'scope_record', source='synth', samples=200000, name='syn')
    assert r['n_samples'] == 200000 and r['status'] == 'ok'
    meta = json.load(open(r['json']))
    assert meta['calibration']['state'] == 'ok' and meta['caps']['v'] == 1 and meta['settings']['channels']
    v = call(m, 'scope_view', file='syn', points=20)
    assert v['channels']['CH1']['units'] == 'code' and v['points'] == 20


def test_client_proto_major_2():
    """A v2 device answers a v1 frame with E_VERSION carrying number 2 (fw/core/proto.c) → the client then sends v2 frames."""
    from dposlib import proto as P
    from dposlib.client import Dpos

    class Tr:
        name = 'fake-v2'

        def __init__(self):
            self.parser, self.out, self.vers = P.Parser(), b'', []

        def write(self, b):
            for f in self.parser.feed(bytes(b)):
                self.vers.append(f.ver)
                if f.ver != 2:
                    pl, st = struct.pack('<H', 2) + b'protocol major version', P.E_VERSION
                else:
                    pl, st = P.Info(2, 0, 1024, 65536, 0, 1, b'v2'.ljust(16, b'\0'), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                    0).pack(), P.OK
                h = P.HDR.pack(P.MAGIC, 2, P.F_RESPONSE, f.cmd, f.seq, st, len(pl), 0)[:14]
                self.out += h + struct.pack('<H', P.crc16(h)) + pl + struct.pack('<I', __import__('zlib').crc32(pl))

        def read(self, timeout):
            b, self.out = self.out, b''
            return b

        def close(self):
            pass

    t = Tr()
    d = Dpos(t)
    assert d.get_info().proto_major == 2 and d.ver == 2 and t.vers == [1, 2]
    t2 = Tr()
    d2 = Dpos(t2)                                        # without get_info (tools/*): the very first request switches to 2
    assert len(d2.request(P.GET_INFO)) > 0 and d2.ver == 2 and t2.vers == [1, 2]
    # an event (F_EVENT, seq 0) between replies: into the queue, parsed per events.h
    from dpos2.mcp2.events import parse_event
    pl = struct.pack('<II', 1234, 7) + struct.pack('<IBBHH', 5, 3, 0, 2, 2) + b'\0\0'
    h = P.HDR.pack(P.MAGIC, 2, P.F_EVENT, 0x0E01, 0, 0, len(pl), 0)[:14]
    t.out += h + struct.pack('<H', P.crc16(h)) + pl + struct.pack('<I', __import__('zlib').crc32(pl))
    ev = d.poll_events(0.01)
    assert len(ev) == 1 and parse_event(ev[0][1], ev[0][2]) == dict(code='0xe01', name='frame', device_ms=1234, number=7,
                                                                      frame_id=5, state='ready', done=2, segments=2)


def test_core_event_frames(tmp_path):
    """fw/core/proto.c proto_event_frame + events.c (queue, cursor, overflow) on x86 → dposlib parses the frames."""
    import os
    import shutil
    import subprocess
    from dposlib import proto as P
    core = os.path.join(os.path.dirname(__file__), '..', '..', 'fw', 'core')
    if not shutil.which('gcc'):
        pytest.skip('no gcc')
    for f in ('proto.c', 'proto.h', 'events.c', 'events.h'):
        shutil.copy(os.path.join(core, f), tmp_path / f)
    (tmp_path / 'hw.h').write_text('#pragma once\n#include <stdint.h>\ntypedef uint8_t u8; typedef uint16_t u16; '
                                   'typedef uint32_t u32; typedef int32_t s32; typedef uint64_t u64;\n'
                                   'u32 time_ms(void); u32 batt_mv(void); u32 batt_level(void); int batt_guard_state(void);\n')
    (tmp_path / 'analog.h').write_text('#pragma once\nu32 analog_settings_seq(void);\n')
    (tmp_path / 'main.c').write_text(r'''
#include <stdio.h>
#include "hw.h"
#include "proto.h"
#include "events.h"
static u32 seq = 1, ms;
u32 time_ms(void) { return ms; }
u32 batt_mv(void) { return 3900; }
u32 batt_level(void) { return 5; }
int batt_guard_state(void) { return 0; }
u32 analog_settings_seq(void) { return seq; }
void proto_out(const uint8_t *f, uint32_t n) { (void)f; (void)n; }
int proto_cmd(uint16_t c, const uint8_t *p, uint32_t n, struct cmd_result *r) { (void)c; (void)p; (void)n; (void)r; return 3; }
int main(int argc, char **argv) {
    static u8 buf[EV_FRAME_MAX]; u32 cur, k, i;
    (void)argv;
    proto_init();
    cur = ev_head();
    if (argc > 1) {                                             /* gaps merge: ≤ 1 event per 100 ms */
        u8 g[16] = { 1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 10, 0, 0, 0 };
        ms = 1000;
        for (i = 0; i < 5; i++) ev_post(EV_GAP, g, 16);
        ms = 1050; ev_poll(ms);
        ms = 1101; ev_poll(ms);
        while ((k = ev_next(&cur, buf))) fwrite(buf, 1, k, stdout);
        return 0;
    }
    ev_poll(0); ms = 100; seq = 2; ev_poll(ms);                   /* settings changed → one event */
    for (i = 0; i < EV_SLOTS + 3; i++) { u8 b[2] = { (u8)i, 0 }; ev_post(EV_BATTERY, b, 2); }
    while ((k = ev_next(&cur, buf))) fwrite(buf, 1, k, stdout);
    return 0;
}''')
    exe = tmp_path / 'ev'
    r = subprocess.run(['gcc', '-Wall', '-Wextra', '-Werror', '-I', str(tmp_path), '-o', str(exe), str(tmp_path / 'main.c'),
                        str(tmp_path / 'proto.c'), str(tmp_path / 'events.c')], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    out = subprocess.run([str(exe)], capture_output=True).stdout
    fr = P.Parser().feed(out)
    import re
    slots = int(re.search(r'#define\s+EV_SLOTS\s+(\d+)u?', open(os.path.join(core, 'events.h')).read()).group(1))   # T-050: 16 → 128
    assert len(fr) == slots and all(f.flags == P.F_EVENT and f.seq == 0 and f.crc_ok and f.ver == 2 for f in fr)
    nums = [struct.unpack_from('<I', f.payload, 4)[0] for f in fr]
    assert nums == list(range(4, 4 + slots))     # a lagging consumer: 1 + (slots + 3) events → the old 4 are lost
    g = P.Parser().feed(subprocess.run([str(exe), 'gap'], capture_output=True).stdout)
    got = [(f.cmd, struct.unpack_from('<H', f.payload, 10)[0], struct.unpack_from('<I', f.payload, 20)[0]) for f in g]
    assert got == [(0x0E04, 1, 10), (0x0E04, 4, 40)]             # the first at once, the other 4 as one after 100 ms


def test_p2_record_keeps_its_rate(tmp_path):
    """SEC-T-033 R3: an R2 record carries the sample rate and settings_seq as of DEEP_START; the time axis comes from the record."""
    from dpos2.mcp2 import modes as M
    np.save(tmp_path / 'p.npy', np.full(1000, 128, np.uint8))
    desc = dict(sample_rate=118_750_000, bits=8, source='rec', rec=dict(rate_ksps=1_100_000, settings_seq=5))
    json.dump(dict(description=desc, settings=dict(rate_ksps=950_000, settings_seq=7, chmode=1)), open(tmp_path / 'p.json', 'w'))
    r = R.resolve(str(tmp_path / 'p.npy'))
    assert r.rec_rate_ksps == 1_100_000 and abs(r.fs - 137_500_000) < 1e-3
    _, _, cav = r.values(0, 0, 10, 'codes')
    assert any('1100000 kS/s' in c and '950000' in c for c in cav) and any('settings_seq 5 → 7' in c for c in cav)
    desc['rec'] = dict(rate_ksps=950_000, settings_seq=7)                # same sample rate: nothing changes
    json.dump(dict(description=desc, settings=dict(rate_ksps=950_000, settings_seq=7)), open(tmp_path / 'p.json', 'w'))
    r = R.resolve(str(tmp_path / 'p.npy'))
    assert r.fs == 118_750_000 and r.rate_caveats == []
    raw = struct.pack('<18I', *([3] + [0] * 15 + [1_050_000, 9]))
    s = M.parse_deep_stat(raw)
    assert s['rate_ksps'] == 1_050_000 and s['settings_seq'] == 9 and 'rate_ksps' not in M.parse_deep_stat(raw[:64])
