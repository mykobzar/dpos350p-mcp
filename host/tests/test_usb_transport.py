"""Substep 6a.1: UsbTransport (libusb) against the simulator through a substitute USB device (no hardware)."""
import struct

import pytest

usb = pytest.importorskip('usb')
import usb.core  # noqa: E402
import usb.util  # noqa: E402

from dposlib import proto as P  # noqa: E402
from dposlib.client import Dpos  # noqa: E402
from dposlib.sim import Device, Link  # noqa: E402
from dposlib.transport import EP_IN, EP_OUT, UsbTransport  # noqa: E402

MAXP = 512


class FakeUsbDevice:
    """The device as libusb sees it: OUT → simulator; the reply is cut into 512-byte packets, after a multiple of 512 — a ZLP.
    read() as a libusb bulk transfer: collects packets until it has size bytes or a short packet arrives."""

    def __init__(self, zlp=True):
        self.link = Link(Device())
        self.packets = []
        self.zlp = zlp
        self.kernel_driver = {0: True, 1: True}
        self.detached = []
        self.bus, self.address = 1, 42

    def is_kernel_driver_active(self, i):
        return self.kernel_driver[i]

    def detach_kernel_driver(self, i):
        self.kernel_driver[i] = False
        self.detached.append(i)

    def write(self, ep, data, timeout=None):
        assert ep == EP_OUT
        out = self.link.feed(bytes(data))
        for o in range(0, len(out), MAXP):
            self.packets.append(out[o:o + MAXP])
        if out and len(out) % MAXP == 0 and self.zlp:
            self.packets.append(b'')
        return len(data)

    def read(self, ep, size, timeout=None):
        assert ep == EP_IN and size % MAXP == 0
        if not self.packets:
            raise usb.core.USBTimeoutError('timeout', -7, 110)
        got = bytearray()
        while self.packets and len(got) < size:
            p = self.packets.pop(0)
            got += p
            if len(p) < MAXP:                    # a short packet or a ZLP ends the transfer
                break
        return got


@pytest.fixture
def fake(monkeypatch):
    claimed = []
    monkeypatch.setattr(usb.util, 'claim_interface', lambda dev, i: claimed.append(i))
    monkeypatch.setattr(usb.util, 'release_interface', lambda dev, i: None)
    monkeypatch.setattr(usb.util, 'dispose_resources', lambda dev: None)
    dev = FakeUsbDevice()
    dev.claimed = claimed
    return dev


def test_open_detaches_kernel_and_claims_data_interface(fake):
    t = UsbTransport(fake)
    assert fake.detached == [0, 1] and fake.claimed == [1] and t.name == 'usb:001:042'
    t.close()


def test_read_timeout_and_zlp_are_empty(fake):
    t = UsbTransport(fake)
    assert t.read(0.01) == b''
    fake.packets = [b'']
    assert t.read(0.01) == b''


@pytest.fixture
def scope(fake):
    d = Dpos(UsbTransport(fake))
    yield d
    d.close()


def test_protocol_over_usb(scope):
    i = scope.get_info()
    assert i.screen_w == 1022 and 'snap_trace' in i.caps_names()
    assert scope.ping(b'z' * 1024) == b'z' * 1024
    assert scope.mem_read(0x40093ef0, 16) == b'DPOS350P' + bytes(8)


def test_large_responses_cross_many_packets(scope, fake):
    # 64 KiB replies: 128 full packets + ZLP; a frame not a multiple of 512 → no ZLP
    assert len(scope.mem_read(0x40000000, 70000)) == 70000
    a = scope.screen_rgb565()
    assert a.shape == (600, 1022)
    tr = scope.trace()
    assert tr.hdr.n > 0 and 'CH2' in tr.codes


@pytest.mark.parametrize('n', [492, 496, 500, 1004, 1012])
def test_frames_exactly_multiple_of_512(scope, n):
    """Reply frame = 16 + n + 4: at n = 492 / 1004 exactly 512 / 1024 bytes → a ZLP after it."""
    assert scope.ping(bytes(range(256)) * (n // 256) + bytes(n % 256)) == bytes(range(256)) * (n // 256) + bytes(n % 256)


def test_without_zlp_still_works(monkeypatch):
    """If the device sends no ZLP (none was seen on the hardware), the frame length is still known from the header."""
    monkeypatch.setattr(usb.util, 'claim_interface', lambda dev, i: None)
    monkeypatch.setattr(usb.util, 'release_interface', lambda dev, i: None)
    monkeypatch.setattr(usb.util, 'dispose_resources', lambda dev: None)
    d = Dpos(UsbTransport(FakeUsbDevice(zlp=False)))
    assert d.ping(b'x' * 492) == b'x' * 492 and d.ping(b'y') == b'y'


def test_status_struct_over_usb(scope):
    s = scope.get_status()
    assert s.usb_type == 2 and s.n > 0 and struct.calcsize(P.Status.FMT) == 40
