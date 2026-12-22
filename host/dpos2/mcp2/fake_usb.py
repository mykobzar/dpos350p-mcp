"""Stand-in usb2 transport without the device: EP2 control — protocol frames are handled by a fake device in the same process
(FakeCapture._handle), EP1 data — prebuilt DPS2 blocks (padded to 512, as usb_link/stream.c) go into the same
C parser as in real reception (usbnative.OfflineParser: d2u_offline/d2u_feed). For checking the USB path of
scope_capture and usbrec: a frame, no frame (trigger timeout), command refusal, a stream without an end."""
import threading
import time

from dposlib import proto as P

from .. import proto2 as P2
from .. import usbnative as U


def pad512(b):
    return b + bytes((-len(b)) % 512)


def stream_blocks(sid, data, chunk=32768, desc=b'{"v":1,"source":"buffer","bits":8,"codec":"raw"}', end=True):
    """Stream blocks: kind 1, data in chunks of chunk bytes (first_sample = offset), kind 2 — each padded to 512."""
    out, seq = [], 0
    out.append(pad512(P2.pack_block(sid, P2.KIND_DESC, 0, 8, seq, 0, 0, desc)))
    seq += 1
    for off in range(0, len(data), chunk):
        part = bytes(data[off:off + chunk])
        out.append(pad512(P2.pack_block(sid, P2.KIND_DATA, 0, 8, seq, off, len(part), part)))
        seq += 1
    if end:
        out.append(pad512(P2.pack_block(sid, P2.KIND_END, 0, 8, seq, 0, 0, b'{"v":1,"end":true}')))
    return b''.join(out)


class FakeUsb(U.NativeUsb):
    """NativeUsb without a device. dev — fake device (its _handle answers frames). on_cmd(cmd, payload, status) →
    EP1 bytes that will be "sent" after the reply (or None); delay — delay before they are delivered, s."""

    def __init__(self, dev, on_cmd=None, delay=0.05):
        self.lib = U._lib()
        self.h = None
        self.name = 'usb2-fake'
        self.dev, self.on_cmd, self.delay = dev, on_cmd, delay
        self.parser = P.Parser(max_payload=1 << 20)
        self.out = bytearray()
        self.lock = threading.Lock()
        self.rx = None
        self.rx_running = False
        self.rx_started = self.rx_stopped = 0

    # ---- EP2 (control) ----
    def write(self, b):
        for f in self.parser.feed(bytes(b)):
            st, pl = self.dev._handle(f)
            with self.lock:
                self.out += P.encode(f.cmd, f.seq, pl, flags=P.F_RESPONSE, status=st, ver=f.ver)
            data = self.on_cmd(f.cmd, f.payload or b'', st) if self.on_cmd else None
            if data:
                threading.Timer(self.delay, self._ep1, args=(data,)).start()

    def read(self, timeout):
        end = time.monotonic() + timeout
        while True:
            with self.lock:
                if self.out:
                    b, self.out = bytes(self.out), bytearray()
                    return b
            if time.monotonic() >= end:
                return b''
            time.sleep(0.001)

    # ---- EP1 (data): the same C parser ----
    def _ep1(self, data):
        with self.lock:
            if self.rx is not None and self.rx_running:
                self.rx.feed(data)

    def rx_start(self, path=None, nurbs=32, urb_size=256 * 1024):
        with self.lock:
            self.rx = U.OfflineParser(path)
            self.rx_running = True
            self.rx_started += 1

    def stats(self):
        with self.lock:
            s = self.rx.stats() if self.rx else dict(getattr(self, 'last_stats', {}))
            s['running'] = int(self.rx_running)
            return s

    def rx_stop(self):
        with self.lock:
            if self.rx is not None:
                self.last_stats = self.rx.stats()
                self.rx.close()
                self.rx = None
            self.rx_running = False
            self.rx_stopped += 1

    def set_crc_hdr_only(self, on):
        pass

    def close(self):
        if self.rx is not None:
            self.rx_stop()
