"""R3, edge cases (review of commit 60d4d9e against the R3 design): N change right after a gap, N = 64, stream end in the middle of a
segment, loss of the kind 1 description on resend, repeated description, STAT with 19/23/27 fields.
Review findings (rate source_rate/N, segment from kind 3 reason 3, middle of the averaging window) are fixed in flow.py."""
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

SRC = 118750000


def blk(kind, seq, first, ns, payload, bits=8):
    h = struct.pack('<4sBBBBIQII', b'DPS2', 1, kind, 0, bits, seq, first, ns, len(payload))
    return h + struct.pack('<I', zlib.crc32(payload, zlib.crc32(h))) + payload


def desc(log2n, index, change, mode='mean'):
    """As the core's json_block(K_DESC): sample_rate = 118750000 >> log2 N (integer), flow.source_rate, flow.decimation."""
    return json.dumps(dict(v=1, stream=1, source='csi', bits=8, codec='raw', sample_rate=SRC >> log2n,
                           flow=dict(policy='auto', decimation=1 << log2n, decimation_mode=mode, decimation_max=64,
                                     source_rate=SRC, sample_index=index, change=change))).encode()


class Rec:
    def __init__(self):
        self.out, self.seq = [], 0

    def add(self, kind, first, ns, payload):
        self.out.append((kind, self.seq, first, ns, len(payload), payload if kind else None, blk(kind, self.seq, first,
                                                                                                    ns, payload)))
        self.seq += 1

    def blocks(self, drop_seq=()):
        return [b[:6] for b in self.out if b[1] not in drop_seq]

    def write(self, path, drop_seq=()):
        with open(path, 'wb') as f:
            f.write(b''.join(b[6] for b in self.out if b[1] not in drop_seq))


def change(r, old, new, at, frame):
    r.add(3, at, 0, struct.pack('<4I', 3, 1 << old, 1 << new, frame))
    r.add(1, 0, 0, desc(new, at, 1))


# ---- N change right after a gap ----
def gap_then_change():
    r = Rec()
    r.add(1, 0, 0, desc(0, 0, 0))
    r.add(0, 0, 1000, bytes(1000))
    r.add(3, 1000, 3000, struct.pack('<4I', 2, 1, 4, 1000))          # 3 frames of 1000 lost (N = 1)
    change(r, 0, 1, 4000, 4)                                           # immediately a change to N = 2 from index 4000
    r.add(0, 4000, 500, bytes([9]) * 500)                             # frame 4 at N = 2: 1000 → 500
    r.add(2, 0, 0, b'{"v":1,"end":true}')
    return r


def test_change_right_after_gap_times():
    fi = F.flow_info(gap_then_change().blocks())
    rs = fi['rate_segments']
    assert [(s['index'], s['decimation']) for s in rs] == [(0, 1), (4000, 2)]
    assert fi['gaps'][0]['index'] == 1000 and fi['gaps'][0]['n_samples'] == 3000
    t = F.sample_times(4500, rs)
    assert t[4000] == pytest.approx(4000 / SRC + 0.5 / SRC)            # gap — time from the rate; average of 2 → +0.5
    assert t[4499] - t[4000] == pytest.approx(499 * 2 / SRC)


def test_change_right_after_gap_npy(tmp_path):
    p = str(tmp_path / 'g.dps2')
    gap_then_change().write(p)
    try:
        lib = U._lib()
    except OSError:
        pytest.skip('no _dps2usb.so')
    import ctypes
    info = ctypes.create_string_buffer(512)
    n = lib.d2u_to_npy(p.encode(), str(tmp_path / 'g.npy').encode(), 0, 8, 128, info, len(info))
    a = np.load(tmp_path / 'g.npy')
    assert n == 4500 and not a[1000:4000].any() and (a[4000:] == 9).all()


# ---- N = 64 ----
def n64():
    r = Rec()
    r.add(1, 0, 0, desc(6, 0, 0))
    r.add(0, 0, 96, bytes(96))                                         # frame 6144 B / 64
    return r


def test_n64_segment():
    rs = F.flow_info(n64().blocks())['rate_segments']
    assert rs[0]['decimation'] == 64 and rs[0]['index'] == 0


def test_n64_rate_exact():
    rs = F.flow_info(n64().blocks())['rate_segments']
    assert rs[0]['sample_rate'] == pytest.approx(SRC / 64, rel=1e-12)


# ---- stream end in the middle of a segment ----
def test_end_mid_segment():
    r = Rec()
    r.add(1, 0, 0, desc(0, 0, 0))
    r.add(0, 0, 1000, bytes(1000))
    change(r, 0, 2, 1000, 1)
    r.add(0, 1000, 100, bytes(100))                                   # frame cut off at CLOSE: 100 of 250
    r.add(2, 0, 0, b'{"v":1,"end":true}')
    fi = F.flow_info(r.blocks())
    assert fi['rate_segments'][-1]['index'] == 1000
    t = F.sample_times(1100, fi['rate_segments'])
    assert t[1099] == pytest.approx(1000 / SRC + 99 * 4 / SRC + 1.5 / SRC)


def test_change_pending_at_close():
    """CLOSE between kind 3 reason 3 and its kind 1 (core: pend = 1 at ST_END — kind 1 is not sent): the segment is built from
    kind 3 reason 3 (as when the description is lost); it holds no data — no harm."""
    r = Rec()
    r.add(1, 0, 0, desc(0, 0, 0))
    r.add(0, 0, 1000, bytes(1000))
    r.add(3, 1000, 0, struct.pack('<4I', 3, 1, 2, 1))
    r.add(2, 0, 0, b'{"v":1,"end":true}')
    fi = F.flow_info(r.blocks())
    rs = fi['rate_segments']
    assert len(rs) == 2 and rs[1]['index'] == 1000 and rs[1]['decimation'] == 2 and not rs[1]['from_desc']
    assert fi['rate_changes'] == 1


# ---- loss of the change's kind 1 (Wi-Fi: resend impossible, ring overwritten → kind 3 reason 1 instead) ----
def test_lost_desc_rate_from_reason3():
    r = gap_then_change()
    lost = [b[1] for b in r.out if b[0] == 1 and b[1] > 0][0]
    fi = F.flow_info(r.blocks(drop_seq=(lost,)))
    assert [(s['index'], s['decimation']) for s in fi['rate_segments']] == [(0, 1), (4000, 2)]


# ---- repeated description at the same place (resend/duplicate) ----
def test_repeated_desc_same_index():
    r = Rec()
    r.add(1, 0, 0, desc(0, 0, 0))
    change(r, 0, 1, 0, 0)                                              # change before the first data: same index 0
    r.add(0, 0, 10, bytes(10))
    fi = F.flow_info(r.blocks())
    assert len(fi['rate_segments']) == 1 and fi['rate_segments'][0]['decimation'] == 2


# ---- sample time with averaging decimation ----
def test_mean_window_center():
    rs = F.flow_info(n64().blocks())['rate_segments']
    t = F.sample_times(2, rs)
    assert t[0] == pytest.approx(31.5 / SRC)


# ---- STAT: 19, 23, 27 fields ----
def test_stat_lengths():
    base = P.pack_stat(state=1, samples=1 << 33)
    zc = struct.pack('<4I', 10, 90, 5, 1 | 7 << 1)
    flow = struct.pack('<4I', 64, 3, 2, 1)
    d19 = P.unpack_stat(base)
    assert 'zero_copy' not in d19 and 'decimation' not in d19 and d19['samples'] == 1 << 33
    d23 = P.unpack_stat(base + zc)
    assert d23['zero_copy'] and 'decimation' not in d23
    d25 = P.unpack_stat(base + zc + flow[:8])                          # truncated reply: do not invent the R3 fields
    assert 'decimation' not in d25
    d27 = P.unpack_stat(base + zc + flow)
    assert d27['decimation'] == 64 and d27['rate_changes'] == 3 and d27['lost_frames'] == 2 and d27['marks'] == 1


def test_flow_flags_n64_and_limits():
    f = P.flow_flags(P.FLOW_AUTO, 6, 6)
    assert f & 3 == 1 and (f >> 4) & 15 == 6 and (f >> 8) & 15 == 6
    for bad in (dict(start_log2=16), dict(start_log2=7, max_log2=6), dict(max_log2=11), dict(policy=2),
                dict(start_log2=7)):                                    # max 0 → 6: start 7 is larger
        with pytest.raises(ValueError):
            P.flow_flags(**bad)
    assert (P.flow_flags(P.FLOW_AUTO, 10, 10) >> 8) & 15 == 10
