"""R3 on the PC without the device: rate change (kind 3 reason 3 + kind 1), honest gaps (kind 3 reason 2), kind 4 marks,
kind 5 segments → flow.flow_info, sample times, .dps2 → .npy in C (data by output sample index)."""
import json
import os
import struct
import sys
import zlib

import numpy as np
import pytest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
from dpos2 import flow as F  # noqa: E402
from dpos2 import proto2 as P  # noqa: E402
from dpos2 import usbnative as U  # noqa: E402


def blk(kind, seq, first, ns, payload, bits=8):
    h = struct.pack('<4sBBBBIQII', b'DPS2', 1, kind, 0, bits, seq, first, ns, len(payload))
    return h + struct.pack('<I', zlib.crc32(payload, zlib.crc32(h))) + payload


def desc(rate, dec, index, change):
    return json.dumps(dict(v=1, stream=1, source='csi', bits=8, codec='raw', sample_rate=rate,
                           flow=dict(policy='auto', decimation=dec, decimation_mode='mean', sample_index=index,
                                     change=change))).encode()


def build(path):
    """0..999 at 118.75 MS/s; a gap of 500 samples (overflow); 1500..1999; change to N = 2 from 2000; 2000..2499
    (values 7); a mark at 2100; a segment at 0."""
    out, seq = [], 0

    def add(*a):
        nonlocal seq
        out.append(blk(a[0], seq, *a[1:]))
        seq += 1
    add(1, 0, 0, desc(118750000, 1, 0, 0))
    add(5, 0, 2500, struct.pack('<4I', 3, 0x89ABCDEF, 0x1234, 128))
    add(0, 0, 1000, (np.arange(1000) & 255).astype(np.uint8).tobytes())
    add(3, 1000, 500, struct.pack('<4I', 2, 1, 2, 500))
    add(0, 1500, 500, (np.arange(1500, 2000) & 255).astype(np.uint8).tobytes())
    add(3, 2000, 0, struct.pack('<4I', 3, 1, 2, 4))
    add(1, 0, 0, desc(59375000, 2, 2000, 1))
    add(4, 2100, 0, struct.pack('<4I', 0x101, 0, 7, 0))
    add(0, 2000, 500, bytes([7]) * 500)
    add(2, 0, 0, b'{"v":1,"end":true}')
    with open(path, 'wb') as f:
        f.write(b''.join(out))


def test_flow_info_and_times(tmp_path):
    p = str(tmp_path / 'r.dps2')
    build(p)
    fi = F.flow_info(U.read_blocks(p))
    rs = fi['rate_segments']
    assert [(s['index'], s['sample_rate'], s['decimation']) for s in rs] == [(0, 118750000, 1), (2000, 59375000, 2)]
    assert rs[1]['t0_s'] == pytest.approx(2000 / 118.75e6)
    assert fi['rate_changes'] == 1
    assert fi['gaps'] == [dict(index=1000, n_samples=500, reason='overflow', info=[2, 1, 2, 500], seq=3)]
    assert fi['marks'][0]['index'] == 2100 and fi['marks'][0]['type'] == 0x101 and fi['marks'][0]['arg'] == 7
    assert fi['segments'][0]['t48'] == 0x123489ABCDEF and fi['segments'][0]['length'] == 2500
    t = F.sample_times(2500, rs)
    assert t[1999] == pytest.approx(1999 / 118.75e6) and t[2001] - t[2000] == pytest.approx(2 / 118.75e6)


def test_to_npy_by_output_index(tmp_path):
    p = str(tmp_path / 'r.dps2')
    build(p)
    try:
        lib = U._lib()
    except OSError:
        pytest.skip('no _dps2usb.so')
    import ctypes
    info = ctypes.create_string_buffer(512)
    n = lib.d2u_to_npy(p.encode(), str(tmp_path / 'r.npy').encode(), 0, 8, 128, info, len(info))
    assert n == 2500
    a = np.load(tmp_path / 'r.npy')
    assert np.array_equal(a[:1000], np.arange(1000) & 255) and not a[1000:1500].any()
    assert np.array_equal(a[1500:2000], np.arange(1500, 2000) & 255) and (a[2000:] == 7).all()
    assert json.loads(info.value.decode())['gap_blocks'] == 2      # overflow + rate change (both kind 3)


def test_open_and_stat_formats():
    q = P.pack_open(1, 3, P.TR_USB, arg0=0x83, arg1=42, flow=P.flow_flags(P.FLOW_AUTO, 1, 5, pick=True))
    assert len(q) == 24 and struct.unpack_from('<I', q, 20)[0] == 1 | 8 | 1 << 4 | 5 << 8
    b = P.pack_stat(state=1) + struct.pack('<4I', 0, 100, 5, 1 | 3 << 1) + struct.pack('<4I', 4, 2, 9, 1)
    d = P.unpack_stat(b)
    assert d['decimation'] == 4 and d['rate_changes'] == 2 and d['lost_frames'] == 9 and d['marks'] == 1
    assert 'decimation' not in P.unpack_stat(P.pack_stat(state=1))
    d = P.unpack_stat(b + struct.pack('<3I', 2, 1500, 1))
    assert d['missed_vsync'] == 2 and d['poll_gap_max_us'] == 1500 and d['bad_frames'] == 1
