"""MCP server against the simulator: tools answer, a waveform arrives, the generator needs no token."""
import asyncio
import json
import os

import numpy as np
import pytest

from dposlib.sim import TcpServer


@pytest.fixture
def srv(tmp_path, monkeypatch):
    s = TcpServer().start()
    monkeypatch.setenv('DPOS_PORT', 'tcp:127.0.0.1:%d' % s.port)
    monkeypatch.setenv('DPOS_AUDIT_LOG', str(tmp_path / 'audit.jsonl'))
    from dposlib import analysis, mcp_server
    monkeypatch.setattr(analysis, 'DATA_DIR', str(tmp_path / 'data'))
    mcp_server._dev = None
    yield mcp_server, tmp_path
    if mcp_server._dev:
        mcp_server._dev.close()
    mcp_server._dev = None
    s.close()


def run(m, name, **args):
    r = asyncio.run(m.mcp.call_tool(name, args))
    assert not r.is_error, r
    return r


def data(r):
    if r.structured_content is not None:
        return r.structured_content.get('result', r.structured_content)
    return json.loads(r.content[0].text)


def test_tools_listed(srv):
    m, _ = srv
    names = {t.name for t in asyncio.run(m.mcp.list_tools())}
    assert {'dpos_info', 'dpos_screenshot', 'dpos_fetch_waveform', 'dpos_capture', 'dpos_generator'} <= names
    assert 'dpos_mem_read' not in names                # tier 4 is off without env


def test_info_and_config(srv):
    m, _ = srv
    i = data(run(m, 'dpos_info'))
    assert i['screen'] == '1022x600' and 'snap_trace' in i['caps']
    c = data(run(m, 'dpos_get_config'))
    assert c['CH2']['volts_per_div'] == pytest.approx(0.2) and c['timebase']['sample_rate_hz'] > 0


def test_fetch_waveform(srv):
    m, tmp = srv
    w = data(run(m, 'dpos_fetch_waveform'))
    ch2 = w['channels']['CH2']
    assert ch2['frequency_hz'] == pytest.approx(1000, rel=0.02)     # 1 kHz calibration square wave
    assert w['channels']['CH1']['frequency_hz'] is None              # CH1 — noise of 0.05 division
    assert 'preview_t_min_max' in ch2 and len(ch2['preview_t_min_max']) <= 500
    z = np.load(w['file'])
    assert len(z['t']) == w['meta']['n'] and 'CH2_volts' in z
    assert w['caveats']


def test_screenshot(srv):
    m, _ = srv
    r = run(m, 'dpos_screenshot')
    assert r.content[0].type == 'image' and r.content[0].mime_type == 'image/png'


def test_capture_and_settings(srv):
    m, tmp = srv
    run(m, 'dpos_set_timebase', seconds_per_div='200us')
    ch = data(run(m, 'dpos_set_channel', channel='CH1', volts_per_div='5V', probe=10))
    assert ch['volts_per_div'] == pytest.approx(5.0) and ch['probe'] == '10X'
    c = data(run(m, 'dpos_capture', timeout_s=1))
    assert c['meta']['run_state'] == 'stop'
    log = (tmp / 'audit.jsonl').read_text().splitlines()
    assert [json.loads(x)['tool'] for x in log] == ['dpos_set_timebase', 'dpos_set_channel', 'dpos_capture']


def test_generator_without_token(srv):
    """T-040: there is no token confirmation, level limits stay on the device side."""
    m, _ = srv
    ok = data(run(m, 'dpos_generator', wave='square', frequency_hz=2000))
    assert 'confirmation_required' not in ok and ok['wave'] == 'square' and ok['frequency_hz'] == 2000


def test_pc_analysis_and_device_modes(srv):
    """dpos_measure / dpos_fft / dpos_report on a simulator record; spectrum and frequency response outside their modes answer with a clear error."""
    m, tmp = srv
    r = data(run(m, 'dpos_measure'))
    assert 'CH1' in r['channels'] and r['channels']['CH1']['frequency_hz']
    f = data(run(m, 'dpos_fft', file=r['file']))
    assert f['fundamental_hz'] > 0 and os.path.exists(f['file'])
    rep = data(run(m, 'dpos_report', file=r['file']))
    assert os.path.getsize(rep['png']) > 10000 and 'CH1' in open(rep['html']).read()
    dm = data(run(m, 'dpos_device_measurements'))
    assert set(dm['CH1']) == {x[0] for x in m.MEAS_FIELDS}
    for tool in ('dpos_spectrum', 'dpos_fra'):
        with pytest.raises(Exception, match='mode'):
            asyncio.run(m.mcp.call_tool(tool, {}))


def test_reconnect_after_device_reboot(srv):
    """After a device reboot the old connection answers ENODEV: the server reconnects and repeats the request once."""
    import errno as _errno
    import types
    m, _ = srv
    data(run(m, 'dpos_status'))
    stale = m._dev

    def get_status(self):
        raise OSError(_errno.ENODEV, 'No such device (it may have been disconnected)')
    stale.get_status = types.MethodType(get_status, stale)
    r = data(run(m, 'dpos_status'))
    assert 'frame' in r and m._dev is not stale


def test_set_channel_enable(srv):
    """dpos_set_channel(enabled=…) turns the channel on and off (the parameter used to be lost)."""
    m, _ = srv
    assert data(run(m, 'dpos_set_channel', channel='CH2', enabled=True))['enabled'] is True
    assert data(run(m, 'dpos_set_channel', channel='CH2', enabled=False))['enabled'] is False


def test_reconnect_after_power_cycle(srv, monkeypatch):
    """The device was switched off: the old connection is dead (ENODEV), the first new open fails too (still enumerating) —
    the server waits and opens again, without /mcp (on the device on 2026-10-26 this needed a server reconnect)."""
    import errno
    m, _ = srv
    real_info = m.Dpos.get_info
    state = dict(fail_open=1)

    def flaky_info(self):
        if state['fail_open']:
            state['fail_open'] -= 1
            raise OSError(errno.ENODEV, 'No such device (it may have been disconnected)')
        return real_info(self)

    data(run(m, 'dpos_info'))
    old = m._dev

    def dead(*a, **kw):
        raise OSError(errno.ENODEV, 'No such device (it may have been disconnected)')
    monkeypatch.setattr(old, 'request', dead)
    monkeypatch.setattr(m.Dpos, 'get_info', flaky_info)
    monkeypatch.setattr(m.time, 'sleep', lambda s: None)
    s = data(run(m, 'dpos_status'))
    assert 'run_state' in s and m._dev is not old and state['fail_open'] == 0


def test_trigger_50pct_from_fresh_capture(srv):
    """The "50 %" action: the level from a fresh record (Auto for the duration), the mode is restored; not via the firmware button on an old record."""
    m, _ = srv
    data(run(m, 'dpos_set_trigger', mode='normal'))
    r = data(run(m, 'dpos_set_trigger', level_50pct=True))
    assert r['mode'] == 'normal'
    t = data(run(m, 'dpos_fetch_waveform', channels=['CH1']))
    ch = t['channels']['CH1']
    cfg = data(run(m, 'dpos_get_config'))
    assert cfg['trigger']['level_px'] == r['level_px']
    assert 'caveats' not in r or r['caveats']


def test_remote_write_paths_mirror_plugin(srv):
    """The PC keeps the same limit as write_ok in files.c: only /apps, /fpga, /cal (T-013)."""
    m, _ = srv
    for ok in ('/apps/X.BIN', '/fpga/0000C2DA.bin', '/cal/A_0000C2DA.cal', '/APPS/x'):
        assert m.remote_write_ok(ok), ok
    for bad in ('/DPOSMCP.BIN', '/DPOSMCP.BIN.new', '/decoders/chips/a.chip', '/update.iso', '/apps/../DPOSMCP.BIN',
                '/apps/X.BIN.', '/apps/X.BIN ', '/apps\x0fx', '/apps', '/apps/', '0:/apps/x', '/apps\\x', '/apps/x.iso', ''):
        assert not m.remote_write_ok(bad), bad


def test_file_install_delete_refuse_outside(srv, tmp_path):
    m, _ = srv
    f = tmp_path / 'a.bin'
    f.write_bytes(b'x')
    for name, args in (('dpos_file_install', dict(local_path=str(f), remote_path='/DPOSMCP.BIN')),
                       ('dpos_file_install', dict(local_path=str(f), remote_path='/decoders/chips/a.chip')),
                       ('dpos_file_delete', dict(remote_path='/DPOSMCP.BIN'))):
        r = asyncio.run(m.mcp.call_tool(name, args)) if False else None
        with pytest.raises(Exception) as e:
            asyncio.run(m.mcp.call_tool(name, args))
        assert 'only in /apps' in str(e.value), (name, e.value)
