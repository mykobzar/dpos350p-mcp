"""DPOS-PC v1 protocol: frame, codes, payload structures. Specification — dpos350p/docs/21_protocol.md."""
import binascii
import struct
import zlib
from dataclasses import dataclass, fields

MAGIC = b'\xa5\x35'
PROTO_MAJOR = 1
PROTO_MINOR = 0
HDR = struct.Struct('<2sBBHHHIH')         # magic, ver, flags, cmd, seq, status, len, hdr_crc
HDR_LEN = HDR.size                        # 16
MAX_REQ_PAYLOAD = 1024
MAX_RESP_PAYLOAD = 65536

F_RESPONSE, F_EVENT, F_CACHED = 1, 2, 4

# commands (§5)
PING, GET_INFO, GET_STATUS, GET_LINK_STATS = 0x0001, 0x0002, 0x0003, 0x0004
GET_CHANNEL, SET_CHANNEL, GET_TIMEBASE, SET_TIMEBASE, GET_TRIGGER, SET_TRIGGER = range(0x0100, 0x0106)
SET_ACQ, WAIT_CAPTURE = 0x0200, 0x0201
GET_GEN, SET_GEN, SET_GEN_ARB, GEN_KEY = 0x0300, 0x0301, 0x0302, 0x0303
SNAPSHOT, READ_SNAPSHOT, READ_MEAS = 0x0400, 0x0401, 0x0402
TOUCH = 0x0410
SAVE_FILE, PRESET = 0x0420, 0x0421
MEM_READ, MEM_WRITE, NOR_READ = 0x0F10, 0x0F11, 0x0F12
FILE_LIST, FILE_READ, FILE_WRITE, FILE_DELETE, MKDIR, FILE_CRC, FILE_RENAME = range(0x0500, 0x0507)   # files.c (23 L8)
APP_LIST, APP_START, REBOOT, USB_MODE = 0x0510, 0x0511, 0x0512, 0x0513
BATTERY = 0x0514                                   # launcher 8: u8 level 0…10, u8 fresh, u16 mV, u32 measurement number
DECODE_PROTOS, DECODE_SET, DECODE_GET, DECODE_EVENTS, DECODE_VALUES, DECODE_CHIPS = 0x0600, 0x0601, 0x0602, 0x0603, 0x0604, 0x0605
IR_SEND, OOK_SEND = 0x0606, 0x0607                                                                     # decview.c: IR frame via the generator (Send)
LCR_GET, LCR_SET, LCR_JOB, LCR_DATA, LCR_CAL_SET = 0x0700, 0x0701, 0x0702, 0x0703, 0x0704                                                   # lcrview.c (29 L2)                 # decview.c (28 UI5)                                                # launcher, files.c

CMD_NAMES = {v: k for k, v in list(globals().items()) if k.isupper() and isinstance(v, int) and k not in (
    'PROTO_MAJOR', 'PROTO_MINOR', 'HDR_LEN', 'MAX_REQ_PAYLOAD', 'MAX_RESP_PAYLOAD', 'F_RESPONSE', 'F_EVENT', 'F_CACHED')}

# statuses (§4)
OK, E_BAD_CRC, E_BAD_LEN, E_UNKNOWN_CMD, E_BAD_ARG, E_UNSUPPORTED = 0, 1, 2, 3, 4, 5
E_BUSY, E_STATE, E_VERSION, E_OVERFLOW, E_RANGE, E_INTERNAL = 7, 8, 11, 12, 13, 255
STATUS_NAMES = {0: 'OK', 1: 'E_BAD_CRC', 2: 'E_BAD_LEN', 3: 'E_UNKNOWN_CMD', 4: 'E_BAD_ARG', 5: 'E_UNSUPPORTED',
                7: 'E_BUSY', 8: 'E_STATE', 11: 'E_VERSION', 12: 'E_OVERFLOW', 13: 'E_RANGE', 255: 'E_INTERNAL'}

# caps (§5.5)
CAP_MEM_READ, CAP_MEM_WRITE, CAP_SNAP_SCREEN, CAP_SNAP_WAVE, CAP_SNAP_TRACE, CAP_MEAS, CAP_TOUCH, CAP_ACQ, \
    CAP_CHANNEL, CAP_TIMEBASE, CAP_TRIGGER, CAP_GEN, CAP_SNAP_SPECTRUM, CAP_SNAP_FRA, CAP_FILES = (1 << i for i in range(15))
CAP_NAMES = ['mem_read', 'mem_write', 'snap_screen', 'snap_wave', 'snap_trace', 'meas', 'touch', 'acq',
             'channel', 'timebase', 'trigger', 'gen', 'snap_spectrum', 'snap_fra', 'files', 'nor_read', 'disk', 'launcher']
CAP_NOR_READ = 1 << 15
BURST = 0x0F23                                      # fast capture (burst.c), not in all apps
CAP_DISK, CAP_LAUNCHER = 1 << 16, 1 << 17          # files on disk + REBOOT; launcher menu (APP_LIST/APP_START)
NOR_SIZE = 0x200000

SNAP_SCREEN, SNAP_WAVE, SNAP_TRACE, SNAP_SPECTRUM, SNAP_FRA = 1, 2, 3, 4, 5
ACQ_RUN, ACQ_STOP, ACQ_SINGLE, ACQ_AUTOSET = 1, 2, 3, 4
TOUCH_TAP, TOUCH_PRESS, TOUCH_RELEASE = 1, 2, 3

SCREEN_W, SCREEN_H, SCREEN_STRIDE = 1022, 600, 0x7fc
DRAM_LO, DRAM_HI = 0x40000000, 0x44000000


def crc16(b):
    return binascii.crc_hqx(b, 0xFFFF)


SUPPORTED_MAJORS = (1, 2)                  # 2 — bare app with protocol v2 (docs/45 §0.1): the frame is the same


def encode(cmd, seq, payload=b'', flags=0, status=0, ver=PROTO_MAJOR):
    h = HDR.pack(MAGIC, ver, flags, cmd, seq, status, len(payload), 0)[:14]
    h += struct.pack('<H', crc16(h))
    return h + payload + (struct.pack('<I', zlib.crc32(payload)) if payload else b'')


@dataclass
class Frame:
    ver: int
    flags: int
    cmd: int
    seq: int
    status: int
    payload: bytes
    crc_ok: bool = True     # False — header intact, payload corrupted


class Parser:
    """Streaming parser: feed(bytes) → list of Frame. A bad hdr_crc skips one byte (resynchronization).
    A frame with len > max_payload is returned without payload (crc_ok=False, payload=None), so that E_BAD_LEN can be answered."""

    def __init__(self, max_payload=MAX_RESP_PAYLOAD, ascii_max=128):
        self.buf = bytearray()
        self.max_payload = max_payload
        self.ascii_max = ascii_max   # the device accepts strings ≤ 32 (§2.2), the host — longer replies
        self.bad_hdr = 0
        self.ascii = []          # ASCII probe strings (§2.2)

    def reset(self):
        self.buf.clear()

    def feed(self, data):
        self.buf += data
        out = []
        while True:
            b = self.buf
            if not b:
                break
            if b[0] == 0x23:                  # '#': ASCII probe, printable characters only up to \r/\n
                for i, c in enumerate(b[:self.ascii_max + 1]):
                    if c in (10, 13):
                        self.ascii.append(bytes(b[:i]).decode('ascii'))
                        del b[:i + 1]
                        break
                    if not 0x20 <= c < 0x7f:
                        del b[:1]
                        break
                else:
                    if len(b) <= self.ascii_max:
                        break
                    del b[:1]
                continue
            i = b.find(MAGIC)
            j = b.find(b'#')
            if 0 <= j < i or i < 0 <= j:
                del b[:j]
                continue
            if i < 0:
                del b[:len(b) - 1 if b[-1] == MAGIC[0] else len(b)]
                break
            if i:
                del b[:i]
            if len(b) < HDR_LEN:
                break
            _, ver, flags, cmd, seq, status, ln, hc = HDR.unpack_from(b)
            if crc16(bytes(b[:14])) != hc:
                self.bad_hdr += 1
                del b[:1]
                continue
            if ln > self.max_payload:
                del b[:HDR_LEN]
                out.append(Frame(ver, flags, cmd, seq, status, None, False))
                continue
            need = HDR_LEN + ln + (4 if ln else 0)
            if len(b) < need:
                break
            p = bytes(b[HDR_LEN:HDR_LEN + ln])
            ok = not ln or struct.unpack_from('<I', b, HDR_LEN + ln)[0] == zlib.crc32(p)
            del b[:need]
            out.append(Frame(ver, flags, cmd, seq, status, p, ok))
        return out


def error_payload(detail=0, text=''):
    return struct.pack('<H', detail) + text.encode('ascii', 'replace')[:64]


# ---- payload structures: fields are only ever appended at the end (§5) ----

class Struct:
    """Base class: FMT is the struct format (LE), dataclass fields in the same order.
    unpack accepts a longer payload (the tail is ignored) and pads a short one with zeros."""
    FMT = ''

    @classmethod
    def size(cls):
        return struct.calcsize(cls.FMT)

    @classmethod
    def unpack(cls, b):
        n = cls.size()
        b = bytes(b[:n]).ljust(n, b'\0')
        return cls(*struct.unpack(cls.FMT, b))

    def pack(self):
        vals = [getattr(self, f.name) for f in fields(self)]
        return struct.pack(self.FMT, *[v.encode()[:16] if isinstance(v, str) else v for v in vals])


@dataclass
class Info(Struct):
    FMT = '<BBHII I16sII HHHBB IIII'
    proto_major: int = PROTO_MAJOR
    proto_minor: int = PROTO_MINOR
    max_req_payload: int = MAX_REQ_PAYLOAD
    max_resp_payload: int = MAX_RESP_PAYLOAD
    caps: int = 0
    plugin_version: int = 0
    plugin_build: bytes = b''
    fw_tag: int = 0x20250619
    fw_check: int = 0
    screen_w: int = SCREEN_W
    screen_h: int = SCREEN_H
    screen_stride: int = SCREEN_STRIDE
    screen_format: int = 1
    channels: int = 2
    plugin_base: int = 0x43100000
    plugin_size: int = 0
    snap_base: int = 0
    snap_size: int = 0

    def caps_names(self):
        return [n for i, n in enumerate(CAP_NAMES) if self.caps >> i & 1]


@dataclass
class Status(Struct):
    FMT = '<III BBBBBBBB IIQ B3x'
    frame: int = 0
    settings_seq: int = 0
    capture_seq: int = 0
    run_state: int = 0
    trig_mode: int = 0
    mode: int = 0
    busy: int = 0
    battery: int = 0
    usb_type: int = 2
    touch_queue: int = 0
    viewing_file: int = 0
    ch_enabled: int = 0
    n: int = 0
    srate_mSa: int = 0
    timebase_idx: int = 0


@dataclass
class StatusV2(Struct):
    """GET_STATUS of protocol 2 (bare app, docs/45 appendix "GET_STATUS v2"): 40 B, followed by SID and launcher info."""
    FMT = '<III BBBBBBH I BBH Q H h'
    frame: int = 0                 # ms / 20
    settings_seq: int = 0
    capture_seq: int = 0           # +1 for each completed P1 / CAPTURE frame
    run_state: int = 1             # 0 something is running, 1 stop
    batt_code: int = 0             # mean LRADC code (6 bits, ~33 mV/code), docs/64
    mode: int = 255                # there are no stock firmware modes
    busy_modes: int = 0            # bit 0 P1, 1 P2, 2 P3 stream, 3 P4
    battery: int = 0               # 0…10 by charge %, with 60 s hysteresis (docs/64)
    batt_guard: int = 0            # 0 normal, 1 low (2/10), 2 streams stopped (1/10)
    batt_mv: int = 0               # mV under load (smoothed); 0 — not measured yet
    ch_enabled: int = 0            # bit 0 CH1, bit 1 CH2
    batt_pct: int = 255            # charge % from the Li-ion curve; 255 — none
    batt_flags: int = 0            # 1 QC charging, 2 on a PC (NOT charging), 4 load correction, 8 "empty" by the floor, 16 R learned
    batt_minutes: int = 0xFFFF     # minutes left at the current rate; 0xFFFF — unknown
    srate_mSa: int = 0             # MSa/s
    batt_mv_comp: int = 0          # mV corrected for load (≈ open-circuit voltage)
    esp_temp_x10: int = -0x8000    # °C × 10 (ESP ≥ 0.13.3); −32768 — none


@dataclass
class Snapshot(Struct):
    FMT = '<IIIB3x'
    snap_id: int = 0
    total_size: int = 0
    frame: int = 0
    kind: int = 0


@dataclass
class TraceChannel(Struct):
    FMT = '<BBBBiBx'
    vdiv_idx: int = 0
    probe: int = 0
    coupling: int = 0
    bw: int = 0
    pos_px: int = 0
    fft: int = 0


@dataclass
class TraceHeader(Struct):
    FMT = '<IIQBBBBhBBI'
    n: int = 0
    ch_mask: int = 0
    srate_mSa: int = 0
    timebase_idx: int = 0
    trig_mode: int = 0
    trig_edge: int = 0
    trig_source: int = 0
    trig_level_px: int = 0
    run_state: int = 0
    segments: int = 0
    frame: int = 0
    # followed by 2 × TraceChannel (TRACE_HDR_LEN in total)


TRACE_HDR_LEN = TraceHeader.size() + 2 * TraceChannel.size()     # 48


@dataclass
class Channel(Struct):
    FMT = '<BBBBBBHiI'
    enabled: int = 0
    vdiv_idx: int = 0
    coupling: int = 0
    probe: int = 0
    bw: int = 0
    fft: int = 0
    _res: int = 0
    pos_px: int = 0
    vdiv_uV: int = 0


CH_ENABLED, CH_VDIV, CH_COUPLING, CH_PROBE, CH_BW, CH_FFT, CH_POS = (1 << i for i in range(7))


@dataclass
class Timebase(Struct):
    FMT = '<B3xQI'
    idx: int = 0
    srate_mSa: int = 0
    n: int = 0


@dataclass
class Trigger(Struct):
    FMT = '<BBBBhBx'
    mode: int = 0
    edge: int = 0
    source: int = 0
    hf_reject: int = 0
    level_px: int = 0
    flags: int = 0


TRIG_MODE, TRIG_EDGE, TRIG_SOURCE, TRIG_HF, TRIG_LEVEL = (1 << i for i in range(5))
TRIG_FLAG_50PCT = 1


@dataclass
class Gen(Struct):
    FMT = '<BBHIiiI'
    wave: int = 0
    enabled: int = 0
    _res: int = 0
    freq_hz: int = 0
    ampl_mV: int = 0
    offset_mV: int = 0
    duty_permille: int = 0


GEN_WAVE, GEN_ENABLED, GEN_FREQ, GEN_AMPL, GEN_OFFSET, GEN_DUTY = (1 << i for i in range(6))

LINK_STATS = ['rx_bytes', 'rx_overflow', 'bad_hdr', 'bad_crc', 'frames_ok', 'dup_hits', 'tx_bytes', 'tx_timeouts',
              'resync_drops', 'usb_reinit']

# device tables (✅ 12 §, tools/dpos_wav.py)
VDIV_UV = [20000000, 10000000, 5000000, 2000000, 1000000, 500000, 200000, 100000, 50000, 20000, 10000, 5000, 2000]
PROBE_MUL = [1, 10, 100]
TB_MIN, TB_MAX = 12, 42


def tb_seconds(idx):
    """Seconds per division by timebase index (12 = 5 ns … 42 = 50 s)."""
    j = idx - TB_MIN
    return [5, 10, 20][j % 3] * 10 ** (j // 3) * 1e-9
