"""L2-C rework 1 (review N-2, N-5): src/ldr_esp_dev.c on the PC (host/esp_dev_host.c) — copies of the ESP_NET_SET request are erased
(in_buf, the free part of the receive ring, the stock firmware receive buffer g_usb_rx_buf 0x42e6845c), MEM_READ does not return these buffers;
proto.c calls the erase on every exit without a command (repeat from cache, foreign protocol version, reset on silence, bad checksum)."""
import ctypes
import os
import subprocess
import zlib

import espmodel as E
from conftest import M

PW = b'Pw-Secret-9876543'


def _lib(tmp_path_factory=None):
    d = os.environ.get('LDR_BUILD') or E.DEFAULT_BUILD   # conftest sets LDR_BUILD inside --basetemp
    os.makedirs(d, exist_ok=True)
    so = os.path.join(d, 'libl2dev.so')
    src = [os.path.join(E.HERE, 'esp_dev_host.c'), os.path.join(E.SRC, 'ldr_esp_dev.c'), os.path.join(E.SRC, 'ring.h')]
    import buildutil as BU
    fl = [*BU.cflags(), '-O1', '-g', '-fPIC', '-shared', '-Wall', '-Wno-unused-function', '-Wno-pointer-to-int-cast',
          '-Wno-int-to-pointer-cast', '-I', E.SRC]
    so = BU.ensure(so, src, fl, lambda out: subprocess.run(['gcc', *fl, src[0], '-o', out], check=True, capture_output=True, text=True))
    L = ctypes.CDLL(so)
    for f in ('h_in_buf', 'h_lin', 'h_ring_buf'):
        getattr(L, f).restype = ctypes.c_void_p
    L.h_ring_put.argtypes = L.h_ring_get.argtypes = [ctypes.c_char_p, ctypes.c_uint32]
    L.h_reject.argtypes = [ctypes.c_uint16]
    L.h_memread_ok.argtypes = [ctypes.c_void_p, ctypes.c_uint32]
    return L


def _has(addr, n, pat):
    return pat in ctypes.string_at(addr, n)


def test_wipe_all_copies_and_memread_refuses():
    L = _lib()
    rxbuf = ctypes.addressof(ctypes.c_uint8.in_dll(L, 'h_usb_rx_buf'))
    req = E.frame(E.C_ESP_NET_SET, E.Esp.net(1, b'HomeNet', PW))
    assert len(req) == 128
    ctypes.memmove(rxbuf, req, len(req))                   # the stock OUT handler read the packet here
    assert L.h_ring_put(req, len(req)) == len(req)         # usb_rx — into the ring
    got = ctypes.create_string_buffer(512)
    assert L.h_ring_get(got, 512) == len(req)
    ctypes.memmove(L.h_in_buf(), got, len(req))            # usb_service — into in_buf
    assert _has(rxbuf, 512, PW) and _has(L.h_in_buf(), 512, PW) and _has(L.h_ring_buf(), 8192, PW)
    # MEM_READ returns none of the buffers (including g_usb_rx_buf — N-2)
    assert not L.h_memread_ok(rxbuf + 60, 64) and not L.h_memread_ok(rxbuf, 1) and not L.h_memread_ok(rxbuf + 511, 1)
    assert not L.h_memread_ok(L.h_in_buf(), 4) and not L.h_memread_ok(L.h_lin(), 4)
    assert L.h_memread_ok(rxbuf + 512, 16)                 # past the buffer (512 bytes of packet) — allowed
    L.h_reject(0x0530)                                     # another code — nothing is erased
    assert _has(rxbuf, 512, PW)
    L.h_reject(E.C_ESP_NET_SET)
    assert not _has(rxbuf, 512, PW) and not _has(L.h_in_buf(), 512, PW) and not _has(L.h_ring_buf(), 8192, PW)


def test_unread_ring_bytes_are_kept():
    """Bytes not yet returned by ring_get (the next request) are not touched by the erase."""
    L = _lib()
    nxt = b'NEXT-REQUEST-BYTES'
    L.h_ring_put(nxt, len(nxt))
    L.h_wipe()
    got = ctypes.create_string_buffer(64)
    assert L.h_ring_get(got, 64) == len(nxt) and got.raw[:len(nxt)] == nxt


def _esp():
    return E.Esp()


def test_reject_hook_on_cached_repeat_version_and_silence():
    e = _esp()
    pl = E.Esp.net(1, b'HomeNet', PW)
    w0 = e.get(E.H_WIPES)
    st, _, det, _ = e.cmd(E.C_ESP_NET_SET, pl, seq=77)
    w1 = e.get(E.H_WIPES)
    assert w1 > w0
    raw = e.feed_raw(E.frame(E.C_ESP_NET_SET, pl, seq=77))   # repeat of the same (code, number) — reply from cache, no command
    assert raw and e.get(E.H_WIPES) == w1 + 1
    e.feed_raw(E.frame(E.C_ESP_NET_SET, pl, seq=78, ver=2))  # foreign protocol version
    assert e.get(E.H_WIPES) == w1 + 2
    half = E.frame(E.C_ESP_NET_SET, pl, seq=79)[:70]         # half a request and silence
    e.feed_raw(half)
    for _ in range(10):
        e.L.h_proto_tick()
    assert e.get(E.H_WIPES) == w1 + 3
    assert e.L.h_lin_n() == 0 and e.scan(PW) & 1 == 0


def test_timeout_no_cs_pulse_and_stuck_bus():
    """Review N-4: the exchange did not finish (el_xfer → −1) — no closing CS pulse; XCH stays set — the channel no longer writes to the bus."""
    L = _lib()
    L.h_bus(0, 0)
    p0 = L.h_pulses_get()
    assert L.h_tx() == 0 and L.h_pulses_get() == p0 + 2            # normal frame: a CS boundary before and after
    L.h_bus(1, 0)                                                  # timeout, but the exchange finished
    p0 = L.h_pulses_get()
    assert L.h_tx() == -1 and L.h_pulses_get() == p0 + 1 and not L.h_stuck()
    assert L.h_rx() == -1 and L.h_pulses_get() == p0 + 1           # the idle one did not go through — no pulse
    L.h_bus(1, 1)                                                  # timeout and XCH is set
    assert L.h_tx() == -1 and L.h_stuck()
    p0 = L.h_pulses_get()
    L.h_bus(0, 0)
    assert L.h_tx() == -1 and L.h_rx() == -1 and L.h_pulses_get() == p0   # until reboot — neither pulse nor exchange
