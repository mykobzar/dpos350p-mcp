"""C1-B return 1 (finding No. 154): the "the app is silent over Wi-Fi" failure on the PC — the real Wi-Fi client against the real proto.c.

Device: with C1TEST running, the client `tools/l4/wifi_link.WifiLink` after DPOSAUTH gets
"the loader did not answer through the ESP module: LinkError", while the ESP module forwarded 6 app frames of 44 bytes each to the client within 10 s
(d_frames 12 → 18, d_bytes 652 → 916). 44 bytes is exactly the E_VERSION answer of the real proto.c of the app to a version 1 request
(16 header + 2 detail + 22 "protocol major version" + 4 CRC).

Here: the app — the C1 model (`scen/model.py`: the real proto.c and c1_cmds.c of the app built for the PC), the ESP module —
a transparent pipe TCP ↔ protocol bytes (the SPI link on the device worked: frames went both ways without errors), the client —
the real `WifiLink` (L4) and `dposlib.client.Dpos`, unchanged. Only `socket.create_connection` is substituted (the
`connect` parameter of WifiLink)."""
import struct

import pytest

from mcpscope.tools.c1.scen import model as M
from mcpscope.tools.l1 import link as L
from mcpscope.tools.l4 import wifi_link as W

GET_INFO = 0x0002


class AppPipe:
    """A socket with the app behind it: the DPOSAUTH line is stripped (like sl_tcp_serve of the ESP module), the rest goes to proto.c."""

    def __init__(self, model):
        self.m, self.auth, self.rx, self.frames = model, b'', b'', []

    def setsockopt(self, *a):
        pass

    def settimeout(self, t):
        pass

    def sendall(self, b):
        b = bytes(b)
        if b'\n' not in self.auth:
            k = b.find(b'\n')
            self.auth += b if k < 0 else b[:k + 1]
            if k < 0:
                return
            b = b[k + 1:]
        if b:
            out = self.m._x(1, b)
            self.rx += out
            self.frames += M.parse_frames(out)

    def recv(self, n):
        if not self.rx:
            raise TimeoutError
        d, self.rx = self.rx[:n], self.rx[n:]
        return d

    def close(self):
        pass


@pytest.fixture
def app():
    m = M.ModelLink()
    yield m
    m.close()


def connect_to(app, pipes):
    def connect(addr, timeout=None):
        p = AppPipe(app)
        pipes.append(p)
        return p
    return connect


def test_app_answers_v1_request_with_44_byte_e_version(app):
    """What the ESP module saw on the device: to GET_INFO version 1 the app answers with a 44-byte frame, E_VERSION, detail 2."""
    raw = app._x(1, M.frame(GET_INFO, 1, ver=1))
    assert len(raw) == 44
    f = M.parse_frames(raw)[0]
    assert (f['ver'], f['status'], struct.unpack_from('<H', f['payload'])[0]) == (2, 11, 2)
    assert f['payload'][2:] == b'protocol major version'


def test_one_attempt_probe_fails_on_v2_app_reproduces_device(app):
    """The device failure reproduced (before fix No. 154): a probe GET_INFO with a single try, as WifiLink._open did
    (`d.retries = 1; d.get_info()`), — the version switch in Dpos.request uses up the try (client.py:142-149: "continue" with a new number),
    there are no more tries → LinkError('protocol switched to 2'), although the app answered."""
    import os
    import sys
    host = os.path.join(M.ROOT, 'host')
    if host not in sys.path:
        sys.path.insert(0, host)
    from dposlib.client import Dpos, LinkError
    pipes = []
    d = Dpos(W.WifiTransport('dpos-esp', 5350, bytearray(b'x'), connect=connect_to(app, pipes)), timeout=1.0)
    d.retries = 1
    with pytest.raises(LinkError, match='protocol switched to 2'):
        d.get_info()
    assert [(f['ver'], f['status']) for f in pipes[0].frames] == [(2, 11)]   # the answer came: E_VERSION, device version 2


class SilentPipe(AppPipe):
    """The app does not answer at all: fix No. 154 must not turn "no answer" into a retry."""

    def sendall(self, b):
        self.frames.append(bytes(b))


def test_no_answer_still_fails_once(app):
    pipes = []

    def connect(addr, timeout=None):
        p = SilentPipe(app)
        pipes.append(p)
        return p
    wl = W.WifiLink('dpos-esp', 5350, bytearray(b'x'), timeout=0.05, connect=connect, sleep=lambda s: None)
    with pytest.raises(L.LinkLost, match=': LinkError$'):
        wl.request(GET_INFO)
    assert len(pipes) == 1 and len(pipes[0].frames) == 2           # DPOSAUTH and one GET_INFO: no extra retry


def test_same_client_code_with_spec_retries_connects(app):
    """The same Dpos over the same pipe, but with the default tries (3, as for USB: tools/l1/link.py DposLink._open):
    the version switch of the protocol spec passes, GET_INFO of the app — version 2. So the app and the link answer per the specification."""
    import os
    import sys
    host = os.path.join(M.ROOT, 'host')
    if host not in sys.path:
        sys.path.insert(0, host)
    from dposlib.client import Dpos
    pipes = []
    tr = W.WifiTransport('dpos-esp', 5350, bytearray(b'x'), connect=connect_to(app, pipes))
    d = Dpos(tr, timeout=1.0)
    info = d.get_info()
    assert info.proto_major == 2 and d.ver == 2
    assert [(f['ver'], f['status']) for f in pipes[0].frames] == [(2, 11), (2, 0)]


def test_wifilink_connects_to_app(app):
    """After fix No. 154 (WifiLink._probe): the switch to version 2 does not use up a try — GET_INFO of the app, then requests with version 2."""
    pipes = []
    wl = W.WifiLink('dpos-esp', 5350, bytearray(b'x'), connect=connect_to(app, pipes), sleep=lambda s: None)
    assert len(wl.request(GET_INFO)) >= 32
    assert wl.d.ver == 2 and wl.d.retries == 3 and wl.connects == 1
    assert [(f['ver'], f['status']) for f in pipes[0].frames] == [(2, 11), (2, 0), (2, 0)]
    wl.reconnect(wait_s=5)                                         # a new connection — again one E_VERSION and the answer
    assert [(f['ver'], f['status']) for f in pipes[1].frames] == [(2, 11), (2, 0)]
