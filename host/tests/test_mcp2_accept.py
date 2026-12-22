"""tools/mcp2_accept.py on the fake device (dpos2.mcp2.fake2): tool calls as the model makes them, json+md report,
capability refusals are "skipped", a battery ≤ 2/10 stops the run."""
import json
import os
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), '..', '..', 'tools'))
import mcp2_accept as A  # noqa: E402

NEED_SO = pytest.mark.skipif(not os.path.exists(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'dpos2', '_dps2usb.so')), reason='no _dps2usb.so: build_dps2usb.sh')  # CAPTURE frame reception in C

from dpos2.mcp2.fake2 import FakeDevice2  # noqa: E402


@pytest.fixture
def fake(tmp_path, monkeypatch):
    d = FakeDevice2(0)
    monkeypatch.setenv('DPOS_SCOPE_DATA', str(tmp_path / 'data'))
    monkeypatch.setenv('DPOS2_ESP', '127.0.0.1:%d' % d.http_port)
    monkeypatch.setenv('DPOS2_UDP_PORT', '0')
    monkeypatch.setenv('DPOS2_PC_IP', '127.0.0.1')
    yield d, 'tcp:127.0.0.1:%d' % d.port, tmp_path
    d.close()


def test_accept_on_fake(fake):
    d, spec, tmp = fake
    rc = A.main(['--port', spec, '--wifi', spec, '--seconds', '1', '--out', str(tmp / 'rep'),
                 '--steps', 'status,caps,events0,p3_usb,p3_wifi,p1,analyze,spectrum,export,generator'])
    rep = json.load(open(tmp / 'rep' / 'mcp2_accept.json'))
    st = {s['step']: s for s in rep['steps']}
    assert st['status']['status'] == 'ok' and st['caps']['status'] == 'ok'
    assert st['p3_usb']['status'] == 'skipped'                      # control is not over USB
    assert st['p3_wifi']['status'] in ('ok', 'fail') and st['p3_wifi']['result']['n_samples'] > 0
    assert st['p1']['status'] == 'skipped'                          # the fake has no FRAME_* → device refusal
    ex = {c['metric']: c for c in st['export']['checks']}
    assert ex['export csv, bytes']['ok'] and ex['export wav, bytes']['ok']
    assert not ex['export sigrok']['ok'] and 'sample rate' in ex['export sigrok']['value']   # pattern without a sample rate
    assert st['generator']['status'] == 'skipped'
    assert '| export |' in open(tmp / 'rep' / 'mcp2_accept.md').read()
    assert rc in (0, 1)


def test_battery_stops_run(fake):
    d, spec, tmp = fake
    d.battery = 1                                     # battery rule: stop only at 1/10
    A.main(['--port', spec, '--seconds', '1', '--out', str(tmp / 'rep'), '--steps', 'status,caps,export'])
    rep = json.load(open(tmp / 'rep' / 'mcp2_accept.json'))
    st = {s['step']: s for s in rep['steps']}
    assert st['status']['status'] == 'fail' and st['caps']['status'] == 'not_run' and 'battery 1/10' in st['caps']['reason']


def test_battery_2_runs(fake):
    d, spec, tmp = fake
    d.battery = 2                                     # at 2/10 everything works (battery rule)
    A.main(['--port', spec, '--seconds', '1', '--out', str(tmp / 'rep'), '--steps', 'status,caps'])
    rep = json.load(open(tmp / 'rep' / 'mcp2_accept.json'))
    st = {s['step']: s for s in rep['steps']}
    assert st['caps']['status'] != 'not_run'


@pytest.fixture
def fake_cap(tmp_path, monkeypatch):
    from dpos2.mcp2.fake_capture import FakeCapture
    d = FakeCapture(0)
    monkeypatch.setenv('DPOS_SCOPE_DATA', str(tmp_path / 'data'))
    monkeypatch.setenv('DPOS2_ESP', '127.0.0.1:%d' % d.http_port)
    monkeypatch.setenv('DPOS2_UDP_PORT', '0')
    monkeypatch.setenv('DPOS2_PC_IP', '127.0.0.1')
    yield d, 'tcp:127.0.0.1:%d' % d.port, tmp_path
    d.close()


@NEED_SO
def test_capture_meas_events(fake_cap):
    """scope_capture: CAPTURE → frame stream → series + MEAS_READ, cross-check on the PC; the "frame ready" event arrives."""
    d, spec, tmp = fake_cap
    rc = A.main(['--port', spec, '--wifi', spec, '--seconds', '1', '--out', str(tmp / 'rep'),
                 '--steps', 'status,events0,p1,capture,events'])
    rep = json.load(open(tmp / 'rep' / 'mcp2_accept.json'))
    st = {s['step']: s for s in rep['steps']}
    assert st['p1']['status'] in ('ok', 'fail', 'not_measured') and st['p1']['result']['segments'] == 100
    cap = st['capture']
    assert cap['status'] == 'ok', cap
    r = cap['result']
    assert r['samples'] > 40000 and r['measurements_device']['max'] == r['measurements_pc_codes']['max']
    ev = st['events']
    assert ev['status'] == 'ok'                                      # events may have been received after the step (counted in checks)
    assert [c for c in ev['checks'] if c['metric'].startswith('events received')][0]['value'] >= 1
    assert rc in (0, 1)


@NEED_SO
def test_capture_no_trigger_refuses(tmp_path, monkeypatch):
    """CAPTURE without a frame (trigger timeout on the device): a clear refusal with a reason, reception does not hang."""
    import asyncio
    import time as _t
    from dpos2.mcp2.fake_capture import FakeCapture
    d = FakeCapture(0, capture_fail=True)
    monkeypatch.setenv('DPOS_SCOPE_DATA', str(tmp_path / 'data'))
    monkeypatch.setenv('DPOS2_ESP', '127.0.0.1:%d' % d.http_port)
    monkeypatch.setenv('DPOS2_UDP_PORT', '0')
    monkeypatch.setenv('DPOS2_PC_IP', '127.0.0.1')
    from dpos2.mcp2 import server
    server.D.drop()
    server.D.spec = 'tcp:127.0.0.1:%d' % d.port
    t0 = _t.monotonic()
    try:
        try:
            r = asyncio.run(server.mcp.call_tool('scope_capture', dict(timeout_ms=100)))
            err = r.content[0].text if r.is_error else None
        except Exception as e:
            err = str(e)
    finally:
        server.D.drop()
        d.close()
    assert err and 'CAPTURE error 1' in err and _t.monotonic() - t0 < 15


class _Dev:
    def __init__(self, lock):
        self.lock, self.drops = lock, 0

    def drop(self):
        self.drops += 1


class _Srv:
    def __init__(self, lock):
        self.D = _Dev(lock)


def test_final_drop_waits_for_lock_and_skips_if_busy():
    import threading
    logs = []
    lock = threading.Lock()
    srv = _Srv(lock)
    lock.acquire()                                                  # a "live record" holds the lock
    assert A._final_drop(srv, logs.append, wait=0.2) is False
    assert srv.D.drops == 0 and logs and 'not closing' in logs[0]
    lock.release()
    assert A._final_drop(srv, logs.append, wait=0.2) is True and srv.D.drops == 1
    assert lock.acquire(blocking=False)                             # the lock is released
    lock.release()


def test_recover_keeps_cancel_if_record_still_running():
    import threading
    from dpos2 import usbrec
    lock = threading.Lock()
    srv = _Srv(lock)
    usbrec.CANCEL.clear()
    lock.acquire()                                                  # the record did not stop
    try:
        assert A._recover(srv, lambda *a: None, wait=0.2) is False
        assert usbrec.CANCEL.is_set() and srv.D.drops == 0          # the cancel is not lost
    finally:
        lock.release()
    assert usbrec.CANCEL.is_set()
    assert A._recover(srv, lambda *a: None, wait=0.2) is True       # the record stopped → reset and flag cleared
    assert srv.D.drops == 1 and not usbrec.CANCEL.is_set()


def test_step_timeout_dumps_stack_of_hung_write(tmp_path, monkeypatch):
    """A step hung in a record (thread): on timeout the stacks of all threads, with the write function, go to a file next to the report, linked in the step entry."""
    import threading
    import types
    stop = threading.Event()

    def fake_usb_write_hang():
        stop.wait(10)

    def step(r, c):
        th = threading.Thread(target=fake_usb_write_hang, name='rec-writer', daemon=True)
        th.start()
        th.join(10)
        return {}, [], {}

    monkeypatch.setattr(A, 'step_defs', lambda a: [('status', 'hung record', step)])
    srv = types.SimpleNamespace(D=_Dev(None))
    a = types.SimpleNamespace(dry_run=False, steps=None, seconds=0, step_timeout=0.3, wifi=None, out=str(tmp_path / 'rep'))
    logs = []
    try:
        rep = A.run(a, srv, logs.append)
    finally:
        stop.set()
    s = rep['steps'][0]
    assert s['status'] == 'fail' and 'timeout' in s['reason']
    assert os.path.dirname(s['stack_file']) == str(tmp_path / 'rep') and s['stack_file'] in s['reason']
    txt = open(s['stack_file']).read()
    assert 'fake_usb_write_hang' in txt and 'rec-writer' in txt
    assert any(s['stack_file'] in l for l in logs)


def _p2_checks(uc, mbps, rate_hz):
    """R2 speed check from step p2 with substituted tool calls."""
    class R:
        dry = False
        calls = []

        def call(self, tool, **kw):
            if tool == 'scope_status':
                return True, dict(sample_rate=rate_hz, fpga_arm=dict(usercode='0x%08X' % uc) if uc is not None else {})
            if tool == 'scope_caps':
                return True, {}
            return True, dict(record_MB=40.5, record_MBps=mbps, csi_lost=0, fifo_errors=0, polls_late=0, ok=True,
                              trigger_frame=3, npy='x')
    a = A.argparse.Namespace(seconds=1, segments=4, deep_mb=40, wifi=None) if hasattr(A, 'argparse') else None
    steps = {n: f for n, _, f in A.step_defs(a)}
    _, checks, _ = steps['p2'](R(), {})
    return next(c for c in checks if c['metric'].startswith('P2 record speed'))


def test_p2_speed_by_scheme():
    ok = _p2_checks(0xC2DA, 118.72, 950_000_000)
    assert ok['ok'] is True and '0xC2DA' in ok['metric'] and '118.75' in ok['metric'] and '118.72' in ok['metric']
    assert _p2_checks(0xC2DA, 100.0, 950_000_000)['ok'] is False
    assert _p2_checks(0xC300, 118.72, 950_000_000)['ok'] is False
    assert _p2_checks(0xC300, 150.5, 950_000_000)['ok'] is True
    nm = _p2_checks(0xC2DA, 118.72, None)
    assert nm['ok'] is None and nm['value'] is None                  # rate not read: not measured
    assert _p2_checks(0xC2DA, 125.0, 1_000_000_000)['ok'] is True    # 1 GS/s clock: norm 125 · 0.98
    assert _p2_checks(0xC2DA, 118.72, 1_000_000_000)['ok'] is False
    assert _p2_checks(None, 118.72, 950_000_000)['ok'] is None       # FPGA design not determined


def test_p2_speed_target_function():
    assert A.p2_speed_target(0xC2DA, 950e6)[0] == pytest.approx(116.375)
    assert A.p2_speed_target(0xC300, None)[0] == 150.0
    assert A.p2_speed_target(0x1234, 950e6)[0] is None
