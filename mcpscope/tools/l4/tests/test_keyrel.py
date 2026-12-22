"""ESP_KEY_RELEASE 0x053A and "key held" after a load failure — by the behaviour of the L4-B loader (L4-S merge, no. 124, no. 128):
APP_START answers OK before the load, "key held" — GET_STATUS `detail` 13 / APP_LIST `status` 6; 13 in the APP_START reply — start without an FPGA design
while the key is held; ESP_KEY_RELEASE: OK — 192 bytes, ESP module < 0.15.0 — E_UNSUPPORTED/27. The fake loader repeats this layout;
comparison with the real loader code — test_keyrel_vs_loader.py."""
import struct

import pytest

from mcpscope.tools.l1 import link as L
from mcpscope.tools.l2 import esp_proto as P
from mcpscope.tools.l3 import fake_loader as F3
from mcpscope.tools.l4 import keyrel as K

from .l4common import relay3, wifi


def key_reply(flags, word11):
    o = bytearray(K.KEY_REPLY_LEN)
    struct.pack_into('<I', o, 0, flags)
    o[8:12] = b'DSU1'
    struct.pack_into('<I', o, 152 + 36, word11)
    return bytes(o)


class KeyFake(F3.FakeLoader):
    """Fake loader with bit 21 by the L4-B layout: APP_START with an FPGA design — OK, then (the load failed) the key is held: GET_STATUS
    E_STATE/13, APP_LIST status 6; "Standard" while the key is held — E_STATE/13 in the APP_START reply; ESP_KEY_RELEASE releases the key."""

    def __init__(self, cap=True, held=False, fail_load=True, old_module=False, **kw):
        super().__init__(F3.Disk(), **kw)
        self.cap, self.held, self.fail_load, self.old_module = cap, held, fail_load, old_module
        self.released, self.starts = 0, 0
        self.disk.mkdirs('/apps')

    def _exec(self, cmd, p):
        if cmd == L.GET_INFO:
            o = bytearray(super()._exec(cmd, p))
            if self.cap:
                struct.pack_into('<I', o, 8, struct.unpack_from('<I', o, 8)[0] | K.CAP_KEY_RELEASE)
            return bytes(o)
        if cmd == K.GET_STATUS:
            raise L.DeviceError(cmd, L.E_STATE, 'KEY HELD: FPGA load' if self.held else 'loader menu is up',
                                K.KEY_HELD_DETAIL if self.held else 0)
        if cmd == K.APP_LIST:
            return bytes([1, K.APP_LIST_KEY_HELD if self.held else 0]) + b'\x01\x08Standard\x00\x00\x00\x00\x00\x00\x00\x00'
        if cmd == K.APP_START:
            self.starts += 1
            if p == b'\0' and self.held:
                raise L.DeviceError(cmd, L.E_STATE, 'power key held by the ESP module: Standard refused', K.KEY_HELD_DETAIL)
            if self.fail_load and p != b'\0':
                self.held = True                       # the OK reply left before the load; the load failed, the key is held
            return b''
        if cmd == K.ESP_KEY_RELEASE:
            if p:
                raise L.DeviceError(cmd, 2, 'empty request', 17)
            if self.old_module:
                raise L.DeviceError(cmd, K.E_UNSUPPORTED, 'module firmware cannot release the key (< 0.15.0)', K.KEY_UNSUPPORTED_DETAIL)
            self.released += 1
            had = self.held
            self.held = False
            return key_reply(1 * had | 2, 0)
        return super()._exec(cmd, p)


def test_numbers_match_loader_source():
    """The numbers are those in the loader (L4-S merge); 27 — not "key held", but "the ESP module does not know op 6"."""
    assert (K.KEY_HELD_DETAIL, K.APP_LIST_KEY_HELD, K.KEY_UNSUPPORTED_DETAIL, K.KEY_REPLY_LEN, K.E_UNSUPPORTED) == (13, 6, 27, 192, 5)


@pytest.mark.parametrize('wifi_', [False, True])
def test_start_ok_then_key_held_seen_in_status(wifi_):
    fake = KeyFake()

    def body(link):
        assert not K.key_held(link)
        assert K.app_start(link, 'MCP', 'FAST') == b''          # OK: start accepted, the load — after the reply
        assert K.key_held(link)                                  # GET_STATUS detail 13
        assert K.app_list_status(link) == K.APP_LIST_KEY_HELD    # APP_LIST status 6
        d, text = K.status_detail(link)
        assert d == 13 and 'KEY HELD' in text
    if wifi_:
        with relay3(fake) as r:
            link = wifi(r)
            body(link)
            link.close()
    else:
        body(fake)
    assert fake.starts == 1                                      # does not repeat by itself


@pytest.mark.parametrize('wifi_', [False, True])
def test_start_without_design_while_held_is_keyheld(wifi_):
    fake = KeyFake(held=True)
    if wifi_:
        with relay3(fake) as r:
            link = wifi(r)
            with pytest.raises(K.KeyHeld, match='ESP_KEY_RELEASE') as e:
                K.app_start(link)
            link.close()
    else:
        with pytest.raises(K.KeyHeld) as e:
            K.app_start(fake)
    assert e.value.status == L.E_STATE and e.value.detail == 13 and fake.starts == 1


def test_other_refusals_unchanged():
    err = L.DeviceError(K.APP_START, L.E_STATE, 'x', 5)
    assert not K.is_key_held(err)
    assert not K.is_key_held(L.DeviceError(K.APP_START, L.E_STATE, 'x', 27))         # 27 — not "key held"
    assert not K.is_key_held(L.DeviceError(K.APP_START, L.E_BUSY, 'x', 13))
    assert not K.is_key_held(L.DeviceError(0x0512, L.E_STATE, 'x', 13))
    assert K.is_key_held(L.DeviceError(K.APP_START, L.E_STATE, 'x', 33), detail=33)


def test_app_start_payload_forms():
    seen = []

    class Rec(L.Link):
        def request(self, cmd, payload=b'', timeout=None):
            seen.append(payload)
            return b''
    K.app_start(Rec())
    K.app_start(Rec(), 'MCP')
    K.app_start(Rec(), 'MCP', 'FAST')
    assert seen == [b'\0', b'MCP\0', b'MCP\0FAST\0']


@pytest.mark.parametrize('wifi_', [False, True])
def test_key_release_sent_once_reply_parsed(wifi_):
    fake = KeyFake()
    K.app_start(fake, 'MCP')
    if wifi_:
        with relay3(fake) as r:
            link = wifi(r)
            rep = K.key_release(link)
            link.close()
    else:
        rep = K.key_release(fake)
    assert fake.released == 1 and rep.had_record and rep.dsf_read and not rep.still_held and not rep.question_removed
    assert rep.dsu1[:4] == b'DSU1' and rep.dsf_word(11) == 0 and not K.key_held(fake)


def test_key_reply_layout():
    rep = K.KeyReply(key_reply(1 | 2 | 4 | 8, 1))
    assert (rep.had_record, rep.dsf_read, rep.still_held, rep.question_removed) == (True, True, True, True)
    assert rep.dsf_word(11) == 1 and rep.dsf_word(2) == 0
    assert K.KeyReply(key_reply(1, 1)).dsf_word(11) is None          # DSF1 not read
    for bad in (b'', bytes(144), bytes(193)):
        with pytest.raises(ValueError):
            K.KeyReply(bad)


def test_key_release_old_module():
    fake = KeyFake(old_module=True)
    K.app_start(fake, 'MCP')
    with pytest.raises(K.ModuleTooOld, match='0.15.0') as e:
        K.key_release(fake)
    assert (e.value.status, e.value.detail) == (5, 27) and K.key_held(fake)


def test_key_release_without_cap_not_sent():
    fake = KeyFake(cap=False)
    with pytest.raises(P.NoCapability):
        K.key_release(fake)
    assert fake.released == 0


def test_key_release_link_lost_is_unsure_not_retried():
    fake = KeyFake()
    with relay3(fake, tcp_drops=[(2, 'after')]) as r:        # 1 — the link probe GET_INFO, 2 — GET_INFO of key_release…
        link = wifi(r)
        info = L.get_info(link)                              # n=2 — "after": the link drops already on GET_INFO; repeat by retry
        assert info.caps & K.CAP_KEY_RELEASE
        link.close()
    fake = KeyFake()
    with relay3(fake, tcp_drops=[(3, 'after')]) as r:        # 3 — the command itself: executed, reply lost (the device switches off)
        link = wifi(r)
        info = L.get_info(link)
        with pytest.raises(K.Unsure, match='switched off'):
            K.key_release(link, info)
        assert fake.released == 1 and r.cmds().count(K.ESP_KEY_RELEASE) == 1
        link.close()


def test_key_release_allowed_by_policy():
    assert K.ESP_KEY_RELEASE not in __import__('mcpscope.tools.l4.wifi_link', fromlist=['x']).USB_ONLY
