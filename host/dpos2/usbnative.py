"""ctypes wrapper over _dps2usb.so (dps2usb.c, dps2udp.c): the single holder of the bare app's USB device; UdpNative —
stream reception over Wi-Fi (UDP) in C, tracking gaps for re-fetch.
Control (protocol frames) — EP2 via write/read, like the dposlib transport; EP1 data — a C stream with a URB queue,
DPS2 blocks with CRC → a .dps2 file; to_npy — conversion to .npy in C (raw by offsets, CPU Rice and FPGA Rice).
Python here only controls: data does not pass through the interpreter."""
import ctypes
import os

HERE = os.path.dirname(os.path.abspath(__file__))
VID, PID = 0x8888, 0x2222


class Stats(ctypes.Structure):
    _fields_ = [('bytes_in', ctypes.c_uint64), ('payload', ctypes.c_uint64), ('blocks', ctypes.c_uint64),
                ('bad_crc', ctypes.c_uint64), ('bad_magic_512', ctypes.c_uint64), ('seq_gaps', ctypes.c_uint64),
                ('seq_back', ctypes.c_uint64), ('kind', ctypes.c_uint64 * 4), ('urb_errors', ctypes.c_uint64),
                ('write_errors', ctypes.c_uint64), ('next_seq', ctypes.c_uint32), ('end_seen', ctypes.c_uint32),
                ('running', ctypes.c_uint32), ('last_errno', ctypes.c_uint32), ('t_first', ctypes.c_double),
                ('t_last', ctypes.c_double)]

    def as_dict(self):
        d = {k: getattr(self, k) for k, _ in self._fields_ if k != 'kind'}
        d['kind'] = list(self.kind)
        return d


class UdpStats(ctypes.Structure):
    """Mirror of struct d2n_stats (dps2udp.c)."""
    _fields_ = [(k, ctypes.c_uint64) for k in (
        'bytes_in', 'datagrams', 'payload', 'blocks', 'bad_crc', 'bad_magic', 'short_dgram', 'duplicates', 'reordered')] + [
        ('kind', ctypes.c_uint64 * 4)] + [(k, ctypes.c_uint64) for k in (
            'resend_requests', 'resend_blocks_requested', 'resent_received', 'lost', 'kernel_drops', 'write_errors',
            'other_stream')] + [(k, ctypes.c_uint32) for k in (
                'high', 'end_seen', 'end_seq', 'missing_now', 'running', 'last_errno', 'rcvbuf', 'stream_id',
                'restarts')] + [('t_first', ctypes.c_double), ('t_last', ctypes.c_double), ('max_gap', ctypes.c_double)]

    def as_dict(self):
        d = {k: getattr(self, k) for k, _ in self._fields_ if k != 'kind'}
        d['kind'] = list(self.kind)
        return d


_LIB = None


def _lib():
    global _LIB
    if _LIB is None:
        _LIB = _load()
    return _LIB


def available():
    return os.path.exists(os.path.join(HERE, '_dps2usb.so'))


def _load():
    path = os.path.join(HERE, '_dps2usb.so')
    if not os.path.exists(path):
        raise OSError('no %s: build with dpos2/build_dps2usb.sh' % path)
    lib = ctypes.CDLL(path, use_errno=True)
    lib.d2u_open.restype = ctypes.c_void_p
    lib.d2u_open.argtypes = [ctypes.c_uint, ctypes.c_uint, ctypes.c_int]
    lib.d2u_bulk.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_char_p, ctypes.c_uint, ctypes.c_uint]
    lib.d2u_rx_start.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int, ctypes.c_uint]
    lib.d2u_rx_stop.argtypes = [ctypes.c_void_p]
    lib.d2u_stats.argtypes = [ctypes.c_void_p, ctypes.POINTER(Stats)]
    lib.d2u_close.argtypes = [ctypes.c_void_p]
    lib.d2u_set_crc_hdr_only.argtypes = [ctypes.c_void_p, ctypes.c_int]
    lib.d2u_offline.restype = ctypes.c_void_p
    lib.d2u_offline.argtypes = [ctypes.c_char_p]
    lib.d2u_feed.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_uint]
    lib.d2u_offline_close.argtypes = [ctypes.c_void_p]
    lib.d2n_open.restype = ctypes.c_void_p
    lib.d2n_open.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_char_p, ctypes.c_double, ctypes.c_double, ctypes.c_int,
                             ctypes.c_int]
    for f in ('d2n_port', 'd2n_complete'):
        getattr(lib, f).argtypes = [ctypes.c_void_p]
    lib.d2n_set_stream.argtypes = [ctypes.c_void_p, ctypes.c_int]
    lib.d2n_stats.argtypes = [ctypes.c_void_p, ctypes.POINTER(UdpStats)]
    lib.d2n_expect.argtypes = [ctypes.c_void_p, ctypes.c_uint32]
    lib.d2n_missing.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint32), ctypes.c_int, ctypes.c_int]
    lib.d2n_give_up.argtypes = [ctypes.c_void_p]
    lib.d2n_lost.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint32), ctypes.c_int]
    lib.d2n_close.argtypes = [ctypes.c_void_p]
    lib.d2u_to_npy.restype = ctypes.c_long
    lib.d2u_to_npy.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                               ctypes.c_char_p, ctypes.c_int]
    return lib


class NativeUsb:
    """dposlib transport (write/read/close) + EP1 stream reception in C."""

    EP_OUT, EP_IN = 0x02, 0x82

    def __init__(self, vid=VID, pid=PID, iface=0):
        self.lib = _lib()
        self.h = self.lib.d2u_open(vid, pid, iface)
        if not self.h:
            e = ctypes.get_errno()
            raise ConnectionError('device %04x:%04x: %s' % (vid, pid, os.strerror(e)))
        self.name = 'usb2-native'
        self._rbuf = ctypes.create_string_buffer(1 << 17)

    def write(self, b):
        b = bytes(b)
        self._live()
        n = self.lib.d2u_bulk(self.h, self.EP_OUT, b, len(b), 2000)
        if n != len(b):
            raise ConnectionError('USB EP2: wrote %d of %d (%s)' % (n, len(b), os.strerror(-n) if n < 0 else ''))

    def read(self, timeout):
        self._live()
        n = self.lib.d2u_bulk(self.h, self.EP_IN, self._rbuf, len(self._rbuf), max(1, int(timeout * 1000)))
        if n == -110 or n == -62:                    # ETIMEDOUT
            return b''
        if n < 0:
            raise ConnectionError('USB EP2: %s' % os.strerror(-n))
        return self._rbuf.raw[:n]

    def set_crc_hdr_only(self, on):
        """Stream opened with arg3 bit 12: data blocks are checked by the header CRC (until rx_start)."""
        self.lib.d2u_set_crc_hdr_only(self.h, 1 if on else 0)

    def rx_start(self, path=None, nurbs=32, urb_size=256 * 1024):
        r = self.lib.d2u_rx_start(self.h, path.encode() if path else None, nurbs, urb_size)
        if r:
            raise OSError(-r, 'd2u_rx_start: ' + os.strerror(-r))

    def _live(self):
        """Transport closed (h = None) → ConnectionError, not a call into C with NULL (SIGSEGV; SEC-T-002)."""
        if not self.h:
            raise ConnectionError('USB transport closed')
        return self.h

    def stats(self):
        s = Stats()
        self._live()
        self.lib.d2u_stats(self.h, ctypes.byref(s))
        return s.as_dict()

    def rx_stop(self):
        if self.h:                                   # closed transport: nothing to stop
            self.lib.d2u_rx_stop(self.h)

    def to_npy(self, dps2_path, npy_path, codec, bits, mid=128):
        info = ctypes.create_string_buffer(512)
        n = self.lib.d2u_to_npy(dps2_path.encode(), npy_path.encode(), codec, bits, mid, info, len(info))
        return n, info.value.decode()

    def close(self):
        if self.h:
            self.lib.d2u_close(self.h)
            self.h = None


class UdpNative:
    """v2 stream reception over UDP in C (dps2udp.c): CRC-checked blocks without duplicates → .dps2; gap tracking for STREAM_RESEND.
    Python only asks missing() and sends the re-fetch over the control channel."""

    def __init__(self, path=None, port=0, rcvbuf=32 << 20, stream_id=0, reorder_wait=0.03, resend_timeout=0.5,
                 max_tries=6):
        self.lib = _lib()
        self.h = self.lib.d2n_open(port, rcvbuf, path.encode() if path else None, reorder_wait, resend_timeout,
                                   max_tries, stream_id)
        if not self.h:
            e = ctypes.get_errno()
            raise OSError(e, 'UDP %d: %s' % (port, os.strerror(e)))
        self.port = self.lib.d2n_port(self.h)
        self._pairs = (ctypes.c_uint32 * 512)()

    def set_stream(self, sid):
        self.lib.d2n_set_stream(self.h, sid)

    def stats(self):
        s = UdpStats()
        self.lib.d2n_stats(self.h, ctypes.byref(s))
        return s.as_dict()

    @property
    def complete(self):
        return bool(self.lib.d2n_complete(self.h))

    def missing(self, no_resend=False, max_pairs=256):
        """Ripe gaps → [(first_seq, count)]; marked as requested (repeat — after resend_timeout)."""
        n = self.lib.d2n_missing(self.h, self._pairs, min(max_pairs, 256), int(no_resend))
        return [(self._pairs[2 * i], self._pairs[2 * i + 1]) for i in range(n)]

    def expect(self, n_blocks):
        self.lib.d2n_expect(self.h, n_blocks)

    def give_up(self):
        self.lib.d2n_give_up(self.h)

    def lost(self, max_n=1 << 20):
        buf = (ctypes.c_uint32 * max_n)()
        n = self.lib.d2n_lost(self.h, buf, max_n)
        return sorted(buf[:n])

    def to_npy(self, dps2_path, npy_path, codec, bits, mid=128):
        info = ctypes.create_string_buffer(512)
        n = self.lib.d2u_to_npy(dps2_path.encode(), npy_path.encode(), codec, bits, mid, info, len(info))
        return n, info.value.decode()

    def close(self):
        """Stops the reception stream and closes the .dps2 (flushed to disk)."""
        if self.h:
            self.lib.d2n_close(self.h)
            self.h = None


def read_blocks(path):
    """.dps2 block headers (and the payload of service blocks): [(kind, seq, first, n_samples, plen, payload|None)]."""
    import struct
    out = []
    with open(path, 'rb') as f:
        while True:
            h = f.read(32)
            if len(h) < 32:
                break
            sid, kind, codec, bits, seq, first, ns, plen, crc = struct.unpack('<BBBBIQIII', h[4:32])
            p = f.read(plen)
            out.append((kind, seq, first, ns, plen, p if kind else None))
    return out


class OfflineParser:
    """EP1 stream parsing without a device (the same C code): feed(bytes) → .dps2; for tests and re-parsing."""

    def __init__(self, out_path=None, crc_hdr_only=False):
        self.lib = _lib()
        self.h = self.lib.d2u_offline(out_path.encode() if out_path else None)
        if not self.h:
            raise OSError('d2u_offline')
        if crc_hdr_only:
            self.lib.d2u_set_crc_hdr_only(self.h, 1)

    def feed(self, b):
        b = bytes(b)
        r = self.lib.d2u_feed(self.h, b, len(b))
        if r:
            raise OSError(-r, 'd2u_feed')

    def stats(self):
        s = Stats()
        self.lib.d2u_stats(self.h, ctypes.byref(s))
        return s.as_dict()

    def close(self):
        if self.h:
            self.lib.d2u_offline_close(self.h)
            self.h = None
