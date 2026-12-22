"""Fake device with P1 (docs/56, as fw/core/p1frame.c): FRAME_ARM/STAT/STOP, segments in the capture buffer (MEM_READ),
a full-rate sine split across lanes in ORDER order — to check parsing and series assembly without the device."""
import struct

import numpy as np

from dposlib import proto as P

from . import p1 as P1
from .fake2 import FakeDevice2

CAP_LO = 0x40100000


def sine_series(t, period=97.3, amp=60.0, mid=128.0):
    return mid + amp * np.sin(2 * np.pi * np.asarray(t, float) / period)


def seg_lanes(k, period=97.3):
    """Segment k: lane l (position i in ORDER), sample j = series at time 8·(j − 52) + i + 1000·k."""
    out = np.zeros((P1.LANES, P1.STRIDE), np.uint8)
    j = np.arange(P1.LANE_SAMP)
    for i, l in enumerate(P1.ORDER):
        out[l, :P1.LANE_SAMP] = np.round(sine_series(8 * (j - 52) + i + 1000 * k, period)).astype(np.uint8)
    return out


class FakeP1(FakeDevice2):
    def __init__(self, *a, rearms=0, fail_after=None, backend=1, place_flags=False, **kw):
        super().__init__(*a, **kw)
        self.backend = backend                           # 1 scope8 (lanes), 2 scope9 (time-ordered, 49 152 samples)
        self.f = None
        self.rearms = rearms
        self.fail_after = fail_after
        self.place_flags = place_flags                   # True: new-format core (T-049): position flags and timestamp correction

    def _handle(self, f):
        p = f.payload or b''
        if f.cmd == P1.FRAME_ARM:
            if len(p) not in (0, 16):
                return P.E_BAD_LEN, b''
            ln, nseg, flags, tmo, off = P1.ARM_REQ.unpack(p) if p else (0, 1, 0, 2000, 0)
            nseg = nseg or 1
            ns = P1.LANES * P1.LANE_SAMP if self.backend == 1 else P1.SEG_BYTES
            if ln not in (0, ns):
                return P.E_UNSUPPORTED, P.error_payload(0, 'scope8: frame length is fixed')
            done = nseg if self.fail_after is None else min(nseg, self.fail_after)
            if self.backend == 1:
                buf = b''.join(seg_lanes(k).tobytes() for k in range(done))
            else:
                buf = b''.join(np.round(sine_series(np.arange(ns) + 1000 * k)).astype(np.uint8).tobytes() for k in range(done))
            need = off + len(buf)
            if len(self.capbuf) < need:
                self.capbuf.extend(bytes(need - len(self.capbuf)))
            self.capbuf[off:need] = buf
            segs = []
            for k in range(done):
                ticks = 24_000 * (k + 1) + 1234
                mf = 0 if flags & 1 else (2 if self.backend == 1 else 4)
                pl = 0                                    # scope8: trigger position flags as in core T-049 (rise / fall / none)
                if self.backend == 1 and self.place_flags:
                    pl = (0x18 | ((-50 & 0xFF) << 8), 0x28, 0)[k % 3]
                segs.append(P1.SEG.pack(k, 1, 5, 1534, 1 | mf | pl, ticks & 0xFFFFFFFF, ticks >> 32,
                                        68, 188, 63, 128 * 256, int(42.4 * 256), int(97.3 * 256)))
            self.f = dict(id=(self.f or {}).get('id', 0) + 1, nseg=nseg, done=done, addr=CAP_LO + off,
                          state=3 if done == nseg else 4, segs=segs)
            self.f['samples'] = ns
            return P.OK, P1.ARM_REP.pack(self.f['id'], ns, nseg, self.backend, 0, P1.SEG_BYTES,
                                         CAP_LO + off, 24528)
        if f.cmd in (P1.FRAME_STAT, P1.FRAME_STOP):
            fr = self.f or dict(id=0, nseg=0, done=0, addr=CAP_LO, state=0, segs=[])
            a, c = struct.unpack_from('<HH', p) if f.cmd == P1.FRAME_STAT and len(p) >= 4 else (0, 0xFFFF)
            a = min(a, fr['done'])
            c = min(c, fr['done'] - a)
            hdr = P1.STAT_HDR.pack(fr['id'], fr['state'], self.backend, fr['done'], fr['nseg'], 0, 0,
                                   fr.get('samples', P1.LANES * P1.LANE_SAMP),
                                   P1.SEG_BYTES, fr['addr'], 1300 * max(fr['done'], 1), 1100, self.rearms, a, c)
            return P.OK, hdr + b''.join(fr['segs'][a:a + c])
        if f.cmd == P1.FRAME_READ:
            return P.E_UNSUPPORTED, P.error_payload(0, 'fake: FRAME_READ only over USB')
        return super()._handle(f)
