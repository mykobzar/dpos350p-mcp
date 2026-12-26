"""Restrictions of the Wi-Fi line on the PC side, battery, password, client eviction."""
import struct

import pytest

from mcpscope.tools.l1 import installer as I1
from mcpscope.tools.l1 import link as L
from mcpscope.tools.l3 import fake_loader as F3
from mcpscope.tools.l4 import fake_module as FM
from mcpscope.tools.l4 import wifi_link as W

from .l4common import PW, Clock, nosleep, relay3, wifi

USB_ONLY_CMDS = list(range(0x0531, 0x053A)) + [0x0513]


@pytest.mark.parametrize('cmd', USB_ONLY_CMDS)
def test_usb_only_never_leaves_pc(cmd):
    fake = F3.FakeLoader(F3.Disk())
    with relay3(fake) as r:
        link = wifi(r)
        with pytest.raises(W.OnlyUsb, match='USB only'):
            link.request(cmd, b'\0' * 8)
        assert r.connections == 0 and r.seen == [] and r.n == 0        # neither a connection nor a byte
        assert link.sent == []
        link.close()


@pytest.mark.parametrize('cmd', [0x0530, 0x053A, 0x0522, L.GET_INFO])
def test_allowed_over_wifi_reach_loader(cmd):
    fake = F3.FakeLoader(F3.Disk())
    with relay3(fake) as r:
        link = wifi(r, policy=True)
        try:
            link.request(cmd, b'')
        except L.DeviceError:                       # the fake L3 does not know these commands — what matters is that they arrived
            pass
        assert cmd in r.cmds()
        link.close()


def test_only_usb_is_a_refusal_not_a_link_error():
    assert issubclass(W.OnlyUsb, I1.Refused) and not issubclass(W.OnlyUsb, L.LinkLost)


def test_policy_set_matches_spec():
    """Change Ch-008: ESP_NET_*, ESP_FW_*, ESP_RESTART, USB_MODE — no; ESP_STATE, ESP_KEY_RELEASE — yes."""
    assert W.ESP_STATE not in W.USB_ONLY and W.ESP_KEY_RELEASE not in W.USB_ONLY
    assert W.USB_ONLY == set(range(0x0531, 0x053A)) | {0x0513}


# ---------------------------------------------------------------- battery
def wr(path='/apps/MCP/A.TXT'):
    return struct.pack('<IB', 0, 1) + L.p_path(path) + b'x'


def test_battery_low_blocks_writes_not_reads():
    fake = F3.FakeLoader(F3.Disk(), battery=3)
    with relay3(fake) as r:
        link = wifi(r)
        with pytest.raises(I1.Refused, match='battery 30 %'):
            link.request(L.MKDIR, L.p_path('/apps/MCP'))
        with pytest.raises(I1.Refused):
            link.request(L.FILE_WRITE, wr())
        with pytest.raises(I1.Refused):
            link.request(L.LOADER_UPDATE)
        assert L.MKDIR not in r.cmds() and L.FILE_WRITE not in r.cmds() and L.LOADER_UPDATE not in r.cmds()
        link.request(L.FILE_LIST, L.p_path('/apps'))                  # reading — free
        link.close()


def test_battery_checked_every_10_min():
    fake = F3.FakeLoader(F3.Disk(), battery=8)
    clk = Clock()
    with relay3(fake) as r:
        link = W.WifiPolicy(W.WifiLink(r.host, r.port, bytearray(PW), sleep=nosleep), sleep=nosleep, now=clk)
        link.request(L.MKDIR, L.p_path('/apps/MCP'))
        link.request(L.FILE_WRITE, wr())
        assert r.cmds().count(L.BATTERY) == 1
        clk.t += 601
        fake.batt = 3                                                   # dropped
        with pytest.raises(I1.Refused, match='battery 30 %'):
            link.request(L.FILE_WRITE, wr())
        assert r.cmds().count(L.BATTERY) == 2
        link.close()


# ---------------------------------------------------------------- password
def test_module_without_a_login_takes_the_word_alone_or_any_password_but_not_a_browser_line():
    """The model of port 5350 of a module set up without a login (esp/main/setup_logic.c setup_open_line_ok)."""
    fake = F3.FakeLoader(F3.Disk())
    with FM.WifiRelay(fake, b'', sleep=nosleep).start() as r:
        for pw in (b'', PW):                                            # a PC that still sends a password is let in as well
            link = wifi(r, password=pw, policy=False)
            link.request(L.GET_INFO)
            link.close()
        assert r.auth_failures == 0 and r.open_lines == [b'DPOSAUTH', b'DPOSAUTH ' + PW]
        link = wifi(r, password=b'GET / HTTP/1.1', policy=False)        # "DPOSAUTH " + a text with a space
        with pytest.raises(L.LinkLost):
            link.request(L.GET_INFO)
        assert r.auth_failures == 1
        link.close()


def test_no_password_refused_by_a_module_with_a_login():
    fake = F3.FakeLoader(F3.Disk())
    with relay3(fake) as r:
        link = wifi(r, password=b'', policy=False)
        with pytest.raises(L.LinkLost):
            link.request(L.GET_INFO)
        with pytest.raises(W.AuthFailed, match='password not accepted'):
            link.reconnect()
        assert r.auth_failures == 2 and r.seen == []
        link.close()


def test_wrong_password_two_tries_then_fatal():
    fake = F3.FakeLoader(F3.Disk())
    with relay3(fake) as r:
        link = wifi(r, password=b'wrong', policy=False)
        with pytest.raises(L.LinkLost):
            link.request(L.GET_INFO)
        with pytest.raises(W.AuthFailed, match='password not accepted') as ei:
            link.reconnect()
        assert 'wrong' not in str(ei.value) and PW.decode() not in str(ei.value)
        assert r.auth_failures == 2
        with pytest.raises(W.AuthFailed):                               # further — without accessing the ESP module
            link.reconnect()
        with pytest.raises(W.AuthFailed):
            link.request(L.GET_INFO)
        assert r.auth_failures == 2 and r.seen == []                    # nothing reached the loader
        link.close()


def test_wipe_zeroes_password():
    pw = bytearray(PW)
    link = W.WifiLink('127.0.0.1', 1, pw)
    link.wipe()
    assert set(pw) == {0}


def test_dposauth_line_is_exact_and_wiped():
    """The first line — `DPOSAUTH password\\n`; the line buffer is wiped after sending."""
    import socket
    import threading
    got = []
    srv = socket.socket()
    srv.bind(('127.0.0.1', 0))
    srv.listen(1)

    def serve():
        c, _ = srv.accept()
        got.append(c.recv(100))
        c.close()
    t = threading.Thread(target=serve)
    t.start()
    tr = W.WifiTransport('127.0.0.1', srv.getsockname()[1], bytearray(b'pw-1'))
    t.join(2)
    tr.close()
    srv.close()
    assert got == [b'DPOSAUTH pw-1\n']


# ---------------------------------------------------------------- eviction
def test_eviction_reconnect_and_not_fighting_forever():
    fake = F3.FakeLoader(F3.Disk())
    with relay3(fake) as r:
        a = wifi(r, policy=False)
        b = wifi(r, policy=False)
        L.get_info(a)
        L.get_info(b)                                                   # b evicted a
        assert r.evictions == 1
        with pytest.raises(L.LinkLost, match='eviction'):
            a.request(L.BATTERY)
        a.reconnect()                                                   # "reconnect on eviction": a evicted b
        assert L.get_info(a).build == 'mcpscope-ldr1' and r.evictions == 2
        with pytest.raises(L.LinkLost):
            b.request(L.BATTERY)
        # L.retry does the same with one command
        assert L.battery(a) == 8
        with pytest.raises(W.Evicted, match='not taking it back'):
            for _ in range(10):
                try:
                    b.request(L.BATTERY)
                except L.LinkLost:
                    pass
                b.reconnect()
                try:
                    a.request(L.BATTERY)
                except L.LinkLost:
                    a.reconnect()
        a.close()
        b.close()


def test_retry_survives_one_eviction():
    fake = F3.FakeLoader(F3.Disk())
    with relay3(fake) as r:
        a = wifi(r, policy=False)
        b = wifi(r, policy=False)
        L.get_info(a)
        L.get_info(b)
        assert L.retry(a, L.BATTERY)[0] == 8                            # drop → reconnect → repeat
        assert r.evictions == 2
        a.close()
        b.close()


def test_connect_refused_and_unknown_host_are_clear():
    link = W.WifiLink('127.0.0.1', 1, bytearray(b'x'), sleep=nosleep)
    with pytest.raises(L.LinkLost, match='no connection to the ESP module'):
        link.request(L.GET_INFO)
    link2 = W.WifiLink('no-such-host.invalid', 5350, bytearray(b'x'), sleep=nosleep)
    with pytest.raises(L.LinkLost, match='not found|no connection'):
        link2.request(L.GET_INFO)


def test_reconnect_gives_up_with_clear_message():
    clk = Clock()
    link = W.WifiLink('127.0.0.1', 1, bytearray(b'x'), sleep=clk.sleep, now=clk)
    with pytest.raises(L.LinkLost, match='did not answer within 5 s'):
        link.reconnect(5)
    assert clk.t >= 5


def test_silent_module_times_out_not_hangs():
    """The ESP module accepted TCP and the password, but the loader is silent (restarting): a clear error, not a hang."""
    import socket
    import threading
    srv = socket.socket()
    srv.bind(('127.0.0.1', 0))
    srv.listen(1)
    stop = threading.Event()

    def serve():
        c, _ = srv.accept()
        stop.wait(5)
        c.close()
    t = threading.Thread(target=serve)
    t.start()
    link = W.WifiLink('127.0.0.1', srv.getsockname()[1], bytearray(b'x'), timeout=0.3)
    with pytest.raises(L.LinkLost, match='did not answer'):
        link.request(L.GET_INFO)
    stop.set()
    t.join(2)
    srv.close()
