"""DPOS350P plugin simulator (21_protocol §8): the same frame and codes, data from real .wav files.

    python -m dposlib.sim [--port 5350] [file.wav ...]
"""
import argparse
import glob
import importlib.util
import os
import socket
import struct
import threading

import numpy as np

from . import proto as P

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
SAMPLES = os.path.join(ROOT, 'dpos350p', 'ref', 'samples')
EGON = os.path.join(ROOT, 'dpos350p', 'fw', 'dpos350p_exe.bin')   # eGON.EXE based at 0x40000000


def _load_dpos_wav():
    spec = importlib.util.spec_from_file_location('dpos_wav', os.path.join(ROOT, 'tools', 'dpos_wav.py'))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


dpos_wav = _load_dpos_wav()

# settings addresses (00_OVERVIEW §3) — model field names
CH_ADDR = [dict(enabled=0x40544ea6, coupling=0x40544ea7, probe=0x40544ea8, vdiv_idx=0x40544ea9, fft=0x40544eaa,
                bw=0x40544eae, pos_px=0x40544ec8),
           dict(enabled=0x40544f6a, coupling=0x40544f6b, probe=0x40544f6c, vdiv_idx=0x40544f6d, fft=0x40544f6e,
                bw=0x40544f72, pos_px=0x40544f88)]
TRIG_ADDR = dict(mode=0x405450e2, edge=0x405450e3, source=0x405450e4, level_px=0x405450e6, hf_reject=0x405450ec)
CAPS_ALL = (1 << 15) - 1 & ~P.CAP_MEM_WRITE & ~P.CAP_SNAP_SPECTRUM & ~P.CAP_SNAP_FRA & ~P.CAP_FILES
# per-channel rate with 2 channels by timebase index — from real .wav files (10 §5.2); the rest is extrapolation 🟡
SRATE_BY_TB = {15: 950e6, 17: 950e6, 18: 950e6, 19: 950e6, 20: 950e6, 22: 475e6, 24: 47.5e6, 27: 4.75e6, 28: 4.75e6}


def srate_for(tb):
    if tb in SRATE_BY_TB:
        return SRATE_BY_TB[tb]
    # ~950 points per 10 screen divisions × 5 screens, no more than 950 MSa/s
    return min(950e6, 4750.0 / (10 * P.tb_seconds(tb)))


class Device:
    """Device model: the state is an "address → value" dictionary as in .wav, plus samples."""

    def __init__(self, wav_paths=None, caps=CAPS_ALL):
        paths = wav_paths or sorted(glob.glob(os.path.join(SAMPLES, '*.wav')))
        self.files = [open(p, 'rb').read() for p in paths]
        self.file_idx = 0
        self.caps = caps
        self.frame = 0
        self.settings_seq = 1
        self.capture_seq = 1
        self.snap = None              # (id, bytes)
        self.snap_id = 0
        self.last = None              # (cmd, seq, response) — duplicate cache (§3.3)
        self.touches = []             # TOUCH log
        self.gen = P.Gen(wave=0, enabled=0, freq_hz=1000, ampl_mV=1000, offset_mV=0, duty_permille=500)
        self.stats = dict.fromkeys(P.LINK_STATS, 0)
        self.image = open(EGON, 'rb').read() if os.path.exists(EGON) else b''
        self.load_file(0)

    # ---- state ----
    def load_file(self, i):
        self.file_idx = i % len(self.files)
        _, self.st, (self.tw, self.th, self.thumb), ch = dpos_wav.parse(self.files[self.file_idx])
        self.samples = {k: np.array(v, np.uint16) for k, v in ch.items()}

    def tick(self, frames=1):
        """Time passes: in RUN every 2 frames — a "new capture" (cyclic shift of the samples)."""
        for _ in range(frames):
            self.frame += 1
            if self.st[0x40544ea4] == 0 and self.frame % 2 == 0:
                for k in self.samples:
                    self.samples[k] = np.roll(self.samples[k], 37)
                self.capture_seq += 1
                if self.st[TRIG_ADDR['mode']] == 1:            # single: stop after the capture
                    self.st[0x40544ea4] = 1

    def changed(self):
        self.settings_seq += 1

    def ch_enabled(self):
        return sum(1 << i for i, a in enumerate(CH_ADDR) if self.st[a['enabled']])

    def _sync_samples(self):
        n = self.st[0x40545118]
        for i, name in enumerate(('CH1', 'CH2')):
            if self.st[CH_ADDR[i]['enabled']] and name not in self.samples:
                self.samples[name] = np.full(n, self.st[CH_ADDR[i]['pos_px']] * 64, np.uint16)

    def channel(self, ch):
        a = CH_ADDR[ch]
        c = P.Channel(**{k: self.st[v] for k, v in a.items()})
        c.vdiv_uV = P.VDIV_UV[c.vdiv_idx] * P.PROBE_MUL[c.probe]
        return c

    def status(self):
        return P.Status(frame=self.frame, settings_seq=self.settings_seq, capture_seq=self.capture_seq,
                        run_state=self.st[0x40544ea4], trig_mode=self.st[TRIG_ADDR['mode']], mode=0, busy=0,
                        battery=7, usb_type=2, touch_queue=0, viewing_file=0, ch_enabled=self.ch_enabled(),
                        n=self.st[0x40545118], srate_mSa=self.st[0x405453a0], timebase_idx=self.st[0x405453f0])

    # ---- snapshots ----
    def make_trace(self):
        self._sync_samples()
        mask = self.ch_enabled()
        h = P.TraceHeader(n=self.st[0x40545118], ch_mask=mask, srate_mSa=self.st[0x405453a0],
                          timebase_idx=self.st[0x405453f0], trig_mode=self.st[TRIG_ADDR['mode']],
                          trig_edge=self.st[TRIG_ADDR['edge']], trig_source=self.st[TRIG_ADDR['source']],
                          trig_level_px=self.st[TRIG_ADDR['level_px']], run_state=self.st[0x40544ea4],
                          segments=self.st[0x405453b8], frame=self.frame)
        out = h.pack()
        for i in range(2):
            c = self.channel(i)
            out += P.TraceChannel(c.vdiv_idx, c.probe, c.coupling, c.bw, c.pos_px, c.fft).pack()
        for i, name in enumerate(('CH1', 'CH2')):
            if mask >> i & 1:
                out += self.samples[name][:h.n].astype('<u2').tobytes()
        return out

    def make_screen(self):
        """A .wav thumbnail stretched to 1022×600, in RGB565 LE with a 0x7fc row stride."""
        t = np.array(self.thumb, np.uint16).reshape(self.th, self.tw)
        yi = np.arange(P.SCREEN_H) * self.th // P.SCREEN_H
        xi = np.arange(P.SCREEN_W) * self.tw // P.SCREEN_W
        img = t[yi][:, xi]
        img[:4, :] = 0xFFFF                                  # frame mark "simulator"
        img[:, :4] = 0xFFFF
        return img.astype('<u2').tobytes()                   # stride = 2 × 1022 = 0x7fc

    def make_wave(self):
        return self.files[self.file_idx]

    # ---- commands ----
    def handle(self, f):
        """Frame → (status, payload)."""
        cmd, p = f.cmd, f.payload
        try:
            cap = CMD_CAPS.get(cmd, 0)
            if cap and not self.caps & cap:
                return P.E_UNSUPPORTED, P.error_payload(0, 'not built')
            fn = HANDLERS.get(cmd)
            if fn is None:
                return P.E_UNKNOWN_CMD, P.error_payload(0, 'unknown cmd 0x%04x' % cmd)
            return fn(self, p)
        except struct.error:
            return P.E_BAD_LEN, P.error_payload(0, 'short payload')

    def h_ping(self, p):
        return P.OK, p

    def h_info(self, p):
        return P.OK, P.Info(caps=self.caps, plugin_version=0x01000000, plugin_build=b'sim', fw_check=0xFFFFFFFF,
                            plugin_size=0x10000, snap_base=0x43200000, snap_size=0x00E00000).pack()

    def h_status(self, p):
        return P.OK, self.status().pack()

    def h_link(self, p):
        return P.OK, struct.pack('<%dI' % len(P.LINK_STATS), *[self.stats[k] & 0xFFFFFFFF for k in P.LINK_STATS])

    def h_mem_read(self, p):
        addr, n = struct.unpack_from('<II', p)
        if n > P.MAX_RESP_PAYLOAD:
            return P.E_BAD_ARG, P.error_payload(4, 'len > 65536')
        if addr < P.DRAM_LO or addr + n > P.DRAM_HI:
            return P.E_RANGE, P.error_payload(0, 'DRAM 0x40000000..0x44000000 only')
        o = addr - P.DRAM_LO
        return P.OK, self.image[o:o + n].ljust(n, b'\0')

    def h_snapshot(self, p):
        kind = p[0]
        make = {P.SNAP_SCREEN: (P.CAP_SNAP_SCREEN, self.make_screen), P.SNAP_WAVE: (P.CAP_SNAP_WAVE, self.make_wave),
                P.SNAP_TRACE: (P.CAP_SNAP_TRACE, self.make_trace)}.get(kind)
        if make is None:
            return P.E_BAD_ARG, P.error_payload(0, 'kind %d' % kind)
        if not self.caps & make[0]:
            return P.E_UNSUPPORTED, P.error_payload(0, 'kind %d not built' % kind)
        self.snap_id += 1
        self.snap = (self.snap_id, make[1]())
        return P.OK, P.Snapshot(self.snap_id, len(self.snap[1]), self.frame, kind).pack()

    def h_read_snapshot(self, p):
        sid, off, n = struct.unpack_from('<III', p)
        if not self.snap or self.snap[0] != sid:
            return P.E_STATE, P.error_payload(0, 'stale snapshot')
        if n > P.MAX_RESP_PAYLOAD:
            return P.E_BAD_ARG, P.error_payload(8, 'len > 65536')
        return P.OK, self.snap[1][off:off + n]

    def h_meas(self, p):
        v = [self.st.get(0x40545810 + 8 * i, 0) for i in range(24)]
        return P.OK, struct.pack('<24qI', *v, 0)

    def h_touch(self, p):
        action, _, x, y, hold = struct.unpack_from('<BBHHH', p)
        if action not in (1, 2, 3):
            return P.E_BAD_ARG, P.error_payload(0, 'action')
        if x >= P.SCREEN_W or y >= P.SCREEN_H:
            return P.E_BAD_ARG, P.error_payload(2, 'outside 1022x600')
        self.touches.append((action, x, y, hold))
        return P.OK, b''

    def h_set_acq(self, p):
        a = p[0]
        if a == P.ACQ_RUN:
            self.st[0x40544ea4] = 0
        elif a == P.ACQ_STOP:
            self.st[0x40544ea4] = 1
        elif a == P.ACQ_SINGLE:
            self.st[TRIG_ADDR['mode']] = 1
            self.st[0x40544ea4] = 0
        elif a == P.ACQ_AUTOSET:
            self.load_file(self.file_idx + 1)
            self.tick(10)
        else:
            return P.E_BAD_ARG, P.error_payload(0, 'action')
        self.changed()
        return P.OK, self.status().pack()

    def h_wait(self, p):
        (frames,) = struct.unpack_from('<I', p)
        start = self.capture_seq
        for _ in range(min(frames, 10000)):
            if self.capture_seq != start:
                break
            self.tick()
        return P.OK, self.status().pack()

    def h_get_channel(self, p):
        if p[0] > 1:
            return P.E_BAD_ARG, P.error_payload(0, 'ch')
        return P.OK, self.channel(p[0]).pack()

    def h_set_channel(self, p):
        ch, _, mask = struct.unpack_from('<BBH', p)
        if ch > 1:
            return P.E_BAD_ARG, P.error_payload(0, 'ch')
        c = P.Channel.unpack(p[4:])
        lim = dict(enabled=(0, 1, 0), vdiv_idx=(0, 12, 1), coupling=(0, 1, 2), probe=(0, 2, 3), bw=(0, 2, 4),
                   fft=(0, 1, 5), pos_px=(0, 503, 8))
        for i, k in enumerate(('enabled', 'vdiv_idx', 'coupling', 'probe', 'bw', 'fft', 'pos_px')):
            if mask >> i & 1:
                lo, hi, off = lim[k]
                v = getattr(c, k)
                if not lo <= v <= hi:
                    return P.E_BAD_ARG, P.error_payload(4 + off, '%s %d..%d' % (k, lo, hi))
                self.st[CH_ADDR[ch][k]] = v
        if mask:
            self.changed()
        return P.OK, self.channel(ch).pack()

    def h_timebase(self, p, set_=False):
        mask, idx = struct.unpack_from('<HB', p)
        if set_ and mask & 1:
            if not P.TB_MIN <= idx <= P.TB_MAX:
                return P.E_BAD_ARG, P.error_payload(2, 'idx %d..%d' % (P.TB_MIN, P.TB_MAX))
            self.st[0x405453f0] = idx
            self.st[0x405453a0] = int(srate_for(idx) * 1000)
            self.changed()
        return P.OK, P.Timebase(self.st[0x405453f0], self.st[0x405453a0], self.st[0x40545118]).pack()

    def h_trigger(self, p, set_=False):
        (mask,) = struct.unpack_from('<H', p)
        t = P.Trigger.unpack(p[2:])
        if set_:
            lim = dict(mode=(0, 2, 0), edge=(0, 1, 1), source=(0, 1, 2), hf_reject=(0, 3, 3), level_px=(0, 503, 4))
            for i, k in enumerate(('mode', 'edge', 'source', 'hf_reject', 'level_px')):
                if mask >> i & 1:
                    v = getattr(t, k)
                    if k == 'level_px' and t.flags & P.TRIG_FLAG_50PCT:
                        y = self.samples.get('CH1' if self.st[TRIG_ADDR['source']] == 0 else 'CH2')
                        v = int((int(y.min()) + int(y.max())) // 128) if y is not None else 250
                    lo, hi, off = lim[k]
                    if not lo <= v <= hi:
                        return P.E_BAD_ARG, P.error_payload(2 + off, '%s %d..%d' % (k, lo, hi))
                    self.st[TRIG_ADDR[k]] = v
            if mask:
                self.changed()
        return P.OK, P.Trigger(**{k: self.st[a] for k, a in TRIG_ADDR.items()}).pack()

    def h_gen(self, p, set_=False):
        (mask,) = struct.unpack_from('<H', p)
        if set_:
            g = P.Gen.unpack(p[2:])
            for i, k in enumerate(('wave', 'enabled', 'freq_hz', 'ampl_mV', 'offset_mV', 'duty_permille')):
                if mask >> i & 1:
                    setattr(self.gen, k, getattr(g, k))
            if mask:
                self.changed()
        return P.OK, self.gen.pack()


HANDLERS = {
    P.PING: Device.h_ping, P.GET_INFO: Device.h_info, P.GET_STATUS: Device.h_status, P.GET_LINK_STATS: Device.h_link,
    P.MEM_READ: Device.h_mem_read, P.SNAPSHOT: Device.h_snapshot, P.READ_SNAPSHOT: Device.h_read_snapshot,
    P.READ_MEAS: Device.h_meas, P.TOUCH: Device.h_touch, P.SET_ACQ: Device.h_set_acq, P.WAIT_CAPTURE: Device.h_wait,
    P.GET_CHANNEL: Device.h_get_channel, P.SET_CHANNEL: Device.h_set_channel,
    P.GET_TIMEBASE: Device.h_timebase, P.SET_TIMEBASE: lambda d, p: d.h_timebase(p, True),
    P.GET_TRIGGER: Device.h_trigger, P.SET_TRIGGER: lambda d, p: d.h_trigger(p, True),
    P.GET_GEN: Device.h_gen, P.SET_GEN: lambda d, p: d.h_gen(p, True),
}
CMD_CAPS = {P.MEM_READ: P.CAP_MEM_READ, P.MEM_WRITE: P.CAP_MEM_WRITE, P.READ_SNAPSHOT: P.CAP_SNAP_SCREEN,
            P.READ_MEAS: P.CAP_MEAS, P.TOUCH: P.CAP_TOUCH, P.SET_ACQ: P.CAP_ACQ, P.WAIT_CAPTURE: P.CAP_ACQ,
            P.GET_CHANNEL: P.CAP_CHANNEL, P.SET_CHANNEL: P.CAP_CHANNEL, P.GET_TIMEBASE: P.CAP_TIMEBASE,
            P.SET_TIMEBASE: P.CAP_TIMEBASE, P.GET_TRIGGER: P.CAP_TRIGGER, P.SET_TRIGGER: P.CAP_TRIGGER,
            P.GET_GEN: P.CAP_GEN, P.SET_GEN: P.CAP_GEN}


class Link:
    """Device byte level: request parsing, duplicate cache, ASCII probe. feed(bytes) → response bytes."""

    def __init__(self, dev):
        self.dev = dev
        self.parser = P.Parser(max_payload=P.MAX_REQ_PAYLOAD, ascii_max=32)

    def feed(self, data):
        d, out = self.dev, bytearray()
        d.stats['rx_bytes'] += len(data)
        for f in self.parser.feed(data):
            if f.payload is None:
                st, rp = P.E_BAD_LEN, P.error_payload(P.MAX_REQ_PAYLOAD, 'request payload > 1024')
            elif not f.crc_ok:
                d.stats['bad_crc'] += 1
                st, rp = P.E_BAD_CRC, P.error_payload()
            elif f.ver != P.PROTO_MAJOR:
                st, rp = P.E_VERSION, P.error_payload(P.PROTO_MAJOR, 'proto %d' % f.ver)
            elif d.last and d.last[:2] == (f.cmd, f.seq):
                d.stats['dup_hits'] += 1
                out += P.encode(f.cmd, f.seq, d.last[3], P.F_RESPONSE | P.F_CACHED, d.last[2])
                continue
            else:
                d.stats['frames_ok'] += 1
                st, rp = d.handle(f)
                d.tick()
                # the last response ≤ 256 bytes is cached; larger (idempotent) ones are not cached (§3.3)
                d.last = (f.cmd, f.seq, st, rp) if len(rp) <= 256 else None
            out += P.encode(f.cmd, f.seq, rp, P.F_RESPONSE, st)
        d.stats['bad_hdr'] = self.parser.bad_hdr
        while self.parser.ascii:
            line = self.parser.ascii.pop(0)
            out += (b'#OK,DPOS350P-MCP,plugin=sim,fw=2025-06-19,proto=1.%d\r\n' % P.PROTO_MINOR
                    if line == '#VER' else b'#ERR,UNKNOWN\r\n')
        d.stats['tx_bytes'] += len(out)
        return bytes(out)


class TcpServer:
    """One client at a time (like a single CDC port)."""

    def __init__(self, dev=None, host='127.0.0.1', port=0):
        self.dev = dev or Device()
        self.sock = socket.create_server((host, port))
        self.port = self.sock.getsockname()[1]
        self.lock = threading.Lock()
        self.thread = None

    def serve_forever(self):
        while True:
            try:
                c, _ = self.sock.accept()
            except OSError:
                return
            threading.Thread(target=self._client, args=(c,), daemon=True).start()

    def _client(self, c):
        link = Link(self.dev)
        with c:
            while True:
                try:
                    data = c.recv(4096)
                except OSError:
                    return
                if not data:
                    return
                with self.lock:
                    r = link.feed(data)
                if r:
                    c.sendall(r)

    def start(self):
        self.thread = threading.Thread(target=self.serve_forever, daemon=True)
        self.thread.start()
        return self

    def close(self):
        self.sock.close()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--port', type=int, default=5350)
    ap.add_argument('wav', nargs='*')
    a = ap.parse_args()
    s = TcpServer(Device(a.wav or None), port=a.port)
    print('DPOS350P simulator: tcp:127.0.0.1:%d (files: %d)' % (s.port, len(s.dev.files)), flush=True)
    s.serve_forever()


if __name__ == '__main__':
    main()
