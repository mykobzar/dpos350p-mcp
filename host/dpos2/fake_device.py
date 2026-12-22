"""Fake device + ESP for self-testing the v2 stream, in the format of the A3 implementation (fw/core/stream.c).

- Control: TCP, dposlib.proto frames; STREAM_OPEN/CLOSE/RESEND/STAT, GET_CAL (like a device without calibration: E_UNKNOWN_CMD
  by default).
- "ESP": HTTP POST /api/wtest/spi, /api/wtest/start?proto=udp&src=spi&ip=…&port=…&sec=…, /api/wtest/stop —
  sets where datagrams are sent (like ESP 0.11.0). Without start, blocks go nowhere.
- Blocks: 0 — description (kind 1, JSON), data, end (kind 2, JSON). pattern: bits 32, sample = u32 counter, 357 samples
  per block (1428 B). buffer: bits 8, byte i = i & 0xFF.
- Impairments: drops, swaps of neighbours, bit corruption, guaranteed loss of the first send (force_drop), blocks
  "overwritten in the ring" (ring_lost → RESEND gets kind 3 with the same number).

Standalone:  python -m dpos2.fake_device --port 5350 --http 8080 [--drop 0.02 ...]
"""
import argparse
import json
import random
import socket
import struct
import threading
import time
import urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import numpy as np

from dposlib import proto as P
from . import proto2 as P2
from .stream import RR


FB = dict(addr=0x41fb8fe8, w=64, h=32, stride=128)          # small "screen" for the screenshot test


def fb_bytes():
    """RGB565: red grows along x, green along y, blue = 31 in the top-left 8×8 square."""
    y, x = np.mgrid[0:FB['h'], 0:FB['stride'] // 2]
    v = ((x * 31 // 63) << 11) | ((y * 63 // 31) << 5) | np.where((x < 8) & (y < 8), 31, 0)
    return v.astype('<u2').tobytes()


ESP_STATUS = {"version": "0.11.0-fake", "uptime_s": 1234, "reset": "power-on", "heap": 100000, "chip_temp_c": 41.5,
              "sta": {"configured": True, "ssid": "lab", "connected": True, "ip": "127.0.0.1", "rssi": -48,
                      "channel": 36, "ghz": 5, "second": 0, "ax": True, "n": True}}
ESP_PHY = {"ssid": "lab", "rssi": -48, "channel": 36, "phymode": "HE20", "ap_phy": "anacax"}


class Impair:
    def __init__(self, drop=0.0, reorder=0.0, corrupt=0.0, resend_drop=None, seed=1, force_drop=()):
        self.drop, self.reorder, self.corrupt = drop, reorder, corrupt
        self.resend_drop = drop if resend_drop is None else resend_drop
        self.force_drop = set(force_drop)
        self.rng = random.Random(seed)


CAP_LO, CAP_HI = 0x40100000, 0x41F00000


class FakeStream(threading.Thread):
    def __init__(self, dev, sid, source, rate_kBps, arg0, arg1, ring_lost=(), ring_blocks=11397, rate_Bps=5e6,
                 codec=P2.CODEC_RAW, rice_bits=8, order=1, mid=128):
        super().__init__(daemon=True)
        self.dev, self.sid, self.source = dev, sid, source
        self.codec, self.order, self.mid = codec, order, mid
        self.bits = 32 if source == P2.SRC_PATTERN else rice_bits if codec == P2.CODEC_RICE else 8
        self.bps = P2.bytes_per_sample(self.bits)
        self.ns = P2.PAYLOAD_MAX // self.bps
        self.total = (arg0 // 4) if source == P2.SRC_PATTERN else arg0 if source == P2.SRC_SYNTH else arg1
        self.syn = (arg1 & 0xFF, (arg1 >> 8) & 0xFF, (arg1 >> 16) or 100)      # amp, noise, period
        self.buf_addr = arg0 if source == P2.SRC_BUFFER else 0
        self.rate = rate_kBps * 1000 if rate_kBps else rate_Bps
        self.ring_lost = set(ring_lost)
        self.ring_blocks = ring_blocks
        self.ring = {}
        self.seq = 0
        self.sample = 0
        self.resent = self.unavailable = 0
        self.state = 1
        self.lock = threading.Lock()
        self.closing = threading.Event()
        self.held = None
        self.t0 = time.monotonic()

    @property
    def imp(self):
        return self.dev.imp

    def _send(self, dg):
        dst = self.dev.dest
        if dst:
            self.dev.sock.sendto(dg, dst)

    def _emit(self, dg, resend=False, seq=None):
        r = self.imp.rng
        if not resend and seq in self.imp.force_drop:
            return
        if r.random() < (self.imp.resend_drop if resend else self.imp.drop):
            return
        if r.random() < self.imp.corrupt:
            b = bytearray(dg)
            b[r.randrange(len(b))] ^= 1 << r.randrange(8)
            dg = bytes(b)
        if not resend and self.held is None and r.random() < self.imp.reorder:
            self.held = dg
            return
        self._send(dg)
        if self.held is not None and not resend:
            self._send(self.held)
            self.held = None

    def _block(self, kind, fs, ns, payload):
        with self.lock:
            seq = self.seq
            self.seq += 1
            dg = P2.pack_block(self.sid, kind, self.codec, self.bits, seq, fs, ns, payload)
            self.ring[seq] = dg
            self.ring.pop(seq - self.ring_blocks, None)
        self._emit(dg, seq=seq)

    def _samples(self, first, n):
        if self.source == P2.SRC_SYNTH:
            return P2.synth_samples(first, n, *self.syn)
        o = self.buf_addr - CAP_LO
        if self.source == P2.SRC_BUFFER and 0 <= o < len(self.dev.capbuf):   # data uploaded with BUF_WRITE
            return np.frombuffer(bytes(self.dev.capbuf[o + first:o + first + n]).ljust(n, b'\0'), np.uint8)
        return (np.arange(first, first + n) & 0xFF).astype(np.uint8)

    def _rice_payload(self, chunk=256):
        """Whole Rice packets of ≤ 256 samples while they fit (the device cuts more precisely, same format)."""
        out, ns = b'', 0
        while not self.total or self.sample + ns < self.total:
            n = chunk if not self.total else min(chunk, self.total - self.sample - ns)
            x = self._samples(self.sample + ns, n).tolist()
            pk = b''.join(w.to_bytes(4, 'big') for w in RR.encode(x, [self.mid] * n, self.bits, self.order))
            if len(out) + len(pk) > P2.PAYLOAD_MAX:
                break
            out += pk
            ns += n
        return ns, out

    def oldest(self):
        return max(0, self.seq - self.ring_blocks)

    def run(self):
        desc = {"v": 1, "stream": self.sid, "source": ["pattern", "buffer", "synth"][self.source],
                "bits": self.bits, "codec": "rice" if self.codec else "raw", "sample_rate": 0, "sample": "fake",
                "block_payload": P2.PAYLOAD_MAX, "ring_blocks": self.ring_blocks, "core": "fake_device"}
        if self.codec == P2.CODEC_RICE:
            desc["rice"] = {"B": self.bits, "order": self.order, "mid": self.mid, "block": 64, "packet_blocks": 16}
        self._block(P2.KIND_DESC, 0, 0, json.dumps(desc).encode())
        sent = 0
        while not self.closing.is_set() and (not self.total or self.sample < self.total):
            ns = self.ns if not self.total else min(self.ns, self.total - self.sample)
            if self.codec == P2.CODEC_RICE:
                ns, payload = self._rice_payload()
            elif self.source == P2.SRC_SYNTH:
                payload = P2.synth_samples(self.sample, ns, *self.syn).tobytes()
            elif self.source == P2.SRC_PATTERN:
                payload = (np.arange(self.sample, self.sample + ns, dtype=np.uint64) & 0xFFFFFFFF).astype('<u4').tobytes()
            else:
                payload = self._samples(self.sample, ns).tobytes()
            self._block(P2.KIND_DATA, self.sample, ns, payload)
            self.sample += ns
            sent += len(payload)
            dt = sent / self.rate - (time.monotonic() - self.t0)
            if dt > 0:
                time.sleep(dt)
        if self.held is not None:
            self._send(self.held)
            self.held = None
        end = {"v": 1, "stream": self.sid, "end": True, "blocks": self.seq + 1, "samples": self.sample,
               "resent": self.resent}
        self.state = 2
        self._block(P2.KIND_END, 0, 0, json.dumps(end).encode())
        self.state = 3

    def resend(self, ranges):
        queued = unav = 0
        for a, n in ranges:
            for q in range(a, a + n):
                if q >= self.seq:
                    continue
                queued += 1
                with self.lock:
                    dg = self.ring.get(q)
                if dg is None or q < self.oldest() or q in self.ring_lost:
                    unav += 1
                    self.unavailable += 1
                    g = struct.pack('<IIII', P2.GAP_OVERWRITTEN, self.oldest(), self.seq, 0)
                    dg = P2.pack_block(self.sid, P2.KIND_GAP, P2.CODEC_RAW, self.bits, q, 0, 0, g)
                else:
                    self.resent += 1
                self._emit(dg, resend=True)
        return queued, unav

    def stat(self):
        return P2.pack_stat(state=self.state, id=self.sid, next_seq=self.seq, oldest_seq=self.oldest(),
                            ring_blocks=self.ring_blocks, resent=self.resent, unavailable=self.unavailable,
                            bytes=self.sample * self.bps, samples=self.sample,
                            elapsed_us=int((time.monotonic() - self.t0) * 1e6))


class FakeDevice:
    def __init__(self, port=0, imp=None, http_port=0, with_cal=False, **stream_kw):
        self.srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.srv.bind(('127.0.0.1', port))
        self.srv.listen(1)
        self.port = self.srv.getsockname()[1]
        self.imp = imp or Impair()
        self.with_cal = with_cal
        self.stream_kw = stream_kw
        self.streams = {}
        self.capbuf = bytearray()          # capture buffer 0x40100000.. (BUF_WRITE / MEM_READ / source buffer)
        self.dest = None
        self.http_log = []
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        threading.Thread(target=self._serve, daemon=True).start()
        dev = self

        class H(BaseHTTPRequestHandler):
            def do_POST(self):
                u = urllib.parse.urlparse(self.path)
                q = dict(urllib.parse.parse_qsl(u.query))
                dev.http_log.append((u.path, q, self.headers.get('Authorization') is not None))
                if u.path == '/api/wtest/start' and q.get('src') == 'spi' and q.get('proto') == 'udp':
                    dev.dest = (q['ip'], int(q['port']))
                elif u.path == '/api/wtest/stop':
                    dev.dest = None
                body = b'{"ok":true}'
                self.send_response(200)
                self.send_header('Content-Length', str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def do_GET(self):
                u = urllib.parse.urlparse(self.path)
                dev.http_log.append((u.path, {}, self.headers.get('Authorization') is not None))
                body = json.dumps({'/api/status': ESP_STATUS, '/api/wifi/phy': ESP_PHY}.get(u.path, {})).encode()
                self.send_response(200 if u.path in ('/api/status', '/api/wifi/phy') else 404)
                self.send_header('Content-Length', str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def log_message(self, *a):
                pass
        self.http = ThreadingHTTPServer(('127.0.0.1', http_port), H)
        self.http_port = self.http.server_address[1]
        threading.Thread(target=self.http.serve_forever, daemon=True).start()

    def _serve(self):
        while True:
            try:
                c, addr = self.srv.accept()
            except OSError:
                return
            threading.Thread(target=self._client, args=(c,), daemon=True).start()

    def _client(self, c):
        parser = P.Parser(max_payload=4096)
        while True:
            try:
                d = c.recv(65536)
            except OSError:
                return
            if not d:
                return
            for f in parser.feed(d):
                st, pl = self._handle(f)
                c.sendall(P.encode(f.cmd, f.seq, pl, flags=P.F_RESPONSE, status=st))

    def _handle(self, f):
        if not f.crc_ok:
            return P.E_BAD_CRC, b''
        if f.cmd == P.PING:
            return P.OK, f.payload
        if f.cmd == P2.GET_CAL and self.with_cal:
            return P.OK, json.dumps({'id': 'fake-cal-1', 'ch': [{'gain': 1.0, 'offset': 0}]}).encode()
        p = f.payload or b''
        if f.cmd == 0x0F57:                       # BUF_WRITE: u32 offset, data — capture buffer only (30 MiB)
            if len(p) < 5:
                return P.E_BAD_LEN, b''
            off, d = struct.unpack_from('<I', p)[0], p[4:]
            if off + len(d) > CAP_HI - CAP_LO:
                return P.E_RANGE, P.error_payload(0, 'capture buffer only')
            if len(self.capbuf) < off + len(d):
                self.capbuf.extend(bytes(off + len(d) - len(self.capbuf)))
            self.capbuf[off:off + len(d)] = d
            return P.OK, struct.pack('<II', off, len(d))
        if f.cmd == P.GET_INFO:                    # like the bare app (fw/core/esp_link.c C_GET_INFO)
            return P.OK, P.Info(P.PROTO_MAJOR, 0, 1024, 65536, P.CAP_MEM_READ | 1 << 18, 1,
                                b'bare0-fake'.ljust(16, b'\0'), 0x20250619, 0, FB['w'], FB['h'], FB['stride'], 1, 2,
                                0, 0, FB['addr'], FB['stride'] * FB['h']).pack()
        if f.cmd == P.GET_STATUS:                  # 40 B: only the frame (ms / 20) and battery are real
            st = bytearray(40)
            struct.pack_into('<I', st, 0, int(time.monotonic() * 50) & 0xFFFFFFFF)
            st[12], st[14], st[16] = 1, 255, 7
            return P.OK, bytes(st)
        if f.cmd == P.MEM_READ and len(p) == 8 and FB['addr'] <= struct.unpack_from('<I', p)[0] < FB['addr'] + FB['stride'] * FB['h']:
            addr, n = struct.unpack_from('<II', p)
            o = addr - FB['addr']
            return P.OK, fb_bytes()[o:o + n].ljust(n, b'\0')
        if f.cmd == P.MEM_READ:
            addr, n = struct.unpack_from('<II', p)
            o = addr - CAP_LO
            return P.OK, bytes(self.capbuf[o:o + n]).ljust(n, b'\0')
        if f.cmd == P2.STREAM_OPEN:
            if len(p) < 1:
                return P.E_BAD_ARG, b''
            q = P2.unpack_open_req(p)
            sid, source, transport, rate, a0, a1 = (q[k] for k in ('stream_id', 'source', 'transport', 'rate_kBps',
                                                                   'arg0', 'arg1'))
            if transport not in (0, 1):
                return P.E_UNSUPPORTED, P.error_payload(0, 'transport: 1 (ESP UDP) only')
            if q['codec'] == P2.CODEC_RICE and source == P2.SRC_PATTERN:
                return P.E_BAD_ARG, P.error_payload(0, 'rice: source buffer/synth')
            s = FakeStream(self, sid, source, rate, a0, a1, codec=q['codec'], rice_bits=q['rice_bits'], order=q['order'],
                           mid=q['mid'], **self.stream_kw)
            self.streams[sid] = s
            s.start()
            return P.OK, P2.pack_open_reply(sid, s.bits, s.ring_blocks, 20000000, codec=s.codec)
        s = self.streams.get(p[0] if p else -1)
        if f.cmd == P2.STREAM_RESEND:
            if len(p) < 4 or len(p) < 4 + 8 * p[1]:
                return P.E_BAD_LEN, b''
            if s is None:
                return P.E_STATE, b''
            if p[1] > P2.RESEND_MAX_RANGES:
                return P.E_BUSY, P.error_payload(0, 'resend queue full')
            _, ranges = P2.unpack_resend(p)
            return P.OK, struct.pack('<II', *s.resend(ranges))
        if f.cmd == P2.STREAM_STAT:
            return P.OK, s.stat() if s else P2.pack_stat()
        if f.cmd == P2.STREAM_CLOSE:
            if s:
                s.closing.set()
            return P.OK, s.stat() if s else P2.pack_stat()
        return P.E_UNKNOWN_CMD, b''

    def close(self):
        for s in self.streams.values():
            s.closing.set()
        self.srv.close()
        self.http.shutdown()


def main():
    a = argparse.ArgumentParser()
    a.add_argument('--port', type=int, default=5350)
    a.add_argument('--http', type=int, default=8080)
    a.add_argument('--drop', type=float, default=0.0)
    a.add_argument('--reorder', type=float, default=0.0)
    a.add_argument('--corrupt', type=float, default=0.0)
    a.add_argument('--rate', type=float, default=5e6, help='data bytes/s (if rate_kBps = 0)')
    a = a.parse_args()
    d = FakeDevice(a.port, Impair(a.drop, a.reorder, a.corrupt), http_port=a.http, rate_Bps=a.rate)
    print('fake device: control tcp:127.0.0.1:%d, ESP http://127.0.0.1:%d' % (d.port, d.http_port), flush=True)
    while True:
        time.sleep(1)


if __name__ == '__main__':
    main()
