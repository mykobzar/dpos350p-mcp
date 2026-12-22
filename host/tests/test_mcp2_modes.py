"""mcp2/modes.py: R2 deep record, R3 with flow control (gaps / auto-reduction / marks), R4 accumulation with
noise comparison, a time slice of a record — against a fake device (fake_modes) over Wi-Fi (UDP, receive in C);
refusal when the mode is not described in GET_CAPS."""
import asyncio
import json
import os
import sys

import numpy as np
import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..'))
from dpos2 import usbnative as U  # noqa: E402
from dpos2.mcp2 import modes as M  # noqa: E402
from dpos2 import proto2 as P2  # noqa: E402
from dpos2.mcp2.fake2 import FakeDevice2  # noqa: E402
from dpos2.mcp2.fake_modes import FakeModes  # noqa: E402

pytestmark = pytest.mark.skipif(not U.available(), reason='no _dps2usb.so')


def _srv(dev, tmp_path, monkeypatch):
    monkeypatch.setenv('DPOS_SCOPE_DATA', str(tmp_path / 'data'))
    monkeypatch.setenv('DPOS2_ESP', '127.0.0.1:%d' % dev.http_port)
    monkeypatch.setenv('DPOS2_UDP_PORT', '0')
    monkeypatch.setenv('DPOS2_PC_IP', '127.0.0.1')
    from dpos2.mcp2 import server
    server.D.drop()
    server.D.spec = 'tcp:127.0.0.1:%d' % dev.port
    return server


@pytest.fixture
def srv(tmp_path, monkeypatch):
    d = FakeModes(0, rate_Bps=20e6)
    s = _srv(d, tmp_path, monkeypatch)
    yield s, d
    s.D.drop()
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
    assert r.is_error, 'a refusal was expected'
    return r.content[0].text


def test_formats():
    assert len(M.pack_deep_start()) == 16 and len(M.pack_accum_start(64)) == 20
    assert M.flow_arg('auto', 1, 64) == 1 | 6 << 8 and M.flow_arg('gaps', 4, 16, pick=True, marks=True) == \
        4 | 8 | 2 << 4 | 4 << 8
    with pytest.raises(M.ModeError):
        M.flow_arg('auto', 3)
    rng = np.random.default_rng(1)
    x = 50 * np.sin(np.arange(40000) / 15) + rng.normal(0, 2, 40000)
    assert abs(M.noise_sigma(x) - 2) < 0.1


def test_refused_without_caps(tmp_path, monkeypatch):
    import copy
    from dpos2.mcp2.fake2 import CAPS
    caps = copy.deepcopy(CAPS)
    for k in ('P2', 'P4'):
        caps['modes'].pop(k, None)
    d = FakeDevice2(0, caps=caps)
    s = _srv(d, tmp_path, monkeypatch)
    try:
        assert 'P2' in call_err(s, 'scope_deep_record') and 'GET_CAPS' in call_err(s, 'scope_deep_record')
        assert 'P4' in call_err(s, 'scope_accum_run')
    finally:
        s.D.drop()
        d.close()


def test_deep_record(srv):
    m, d = srv
    r = call(m, 'scope_deep_record', pre_pct=20, trigger_after_s=0.2, name='deep')
    assert r['ok'] and r['frames'] > 0 and r['upload']['status'] == 'ok'
    x = np.load(r['npy'])
    assert len(x) == d.deep_bytes and np.array_equal(x, ((np.arange(len(x)) + 17) & 255).astype(np.uint8))
    meta = json.load(open(r['json']))
    assert meta['deep_stat']['state_name'] == 'ready' and meta['trigger_sent'] and meta['calibration']['state'] == 'ok'


def test_stream_auto_and_view_time(srv):
    m, d = srv
    r = call(m, 'scope_stream', source='synth', samples=300_000, flow='auto', marks=True, name='fa')
    assert d.last_flow & 3 == 1 and d.last_flow & 4
    assert r['rate_changes'] == 1 and [s['sample_rate'] for s in r['rate_segments']] == [118_750_000, 59_375_000]
    assert r['marks'] == 1 and r['gaps'] == 0
    i1 = r['rate_segments'][1]['index']
    v = call(m, 'scope_view_time', file='fa', points=100, units='codes')
    assert len(v['rate_segments']) == 2 and len(v['marks']) == 1
    t_change = i1 / 118_750_000
    assert abs(v['t_stop'] - (t_change + (300_000 - i1) / 59_375_000)) < 1e-9
    assert not any(p['i'] < i1 <= p['i'] for p in v['points'])
    w = call(m, 'scope_view_time', file='fa', t0=t_change, t1=t_change + 1e-4, units='codes')
    assert w['start'] == i1 and w['stop'] == i1 + round(1e-4 * 59_375_000)


def test_stream_gaps(srv):
    m, d = srv
    r = call(m, 'scope_stream', source='synth', samples=150_000, flow='gaps', name='fg')
    assert d.last_flow & 3 == 0 and r['gaps'] == 1 and r['gap_samples'] == 5000 and r['rate_changes'] == 0
    v = call(m, 'scope_view_time', file='fg', units='codes')
    assert len(v['gaps']) == 1 and any('gap' in c for c in v['caveats'])


def test_stream_rejects(srv):
    m, _ = srv
    assert 'power of two' in call_err(m, 'scope_stream', source='synth', samples=1000, decimation_start=3)
    assert 'without compression' in call_err(m, 'scope_stream', source='synth', samples=1000, codec='rice', flow='auto')


def test_accum_noise(srv):
    m, d = srv
    r = call(m, 'scope_accum_run', frames=64, name='acc')
    assert r['added'] == 64 and r['length'] == 48000 and r['pre'] == 24000
    x = np.load(r['npy'])
    assert x.dtype == np.float32 and len(x) == 48000
    n = r['noise']
    assert abs(n['single_codes'] - 3) < 0.4 and abs(n['ratio'] - 8) < 1.5 and n['bits_gained'] > 2.5
    meta = json.load(open(r['json']))
    assert meta['accum']['state'] == 'ready' and meta['noise'] == n


def test_flow_arg_max1_is_not_default():
    """decimation_max=1: not 0 "default up to 64" — honest gaps without decimation (the core changes N only in auto)."""
    for pol in ('auto', 'gaps'):
        f = M.flow_arg(pol, 1, 1)
        assert f & 3 == P2.FLOW_GAPS and (f >> 4) & 15 == 0
    assert (M.flow_arg('auto', 1, 2) >> 8) & 15 == 1 and M.flow_arg('auto', 1, 2) & 3 == P2.FLOW_AUTO
