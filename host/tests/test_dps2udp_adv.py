"""Checks of UdpNative (dps2udp.c) on edge cases: a late block after "lost", races of Python calls with the receive
thread, a huge number jump, a false "done", duplicates in .dps2 when converting to .npy."""
import os
import socket
import struct
import sys
import tempfile
import threading
import time
import zlib

import numpy as np
import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.join(HERE, '..')]
from dpos2 import usbnative as U  # noqa: E402

pytestmark = pytest.mark.skipif(not U.available(), reason='no _dps2usb.so (dpos2/build_dps2usb.sh)')


def block(kind, seq, first, payload, sid=1, codec=0, bits=8):
    h = b'DPS2' + struct.pack('<BBBBIQII', sid, kind, codec, bits, seq, first, len(payload), len(payload))
    return h + struct.pack('<I', zlib.crc32(payload, zlib.crc32(h[:28])) & 0xffffffff) + payload


def mk(**kw):
    d = tempfile.mkdtemp()
    out = os.path.join(d, 'x')
    rx = U.UdpNative(out + '.dps2', stream_id=1, **kw)
    tx = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    return rx, tx, ('127.0.0.1', rx.port), out


def wait(cond, t=2.0):
    end = time.time() + t
    while time.time() < end:
        if cond():
            return True
        time.sleep(0.005)
    return cond()



def test_late_block_after_lost_is_not_lost():
    """Without resend a gap becomes "lost" after resend_timeout; if the block still arrives later (a large network
    delay), it is written to .dps2 and .npy — so the loss counter and the loss list must release it (the code intended this,
    dps2udp.c on_block branch tries == -2)."""
    rx, tx, dst, out = mk(reorder_wait=0.01, resend_timeout=0.05)
    for q in (0, 1, 3):
        tx.sendto(block(0, q, q * 4, b'abcd'), dst)
    assert wait(lambda: rx.stats()['blocks'] == 3)
    time.sleep(0.1)
    rx.missing(no_resend=True)                     # seq 2 → lost
    assert rx.stats()['lost'] == 1
    tx.sendto(block(0, 2, 8, b'abcd'), dst)        # late block
    assert wait(lambda: rx.stats()['blocks'] == 4)
    st, lost = rx.stats(), rx.lost()
    rx.close()
    assert st['lost'] == 0 and lost == [], 'block 2 received and written but still counted as lost: %s %s' % (st['lost'], lost)


def test_complete_false_with_hole_before_end():
    rx, tx, dst, out = mk(reorder_wait=0.01, resend_timeout=0.05)
    tx.sendto(block(0, 0, 0, b'abcd'), dst)
    tx.sendto(block(2, 2, 4, b'{}'), dst)          # end, seq 1 did not arrive
    assert wait(lambda: rx.stats()['end_seen'] == 1)
    assert not rx.complete
    rx.give_up()
    st = rx.stats()
    assert st['lost'] == 1 and st['missing_now'] == 0
    assert rx.complete                             # "end received and everything resolved" — but with a loss: status must be gaps
    rx.close()


def test_concurrent_python_calls_consistent():
    """The receive thread and frequent stats/missing/lost/expect from two Python threads: no crashes, the counters agree."""
    rx, tx, dst, out = mk(reorder_wait=0.002, resend_timeout=0.01, max_tries=1000)
    N = 20000
    stop = threading.Event()
    errs = []

    def poke():
        try:
            while not stop.is_set():
                for a, n in rx.missing():
                    for q in range(a, a + n):
                        tx2.sendto(block(0, q, q * 8, struct.pack('<Q', q)), dst)
                rx.stats()
                rx.lost(1024)
        except Exception as e:                      # pragma: no cover
            errs.append(e)
    tx2 = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    th = [threading.Thread(target=poke) for _ in range(2)]
    for t in th:
        t.start()
    for q in range(N):
        if q % 97 == 5:
            continue                                # gaps — the poke threads fetch them again
        tx.sendto(block(0, q, q * 8, struct.pack('<Q', q)), dst)
    tx.sendto(block(2, N, N * 8, b'{}'), dst)
    ok = wait(lambda: rx.complete, 10)
    stop.set()
    for t in th:
        t.join()
    st = rx.stats()
    rx.close()
    assert not errs
    assert ok, st
    assert st['blocks'] == N + 1 and st['lost'] == 0 and st['missing_now'] == 0
    n, info = rx.to_npy(out + '.dps2', out + '.npy', 0, 8)
    y = np.load(out + '.npy')
    assert n == N * 8 and np.array_equal(y.view('<u8'), np.arange(N, dtype='<u8'))


def test_huge_seq_jump_bounded():
    """A first block with a huge number (a foreign tail, a fault): the gap list is bounded, no hang and no OOM."""
    rx, tx, dst, out = mk(reorder_wait=0.01, resend_timeout=0.05)
    t = time.time()
    tx.sendto(block(0, 50_000_000, 0, b'abcd'), dst)
    assert wait(lambda: rx.stats()['blocks'] == 1, 10)
    st = rx.stats()
    assert time.time() - t < 10
    assert st['missing_now'] + st['lost'] == 50_000_000
    rx.give_up()
    assert rx.stats()['missing_now'] == 0
    rx.close()


def test_npy_dedup_16bit():
    rx, tx, dst, out = mk()
    x = np.arange(3000, dtype='<u2')
    for k in range(3):
        p = x[k * 1000:(k + 1) * 1000].tobytes()
        tx.sendto(block(0, k, k * 1000, p, bits=16), dst)
    assert wait(lambda: rx.stats()['blocks'] == 3)
    rx.close()
    with open(out + '.dps2', 'ab') as f:            # the same block a second time in the file (as after a resend by the old path)
        f.write(block(0, 1, 1000, x[1000:2000].tobytes(), bits=16))
    n, info = rx.to_npy(out + '.dps2', out + '.npy', 0, 16)
    y = np.load(out + '.npy')
    assert n == 3000 and y.dtype == np.dtype('<u2') and np.array_equal(y, x)
