"""L2-V: layouts of the ESP_* commands (0x0530…0x0539), APP_DELETE (0x0522) and APP_DELETE_STAT (0x0523), GET_INFO bits 19/20 — exactly per
the loader protocol spec: codes, admission rules, `detail`, layouts of ESP_* and APP_DELETE. Only pure functions here: request packing,
reply parsing, texts. Exchange with the device — `esp_lib.py`; link — `tools/l1/link.py` (DposLink) unchanged.
Numbers are little-endian. Passwords appear in this module only as packing arguments: they never get into texts or exceptions."""
import struct
import zlib

from mcpscope.tools.l1 import link as L

APP_DELETE, APP_DELETE_STAT = 0x0522, 0x0523
ESP_STATE, ESP_NET_SET, ESP_NET_FORGET, ESP_FW_BEGIN, ESP_FW_DATA, ESP_FW_APPLY, ESP_FW_CONFIRM, ESP_FW_STAT, ESP_RESTART, \
    ESP_FW_CANCEL = range(0x0530, 0x053A)
ESP_CMDS = tuple(range(0x0530, 0x053A))
ESP_FACTORY_RESET, ESP_FACTORY_RESET_STAT = 0x053B, 0x053C      # loader 3.1.0 (S8 3.16 §5.3.1; cycle T8)
E_UNSUPPORTED = 5                       # proto.h: E_UNSUPPORTED = 5 (loader spec: detail 21)
CAP_ESP, CAP_APP_DELETE = 1 << 19, 1 << 20
CAP_ESP_SETUP = 1 << 22                 # loader 3.1.0: ESP_NET_SET op 4 (admin password), ESP_FACTORY_RESET and its STAT

DATA_MAX = 4064                         # loader spec: data of one ESP_FW_DATA — 1…4064
PROBE_MAX = 65536                       # loader spec: probe — len ≤ 65 536
FL_PROBE = 1

# states of the FW block and of APP_DELETE_STAT (loader spec)
FW_NONE, FW_WAITING, FW_DECLINED, FW_TIMEOUT, FW_APPLYING, FW_ACCEPTED, FW_REFUSED, FW_COND, FW_SENT_UNKNOWN = range(9)
FW_NAMES = ['no request', 'waiting for the operator on the screen', 'declined by the operator', 'no answer from the operator', 'applying',
            'ESP module accepted "apply"', 'refused: ESP module did not accept "apply"', 'refused: condition after confirmation',
            '"apply" sent, outcome not verified (no replies from the ESP module)']
FW_TERMINAL = {FW_DECLINED, FW_TIMEOUT, FW_ACCEPTED, FW_REFUSED, FW_COND, FW_SENT_UNKNOWN}
DEL_NONE, DEL_WAITING, DEL_DECLINED, DEL_TIMEOUT, DEL_REMOVING, DEL_DONE, DEL_FAILED, DEL_COND = range(8)
DEL_NAMES = ['no request', 'waiting for the operator on the screen', 'declined by the operator', 'no answer from the operator', 'deleting',
             'deleted and verified', 'refused: deletion failed, part may remain', 'refused: condition after confirmation']
DEL_TERMINAL = {DEL_DECLINED, DEL_TIMEOUT, DEL_DONE, DEL_FAILED, DEL_COND}
# states of the RST block (ESP_FACTORY_RESET, loader spec §5.3.5)
RST_NONE, RST_WAITING, RST_DECLINED, RST_TIMEOUT, RST_SENDING, RST_DONE, RST_REFUSED, RST_COND, RST_SENT_UNKNOWN = range(9)
RST_NAMES = ['no request', 'waiting for the operator on the screen', 'declined by the operator', 'no answer from the operator', 'sending',
             'ESP module erased its settings', 'refused: the ESP module did not reset', 'refused: condition after confirmation',
             'reset sent, outcome not verified (no replies from the ESP module)']
RST_TERMINAL = {RST_DECLINED, RST_TIMEOUT, RST_DONE, RST_REFUSED, RST_COND, RST_SENT_UNKNOWN}
RST_NOT_VISIBLE = 255                   # RST block reason in state 6: settings still stored, the module gave no result

# ESP module states (DSU1, word 4)
M_IDLE, M_RX, M_READY, M_APPLYING, M_FAILED, M_PROBE_RX, M_PROBE_OK = range(7)
M_NAMES = ['idle', 'rx', 'ready', 'applying', 'failed', 'probe_rx', 'probe_ok']

MODULE_ERR = ['OK', 'BUSY_FPGA', 'BUSY_OTHER', 'TRIAL', 'SIZE', 'SAME', 'CHIP', 'IMAGE', 'CRC', 'VERIFY', 'WRITE', 'STATE', 'MISMATCH',
              'NEED_DEVICE', 'NOTHING', 'BAD_ARG', 'TIMEOUT', 'NO_MEM', 'CANCELLED', 'BUSY_UPDATE']

# Loader spec. Key — detail; value — (protocol status, text)
DETAIL = {
    1: 'factory mode or not the menu',
    2: 'busy: a start, an FPGA design load or a question on the device screen is in progress',
    3: 'operator refused or was silent less than 60 s ago: retry later',
    4: 'battery below 40 %',
    5: 'battery not measured',
    6: 'APP_DELETE: no such target',
    7: 'APP_DELETE: target is not guarded by a question (delete with FILE_DELETE) or the path is invalid',
    8: 'APP_DELETE: disk read error',
    16: 'ESP module gave no valid reply',
    17: 'request of wrong length or field out of range',
    18: 'no image being received in the ESP module (not in the required state)',
    19: 'wrong image: length or CRC-32 differ from what the ESP module received',
    21: 'ESP module does not support restart by frame (0.14.2 and older; frame — since 0.14.3)',
    22: 'target is guarded by a question on the screen: use APP_DELETE (in CAL/ writing and renaming finished files is forbidden)',
    23: 'frame sent, but the field did not change: the ESP module did not perform the action, reason not visible',
    24: 'command sent, outcome not verified: read the state (ESP_STATE), do not repeat blindly',
    25: 'ESP module went back to the previous firmware (self-rollback)',
    26: 'the operator already declined an image with this length, CRC-32 and version; not asked again until the loader restarts',
    28: 'not supported by this module firmware: the admin password and the reset need ESP module 0.16.0 or newer (if the module is 0.16.0 or newer: it '
        'refused the value of the new admin password)',
    29: 'the ESP module is LOCKED (a home network without a stored admin password): the trial firmware is NOT confirmed and returns to the previous one '
        'by itself within 300 s; do not confirm again',
}


def explain(e):
    """Device refusal text for the operator. Only DeviceError properties (command, status, detail, device text); no request data."""
    d = getattr(e, 'detail', 0)
    if d >> 8 == 1:
        c = d & 255
        name = MODULE_ERR[c] if c < len(MODULE_ERR) else str(c)
        if c == 2:                      # BUSY_OTHER: another settings request holds the lock of the module (FRAMES 1.6 §4)
            return 'ESP module is busy with another settings request (BUSY_OTHER): nothing changed, try again'
        return 'ESP module replied with refusal %s (code %d)' % (name, c)
    return DETAIL.get(d) or ('status %d %s' % (e.status, e.text))


# ---------------------------------------------------------------- requests
def pack_net_set(op, ssid, password):
    """ESP_NET_SET: 108 bytes exactly as frame 11 data (loader spec). op 1 — home network (ssid: bytes 1…32; password 0 or 8…64),
    op 2 — password of the own access point (ssid empty, password 8…63), op 4 — admin password of the module (loader 3.1.0, module
    0.16.0; ssid empty, 8…63 bytes 0x21…0x7E, not the published first-setup password). Checks as in `cfg_set_home`/`cfg_set_ap_pass`
    (`cfg_logic.c:25-56`) and `auth_pass_check` (`auth_logic.c`):
    error — ValueError without field values. Returns a bytearray: the caller must wipe it after sending (`wipe`)."""
    ssid, password = bytes(ssid), bytes(password)
    if op == 1:
        if not 1 <= len(ssid) <= 32 or b'\0' in ssid:
            raise ValueError('network name: 1…32 bytes without NUL')
        if len(password) > 64 or (password and len(password) < 8) or b'\0' in password or not _printable(password):
            raise ValueError('network password: 0 or 8…64 printable characters')
    elif op == 2:
        if ssid:
            raise ValueError('the access point password has no name')
        if not 8 <= len(password) <= 63 or b'\0' in password or not _printable(password):
            raise ValueError('access point password: 8…63 printable characters')
    elif op == 4:
        if ssid:
            raise ValueError('the admin password has no name')
        if not 8 <= len(password) <= 63 or not all(0x21 <= c <= 0x7E for c in password):
            raise ValueError('admin password: 8…63 characters, ASCII without spaces')
    else:
        raise ValueError('op ESP_NET_SET: 1, 2 or 4')
    o = bytearray(108)
    struct.pack_into('<III', o, 0, op, len(ssid), len(password))
    o[12:12 + len(ssid)] = ssid
    o[44:44 + len(password)] = password
    return o


def _printable(b):
    return all(32 <= c != 127 for c in b)


def wipe(buf):
    """Wipe a bytearray (the PC-side copy of a password)."""
    if isinstance(buf, bytearray):
        for i in range(len(buf)):
            buf[i] = 0


def pack_fw_begin(length, crc, flags=0, version=''):
    v = version.encode('ascii')
    if len(v) > 31 or flags & ~FL_PROBE:
        raise ValueError('version up to 31 characters, flags — only bit 0')
    return struct.pack('<III', length, crc, flags) + v.ljust(32, b'\0')


def pack_fw_data(total, offset, crc_total, data):
    if not 1 <= len(data) <= DATA_MAX:
        raise ValueError('ESP_FW_DATA data: 1…%d bytes' % DATA_MAX)
    return struct.pack('<III', total, offset, crc_total) + bytes(data)


def pack_fw_apply(length, crc):
    return struct.pack('<II', length, crc)


def pack_app_delete(path, whole=True):
    b = path.encode('latin-1')
    if not b.startswith(b'/') or len(b) >= 128:
        raise ValueError('path from the disk root, shorter than 128 bytes')
    return b + b'\0' + (b'\x01' if whole else b'')


# ---------------------------------------------------------------- replies
def _s(b):
    return bytes(b).split(b'\0')[0].decode('latin-1')


def parse_fw_block(b):
    """FW block (168 bytes) → dict."""
    if len(b) < 168:
        raise ValueError('FW block: %d bytes, need 168' % len(b))
    st = b[0]
    if st not in range(9):
        raise ValueError('FW block: unknown state %d' % st)
    d = dict(state=st, secs=b[1], channel=b[2], flags=b[3], reason=b[4], phase=b[5], batt=b[6],
             len=struct.unpack_from('<I', b, 8)[0], crc=struct.unpack_from('<I', b, 12)[0], dsu=None)
    if d['flags'] & 1:
        d['dsu'] = parse_dsu1(b[24:168])
    return d


def parse_dsu1(b):
    """DSU1 (144 bytes; ESP frames spec) → dict. Magic and CRC-32 (bytes 4…139 at 140) are checked."""
    if len(b) < 144 or struct.unpack_from('<I', b, 0)[0] != 0x31555344 or struct.unpack_from('<I', b, 140)[0] != zlib.crc32(b[4:140]) & 0xffffffff:
        raise ValueError('DSU1: magic or CRC-32')
    w = struct.unpack_from('<36I', b)
    return dict(seq=w[1], op=w[2], result=w[3], state=w[4], rx_next=w[5], len=w[6], crc=w[7], flags=w[8], run_len=w[9], run_crc=w[10],
                trial_left=w[11], silent_s=w[12], last_err=w[17], source=w[18], version=_s(b[76:108]), run_version=_s(b[108:140]),
                on_trial=bool(w[8] & 1), busy_fpga=bool(w[8] & 16), run_crc_known=bool(w[8] & 64))


def parse_dsc1(b):
    if len(b) < 72 or struct.unpack_from('<I', b, 0)[0] != 0x31435344 or struct.unpack_from('<I', b, 68)[0] != zlib.crc32(b[4:68]) & 0xffffffff:
        raise ValueError('DSC1: magic or CRC-32')
    w = struct.unpack_from('<9I', b)
    return dict(seq=w[1], op=w[2], result=w[3], flags=w[4], rssi=struct.unpack_from('<i', b, 20)[0], addr=w[6], slot=w[7],
                ssid=_s(b[32:68]), home=bool(w[4] & 1), ap_pass_set=bool(w[4] & 2), in_net=bool(w[4] & 8), ap_on=bool(w[4] & 16),
                changed=bool(w[4] & 32), admin_set=bool(w[4] & 0x80), admin_none=bool(w[4] & 0x400), ap_none=bool(w[4] & 0x800),
                setup_state=setup_state(w[4]))


def setup_state(flags):
    """DSC1 flags 7…10 (FRAMES 1.7 §4) → 'set_up' / 'never_set_up' / 'locked' as `cfg.setup_state` of the module status. A module
    that is set up has flag 7 (a valid admin password is stored) or flag 10 (the stored choice "no login"). None — none of the
    four is set: a module older than 0.16.0 (or 0.16.0 right after a reset, before its restart)."""
    if flags & 0x100:
        return 'never_set_up'
    if flags & 0x200:
        return 'locked'
    return 'set_up' if flags & 0x480 else None


NO_LOGIN_WORDS = 'NO LOGIN by the stored choice (anyone on the same network can control the instrument)'
OPEN_AP_WORDS = 'OPEN by the stored choice (no password)'


def login_words(c):
    """DSC1 dict → how the module asks for a login, in words (flags 7 and 10)."""
    return 'admin password stored' if c['admin_set'] else NO_LOGIN_WORDS if c['admin_none'] else 'admin password not stored'


def ap_pass_words(c):
    """DSC1 dict → the password of the module's own access point, in words (flags 1 and 11)."""
    return 'set' if c['ap_pass_set'] else 'none: ' + OPEN_AP_WORDS if c['ap_none'] else 'not set'


def parse_rst_block(b):
    """RST block (80 bytes; ESP_FACTORY_RESET and its STAT) → dict; `dsc` — DSC1 or None."""
    if len(b) < 80:
        raise ValueError('RST block: %d bytes, need 80' % len(b))
    if b[0] not in range(9):
        raise ValueError('RST block: unknown state %d' % b[0])
    d = dict(state=b[0], secs=b[1], channel=b[2], flags=b[3], reason=b[4], phase=b[5], after=bool(b[3] & 2), dsc=None)
    if d['flags'] & 1:
        d['dsc'] = parse_dsc1(b[8:80])
    return d


def version_tuple(text):
    """'0.16.0' → (0, 16, 0); None when the text is not three numbers (a suffix after the third number is ignored)."""
    import re
    m = re.match(r'^(\d+)\.(\d+)\.(\d+)', text or '')
    return tuple(int(x) for x in m.groups()) if m else None


NO_PASSWORDS = (0, 16, 0)               # first module firmware without compiled-in passwords (cycle T8)


def parse_dln1(b):
    """Lines block (28 bytes: reply of kind 5, bytes 52…79): magic, levels, output enables, pull-ups and pull-downs, counter, CRC-32 56…75."""
    if len(b) < 28 or struct.unpack_from('<I', b, 0)[0] != 0x314e4c44 or struct.unpack_from('<I', b, 24)[0] != zlib.crc32(b[4:24]) & 0xffffffff:
        raise ValueError('DLN1: magic or CRC-32')
    lv, en, up, down, cnt = struct.unpack_from('<5I', b, 4)
    return dict(levels=lv, outputs=en, pull_up=up, pull_down=down, uncommanded=cnt)


def parse_esp_state(b):
    """ESP_STATE (292 bytes) → dict; blocks missing from the mask — None."""
    if len(b) < 292:
        raise ValueError('ESP_STATE: %d bytes, need 292' % len(b))
    m = struct.unpack_from('<I', b, 0)[0]
    out = dict(mask=m, dsu=None, dsc=None, dln=None, dsf=None)
    try:
        if m & 1:
            out['dsu'] = parse_dsu1(b[8:152])
        if m & 2:
            out['dsc'] = parse_dsc1(b[152:224])
        if m & 4:
            out['dln'] = parse_dln1(b[224:252])
    except ValueError:
        raise ValueError('ESP_STATE: block does not match the layout') from None
    if m & 8:
        w = struct.unpack_from('<10I', b, 252)
        out['dsf'] = dict(state=w[0], rx_next=w[1], len=w[2], crc=w[3], result=w[4], usercode=w[5], jtag=w[6], load_ms=w[7],
                          restored=w[8], key_pressed=bool(w[9]))
    return out


def parse_app_delete_stat(b):
    if len(b) < 136:
        raise ValueError('APP_DELETE_STAT: %d bytes, need 136' % len(b))
    st = b[0]
    if st not in range(8):
        raise ValueError('APP_DELETE_STAT: unknown state %d' % st)
    u = lambda o: struct.unpack_from('<I', b, o)[0]    # noqa: E731
    return dict(state=st, secs=b[1], channel=b[2], target=b[3], reason=b[4], phase=b[5], batt=b[6], files=u(8), size=u(12), cal_files=u(16),
                flags=u(20), name=_s(b[24:56]), version=_s(b[56:72]), folder=_s(b[72:88]), file=_s(b[88:136]))


def caps_text(info):
    return 'ESP_* (bit 19): %s; APP_DELETE (bit 20): %s; module setup (bit 22): %s' % (
        'yes' if info.caps & CAP_ESP else 'no', 'yes' if info.caps & CAP_APP_DELETE else 'no', 'yes' if info.caps & CAP_ESP_SETUP else 'no')


class NoCapability(L.DeviceError):
    """The loader did not declare the bit (loader spec): the command is not sent."""

    def __init__(self, bit):
        super().__init__(0, 0, 'loader did not declare GET_INFO bit %d: the command is not sent' % bit)
