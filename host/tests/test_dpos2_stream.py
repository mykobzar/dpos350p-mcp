"""Stream v2: the DPS2 receiver against the fake device and ESP (dpos2.fake_device) over localhost."""
import json
import os
import struct

import numpy as np
import pytest

from dposlib.client import Dpos
from dposlib.transport import TcpTransport
from dpos2 import proto2 as P2
from dpos2 import stream as S
from dpos2.fake_device import FakeDevice, Impair
from dpos2.stream_cli import record

NS = P2.PAYLOAD_MAX // 4          # 357 u32 samples per pattern block


def _check_counter(npy, meta):
    a = np.load(npy, mmap_mode='r')
    assert a.dtype == {8: np.uint8, 32: np.dtype('<u4')}[meta['bits']]
    assert len(a) == meta['n_samples']
    mask = (1 << meta['bits']) - 1
    ref = ((np.arange(len(a), dtype=np.uint64) + meta['base_sample']) & mask).astype(a.dtype)
    good = np.ones(len(a), bool)
    for g in meta['gaps']:
        good[g['index']:g['index'] + g['n_samples']] = False
        assert not np.any(a[g['index']:g['index'] + g['n_samples']])      # holes are zeros
    assert np.array_equal(a[good], ref[good])


def _run(tmp_path, dev_kw, **rec_kw):
    d = FakeDevice(0, **dev_kw)
    try:
        with Dpos(TcpTransport('127.0.0.1', d.port), timeout=1.0) as dev:
            res = record(dev, '127.0.0.1:%d' % d.http_port, str(tmp_path / 'rec'), quiet=True, udp_port=0,
                         pc_ip='127.0.0.1', **rec_kw)
    finally:
        d.close()
    meta = json.load(open(tmp_path / 'rec.json'))
    return res, meta, d


def test_formats():
    dg = P2.pack_block(3, P2.KIND_DATA, 0, 32, 7, 1 << 40, 1, b'\x01\x02\x03\x04')
    assert len(dg) == 36 and dg[:4] == b'DPS2' and struct.unpack_from('<I', dg)[0] == 0x32535044
    b = P2.parse_block(dg)
    assert (b.stream_id, b.block_seq, b.first_sample, b.n_samples, b.payload) == (3, 7, 1 << 40, 1, b'\x01\x02\x03\x04')
    bad = bytearray(dg)
    bad[20] ^= 1
    try:
        P2.parse_block(bad)
        assert False
    except P2.BlockError as e:
        assert str(e) == 'crc'
    assert P2.pack_open(1, 0, 1, 0, 1000, 0) == bytes([1, 0, 1, 0]) + struct.pack('<III', 0, 1000, 0)
    assert len(P2.pack_stat()) == 76 and P2.unpack_stat(P2.pack_stat(bytes=1 << 33, next_seq=5))['bytes'] == 1 << 33
    assert P2.pack_resend(1, [(5, 2)]) == struct.pack('<BBHII', 1, 1, 0, 5, 2)


def test_intervals():
    iv = S.Intervals()
    for a, b in [(10, 20), (30, 40), (20, 25), (0, 5), (24, 31)]:
        iv.add(a, b)
    assert list(zip(iv.a, iv.b)) == [(0, 5), (10, 40)]
    assert iv.holes(0, 50) == [(5, 10), (40, 50)]


def test_clean_bytes(tmp_path):
    total = 3000 * P2.PAYLOAD_MAX
    res, meta, d = _run(tmp_path, dict(with_cal=True, rate_Bps=20e6), total_bytes=total)
    assert res['status'] == 'ok' and res['stop_reason'] == 'end'
    assert meta['n_samples'] == total // 4 and not meta['gaps'] and meta['bits'] == 32
    assert meta['descriptions'][0]['desc']['source'] == 'pattern' and meta['end']['samples'] == total // 4
    assert meta['calibration']['id'] == 'fake-cal-1'
    paths = [p for p, q, auth in d.http_log]
    assert paths == ['/api/wtest/spi', '/api/wtest/start', '/api/wtest/stop']
    q = d.http_log[1][1]
    assert q['proto'] == 'udp' and q['src'] == 'spi' and q['ip'] == '127.0.0.1' and int(q['port']) == meta['udp_port']
    _check_counter(tmp_path / 'rec.npy', meta)


def test_impaired(tmp_path):
    imp = Impair(drop=0.03, reorder=0.02, corrupt=0.01, resend_drop=0.2, seed=7, force_drop={1, 2, 800, 801, 1500})
    res, meta, _ = _run(tmp_path, dict(imp=imp, rate_Bps=10e6, ring_lost={800, 801}), total_bytes=3000 * P2.PAYLOAD_MAX)
    st = meta['stats']
    assert st['bad_crc'] > 0 and st['reordered'] > 0 and st['resent_received'] > 50
    assert st['unrecoverable_blocks'] == 2 and st['unrecoverable_by_cause'] == {'ring_overwritten': 2}
    assert st['gap_blocks'] == 2 and st['resend_missed'] >= 2 and st['end_received']
    assert [(g['cause'], g['n_samples'], g['index']) for g in meta['gaps']] == [('lost_blocks', 2 * NS, 799 * NS)]
    _check_counter(tmp_path / 'rec.npy', meta)
    assert res['status'] == 'gaps'


def test_duration_close(tmp_path):
    res, meta, _ = _run(tmp_path, dict(imp=Impair(drop=0.02, seed=3), rate_Bps=4e6), duration=1.0)
    assert res['stop_reason'] == 'duration' and meta['stats']['end_received'] and res['status'] == 'ok'
    assert meta['stats']['unrecoverable_blocks'] == 0 and not meta['gaps']
    assert meta['n_samples'] == meta['end']['samples'] > 0
    _check_counter(tmp_path / 'rec.npy', meta)


def test_buffer_source(tmp_path):
    res, meta, _ = _run(tmp_path, dict(imp=Impair(drop=0.05, seed=5), rate_Bps=10e6),
                        source=P2.SRC_BUFFER, buffer=(0x42000000, 100000), get_cal=False)
    assert res['status'] == 'ok' and meta['bits'] == 8 and meta['n_samples'] == 100000
    _check_counter(tmp_path / 'rec.npy', meta)


def _check_synth(npy, meta, B, syn):
    a = np.load(npy, mmap_mode='r')
    assert a.dtype == np.uint8 and len(a) == meta['n_samples']
    ref = P2.synth_samples(meta['base_sample'], len(a), *syn).astype(np.int64)
    if B < 8:
        sh = 8 - B
        ref = np.minimum((ref + (1 << (sh - 1))) >> sh, (1 << B) - 1)
    assert np.array_equal(a.astype(np.int64), ref)


def test_synth_raw(tmp_path):
    syn = (90, 4, 37)
    res, meta, _ = _run(tmp_path, dict(imp=Impair(drop=0.03, seed=7), rate_Bps=10e6),
                        source=P2.SRC_SYNTH, synth=syn, samples=60000, get_cal=False)
    assert res['status'] == 'ok' and meta['bits'] == 8 and meta['codec'] == 0 and meta['n_samples'] == 60000
    _check_synth(tmp_path / 'rec.npy', meta, 8, syn)


def test_synth_rice(tmp_path):
    for B, order, mid in ((8, 1, 128), (6, 2, 128), (5, 0, 0)):
        syn = (100, 3, 100)
        d = tmp_path / ('b%d' % B)
        d.mkdir()
        res, meta, _ = _run(d, dict(imp=Impair(drop=0.03, reorder=0.02, corrupt=0.01, seed=B), rate_Bps=10e6),
                            source=P2.SRC_SYNTH, synth=syn, samples=40000, get_cal=False, codec=P2.CODEC_RICE,
                            rice_bits=B, order=order, mid=mid)
        assert res['status'] == 'ok' and meta['codec'] == 1 and meta['bits'] == B and meta['n_samples'] == 40000
        c = meta['compression']
        assert c['samples'] == 40000 and c['bad_blocks'] == 0 and c['bits_per_sample'] < (B if order else B + 0.5)
        assert meta['open_request']['codec'] == 1 and meta['open_request']['mid'] == mid
        _check_synth(d / 'rec.npy', meta, B, syn)
        assert not (d / 'rec.npy.rice.part').exists()


def test_open_codec_bytes():
    b = P2.pack_open(2, P2.SRC_SYNTH, 1, 0, 1000, P2.synth_arg(100, 3, 100), codec=1, rice_bits=6, order=2, mid=120)
    assert len(b) == 20 and b[3] == 1 | 2 << 2 | 6 << 4 and b[16] == 120
    q = P2.unpack_open_req(b)
    assert (q['codec'], q['rice_bits'], q['order'], q['mid'], q['arg1'] >> 16) == (1, 6, 2, 120, 100)
    assert P2.unpack_open_req(P2.pack_open(1, 0, 1, 0, 0, 0))['mid'] == 128


def test_real_upload(tmp_path):
    """BUF_WRITE → capture buffer → buffer stream, raw and Rice; a slice of real scope8 captures (dpos2/real_cli.py)."""
    from dpos2 import real_cli as RC
    x = RC.build_slice(os.path.join(os.path.dirname(__file__), '..', '..', 'dpos350p', 'ref', 'probe',
                                    'scope8_scale_20261107.npz'), 120000)
    assert x.size == 120000 and x.dtype == np.uint8
    d = FakeDevice(0, imp=Impair(drop=0.02, seed=3), rate_Bps=10e6)
    try:
        with Dpos(TcpTransport('127.0.0.1', d.port), timeout=1.0) as dev:
            up = RC.upload(dev, x, 4096, quiet=True)
            assert up['verify_bad'] == 0 and up['bytes'] == x.size
            for run, kw in (('raw', {}), ('rice8', dict(codec=P2.CODEC_RICE, rice_bits=8, order=1)),
                            ('rice6', dict(codec=P2.CODEC_RICE, rice_bits=6, order=2))):
                res = record(dev, '127.0.0.1:%d' % d.http_port, str(tmp_path / run), quiet=True, udp_port=0,
                             pc_ip='127.0.0.1', source=P2.SRC_BUFFER, buffer=(RC.CAP_BUF_LO + 4096, x.size),
                             get_cal=False, **kw)
                assert res['status'] == 'ok'
                got = np.load(tmp_path / (run + '.npy'))
                assert np.array_equal(got, RC.quant(x, kw.get('rice_bits', 8)))
                if kw:
                    assert res['compression']['bits_per_sample'] < kw['rice_bits']
    finally:
        d.close()


def test_rice_live_and_fallback(tmp_path):
    """Rice: decoding on receive (C) and the fallback path (Python in finish) give the same result; .rice is kept."""
    from dpos2 import rice_c
    if not rice_c.available():                  # the live decoder is the C one (_rice_dec.so), built, not in git
        pytest.skip('run host/dpos2/build_rice.sh (C Rice decoder for the live path)')
    syn = (100, 3, 100)
    out = {}
    for live in (True, False):
        d = tmp_path / ('live%d' % live)
        d.mkdir()
        res, meta, _ = _run(d, dict(imp=Impair(drop=0.03, seed=11), rate_Bps=10e6), source=P2.SRC_SYNTH, synth=syn,
                            samples=30000, get_cal=False, codec=P2.CODEC_RICE, rice_bits=6, order=2,
                            rx_kw=dict(live_rice=live, keep_rice=True))
        assert res['status'] == 'ok' and meta['compression']['samples'] == 30000
        assert meta['compression']['decoder'].startswith('c' if live else 'python')
        assert (d / 'rec.rice').stat().st_size > 0
        out[live] = np.load(d / 'rec.npy')
        _check_synth(d / 'rec.npy', meta, 6, syn)
    assert np.array_equal(out[True], out[False])
