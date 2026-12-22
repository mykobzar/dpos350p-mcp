"""Review of 28f02fb/072e17c/13dc31d (core protocol v2, events): the dposlib client against a fake v2 device that
answers a v1 frame with E_VERSION (detail 2), as fw/core/proto.c does, and inserts event frames between replies, as
usb_link.c/esp_link.c do. Findings are xfail(strict): they pass while the bug is there."""
import os
import struct
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
from dposlib import proto as P  # noqa: E402
from dposlib.client import Dpos  # noqa: E402

F_EVENT = 2


class FakeV2:
    """A protocol 2 device: E_VERSION on another version; an event before each reply (if set)."""

    def __init__(self, events_before=0):
        self.parser = P.Parser()
        self.out = bytearray()
        self.events_before = events_before
        self.ev_no = 0

    def write(self, b):
        for f in self.parser.feed(bytes(b)):
            for _ in range(self.events_before):
                pl = struct.pack('<II', 0, self.ev_no) + bytes([5, 0])
                self.ev_no += 1
                self.out += P.encode(0x0E06, 0, pl, flags=F_EVENT, ver=2)
            if f.ver != 2:
                pl = struct.pack('<H', 2) + b'protocol major version'
                self.out += P.encode(f.cmd, f.seq, pl, flags=P.F_RESPONSE, status=P.E_VERSION, ver=2)
            else:
                self.out += P.encode(f.cmd, f.seq, b'ok%d' % f.seq, flags=P.F_RESPONSE, ver=2)

    def read(self, timeout):
        b, self.out = bytes(self.out), bytearray()
        return b

    def close(self):
        pass


def test_request_switches_to_v2():
    d = Dpos(FakeV2(), timeout=0.2, retries=3)
    assert d.request(P.PING).startswith(b'ok') and d.ver == 2


def test_events_between_answers_are_kept():
    d = Dpos(FakeV2(events_before=2), timeout=0.2, retries=3)
    d.ver = 2
    assert d.request(P.PING).startswith(b'ok')
    r = d.request_many([(P.PING, b'')] * 4)
    assert all(x.startswith(b'ok') for x in r)
    ev = d.poll_events()
    assert len(ev) == 2 * 5 and all(code == 0x0E06 for _, code, _ in ev)


def test_request_many_first_switches():
    """Was a finding (b1d1d82): request_many raised DposError on the first request; now it switches to v2 and re-requests."""
    d = Dpos(FakeV2(), timeout=0.2, retries=3)
    r = d.request_many([(P.PING, b'')] * 3)
    assert all(x.startswith(b'ok') for x in r) and d.ver == 2


def test_status_v2_layout():
    """GET_STATUS v2: parsing by frame version."""
    raw = bytearray(58)
    struct.pack_into('<III', raw, 0, 50, 7, 3)
    raw[12], raw[15], raw[16], raw[17] = 0, 0b0101, 6, 1
    struct.pack_into('<I', raw, 20, 3)
    struct.pack_into('<Q', raw, 28, 950_000_000_000)
    struct.pack_into('<h', raw, 38, 452)
    s = P.StatusV2.unpack(bytes(raw))
    assert (s.settings_seq, s.capture_seq, s.busy_modes, s.battery, s.batt_guard, s.ch_enabled, s.srate_mSa,
            s.esp_temp_x10) == (7, 3, 5, 6, 1, 3, 950_000_000_000, 452)
