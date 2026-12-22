"""L4-V, aligned with the loader by the L4-S merge: ESP_KEY_RELEASE (0x053A, "release the key") and "key held" after an FPGA design load failure
(loader protocol spec; change Ch-008; findings no. 124, no. 128).

What it is: after an FPGA design load failure the ESP module answers "stock FPGA design restored, key held" (the ESP module key holds the power). The loader
itself neither repeats nor switches off: the error goes to whoever started it, the PC decides — repeat APP_START (the same or another FPGA design) or
ESP_KEY_RELEASE (frame 10 `op` 6) — the device SWITCHES OFF.

How the PC learns "key held" — by the real loader behaviour (L4-B, `loader/src/ldr_apps.c`, `loader.c` GET_STATUS):
  * APP_START answers OK BEFORE the FPGA design load (D-4 of L3-A): the PC reads the load outcome afterwards — GET_STATUS (status `E_STATE`, `detail` 13
    `AL_KEY_HELD`, while the key is held and there is no decision) and APP_LIST (byte `status` = 6). This is `key_held()`.
  * In the reply of APP_START itself `E_STATE`/13 comes only when the key is already held and the start does not load an FPGA design ("Standard", an app without
    an FPGA design) — then `app_start()` raises `KeyHeld`.
  * 27 — NOT "key held", but an ESP_KEY_RELEASE refusal `E_UNSUPPORTED`: the ESP module firmware is older than 0.15.0 and does not know frame 10 `op` 6
    (`ldr_esp.h` `ED_KEY_UNSUPPORTED`) → `ModuleTooOld`.
The OK reply to ESP_KEY_RELEASE — 192 bytes (`ldr_esp.c` `es_cmd_key_release`, choice of L4-B): +0 u32 flags (bit 0 — the loader had a "key held"
record; 1 — `DSF1` read after the command; 2 — according to it the key is still held; 3 — the question on the screen removed; 4 — since loader 2.3.1:
`DSF1` not read, the record removed without a check), +4 u32 0, +8 `DSU1` of the ESP module
reply to `op` 6 (144 bytes), +152 words 2…11 of `DSF1` (40 bytes; word 11 — "key held"). The request is empty (otherwise `E_BAD_LEN`).
Over Wi-Fi ESP_KEY_RELEASE is allowed (change Ch-008; the channel admission `loader/src/ldr_wifi.c` `wl_admit` does not forbid it).
"""
import struct

from mcpscope.tools.l1 import link as L
from mcpscope.tools.l2 import esp_proto as P

ESP_KEY_RELEASE = 0x053A
CAP_KEY_RELEASE = 1 << 21                 # GET_INFO +8, bit 21 (loader spec)
GET_STATUS = 0x0003
APP_LIST = 0x0510
APP_START = 0x0511
E_UNSUPPORTED = 5                         # loader/src/proto.h
KEY_HELD_DETAIL = 13                      # AL_KEY_HELD (loader/src/ldr_apps.h): GET_STATUS detail; APP_START — start without an FPGA design while the key is held
APP_LIST_KEY_HELD = 6                     # APP_LIST byte status (ldr_apps.c apps_list): menu, key held, a decision is needed
KEY_UNSUPPORTED_DETAIL = 27               # ED_KEY_UNSUPPORTED (loader/src/ldr_esp.h): ESP_KEY_RELEASE, ESP module < 0.15.0
KEY_REPLY_LEN = 192                       # ESP_KEY_LEN (loader/src/ldr_esp.h)
DSU1_LEN = 144
DSF1_WORDS = 10                           # words 2…11


class KeyHeld(L.DeviceError):
    """The ESP module key is held after a load failure, it holds the power. Whoever started decides: repeat APP_START with an FPGA design or `key_release`."""

    def __init__(self, err):
        super().__init__(err.cmd, err.status, 'FPGA design not loaded, the ESP module key holds the power: repeat APP_START with an FPGA design or '
                         'ESP_KEY_RELEASE (the device will switch off)', err.detail)


class ModuleTooOld(L.DeviceError):
    """ESP_KEY_RELEASE: the ESP module firmware is older than 0.15.0 and does not know "release the key" (frame 10 `op` 6); the key is not released."""

    def __init__(self, err):
        super().__init__(err.cmd, err.status, 'the ESP module firmware cannot release the key (< 0.15.0); the key is not released', err.detail)


class Unsure(L.LinkLost):
    """ESP_KEY_RELEASE sent, the link dropped: the device probably switched off (as intended); no confirmation."""


class KeyReply:
    """Parsed OK reply to ESP_KEY_RELEASE (layout — at the top of the file)."""

    def __init__(self, raw):
        if len(raw) != KEY_REPLY_LEN:
            raise ValueError('ESP_KEY_RELEASE reply: %d bytes, expected %d' % (len(raw), KEY_REPLY_LEN))
        self.raw = bytes(raw)
        self.flags = struct.unpack_from('<I', raw, 0)[0]
        self.dsu1 = self.raw[8:8 + DSU1_LEN]
        self.dsf = struct.unpack_from('<%dI' % DSF1_WORDS, raw, 152)      # words 2…11
        self.had_record = bool(self.flags & 1)
        self.dsf_read = bool(self.flags & 2)
        self.still_held = bool(self.flags & 4)
        self.question_removed = bool(self.flags & 8)
        self.unverified = bool(self.flags & 16)    # loader 2.3.1 (return 1 of L4-S, M-3): the record removed without DSF1

    def dsf_word(self, n):
        """Word n (2…11) of `DSF1` read after the command; None — `DSF1` not read."""
        if not self.dsf_read:
            return None
        if not 2 <= n <= 11:
            raise ValueError('DSF1 word %d outside 2…11' % n)
        return self.dsf[n - 2]

    def __repr__(self):
        return 'KeyReply(flags=%#x, held=%s)' % (self.flags, self.still_held if self.dsf_read else '?')


def is_key_held(err, detail=None):
    """Is the APP_START refusal "key held"? (status E_STATE and `detail` 13 — start without an FPGA design while the key is held.)"""
    return (isinstance(err, L.DeviceError) and err.cmd == APP_START and err.status == L.E_STATE
            and err.detail == (KEY_HELD_DETAIL if detail is None else detail))


def app_start(link, folder='', design=None, detail=None):
    """APP_START: '' — Standard; `folder`, `folder` + `kind`. OK — start accepted (FPGA design load — after the reply; outcome — `key_held`);
    refusal "key held" (start without an FPGA design) → KeyHeld; other refusals — as is (DeviceError). Does not repeat by itself."""
    if not folder:
        payload = b'\0'
    else:
        payload = folder.encode('latin-1') + b'\0' + ((design.encode('latin-1') + b'\0') if design else b'')
    try:
        return link.request(APP_START, payload)
    except L.DeviceError as e:
        if is_key_held(e, detail):
            raise KeyHeld(e) from None
        raise


def status_detail(link):
    """GET_STATUS → (detail, text). The loader always answers GET_STATUS with status E_STATE (text and detail — the state)."""
    try:
        link.request(GET_STATUS)
    except L.DeviceError as e:
        if e.status == L.E_STATE:
            return e.detail, e.text
        raise
    return 0, ''


def app_list_status(link):
    """Byte `status` of the APP_LIST reply (second byte): 0 menu, 1 not menu, 5 start refusal, 6 — key held."""
    raw = link.request(APP_LIST)
    if len(raw) < 2:
        raise ValueError('APP_LIST shorter than 2 bytes')
    return raw[1]


def key_held(link):
    """Is the ESP module key held after a load failure with no decision yet? By GET_STATUS (`detail` 13) — this is how the loader reports a start
    refusal with an FPGA design (APP_START answered OK before the load). Read only."""
    return status_detail(link)[0] == KEY_HELD_DETAIL


def key_release(link, info=None):
    """ESP_KEY_RELEASE: only if the loader declared bit 21; one send, no repeat (action: the device switches off).
    A link drop after sending — `Unsure` (expected: the device switches off); ESP module < 0.15.0 — `ModuleTooOld`. → KeyReply."""
    info = info or L.get_info(link)
    if not info.caps & CAP_KEY_RELEASE:
        raise P.NoCapability(21)
    try:
        raw = link.request(ESP_KEY_RELEASE)
    except L.LinkLost as e:
        raise Unsure('ESP_KEY_RELEASE sent, the link dropped (%s): the device probably switched off' % e) from None
    except L.DeviceError as e:
        if e.status == E_UNSUPPORTED and e.detail == KEY_UNSUPPORTED_DETAIL:
            raise ModuleTooOld(e) from None
        raise
    return KeyReply(raw)
