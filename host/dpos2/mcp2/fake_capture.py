"""Fake device with CAPTURE 0x0030 and MEAS_READ 0x0300 (as fw/core/capmeas.c, docs/53 §7) on top of FakeP1: the frame is
a sine segment from fake_p1.seg_lanes, the frame stream is the usual fake buffer-source stream over UDP, plus a "frame ready" event."""
import struct

from dposlib import proto as P

from .. import proto2 as P2
from ..fake_device import CAP_LO, FakeStream
from . import p1 as P1
from .fake_p1 import FakeP1, seg_lanes


class FakeCapture(FakeP1):
    def __init__(self, *a, capture_fail=False, **kw):
        super().__init__(*a, **kw)
        self.cap_fail = capture_fail
        self.cap_frame = 0

    def _handle(self, f):
        p = f.payload or b''
        if f.cmd == 0x0030:                               # CAPTURE: u8 sid, u8 transport, u16 flags, u32 timeout
            if len(p) != 8:
                return P.E_BAD_LEN, b''
            sid = p[0] or 1
            self.cap_frame += 1
            if self.cap_fail:
                return P.OK, struct.pack('<BBBBI', sid, 1, p[1], 0, self.cap_frame)   # the stream will not open (timeout)
            seg = seg_lanes(0).tobytes()
            buf = bytearray(P1.SEG_BYTES)
            buf[:len(seg)] = seg
            if len(self.capbuf) < len(buf):
                self.capbuf.extend(bytes(len(buf) - len(self.capbuf)))
            self.capbuf[:len(buf)] = buf
            s = FakeStream(self, sid, P2.SRC_BUFFER, 0, CAP_LO, P1.SEG_BYTES, **self.stream_kw)
            self.streams[sid] = s
            s.start()
            self.emit(0x0E01, struct.pack('<IBBHHH', self.cap_frame, 3, 0, 1, 1, 0))   # EV_FRAME: ready
            return P.OK, struct.pack('<BBBBI', sid, 1, p[1], 0, self.cap_frame)
        if f.cmd == 0x0300:                               # MEAS_READ → 40 B + text
            lanes = seg_lanes(0)[:, :P1.LANE_SAMP]
            mn, mx = int(lanes.min()), int(lanes.max())
            mean, rms = float(lanes.mean()), float(lanes.std())
            per = 97.3
            return P.OK, struct.pack('<IHBBBBHiIIIIII', self.cap_frame, 0, 1, 1 | 4, mn, mx, 50, int(mean * 256),
                                     int(rms * 256), int(per * 256), int(950e6 / per * 1000) & 0xFFFFFFFF, 950000,
                                     1 if self.cap_fail else 0, self.cap_frame) + (b'timeout' if self.cap_fail else b'')
        return super()._handle(f)
