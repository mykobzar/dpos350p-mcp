"""Protocol and client against the simulator."""
import struct

import numpy as np
import pytest

from dposlib import proto as P
from dposlib.client import Dpos, DposError
from dposlib.sim import Device, Link, TcpServer
from dposlib.transport import TcpTransport


# ---- protocol test vectors ----
def test_vectors():
    assert P.encode(P.GET_INFO, 1).hex(' ') == 'a5 35 01 00 02 00 01 00 00 00 00 00 00 00 21 04'
    assert P.encode(P.PING, 7, b'hello').hex(' ') == \
        'a5 35 01 00 01 00 07 00 00 00 05 00 00 00 60 89 68 65 6c 6c 6f 86 a6 10 36'
    assert P.encode(P.PING, 7, b'hello', P.F_RESPONSE).hex(' ') == \
        'a5 35 01 01 01 00 07 00 00 00 05 00 00 00 29 51 68 65 6c 6c 6f 86 a6 10 36'
    assert P.encode(P.MEM_READ, 3, struct.pack('<II', 0x40093ef0, 16)).hex(' ') == \
        'a5 35 01 00 10 0f 03 00 00 00 08 00 00 00 0c dc f0 3e 09 40 10 00 00 00 32 4b f0 4d'


def test_struct_sizes():
    assert (P.Info.size(), P.Status.size(), P.Snapshot.size(), P.TRACE_HDR_LEN) == (64, 40, 16, 48)
    assert (P.Channel.size(), P.Timebase.size(), P.Trigger.size(), P.Gen.size()) == (16, 16, 8, 20)


def test_struct_extensible():
    s = P.Status(frame=5, n=7)
    b = s.pack()
    assert P.Status.unpack(b + b'tail') == s          # longer — the tail is ignored
    assert P.Status.unpack(b[:4]).frame == 5           # shorter — zeros


# ---- parser ----
def test_parser_resync_and_split():
    f1, f2 = P.encode(P.PING, 1, b'abc'), P.encode(P.GET_INFO, 2)
    bad = bytearray(P.encode(P.PING, 3, b'x'))
    bad[14] ^= 1                                       # corrupted hdr_crc → silently skipped
    stream = b'\x00\xa5junk' + bytes(bad) + f1 + f2
    p = P.Parser()
    got = []
    for i in range(len(stream)):                       # byte by byte
        got += p.feed(stream[i:i + 1])
    assert [(f.cmd, f.seq, f.payload) for f in got] == [(P.PING, 1, b'abc'), (P.GET_INFO, 2, b'')]
    assert p.bad_hdr >= 1


def test_parser_bad_payload_crc():
    b = bytearray(P.encode(P.PING, 9, b'hello'))
    b[17] ^= 0xff
    (f,) = P.Parser().feed(bytes(b))
    assert f.seq == 9 and not f.crc_ok


def test_parser_ascii_probe_and_binary_mix():
    p = P.Parser()
    fr = p.feed(b'#VER\r\n' + P.encode(P.PING, 1, b'\n\n'))
    assert p.ascii == ['#VER'] and fr[0].payload == b'\n\n'


# ---- device level ----
def req(link, cmd, seq, payload=b''):
    (f,) = P.Parser().feed(link.feed(P.encode(cmd, seq, payload)))
    return f


def test_link_errors():
    link = Link(Device())
    assert req(link, 0x7777, 1).status == P.E_UNKNOWN_CMD
    b = bytearray(P.encode(P.PING, 2, b'zz'))
    b[16] ^= 1
    (f,) = P.Parser().feed(link.feed(bytes(b)))
    assert f.status == P.E_BAD_CRC
    big = P.HDR.pack(P.MAGIC, 1, 0, P.PING, 3, 0, 5000, 0)[:14]
    (f,) = P.Parser().feed(link.feed(big + struct.pack('<H', P.crc16(big))))
    assert f.status == P.E_BAD_LEN and f.seq == 3
    assert req(link, P.MEM_READ, 4, struct.pack('<II', 0x01c28000, 4)).status == P.E_RANGE


def test_link_duplicate_cache():
    dev = Device()
    link = Link(dev)
    pl = struct.pack('<BBH', 0, 0, P.CH_VDIV) + P.Channel(vdiv_idx=5).pack()
    a = req(link, P.SET_CHANNEL, 10, pl)
    seq_after = dev.settings_seq
    b = req(link, P.SET_CHANNEL, 10, pl)              # repeat: not executed
    assert b.flags & P.F_CACHED and b.payload == a.payload and dev.settings_seq == seq_after


def test_ascii_probe_reply():
    out = Link(Device()).feed(b'#VER\n#FOO\n')
    assert out.startswith(b'#OK,DPOS350P-MCP') and out.endswith(b'#ERR,UNKNOWN\r\n')


# ---- client over TCP ----
@pytest.fixture
def scope():
    srv = TcpServer().start()
    d = Dpos(TcpTransport('127.0.0.1', srv.port))
    yield d
    d.close()
    srv.close()


def test_info_status(scope):
    assert scope.probe().startswith('#OK,DPOS350P-MCP')
    i = scope.get_info()
    assert i.screen_w == 1022 and 'snap_trace' in i.caps_names() and 'mem_write' not in i.caps_names()
    s = scope.get_status()
    assert s.n > 0 and s.srate_mSa > 0 and s.usb_type == 2
    assert scope.ping(b'x' * 1024) == b'x' * 1024


def test_mem_read_image(scope):
    assert scope.mem_read(0x40093ef0, 16) == b'DPOS350P' + bytes(8)
    assert len(scope.mem_read(0x40000000, 70000)) == 70000       # two requests


def test_unsupported(scope):
    with pytest.raises(DposError) as e:
        scope.request(P.MEM_WRITE, struct.pack('<I', 0x43f00000) + b'\0' * 4)
    assert e.value.status == P.E_UNSUPPORTED


def test_trace_matches_wav(scope):
    import dposlib.sim as S
    tr = scope.trace()
    _, st, _, ch = S.dpos_wav.parse(open(sorted(__import__('glob').glob(S.SAMPLES + '/*.wav'))[0], 'rb').read())
    assert tr.hdr.n == st[0x40545118] and tr.fs == st[0x405453a0] / 1000
    assert set(tr.codes) == set(ch)
    v = tr.volts('CH2')                                # 1 kHz square wave, 0.2 V/div
    assert 0.8 < v.max() - v.min() < 1.3 and abs(np.median(v)) < 0.7


def test_screen_and_wave(scope):
    a = scope.screen_rgb565()
    assert a.shape == (600, 1022)
    png = scope.screenshot_png()
    assert png[:8] == b'\x89PNG\r\n\x1a\n'
    w = scope.wave_file()
    assert struct.unpack_from('>I', w, 0x18)[0] == len(w)


def test_settings_and_readback(scope):
    s0 = scope.get_status().settings_seq
    c = scope.set_channel(0, vdiv_idx=4, probe=1)
    assert (c.vdiv_idx, c.probe, c.vdiv_uV) == (4, 1, 10_000_000)
    assert scope.get_status().settings_seq > s0
    with pytest.raises(DposError) as e:
        scope.set_channel(0, vdiv_idx=13)
    assert e.value.status == P.E_BAD_ARG
    tb = scope.set_timebase(30)
    assert tb.idx == 30 and tb.srate_mSa > 0
    t = scope.set_trigger(mode=2, level_px=300)
    assert (t.mode, t.level_px) == (2, 300)
    assert scope.set_trigger(flags=P.TRIG_FLAG_50PCT).level_px != 300


def test_single_capture(scope):
    scope.set_acq(P.ACQ_STOP)
    s0 = scope.get_status()
    scope.set_acq(P.ACQ_SINGLE)
    s1 = scope.wait_capture(50)
    assert s1.capture_seq != s0.capture_seq and s1.run_state == 1


def test_touch_and_meas(scope):
    scope.touch(100, 200)
    with pytest.raises(DposError):
        scope.touch(2000, 10)
    m = scope.read_meas()
    assert len(m['CH1']) == 12


def test_request_many_matches_sequential(scope):
    """A batch of requests "in flight": replies by seq, order as in the request, data = reading one by one."""
    regions = [(0x40000000 + 0x1000 * i, 64 + i) for i in range(11)]       # 11 > window=8: two batches
    many = scope.mem_read_many(regions)
    assert many == [scope.mem_read(a, n) for a, n in regions]
