"""dpos2/_dps2usb.so: .dps2 → .npy (dps2usb.c d2u_to_npy) on files built as on the device (stream.c): raw with a gap,
CPU Rice per block (codec 1), the FPGA Rice stream (codec 3) across block boundaries, with a dropped block."""
import os
import struct
import sys
import tempfile
import zlib

import numpy as np
import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.join(HERE, '..'), os.path.join(HERE, '..', '..', 'fpga', 'scope9')]
from dpos2 import usbnative as U  # noqa: E402
import rice_ref as R  # noqa: E402

lib_ok = os.path.exists(os.path.join(HERE, '..', 'dpos2', '_dps2usb.so'))
pytestmark = pytest.mark.skipif(not lib_ok, reason='no _dps2usb.so (dpos2/build_dps2usb.sh)')


def block(kind, codec, bits, seq, first, ns, payload):
    h = b'DPS2' + struct.pack('<BBBBIQII', 1, kind, codec, bits, seq, first, ns, len(payload))
    return h + struct.pack('<I', zlib.crc32(payload, zlib.crc32(h[:28])) & 0xffffffff) + payload


def words_to_bytes(ws):
    return b''.join(struct.pack('>I', w) for w in ws)


def to_npy(blocks, codec, bits, mid=128):
    d = tempfile.mkdtemp()
    p, q = os.path.join(d, 'x.dps2'), os.path.join(d, 'x.npy')
    open(p, 'wb').write(b''.join(blocks))
    lib = U._lib()
    import ctypes
    info = ctypes.create_string_buffer(512)
    n = lib.d2u_to_npy(p.encode(), q.encode(), codec, bits, mid, info, 512)
    return n, np.load(q), info.value.decode()


def test_raw_with_gap():
    rng = np.random.default_rng(1)
    x = rng.integers(0, 256, 100000, dtype=np.uint8)
    bl = [block(1, 0, 8, 0, 0, 0, b'{}')]
    seq = 1
    for o in range(0, len(x), 30000):
        if o == 30000:
            bl.append(block(3, 0, 8, seq, o, 30000, struct.pack('<4I', 2, 1, 2, 30000)))   # a piece dropped out
        else:
            bl.append(block(0, 0, 8, seq, o, len(x[o:o + 30000]), x[o:o + 30000].tobytes()))
        seq += 1
    n, y, info = to_npy(bl, 0, 8)
    assert n == len(x)
    assert np.array_equal(y[:30000], x[:30000]) and np.array_equal(y[60000:], x[60000:])
    assert not y[30000:60000].any()
    assert '"gap_blocks":1' in info


def test_rice_cpu_blocks():
    rng = np.random.default_rng(2)
    x = (128 + 20 * np.sin(np.arange(64 * 16 * 6) / 9) + rng.integers(-2, 3, 64 * 16 * 6)).astype(np.uint8)
    bl, seq = [], 0
    for o in range(0, len(x), 64 * 16):
        ws = R.encode([int(v) for v in x[o:o + 1024]], [128] * 1024, B=8, order=1)
        bl.append(block(0, 1, 8, seq, o, 1024, words_to_bytes(ws)))
        seq += 1
    n, y, _ = to_npy(bl, 1, 8)
    assert n == len(x) and np.array_equal(y, x)


def fpga_stream(x, order):
    e = R.Encoder(B=8, order=order, pkt_blocks=256)
    e.feed([int(v) for v in x], [128] * len(x))
    return words_to_bytes(e.flush())


@pytest.mark.parametrize('drop', [False, True])
def test_rice_fpga_stream(drop):
    rng = np.random.default_rng(3)
    x = (128 + 30 * np.sin(np.arange(64 * 256 * 5) / 37) + rng.integers(-3, 4, 64 * 256 * 5)).astype(np.uint8)
    s = fpga_stream(x, 1)
    bl, seq, o = [], 0, 0
    sizes = [3001, 2777, 4096, 1000, 2000]
    i = 0
    while o < len(s):
        k = min(sizes[i % len(sizes)], len(s) - o)
        if not (drop and i == 5):
            bl.append(block(0, 3, 8, seq, o, 0, s[o:o + k]))
        seq += 1
        o += k
        i += 1
    n, y, info = to_npy(bl, 3, 8)
    if not drop:
        assert n == len(x) and np.array_equal(y, x)
    else:
        # the first part before the loss — whole packets from the start; the second — from the first header after the gap
        assert '"runs":2' in info
        pk = len(y) // (64 * 256)
        assert len(y) % (64 * 256) == 0 and 2 <= pk < 5
        assert np.array_equal(y[:64 * 256], x[:64 * 256])
