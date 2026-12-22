"""v2 stream reception over UDP: one DPS2 block per datagram.

Format — as implemented on the device: payload ≤ 1428 B, bits 32 (pattern) or 8 (buffer).
What it does: CRC check, block_seq accounting (order, duplicates, gaps), STREAM_RESEND re-fetch requests over the control
channel, blocks kind 1 (JSON description), 2 (end), 3 (gap on the device). Data (codec 0) is written by
first_sample into `.npy` (u1 for bits ≤ 8, <u2 for ≤ 16, otherwise <u4), next to it `.json`: capture descriptions, parameters, statistics,
gaps. The PC keeps nothing about the device — the file is self-contained.

Layers:
  StreamReceiver — logic without sockets (datagram → state; re-fetch timers on the passed-in time);
  NpyWriter      — writing by offsets into .npy, the header is written on close;
  UdpStream      — socket + control thread for re-fetch (without blocking reception);
  open_stream/close_stream — STREAM_OPEN/CLOSE via dposlib.client.Dpos.
"""
import bisect
import json
import os
import queue
import struct
import socket
import threading
import time

import numpy as np

from . import proto2 as P2

import sys as _sys
_sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'fpga', 'scope9'))
import rice_ref as RR  # noqa: E402  (Rice decoder — shared with the FPGA and the core, fpga/scope9/rice_enc.md)

NPY_HDR_LEN = 128


class NpyWriter:
    """Writes samples by index into .npy. Holes stay zeros (sparse file). Read with: np.load(mmap_mode='r')."""

    def __init__(self, path, bits):
        self.path = path
        self.bps = P2.bytes_per_sample(bits)
        self.dtype = {1: '|u1', 2: '<u2', 4: '<u4'}[self.bps]
        self.fd = os.open(path, os.O_RDWR | os.O_CREAT | os.O_TRUNC, 0o644)
        self.n = 0
        self._header(0)

    def _header(self, n):
        d = "{'descr': '%s', 'fortran_order': False, 'shape': (%d,), }" % (self.dtype, n)
        h = b'\x93NUMPY\x01\x00' + (NPY_HDR_LEN - 10).to_bytes(2, 'little')
        body = d.encode('latin1')
        body += b' ' * (NPY_HDR_LEN - 10 - len(body) - 1) + b'\n'
        os.pwrite(self.fd, h + body, 0)

    def write(self, index, data):
        os.pwrite(self.fd, data, NPY_HDR_LEN + index * self.bps)
        self.n = max(self.n, index + len(data) // self.bps)

    def close(self):
        self._header(self.n)
        os.ftruncate(self.fd, NPY_HDR_LEN + self.n * self.bps)
        os.close(self.fd)


class Intervals:
    """Merged half-open intervals [a, b) of samples."""

    def __init__(self):
        self.a, self.b = [], []

    def add(self, a, b):
        i = bisect.bisect_left(self.b, a)          # first interval whose end is ≥ a
        j = bisect.bisect_right(self.a, b)         # intervals starting at ≤ b
        if i < j:
            a, b = min(a, self.a[i]), max(b, self.b[j - 1])
        self.a[i:j], self.b[i:j] = [a], [b]

    def holes(self, lo, hi):
        out, cur = [], lo
        for a, b in zip(self.a, self.b):
            if a > cur:
                out.append((cur, min(a, hi)))
            cur = max(cur, b)
        if cur < hi:
            out.append((cur, hi))
        return [(a, b) for a, b in out if b > a]


class StreamReceiver:
    """Reception logic for one stream. resend(ranges) — non-blocking re-fetch request (queues it)."""

    def __init__(self, npy_path, stream_id=None, resend=None, reorder_wait=0.03, resend_timeout=0.5,
                 max_tries=6, buffer_limit=1 << 16, keep_rice=False, live_rice=True):
        self.npy_path = npy_path
        self.stream_id = stream_id
        self.resend = resend
        self.reorder_wait, self.resend_timeout, self.max_tries = reorder_wait, resend_timeout, max_tries
        self.buffer_limit = buffer_limit
        self.writer = None
        self.rice_f = None             # .rice.part: compressed blocks (codec 1) until finish(), if there is no C decoder
        self.keep_rice = keep_rice     # .rice: copy of compressed blocks (<QII first, n, len> + payload) next to the .npy
        self.keep_f = None
        self.live = None               # C decoder (rice_c) — decoding during reception
        if live_rice:
            from . import rice_c
            self.live = rice_c if rice_c.available() else None
        self.rice_n = self.rice_bad = self.rice_pay = 0
        self.rice_dt = 0.0
        self.bits = self.codec = None
        self.base = None               # first_sample that corresponds to index 0 in the .npy
        self.pending = []              # data blocks until base is determined
        self.low = 0                   # all block_seq < low are resolved (received or lost)
        self.done_above = set()        # resolved ≥ low
        self.high = -1
        self.missing = {}              # seq → [t_seen, tries, t_req]
        self.end_seq = None
        self.end_info = None
        self.descs = []
        self.dev_gaps = []             # kind 3: dict(block_seq, reason, oldest_seq, next_seq, ...)
        self.lost = {}                 # seq → reason
        self.cover = Intervals()
        self.t_first = self.t_last = None
        self.s = dict(datagrams=0, bytes=0, payload_bytes=0, bad_magic=0, bad_crc=0, bad_len=0, short=0,
                      other_stream=0, duplicates=0, blocks=0, data_blocks=0, desc_blocks=0, gap_blocks=0,
                      end_blocks=0, reordered=0, resend_requests=0, resend_blocks_requested=0, resent_received=0,
                      resend_missed=0, unsupported_codec=0, len_mismatch=0, before_base=0, format_changes=0,
                      max_gap_ms=0.0)

    # ---- number accounting ----
    def _resolve(self, seq):
        if seq < self.low or seq in self.done_above:
            return False
        self.done_above.add(seq)
        while self.low in self.done_above:
            self.done_above.discard(self.low)
            self.low += 1
        return True

    def _mark_lost(self, seq, why):
        if self._resolve(seq):
            self.lost[seq] = why
        self.missing.pop(seq, None)

    def _note_seq(self, seq, t):
        if seq > self.high:
            for q in range(self.high + 1, seq):
                if q >= self.low and q not in self.done_above:
                    self.missing.setdefault(q, [t, 0, 0.0])
            self.high = seq
        elif seq in self.missing:
            self.s['reordered'] += 1
            if self.missing[seq][1]:
                self.s['resent_received'] += 1
        self.missing.pop(seq, None)

    # ---- reception ----
    def on_datagram(self, buf, t=None):
        t = time.monotonic() if t is None else t
        self.s['datagrams'] += 1
        self.s['bytes'] += len(buf)
        if self.t_last is not None:
            self.s['max_gap_ms'] = max(self.s['max_gap_ms'], (t - self.t_last) * 1e3)
        if self.t_first is None:
            self.t_first = t
        self.t_last = t
        try:
            b = P2.parse_block(buf)
        except P2.BlockError as e:
            self.s['bad_' + str(e) if str(e) != 'short' else 'short'] += 1
            return None
        if self.stream_id is None:
            self.stream_id = b.stream_id
        if b.stream_id != self.stream_id:
            self.s['other_stream'] += 1
            return None
        seq = b.block_seq
        if seq < self.low or seq in self.done_above:
            self.s['duplicates'] += 1
            return None
        self._note_seq(seq, t)
        self._resolve(seq)
        self.s['blocks'] += 1
        if b.kind == P2.KIND_DATA:
            self._on_data(b)
        elif b.kind == P2.KIND_DESC:
            self.s['desc_blocks'] += 1
            try:
                d = json.loads(b.payload.decode('utf-8'))
            except (UnicodeDecodeError, ValueError):
                d = {'raw_hex': b.payload.hex()}
            self.descs.append(dict(block_seq=seq, first_sample=b.first_sample, bits=b.bits, codec=b.codec, desc=d))
        elif b.kind == P2.KIND_END:
            self.s['end_blocks'] += 1
            self.end_seq = seq
            try:
                self.end_info = json.loads(b.payload.decode('utf-8')) if b.payload else {}
            except (UnicodeDecodeError, ValueError):
                self.end_info = {'raw_hex': b.payload.hex()}
            for q in range(self.high + 1, seq):      # (high is already ≥ seq; just in case)
                self.missing.setdefault(q, [t, 0, 0.0])
        elif b.kind == P2.KIND_GAP:
            self.s['gap_blocks'] += 1
            reason, oldest, nxt = (struct.unpack_from('<III', b.payload) if len(b.payload) >= 12 else (0, 0, 0))
            self.dev_gaps.append(dict(block_seq=seq, reason=reason, oldest_seq=oldest, next_seq=nxt,
                                      first_sample=b.first_sample, n_samples=b.n_samples))
            if reason == P2.GAP_OVERWRITTEN:        # re-fetch impossible: block seq is lost
                self.lost[seq] = 'ring_overwritten'
        self._try_base()
        return b

    def _on_data(self, b):
        self.s['data_blocks'] += 1
        if b.codec not in (P2.CODEC_RAW, P2.CODEC_RICE):
            self.s['unsupported_codec'] += 1
            return
        if self.bits is None:
            self.bits, self.codec = b.bits, b.codec
            # Rice: decoded B-bit codes q (u1) are written to the .npy; compressed blocks until finish() are in .rice.part
            self.writer = NpyWriter(self.npy_path, 8 if b.codec == P2.CODEC_RICE else b.bits)
        elif b.codec != self.codec:
            self.s['format_changes'] += 1
            return
        elif P2.bytes_per_sample(b.bits) != self.writer.bps:
            self.s['format_changes'] += 1              # a different sample size is not written into the same file
            return
        if b.codec == P2.CODEC_RAW and b.payload and len(b.payload) != b.n_samples * self.writer.bps:
            self.s['len_mismatch'] += 1
        if self.base is None:
            self.pending.append(b)
            if len(self.pending) > self.buffer_limit:   # the start was never resolved — take what we have
                self._set_base(min(p.first_sample for p in self.pending))
        else:
            self._write(b)

    def _try_base(self):
        if self.base is None and self.pending:
            first = min(self.pending, key=lambda p: p.block_seq)
            if self.low > first.block_seq:              # everything before the first data block is resolved
                self._set_base(first.first_sample)

    def _set_base(self, base):
        self.base = base
        for p in sorted(self.pending, key=lambda p: p.block_seq):
            self._write(p)
        self.pending = []

    def _write(self, b):
        idx = b.first_sample - self.base
        if idx < 0:
            self.s['before_base'] += 1
            return
        self.s['payload_bytes'] += len(b.payload)
        if b.codec == P2.CODEC_RICE:
            rec = struct.pack('<QII', b.first_sample, b.n_samples, len(b.payload)) + b.payload
            if self.keep_rice:
                if self.keep_f is None:
                    self.keep_f = open(os.path.splitext(self.npy_path)[0] + '.rice', 'wb')
                self.keep_f.write(rec)
            self.cover.add(b.first_sample, b.first_sample + b.n_samples)
            if self.live is not None:               # straight into the .npy
                t = time.perf_counter()
                try:
                    vals = self.live.decode(b.payload, self._rice_mid(), b.n_samples)
                except ValueError:
                    vals = None
                self.rice_dt += time.perf_counter() - t
                self.rice_pay += len(b.payload)
                if vals is None or len(vals) != b.n_samples:
                    self.rice_bad += 1
                    self.writer.n = max(self.writer.n, idx + b.n_samples)
                else:
                    self.writer.write(idx, vals.tobytes())
                    self.rice_n += b.n_samples
                return
            if self.rice_f is None:
                self.rice_f = open(self.npy_path + '.rice.part', 'wb')
            self.rice_f.write(rec)
            self.writer.n = max(self.writer.n, idx + b.n_samples)
            return
        self.writer.write(idx, b.payload)
        self.cover.add(b.first_sample, b.first_sample + len(b.payload) // self.writer.bps)

    def _rice_info(self):
        return next((d['desc'].get('rice') for d in reversed(self.descs) if d['desc'].get('rice')), None) or {}

    def _rice_mid(self):
        return self._rice_info().get('mid', 128)

    def _rice_summary(self, n, pay, bad, dt, how):
        rice = self._rice_info()
        B = self.bits or 8
        return dict(codec='rice', B=B, order=rice.get('order'), mid=rice.get('mid', 128), samples=n, payload_bytes=pay,
                    bits_per_sample=round(8 * pay / n, 4) if n else None,
                    ratio_vs_8bit=round(n / pay, 4) if pay else None,
                    ratio_vs_B=round(n * B / 8 / pay, 4) if pay else None,
                    bad_blocks=bad, decode_seconds=round(dt, 3), decoder=how,
                    note='payload_bytes — Rice data without DPS2 headers (32 B per block)')

    def _rice_decode(self):
        """Compressed blocks → .npy (B-bit codes q, u1) and a compression summary. Decoder — fpga/scope9/rice_ref.decode_bytes."""
        mid = self._rice_mid()
        self.rice_f.close()
        t = time.monotonic()
        n = bad = pay = 0
        with open(self.npy_path + '.rice.part', 'rb') as f:
            while True:
                h = f.read(16)
                if len(h) < 16:
                    break
                fs, ns, pl = struct.unpack('<QII', h)
                data = f.read(pl)
                pay += pl
                try:
                    vals = [v for p in RR.decode_bytes(data, mid=mid) for v in p[4]]
                except ValueError:
                    vals = []
                if len(vals) != ns:
                    bad += 1
                    continue
                self.writer.write(fs - self.base, bytes(vals))
                n += ns
        os.unlink(self.npy_path + '.rice.part')
        return self._rice_summary(n, pay, bad, time.monotonic() - t, 'python (finish)')

    # ---- re-fetch ----
    def poll(self, t=None):
        """Timers: request re-fetch of ripe gaps, give up on hopeless ones. → list of requested ranges."""
        t = time.monotonic() if t is None else t
        ask = []
        for q, m in list(self.missing.items()):
            t_seen, tries, t_req = m
            if t - t_seen < self.reorder_wait:
                continue
            if tries and t - t_req < self.resend_timeout:
                continue
            if tries >= self.max_tries or self.resend is None:
                if self.resend is None and t - t_seen < self.resend_timeout:
                    continue
                self._mark_lost(q, 'no_resend')
                continue
            m[1] += 1
            m[2] = t
            ask.append(q)
        if ask:
            rng = P2.to_ranges(ask)
            self.s['resend_requests'] += 1
            self.s['resend_blocks_requested'] += len(ask)
            self.resend(rng)
        self._try_base()
        return ask

    def on_resend_reply(self, queued, unavailable):
        """STREAM_RESEND reply: queued / of which overwritten. kind 3 blocks with the same numbers will arrive for the overwritten ones."""
        self.s['resend_queued'] = self.s.get('resend_queued', 0) + queued
        self.s['resend_missed'] += unavailable

    def expect_until(self, n_blocks, t=None):
        """The device reported the number of issued block_seq (STREAM_CLOSE.blocks): the tail after high is also gaps."""
        t = time.monotonic() if t is None else t
        for q in range(self.high + 1, n_blocks):
            if q >= self.low and q not in self.done_above:
                self.missing.setdefault(q, [t, 0, 0.0])
        self.high = max(self.high, n_blocks - 1)

    @property
    def complete(self):
        """End received and everything before it resolved."""
        return self.end_seq is not None and self.low > self.end_seq

    def give_up(self):
        for q in list(self.missing):
            self._mark_lost(q, 'timeout')

    # ---- result ----
    def finish(self, json_path=None, extra=None):
        self.give_up()
        if self.pending:
            self._set_base(min(p.first_sample for p in self.pending))
        n = 0
        compression = None
        if self.rice_f is not None:
            compression = self._rice_decode()
        elif self.codec == P2.CODEC_RICE:
            compression = self._rice_summary(self.rice_n, self.rice_pay, self.rice_bad, self.rice_dt, 'c (live)')
        if self.keep_f is not None:
            self.keep_f.close()
        if self.writer:
            n = self.writer.n
            self.writer.close()
        secs = (self.t_last - self.t_first) if self.t_first is not None and self.t_last > self.t_first else 0.0
        gaps = []
        if self.base is not None:
            dev = [(g['first_sample'], g['first_sample'] + g['n_samples']) for g in self.dev_gaps
                   if g['reason'] != P2.GAP_OVERWRITTEN and g['n_samples']]
            for a, b in self.cover.holes(self.base, self.base + n):
                cause = 'device_overflow' if any(x < b and y > a for x, y in dev) else 'lost_blocks'
                gaps.append(dict(first_sample=a, n_samples=b - a, index=a - self.base, cause=cause))
        lost_by = {}
        for why in self.lost.values():
            lost_by[why] = lost_by.get(why, 0) + 1
        st = dict(self.s, seconds=round(secs, 3),
                  MBps=round(self.s['bytes'] / secs / 1e6, 3) if secs else 0.0,
                  payload_MBps=round(self.s['payload_bytes'] / secs / 1e6, 3) if secs else 0.0,
                  samples_per_s=round(n / secs, 1) if secs else 0.0,
                  last_seq=self.high, end_received=self.end_seq is not None,
                  unrecoverable_blocks=len(self.lost), unrecoverable_by_cause=lost_by,
                  unrecoverable_ranges=P2.to_ranges(self.lost)[:1000],
                  device_gaps=len(self.dev_gaps), gap_samples=sum(g['n_samples'] for g in gaps))
        st['max_gap_ms'] = round(st['max_gap_ms'], 2)
        meta = dict(format='dpos2-stream', version=1, npy=os.path.basename(self.npy_path),
                    dtype=(self.writer.dtype if self.writer else None), bits=self.bits, codec=self.codec,
                    stream_id=self.stream_id, base_sample=self.base, n_samples=n,
                    note='index i in .npy = sample first_sample base_sample+i; holes (gaps) are filled with zeros',
                    descriptions=self.descs, end=self.end_info, device_gap_blocks=self.dev_gaps[:10000],
                    gaps=gaps[:10000], stats=st)
        if compression:
            meta['compression'] = compression
        if extra:
            meta.update(extra)
        if json_path:
            with open(json_path, 'w') as f:
                json.dump(meta, f, ensure_ascii=False, indent=1)
        return meta


class UdpStream:
    """UDP socket + control thread for re-fetch. control(ranges) → (queued, unavailable) — called outside the reception thread."""

    def __init__(self, port=0, bind='0.0.0.0', rcvbuf=8 << 20):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, rcvbuf)
        self.sock.bind((bind, port))
        self.sock.settimeout(0.01)
        self.port = self.sock.getsockname()[1]

    def run(self, rx, control=None, duration=0, max_bytes=0, idle=3.0, stop_event=None, progress=None):
        """Receive until the end of the stream / duration / max_bytes / idle s of silence. → stop reason."""
        reqs, replies = queue.Queue(), queue.Queue()
        worker = None
        if control is not None:
            def work():
                while True:
                    r = reqs.get()
                    if r is None:
                        return
                    try:
                        replies.put(control(r))
                    except Exception as e:            # the control channel must not break reception
                        replies.put(e)
            worker = threading.Thread(target=work, daemon=True)
            worker.start()
            rx.resend = reqs.put
        buf = bytearray(65536)
        t_open = time.monotonic()
        t_tick = t_open
        b_tick = 0
        why = 'stopped'
        try:
            while True:
                t = time.monotonic()
                if stop_event is not None and stop_event.is_set():
                    break
                if rx.complete:
                    why = 'end'
                    break
                if duration and rx.t_first is not None and t - rx.t_first >= duration:
                    why = 'duration'
                    break
                if max_bytes and rx.s['payload_bytes'] >= max_bytes:
                    why = 'bytes'
                    break
                if idle and t - max(rx.t_last or 0.0, t_open) > idle and not rx.missing:
                    why = 'idle'
                    break
                self._pump(rx, buf)
                while not replies.empty():
                    r = replies.get()
                    if isinstance(r, Exception):
                        rx.s.setdefault('control_errors', 0)
                        rx.s['control_errors'] += 1
                    elif r:
                        rx.on_resend_reply(*r)
                rx.poll(time.monotonic())
                if progress and t - t_tick >= 1.0:
                    progress(rx, (rx.s['payload_bytes'] - b_tick) / (t - t_tick))
                    t_tick, b_tick = t, rx.s['payload_bytes']
        finally:
            if worker:
                reqs.put(None)
        return why

    def _pump(self, rx, buf):
        try:
            n = self.sock.recv_into(buf)
            rx.on_datagram(memoryview(buf)[:n], time.monotonic())
        except socket.timeout:
            pass

    def drain(self, rx, control=None, seconds=1.0):
        """After STREAM_CLOSE: wait for the end/re-fetch up to seconds."""
        return self.run(rx, control, duration=0, idle=seconds)

    def close(self):
        self.sock.close()


class UsbBlockStream(UdpStream):
    """DPS2 blocks from EP1 IN of the bare app (transport 2): each block is padded to a multiple of 512, blocks follow
    back to back in one bulk stream; split by header. dev — Dpos with transport usb2 (control on EP2 of the same device)."""

    def __init__(self, dev, ep=0x81, read_size=1 << 20):
        import usb.core
        self._timeout_err = usb.core.USBTimeoutError
        self.udev = dev.tr.dev
        self.ep, self.read_size = ep, read_size
        self.pend = bytearray()
        self.port = 0
        self.skipped = 0

    def flush_old(self):
        """Leftovers of the previous stream before STREAM_OPEN."""
        try:
            while self.udev.read(self.ep, self.read_size, timeout=100):
                pass
        except Exception:
            pass
        self.pend.clear()

    def _pump(self, rx, buf):
        try:
            self.pend += self.udev.read(self.ep, self.read_size, timeout=20)
        except self._timeout_err:
            return
        t = time.monotonic()
        p, pos, n = self.pend, 0, len(self.pend)
        mv = memoryview(p)
        while n - pos >= 32:
            if p[pos:pos + 4] != b'DPS2':
                self.skipped += 1                    # not a block start: next 512 boundary
                pos += 512
                continue
            plen = int.from_bytes(p[pos + 24:pos + 28], 'little')
            step = (32 + plen + 511) & ~511
            if n - pos < step:
                break
            rx.on_datagram(mv[pos:pos + 32 + plen], t)
            pos += step
        mv.release()
        del p[:pos]

    def close(self):
        pass


# ---- control via dposlib (protocol 21 frames, major 1 for now) ----
def local_ip_toward(host):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect((host, 9))
        return s.getsockname()[0]
    finally:
        s.close()


def ip_u32(ip):
    return int.from_bytes(socket.inet_aton(ip), 'little')


def open_stream(dev, stream_id=1, source=P2.SRC_PATTERN, rate_kBps=0, arg0=0, arg1=0, transport=None, **codec_kw):
    """dev — dposlib.client.Dpos. codec_kw: codec, rice_bits, order, mid (P2.pack_open). → parameters dict."""
    tr = P2.TR_ESP_UDP if transport is None else transport
    return P2.unpack_open(dev.request(P2.STREAM_OPEN, P2.pack_open(stream_id, source, tr, rate_kBps,
                                                                     arg0, arg1, **codec_kw)))


def close_stream(dev, stream_id):
    return P2.unpack_stat(dev.request(P2.STREAM_CLOSE, bytes([stream_id])))


def stream_stat(dev, stream_id):
    return P2.unpack_stat(dev.request(P2.STREAM_STAT, bytes([stream_id])))


def resend_control(dev, stream_id):
    """→ control(ranges) for UdpStream.run: STREAM_RESEND with ≤ 32 ranges; → (queued, overwritten)."""
    def control(ranges):
        q = u = 0
        for i in range(0, len(ranges), P2.RESEND_MAX_RANGES):
            a, b = P2.unpack_resend_reply(dev.request(P2.STREAM_RESEND,
                                                      P2.pack_resend(stream_id, ranges[i:i + P2.RESEND_MAX_RANGES])))
            q += a
            u += b
        return q, u
    return control
