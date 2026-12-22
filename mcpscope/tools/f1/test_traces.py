"""F1-S: traces for RTL — the C1TEST app (app_trace.py) and the stock firmware (stock_trace.py) are built on the PC; comparison with RTL —
run_sim.sh (iverilog on this machine; runs app2…app5, stock1000, stock0)."""
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import app_trace as A  # noqa: E402
import pytest  # noqa: E402
T = pytest.importorskip('stock_trace', reason='stock_trace.py is not published (derived from the decompiled stock firmware)')  # noqa: E402


def kinds(path):
    out = {}
    for ln in open(path):
        out[ln[0]] = out.get(ln[0], 0) + 1
    return out


def test_app_step5_trace(tmp_path):
    i = A.run_step(5, str(tmp_path))
    assert i['model_ok'] and i['reads_compared'] > 500
    k = kinds(tmp_path / 'app5.txt')
    assert k.get('H') == 1 and k.get('X') == 1                  # hold after "0x01 test" and at the end
    last = open(tmp_path / 'app5.txt').read().split('\n')[-2]
    assert last.startswith('X ') and last.endswith(' 0')        # "Power off" (0xA5) — the model powered off
    assert i['counters']['w0003_01'] >= 1 and i['counters']['power_off'] == 1


def test_app_step3_trace_has_clock_changes(tmp_path):
    i = A.run_step(3, str(tmp_path))
    assert i['model_ok'] and i['lines']['C'] == 3 and i['counters']['fast_strobes'] > 0 and i['counters']['fast_bad'] == 0


def test_squeeze_keeps_order_and_caps_gaps():
    lines = ['P 0 1', 'R 10 -1', 'P 2000000 1', 'C 2000100 95000000', 'H 9000000 1', '']
    out, cut = A.squeeze(lines)
    ts = [int(ln.split()[1]) for ln in out if ln]
    assert ts == sorted(ts) and max(b - a for a, b in zip(ts, ts[1:])) <= A.GAP_MAX and len(cut) == 2


def test_stock_trace(tmp_path):
    r = T.make(str(tmp_path / 's.txt'), t_read=1000.0)
    assert 'smec' in r['hang'] and r['hold'] == 1 and not r['lock'] and r['reads'] > 1000
    assert set(r['write_addrs']) <= {'0x%04X' % a for a in range(0x67, 0x6D)}


def test_check_app_rules(tmp_path):
    import check_app as C
    from mcpscope.tools.c1.ref import s1ref as S
    good = bytes((i + 7) & 0xFF for i in range(S.LINE_BYTES))
    bad = bytearray(good)
    bad[100] ^= 1
    p = tmp_path / 'c.txt'
    p.write_text('K 1 03\n' + '\n'.join('%02x' % b for b in good) + '\nE\n')
    assert C.check(str(p), out=lambda s: None)
    p.write_text('K 1 03\n' + '\n'.join('%02x' % b for b in bad) + '\nE\n')
    assert not C.check(str(p), out=lambda s: None)
