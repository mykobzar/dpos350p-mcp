"""dpos2 UdpNative (dps2udp.c): receiving DPS2 blocks over UDP in C — reordering, duplicates, gaps with resend, an overwritten block
(kind 3 with the same number), a foreign stream; the resulting .npy matches the reference (raw and CPU Rice). Plus speed on loopback."""
import os
import random
import socket
import struct
import subprocess
import sys
import tempfile
import time
import zlib

import numpy as np
import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.join(HERE, '..'), os.path.join(HERE, '..', '..', 'fpga', 'scope9')]
from dpos2 import usbnative as U  # noqa: E402
import rice_ref as R  # noqa: E402

pytestmark = pytest.mark.skipif(not U.available(), reason='no _dps2usb.so (dpos2/build_dps2usb.sh)')


def block(kind, codec, bits, seq, first, ns, payload, sid=1):
    h = b'DPS2' + struct.pack('<BBBBIQII', sid, kind, codec, bits, seq, first, ns, len(payload))
    return h + struct.pack('<I', zlib.crc32(payload, zlib.crc32(h[:28])) & 0xffffffff) + payload


def run_device(blocks, drop, overwritten, codec, bits, mid=128):
    """Sends blocks (by number) with drop losses, reordering and duplicates; answers resend requests with the block or kind 3."""
    d = tempfile.mkdtemp()
    out = os.path.join(d, 'x')
    rx = U.UdpNative(out + '.dps2', stream_id=1, reorder_wait=0.01, resend_timeout=0.1)
    tx = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    dst = ('127.0.0.1', rx.port)
    rnd = random.Random(5)
    order = list(range(len(blocks)))
    for i in range(0, len(order) - 3, 7):                  # reordering in places
        order[i], order[i + 2] = order[i + 2], order[i]
    tx.sendto(block(0, codec, bits, 0, 0, 0, b'\x00' * 8, sid=7), dst)   # foreign stream
    for q in order:
        if q in drop:
            continue
        tx.sendto(blocks[q], dst)
        if rnd.random() < 0.05:
            tx.sendto(blocks[q], dst)                      # duplicate
    rx.expect(len(blocks))
    asked = []
    t_end = time.time() + 5
    while not rx.complete and time.time() < t_end:
        time.sleep(0.02)
        for a, n in rx.missing():
            asked.append((a, n))
            for q in range(a, a + n):
                if q in overwritten:                       # overwritten in the ring: kind 3 with the same number
                    b = blocks[q]
                    first = struct.unpack_from('<Q', b, 12)[0]
                    tx.sendto(block(3, codec, bits, q, first, 0, struct.pack('<4I', 2, 0, 0, 0)), dst)
                else:
                    tx.sendto(blocks[q], dst)
    st = rx.stats()
    rx.give_up()
    rx.close()
    n, info = rx.to_npy(out + '.dps2', out + '.npy', codec, bits, mid)
    return st, asked, n, np.load(out + '.npy'), info


def test_raw_resend_dups_overwritten():
    rng = np.random.default_rng(1)
    x = rng.integers(0, 256, 1400 * 300, dtype=np.uint8)
    blocks = [block(1, 0, 8, 0, 0, 0, b'{"codec":"raw","bits":8}')]
    for k, o in enumerate(range(0, len(x), 1400)):
        blocks.append(block(0, 0, 8, k + 1, o, 1400, x[o:o + 1400].tobytes()))
    blocks.append(block(2, 0, 8, len(blocks), len(x), 0, b'{}'))
    drop = {5, 6, 7, 100, 200, 250, len(blocks) - 1}       # and the end block itself
    over = {100}
    st, asked, n, y, info = run_device(blocks, drop, over, 0, 8)
    assert st['end_seen'] and st['missing_now'] == 0 and st['lost'] == 0
    assert st['other_stream'] == 1 and st['duplicates'] > 0 and st['bad_crc'] == 0
    assert st['resent_received'] == len(drop) and st['kind'][3] == 1
    lo = 99 * 1400                                          # block 100 = samples 99*1400.. — overwritten → zeros
    assert n == len(x)
    assert np.array_equal(y[:lo], x[:lo]) and np.array_equal(y[lo + 1400:], x[lo + 1400:]) and not y[lo:lo + 1400].any()


def test_rice_cpu_resend():
    rng = np.random.default_rng(2)
    N = 1024
    x = (128 + 20 * np.sin(np.arange(N * 120) / 9) + rng.integers(-2, 3, N * 120)).astype(np.uint8)
    blocks = []
    for k, o in enumerate(range(0, len(x), N)):
        ws = R.encode([int(v) for v in x[o:o + N]], [128] * N, B=8, order=1)
        p = b''.join(struct.pack('>I', w) for w in ws)
        assert len(p) <= 1428
        blocks.append(block(0, 1, 8, k, o, N, p))
    blocks.append(block(2, 1, 8, len(blocks), len(x), 0, b'{}'))
    st, asked, n, y, info = run_device(blocks, {0, 3, 50, 51, 52}, set(), 1, 8)
    assert st['lost'] == 0 and st['end_seen'] and st['resent_received'] == 5
    assert n == len(x) and np.array_equal(y, x)


def test_no_resend_counts_lost():
    blocks = [block(0, 0, 8, k, k * 10, 10, bytes(range(10))) for k in range(20)]
    d = tempfile.mkdtemp()
    rx = U.UdpNative(os.path.join(d, 'x.dps2'), reorder_wait=0.01, resend_timeout=0.05)
    tx = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    for k, b in enumerate(blocks):
        if k not in (3, 4, 10):
            tx.sendto(b, ('127.0.0.1', rx.port))
    time.sleep(0.2)
    assert rx.missing(no_resend=True) == []
    time.sleep(0.1)
    rx.missing(no_resend=True)
    assert rx.lost() == [3, 4, 10] and rx.stats()['lost'] == 3
    rx.close()


SENDER = r'''
import socket, struct, sys, zlib, time
port, n = int(sys.argv[1]), int(sys.argv[2])
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 4 << 20)
pay = bytes(range(256)) * 5 + bytes(148)          # 1428
dst = ('127.0.0.1', port)
for q in range(n):
    h = b'DPS2' + struct.pack('<BBBBIQII', 1, 0, 0, 8, q, q * 1428, 1428, 1428)
    s.sendto(h + struct.pack('<I', zlib.crc32(pay, zlib.crc32(h[:28]))) + pay, dst)
'''


def test_loopback_speed(capsys):
    """The C receiver keeps up with the sender on loopback; receiver CPU per MB — to estimate 8.3 MB/s Wi-Fi."""
    n = 100000                                             # ~146 MB
    rx = U.UdpNative(None, stream_id=1)
    c0 = os.times()
    t0 = time.monotonic()
    p = subprocess.Popen([sys.executable, '-c', SENDER, str(rx.port), str(n)])
    p.wait()
    t_send = time.monotonic() - t0
    time.sleep(0.3)
    c1 = os.times()
    st = rx.stats()
    rx.close()
    cpu = (c1.user - c0.user) + (c1.system - c0.system)
    mb = st['bytes_in'] / 1e6
    got = st['blocks'] / n
    with capsys.disabled():
        print('\nloopback: %.0f MB in %.2f s = %.0f MB/s from the sender; received %.2f %%, kernel dropped %d, '
              'receiver CPU %.2f s = %.1f ms/MB (8.3 MB/s Wi-Fi → %.1f %% of a core)' % (
                  mb, t_send, mb / t_send, 100 * got, st['kernel_drops'], cpu, 1e3 * cpu / mb, 100 * cpu / mb * 8.3))
    assert st['bad_crc'] == 0
    assert got > 0.999                                     # ≥ 50 MB/s from the sender without loss (8.3 needed for Wi-Fi)
    assert 1e3 * cpu / mb < 20                             # < 2 % of a core at 1 MB/s → < 17 % at 8.3 even in the worst case


# ---- end-to-end recording with stream_cli.record_native against the fake device and ESP (dpos2.fake_device) ----
from dposlib.client import Dpos  # noqa: E402
from dposlib.transport import TcpTransport  # noqa: E402
from dpos2 import proto2 as P2  # noqa: E402
from dpos2.fake_device import FakeDevice, Impair  # noqa: E402
from dpos2.stream_cli import record_native  # noqa: E402

NS = P2.PAYLOAD_MAX // 4


def _native(tmp_path, dev_kw, **kw):
    d = FakeDevice(0, **dev_kw)
    try:
        with Dpos(TcpTransport('127.0.0.1', d.port), timeout=1.0) as dev:
            res = record_native(dev, '127.0.0.1:%d' % d.http_port, str(tmp_path / 'rec'), quiet=True, udp_port=0,
                                pc_ip='127.0.0.1', **kw)
    finally:
        d.close()
    import json
    return res, json.load(open(tmp_path / 'rec.json')), d


def test_native_clean(tmp_path):
    total = 3000 * P2.PAYLOAD_MAX
    res, meta, d = _native(tmp_path, dict(with_cal=True, rate_Bps=20e6), total_bytes=total)
    assert res['status'] == 'ok' and res['stop_reason'] == 'end' and res['receiver'] == 'c'
    a = np.load(tmp_path / 'rec.npy')
    assert a.dtype == np.dtype('<u4') and len(a) == total // 4
    assert np.array_equal(a, np.arange(len(a), dtype=np.uint32))
    assert meta['calibration']['id'] == 'fake-cal-1' and meta['description']['source'] == 'pattern'
    assert [p for p, q, auth in d.http_log] == ['/api/wtest/spi', '/api/wtest/start', '/api/wtest/stop']


def test_native_impaired(tmp_path):
    imp = Impair(drop=0.03, reorder=0.02, corrupt=0.01, resend_drop=0.2, seed=7, force_drop={1, 2, 800, 801, 1500})
    res, meta, _ = _native(tmp_path, dict(imp=imp, rate_Bps=10e6, ring_lost={800, 801}),
                           total_bytes=3000 * P2.PAYLOAD_MAX)
    r = meta['receive']
    assert r['bad_crc'] > 0 and r['reordered'] > 0 and r['resent_received'] > 50 and r['lost'] == 0
    assert res['gap_blocks'] == 2 and res['resend_missed'] >= 2 and res['end_received'] and res['status'] == 'gaps'
    a = np.load(tmp_path / 'rec.npy')
    ref = np.arange(len(a), dtype=np.uint32)
    hole = slice(799 * NS, 801 * NS)                       # blocks 800, 801 (seq 0 — description) overwritten in the ring
    assert not a[hole].any()
    good = np.ones(len(a), bool)
    good[hole] = False
    assert len(a) == 3000 * NS and np.array_equal(a[good], ref[good])


def test_native_duration_close(tmp_path):
    res, meta, _ = _native(tmp_path, dict(imp=Impair(drop=0.02, seed=3), rate_Bps=4e6), duration=1.0)
    assert res['stop_reason'] == 'duration' and res['end_received'] and res['status'] == 'ok'
    a = np.load(tmp_path / 'rec.npy')
    assert len(a) == meta['end']['samples'] > 0 and np.array_equal(a, np.arange(len(a), dtype=np.uint32))


def test_native_synth_rice(tmp_path):
    for B, order, mid in ((8, 1, 128), (6, 2, 128), (5, 0, 0)):
        syn = (100, 3, 100)
        d = tmp_path / ('b%d' % B)
        d.mkdir()
        res, meta, _ = _native(d, dict(imp=Impair(drop=0.03, reorder=0.02, corrupt=0.01, seed=B), rate_Bps=10e6),
                               source=P2.SRC_SYNTH, synth=syn, samples=40000, get_cal=False, codec=P2.CODEC_RICE,
                               rice_bits=B, order=order, mid=mid)
        assert res['status'] == 'ok' and meta['codec'] == 1
        a = np.load(d / 'rec.npy')
        ref = P2.synth_samples(0, 40000, *syn).astype(np.int64)
        if B < 8:
            sh = 8 - B
            ref = np.minimum((ref + (1 << (sh - 1))) >> sh, (1 << B) - 1)
        assert len(a) == 40000 and np.array_equal(a.astype(np.int64), ref)
