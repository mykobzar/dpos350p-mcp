"""STREAM_OPEN with block G and Rice v2 (scope9-S) — the core stream.c on x86 against a model of the stream registers
(fw/tools/stream_host: stub_core.c fmr, main_dec.c): what is written to G/K, parameter checks, the record description (kind 1:
sample rate after G, format v2, B, mid, "dec"), the old path on scope9 without G."""
import json
import os
import shutil
import subprocess
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
from dpos2 import usbnative as U  # noqa: E402

pytestmark = pytest.mark.skipif(not os.path.exists(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'dpos2', '_dps2usb.so')), reason='no _dps2usb.so: build_dps2usb.sh')

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
H = os.path.join(ROOT, 'fw/tools/stream_host')


@pytest.fixture(scope='module')
def res(tmp_path_factory):
    if not shutil.which('gcc'):
        pytest.skip('no gcc')
    t = tmp_path_factory.mktemp('sd')
    core = os.path.join(ROOT, 'fw/core')
    for h in os.listdir(core):
        if h.endswith('.h') and h not in ('hw.h', 'proto.h', 'spi_esp.h'):
            shutil.copy(os.path.join(core, h), t)
    for c in ('stream.c', 'rice.c', 'decim.c', 'flowctl.c'):
        shutil.copy(os.path.join(core, c), t)
    b = subprocess.run(['gcc', '-O2', '-w', '-I' + H, '-I' + str(t), os.path.join(H, 'main_dec.c'), str(t / 'stream.c'),
                        str(t / 'rice.c'), str(t / 'decim.c'), str(t / 'flowctl.c'), os.path.join(H, 'stub.c'), os.path.join(H, 'stub_core.c'), '-lz',
                        '-o', str(t / 'sd')], capture_output=True, text=True)
    assert b.returncode == 0, b.stderr[-3000:]
    r = subprocess.run([str(t / 'sd')], cwd=t, capture_output=True, text=True, timeout=60)
    assert r.returncode == 0, r.stdout + r.stderr
    out = {}
    for line in r.stdout.splitlines():
        if line.startswith('{'):
            j = json.loads(line)
            out[j['case']] = j
    return t, out


def desc(t, name):
    data = (t / ('dec_%s.bin' % name)).read_bytes()
    op = U.OfflineParser(str(t / ('dec_%s.dps2' % name)))
    op.feed(data)
    op.close()
    blocks = U.read_blocks(str(t / ('dec_%s.dps2' % name)))
    assert blocks and blocks[0][0] == 1
    return json.loads(blocks[0][5])


def test_mean(res):
    t, r = res
    c = r['mean']
    assert c['status'] == 0 and c['bits'] == 14 and c['rice_on'] and c['rice_bits'] == 14 and c['order'] == 1
    assert (c['g_n'], c['g_mode'], c['g_sh'], c['g_ow'], c['g_two']) == (64, 2, 6, 14, 0) and c['src_dec'] == 1
    assert c['mid16'] == 8192
    d = desc(t, 'mean')
    assert d['sample_rate'] == 950000000 // 64 and d['bits'] == 14 and d['codec'] == 'rice-fpga'
    assert d['rice']['format'] == 'v2' and d['rice']['B'] == 14 and d['rice']['mid'] == 8192
    assert d['dec']['mode'] == 'mean' and d['dec']['n'] == 64 and d['dec']['source_rate'] == 950000000


def test_pick_and_sums(res):
    t, r = res
    assert r['pick']['status'] == 0 and r['pick']['g_mode'] == 0 and r['pick']['rice_bits'] == 8
    assert r['sums']['status'] == 0 and r['sums']['rice_bits'] == 16 and desc(t, 'sums')['dec']['elements_per_segment'] == 5


@pytest.mark.parametrize('case,status', [('minmax_n8', 4), ('sums_b8', 4), ('no_g_design', 5), ('raw_codec', 5),
                                         ('cfg_err', 4), ('n_not_8k', 4), ('n_3', 4), ('n_24bit', 4), ('n_huge', 4), ('two_ch_mismatch', 4), ('v1_lane_b12', 4)])
def test_refusals(res, case, status):
    c = res[1][case]
    assert c['status'] == status, c
    assert c['src_dec'] == 0 and c['rice_on'] == 0 and c['stream'] == 0 or case in ('no_g_design', 'raw_codec', 'cfg_err'), c
    if case not in ('cfg_err',):                           # nothing written to G / stream after a refusal
        assert c['g_writes'] == 0 and c['stream'] == 0 and c['rice_on'] == 0 and c['src_dec'] == 0, c
    if case == 'cfg_err':                                  # error only after dstart (stream on): csi_off — lines 0, PCLK back
        assert c['stream'] == 0 and c['lines'] == 0 and c['pclk'] == 1, c


def test_big_n_is_not_truncated(res):
    """SEC-T-014 F1: N near the 24-bit limit — the auto-reduction maximum is clipped without u32 overflow, N in the FPGA is whole."""
    t, r = res
    c = r['n_big_ok']
    assert c['status'] == 0 and c['g_n'] == 0x400000, c
    d = desc(t, 'n_big_ok')
    assert d['flow']['decimation'] == 0x400000 and d['flow']['decimation_max'] == 0x800000 and d['sample_rate'] > 0
    c = r['n_max_ok']
    assert c['status'] == 0 and c['g_n'] == 0xFFFFF8, c
    assert desc(t, 'n_max_ok')['flow']['decimation_max'] == 0xFFFFF8


def test_v2_on_the_bus_and_old_path(res):
    t, r = res
    c = r['v2_lane_b12']
    assert c['status'] == 0 and c['rice_bits'] == 12 and c['src_dec'] == 0 and c['g_writes'] == 0
    assert desc(t, 'v2_lane_b12')['rice']['format'] == 'v2'
    c = r['v1_lane_b6']
    assert c['status'] == 0 and c['rice_bits'] == 6 and c['g_writes'] == 0
    d = desc(t, 'v1_lane_b6')
    assert d['rice']['format'] != 'v2' and 'dec' not in d and d['sample_rate'] == 118750000


def test_auto_n_with_g_restarts_the_stream(res):
    """R3 auto-reduction with G: an N change by restarting the FPGA stream — kind 3 reason 3 (old/new N, pause), kind 1 with the new
    sample rate and byte_index, a 4-byte hole in the compressed stream offsets, EV_GAP reason 3; G set up again."""
    import struct
    t, r = res
    c = r['auto']
    assert c['status'] == 0 and c['ring_starts'] == 3 and c['ring_stops'] == 3, c   # open + 2 restarts; 2 + the final stop
    assert r['auto_policy']['status'] == 0                # automatic N with G is accepted now
    assert c['n_hist'][:3] == [64, 128, 256] and c['ev_gap'] >= 2 and c['ev_gap_cause'] == 3, c
    data = (t / 'dec_auto.bin').read_bytes()
    op = U.OfflineParser(str(t / 'dec_auto.dps2'))
    op.feed(data)
    st = op.stats()
    op.close()
    assert st['bad_crc'] == 0, st
    bl = U.read_blocks(str(t / 'dec_auto.dps2'))
    gaps = [(seq, first, struct.unpack('<4I', p[:16])) for kind, seq, first, ns, plen, p in bl if kind == 3]
    rc = [g for g in gaps if g[2][0] == 3]
    assert [(g[2][1], g[2][2]) for g in rc[:2]] == [(64, 128), (128, 256)], gaps
    descs = [json.loads(p) for kind, seq, first, ns, plen, p in bl if kind == 1]
    assert descs[0]['dec']['n'] == 64 and descs[1]['dec']['n'] == 128 and descs[1]['sample_rate'] == 950000000 // 128
    assert descs[1]['flow']['byte_index'] == rc[0][1] and descs[1]['flow']['decimation_mode'] == 'G'
    data_blocks = sorted((first, plen) for kind, seq, first, ns, plen, p in bl if kind == 0)
    ends = {f + n for f, n in data_blocks}
    assert rc[0][1] - 4 in ends            # 4-byte hole before the restarted stream (new run for the decoder)
    assert all(f not in range(rc[0][1] - 4, rc[0][1]) for f, n in data_blocks)


def test_auto_n_restart_refused_by_g(res):
    """G does not accept the new N (128): everything off (csi_off: FPGA stream, lines 0), kind 3 reason 5 (64 → 128 refused, pause),
    then the end; EV_GAP reason 5."""
    import struct
    t, r = res
    c = r['auto_fail']
    assert c['status'] == 0 and c['stream_off'] == 1 and c['lines'] == 0 and c['ev_gap_cause'] == 5, c
    assert c['ring_starts'] == 1 and c['ring_stops'] >= 1, c        # never restarted
    op = U.OfflineParser(str(t / 'dec_auto_fail.dps2'))
    op.feed((t / 'dec_auto_fail.bin').read_bytes())
    st = op.stats()
    op.close()
    assert st['bad_crc'] == 0 and st['end_seen'] == 1, st
    bl = U.read_blocks(str(t / 'dec_auto_fail.dps2'))
    fail = [struct.unpack('<4I', p[:16]) for kind, seq, first, ns, plen, p in bl if kind == 3 and p[:4] == b'\x05\0\0\0']
    assert len(fail) == 1 and fail[0][1:3] == (64, 128) and fail[0][3] > 0, fail
    assert bl[-1][0] == 2                                           # the end block closes the stream


def test_scope8_auto_no_overrunning_step_up(res):
    """R3 on scope8 (r2b: 3 overflows after 60 s): a raise to N = 2 (59 MB/s) is not done — it does not fit into 85 % of the
    45 MB/s channel. T-035: start right away with N = 4 (the first kind 1 description), without steps 1 → 2 → 4; the lag holds at the largest
    N (max log2 = 2) — no steps at all, and no step up after a quiet period either."""
    import struct
    t, r = res
    assert r['raw_auto']['status'] == 0 and r['raw_auto']['frames'] > 15000, r['raw_auto']
    op = U.OfflineParser(str(t / 'raw_auto.dps2'))
    op.feed((t / 'raw_auto.bin').read_bytes())
    st = op.stats()
    op.close()
    assert st['bad_crc'] == 0, st
    bl = U.read_blocks(str(t / 'raw_auto.dps2'))
    steps = [struct.unpack('<4I', p[:16])[1:3] for kind, seq, first, ns, plen, p in bl if kind == 3 and p[:4] == b'\x03\0\0\0']
    assert steps == [], steps                             # T-035: start at N = 4, never back up to 59 MB/s
    d0 = [json.loads(p) for kind, seq, first, ns, plen, p in bl if kind == 1][0]
    assert d0['flow']['decimation'] == 4 and d0['flow']['policy'] == 'auto', d0


def test_capacity_estimate_recovers(res):
    """Check of 933eb3f: the capacity estimate lowered by an overload does not stick — after 45 s it returns to 45 MB/s, and the stream
    rises to N = 4 (29.7 MB/s), but not to N = 2 (59 MB/s)."""
    import struct
    t, r = res
    assert r['raw_recover']['status'] == 0, r['raw_recover']
    op = U.OfflineParser(str(t / 'raw_recover.dps2'))
    op.feed((t / 'raw_recover.bin').read_bytes())
    op.close()
    bl = U.read_blocks(str(t / 'raw_recover.dps2'))
    steps = [struct.unpack('<4I', p[:16])[1:3] for kind, seq, first, ns, plen, p in bl if kind == 3 and p[:4] == b'\x03\0\0\0']
    assert (4, 8) in steps and (8, 4) in steps and (4, 2) not in steps, steps
    assert steps.index((8, 4)) > steps.index((4, 8)), steps
