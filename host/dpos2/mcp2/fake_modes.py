"""Fake device with P2, P3 stream control and P4 (for checking mcp2/modes.py without the device).

- GET_CAPS: modes P2, P4 and commands DEEP_* (0x0210…), ACCUM_* (0x0230…) — as caps.c will have;
- DEEP_START/STAT/STOP/READ (docs/58 §7): the record = counter (k + 17) & 255 in "memory" (the fake's capture buffer),
  DEEP_READ — a source buffer stream over Wi-Fi (transport 1);
- ACCUM_START/STAT/READ/STOP (docs/59 §2): mean of N sine frames (as fake_p1) with noise σ = 3 codes per frame;
- STREAM_OPEN with arg3 (45 §0.6): synth with auto rate reduction (kind 3 reason 3 + a new kind 1 with flow), with an honest gap
  (kind 3 reason 2) and a kind 4 mark;
- FRAME_ARM (P1) — a sine frame with the same noise σ = 3 (to compare single vs averaged noise)."""
import copy
import json
import struct
import types

import numpy as np

from dposlib import proto as P

from .. import proto2 as P2
from ..fake_device import CAP_LO, FakeStream
from . import fake_p1 as FP
from . import modes as M
from . import p1 as P1
from .fake2 import CAPS as CAPS2

CAPS = copy.deepcopy(CAPS2)
CAPS['modes'].update(P2={'memory_MB': 45}, P4={'frame_samples': 49120, 'max_frames': {'16': 257, '32': 16777216},
                                               'equivalent_time': False})
CAPS['commands'].update({n: {'cmd': c, 'params': []} for n, c in (
    ('DEEP_START', M.DEEP_START), ('DEEP_STOP', M.DEEP_STOP), ('DEEP_STAT', M.DEEP_STAT), ('DEEP_READ', M.DEEP_READ),
    ('ACCUM_START', M.ACCUM_START), ('ACCUM_STAT', M.ACCUM_STAT), ('ACCUM_READ', M.ACCUM_READ),
    ('ACCUM_STOP', M.ACCUM_STOP))})
DEEP_OFF, ACC_OFF = 4 << 20, 3 << 20
NOISE = 3.0
SR = 118_750_000


class FlowStream(FakeStream):
    """synth with stream control: policy auto — at one third of the stream the rate / 2; gaps — a 5000-sample gap at two
    thirds; marks — a kind 4 mark at the half."""

    def __init__(self, *a, flow=0, **kw):
        super().__init__(*a, **kw)
        self.flow = flow

    def _desc(self, rate, dec, idx, change):
        d = {"v": 1, "stream": self.sid, "source": "synth", "bits": self.bits, "codec": "raw", "sample_rate": rate,
             "core": "fake_modes", "flow": {"policy": "auto" if self.flow & 3 else "gaps", "decimation": dec,
                                             "decimation_mode": "pick" if self.flow & 8 else "mean",
                                             "source_rate": SR, "sample_index": idx, "change": change}}
        self._block(P2.KIND_DESC, idx, 0, json.dumps(d).encode())

    def run(self):
        self._desc(SR, 1, 0, 0)
        auto, gap, mark = self.flow & 3, not self.flow & 3, self.flow & 4
        done_c = done_g = done_m = False
        while not self.closing.is_set() and self.sample < self.total:
            if auto and not done_c and self.sample >= self.total // 3:
                self._block(P2.KIND_GAP, self.sample, 0, struct.pack('<4I', 3, 1, 2, 7))
                self._desc(SR // 2, 2, self.sample, 1)
                done_c = True
            if gap and not done_g and self.sample >= 2 * self.total // 3:
                self._block(P2.KIND_GAP, self.sample, 5000, struct.pack('<4I', 2, 0, 0, 0))
                self.sample += 5000
                done_g = True
            if mark and not done_m and self.sample >= self.total // 2:
                self._block(4, self.sample, 0, struct.pack('<3I', 1, 128, 0))
                done_m = True
            ns = min(self.ns, self.total - self.sample)
            self._block(P2.KIND_DATA, self.sample, ns, P2.synth_samples(self.sample, ns, *self.syn).tobytes())
            self.sample += ns
        end = {"v": 1, "stream": self.sid, "end": True, "blocks": self.seq + 1, "samples": self.sample}
        self.state = 2
        self._block(P2.KIND_END, 0, 0, json.dumps(end).encode())
        self.state = 3


class FakeModes(FP.FakeP1):
    def __init__(self, *a, deep_bytes=300_000, **kw):
        super().__init__(*a, caps=CAPS, **kw)
        self.deep = None
        self.deep_bytes = deep_bytes
        self.acc = None
        self.rng = np.random.default_rng(11)
        self.last_flow = None

    def _put(self, off, data):
        if len(self.capbuf) < off + len(data):
            self.capbuf.extend(bytes(off + len(data) - len(self.capbuf)))
        self.capbuf[off:off + len(data)] = data

    def _buffer_stream(self, p, addr, ln):
        sid, tr = p[0], p[1]
        if tr != 1:
            return P.E_UNSUPPORTED, P.error_payload(0, 'fake: upload over Wi-Fi (transport 1) only')
        q = P2.pack_open(sid or 1, P2.SRC_BUFFER, 1, 0, addr, ln)
        return super()._handle(types.SimpleNamespace(cmd=P2.STREAM_OPEN, payload=q, crc_ok=True, seq=0))

    def _deep_stat(self):
        d = self.deep or dict(state=0, n=0)
        fb = 49152
        return struct.pack('<16I', d['state'], d['n'] // fb + 1, 900, fb, 8, d['n'] // fb + 1, d['n'],
                           0 if d['state'] == 3 else 0xFFFFFFFF, 0, 0, 0, 45 << 20, 1, 300_000, d.get('pre', 0), 0)

    def _acc_stat(self):
        a = self.acc or dict(state=0, n=0, done=0, ln=0, pre=0)
        return M.ACC_STAT.pack(1, a['state'], 32, 1, 0, a['n'], a['done'], 3, a['done'] + 3, a['ln'], a['pre'], 5,
                               CAP_LO + ACC_OFF + (4 << 20), 2, 1) + b'\0'   # 3 dropped: 2 falling, 1 no rise

    def _handle(self, f):
        p = f.payload or b''
        if f.cmd == M.DEEP_START:
            if len(p) != 16:
                return P.E_BAD_LEN, b''
            nb, pre = struct.unpack_from('<IB', p)
            n = nb or self.deep_bytes
            self._put(DEEP_OFF, ((np.arange(n) + 17) & 255).astype(np.uint8).tobytes())
            self.deep = dict(state=1 if pre else 3, n=n, pre=pre)
            return P.OK, self._deep_stat()
        if f.cmd == M.DEEP_STAT:
            return P.OK, self._deep_stat()
        if f.cmd == M.DEEP_STOP:
            if self.deep:
                self.deep['state'] = 3
            return P.OK, self._deep_stat()
        if f.cmd == M.DEEP_READ:
            if not self.deep or self.deep['state'] != 3:
                return P.E_STATE, P.error_payload(0, 'no record')
            return self._buffer_stream(p, CAP_LO + DEEP_OFF, self.deep['n'])
        if f.cmd == M.ACCUM_START:
            if len(p) != 20:
                return P.E_BAD_LEN, b''
            n, pre, ln, width, flags, batch, tmo = M.ACC_START.unpack(p)
            if flags & 1:
                return P.E_UNSUPPORTED, P.error_payload(0, 'equivalent-time sampling: not yet')
            pre, ln = pre or 24000, ln or 48000
            t = np.arange(ln)
            clean = FP.sine_series(t)
            frames = np.clip(np.round(clean + self.rng.normal(0, NOISE, (n, ln))), 0, 255)
            sums = frames.sum(0)
            mean16 = np.round(sums * 256 / n).astype('<u2')
            self._put(ACC_OFF, mean16.tobytes())
            self._put(ACC_OFF + (4 << 20), sums.astype('<u4').tobytes())
            self.acc = dict(state=3, n=n, done=n, ln=ln, pre=pre)
            return P.OK, struct.pack('<IIIBBHI', 1, ln, pre, width or 32, 1, batch or 16, CAP_LO + ACC_OFF)
        if f.cmd in (M.ACCUM_STAT, M.ACCUM_STOP):
            return P.OK, self._acc_stat()
        if f.cmd == M.ACCUM_READ:
            if len(p) != 8:
                return P.E_BAD_LEN, b''
            if not self.acc:
                return P.E_STATE, P.error_payload(0, 'nothing accumulated')
            ln = self.acc['ln']
            if p[2] == 1:
                return self._buffer_stream(p, CAP_LO + ACC_OFF, ln * 2)
            return self._buffer_stream(p, CAP_LO + ACC_OFF + (4 << 20), ln * 4)
        if f.cmd == P2.STREAM_OPEN and len(p) >= 24:
            q = P2.unpack_open_req(p)
            self.last_flow = struct.unpack_from('<I', p, 20)[0]
            if q['source'] != P2.SRC_SYNTH:
                return P.E_UNSUPPORTED, P.error_payload(0, 'fake flow: synth only')
            s = FlowStream(self, q['stream_id'], P2.SRC_SYNTH, q['rate_kBps'], q['arg0'], q['arg1'], flow=self.last_flow,
                           **self.stream_kw)
            self.streams[q['stream_id']] = s
            s.start()
            return P.OK, P2.pack_open_reply(q['stream_id'], s.bits, s.ring_blocks, 20000000)
        r = super()._handle(f)
        if f.cmd == P1.FRAME_ARM and r[0] == P.OK and self.f:             # noise in the P1 frame, as from a real ADC
            o = self.f['addr'] - CAP_LO
            n = self.f['done'] * P1.SEG_BYTES
            x = np.frombuffer(bytes(self.capbuf[o:o + n]), np.uint8).astype(np.float64)
            self.capbuf[o:o + n] = np.clip(np.round(x + self.rng.normal(0, NOISE, n)), 0, 255).astype(np.uint8).tobytes()
        return r
