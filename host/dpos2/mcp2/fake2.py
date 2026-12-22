"""Fake device with GET_CAPS (for checking MCP v2 without the device): dpos2.fake_device + capability description, CH_SET,
TB_SET, TRIG_SET, GET_CAL with a scale, GET_STATUS with byte 17 (battery protection). Formats — README.md draft."""
import json
import os
import struct
import time
import zlib

from dposlib import proto as P

from .. import proto2 as P2
from ..fake_device import FakeDevice

CAPS = json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'caps_core_sample.json')))
CAPS['modes']['P3'].update(sources=['pattern', 'buffer', 'synth'], codecs=['raw', 'rice'])   # fake stream: no CSI


def make_cal():
    """C3 calibration file: CH1 scale at 1 V/div (vdiv_idx 4): 28 codes per volt, zero 128 at PWM 2048."""
    from .. import calfile as CF
    f = CF.CalFile('00112233445566778899aabbccddeeff', 0xC2DA, created=1)
    f.add(CF.T_SCALE, dict(channel=0, rows=[dict(vdiv_idx=4, pwm=2048, codes_per_volt=28.0, zero=128.0, probe_used=1)]))
    return f.to_bytes()


CAL_BYTES = make_cal()


class FakeDevice2(FakeDevice):
    def __init__(self, *a, caps=CAPS, battery=7, guard=0, **kw):
        super().__init__(*a, **kw)
        self.caps, self.battery, self.guard = caps, battery, guard
        self.seq = 0
        self.ch = {}
        self.cal = CAL_BYTES
        self.clients = []
        self.ev_no = 0
        self._batt_sent = None

    def _client(self, c):                                 # as FakeDevice._client + sockets for events
        self.clients.append(c)
        try:
            super()._client(c)
        finally:
            if c in self.clients:
                self.clients.remove(c)

    def emit(self, code, payload=b''):
        """Event frame (docs/45 §0.5, fw/core/events.h): u32 ms, u32 number, event fields."""
        pl = struct.pack('<II', int(time.monotonic() * 1000) & 0xFFFFFFFF, self.ev_no) + payload
        self.ev_no += 1
        h = P.HDR.pack(P.MAGIC, 2, P.F_EVENT, code, 0, 0, len(pl), 0)[:14]
        fr = h + struct.pack('<H', P.crc16(h)) + pl + struct.pack('<I', zlib.crc32(pl))
        for c in list(self.clients):
            try:
                c.sendall(fr)
            except OSError:
                pass

    def _handle(self, f):
        p = f.payload or b''
        if (self.battery, self.guard) != self._batt_sent and self._batt_sent is not None:
            self.emit(0x0E06, bytes([self.battery, self.guard]))          # battery changed
        self._batt_sent = (self.battery, self.guard)
        if f.cmd == P2.GET_CAPS:
            if self.caps is None:
                return P.E_UNKNOWN_CMD, b''
            return P.OK, json.dumps(self.caps).encode()
        if f.cmd == P2.GET_CAL:                            # as fw/core/cal.c cal_get
            off, mx = struct.unpack_from('<II', p) if len(p) >= 8 else (0, 1 << 30)
            if self.cal is None:
                return P.OK, struct.pack('<BBHIIII', 0, 0, 64, 0, 0, off, 0)
            crc = struct.unpack_from('<I', self.cal, 60)[0]
            d = self.cal[off:off + min(mx, 1000)]
            return P.OK, struct.pack('<BBHIIII', 1, 1, 64, crc, len(self.cal), off, len(d)) + d
        if f.cmd == 0x0F50 and self.caps:                  # FPGA_ARM: admission by USERCODE (as fpga_cmds.c)
            uc = struct.unpack_from('<I', p)[0] if len(p) >= 4 else 0
            self.armed_with = uc
            if self.caps.get('fpga') is not None:
                self.caps = dict(self.caps, fpga=dict(self.caps['fpga'], armed=bool(uc), usercode='0x%04X' % (uc & 0xFFFF)))
            return P.OK, struct.pack('<II', 1 if uc else 0, 3) + bytes(8)
        if f.cmd == 0x0105 and self.caps:                  # SETTINGS_GET (analog_describe)
            chs = [dict(on=c['on'], vdiv_idx=c['vdiv'], probe=c['probe'], duty=c['duty'])
                   for c in (self.ch.get(i, dict(on=1, vdiv=4, probe=1, duty=2048)) for i in range(2))]
            return P.OK, json.dumps(dict(rate_ksps=950000, chmode=0, channels=chs, settings_seq=self.seq)).encode()
        if f.cmd == P.GET_STATUS:
            st = bytearray(40)
            st[12], st[14], st[16], st[17] = 1, 255, self.battery, self.guard
            return P.OK, bytes(st)
        if f.cmd == 0x0100 and self.caps:                  # CH_SET as fw/core/cmds_v2.c
            if len(p) not in (20, 24):
                return P.E_BAD_LEN, b''
            if len(p) == 24 and struct.unpack_from('<I', p, 20)[0] != self.seq:
                return 14, P.error_payload(0, 'settings_seq')
            ch, mask, on, vdiv, probe, ac, bw, _, off, duty, _uv = struct.unpack_from('<BBBBBBBBiIi', p)
            c = self.ch.setdefault(ch, dict(on=1, vdiv=4, probe=1, ac=0, bw=0, offset=0, duty=2048))
            for bit, k, v in ((1, 'on', on), (2, 'vdiv', vdiv), (4, 'probe', probe), (8, 'ac', ac), (16, 'bw', bw),
                              (32, 'offset', off), (64, 'duty', duty)):
                if mask & bit:
                    c[k] = v
            self.seq += 1
            return P.OK, struct.pack('<8BIiIIi', ch, c['on'], c['vdiv'], c['probe'], c['ac'], c['bw'], c['bw'], 0,
                                     c['duty'], c['offset'], self.seq, 0, 0)
        if f.cmd == 0x0110 and self.caps:                  # TB_SET
            if len(p) not in (12, 16):
                return P.E_BAD_LEN, b''
            rate = struct.unpack_from('<I', p)[0]
            if p[7]:                                       # byte 7 reserved = 0 (the above_1g flag was removed, fw/core/analog_rate.h)
                return P.E_BAD_ARG, b''
            if rate and not 800000 <= rate <= 1000000:
                return P.E_RANGE, b''
            rate = rate or 950000
            return P.OK, struct.pack('<IIBBHI', rate, rate * 100, 0 if p[4] == 255 else p[4], 0, 0,
                                     self.seq)
        return super()._handle(f)


# =========================================================================================================
# P-10 Z2: the C1TEST test app (FAST design): GET_CAPS of the real device (caps_c1test_sample.json — the P-9v3 reply),
# DESIGN_GET/LIST/SWITCH (Ch-034), SERIES_* (Ch-036), TRIG_SET/TRIG_GET (Ch-037), CH_GET, TB_SET/TB_GET in the C1TEST layout.
# TRIG_SET/TRIG_GET are not yet in the real C1TEST GET_CAPS (Z1 writes them): here the description per Ch-037 §6 — until checked against the device reply 🟡.
# =========================================================================================================
import copy                                                  # noqa: E402

import numpy as np                                           # noqa: E402

from ..frame_header import FLAG_LOCKLOST, FLAG_MISSED, FLAG_OVERFLOW, Header, FRAME_FAST   # noqa: E402
from ..fake_device import FakeStream                         # noqa: E402

CAPS_C1TEST = json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'caps_c1test_sample.json')))
KIND_NAMES = ['?', 'BASE', 'FAST', 'STREAM', 'MID', 'GENERATOR']
EDGE_AT = 3                                                  # rising edge at sample 3 of the event word (60 → 200 across level 128)


def caps_for_kind(kind, base=CAPS_C1TEST):
    """C1TEST GET_CAPS (the real Z1 reply, getcaps_p10.json) for the running design `kind`: 2 FAST — as on the device; another one — series
    and trigger unavailable, the reason and the required design in `modes`."""
    c = copy.deepcopy(base)
    c['design']['kind'], c['design']['kind_name'] = kind, KIND_NAMES[kind]
    if kind != 2:
        c['modes']['series'] = dict(available=False, reason='the running design is %s: no frame series' % KIND_NAMES[kind],
                                    need_design='FAST', detail=0x0202)
    return c


def reply_of(caps, name):
    return caps['commands'][name]['reply']


def pack_fields(fields, values):
    """dict name → number per the field description; unnamed ones — 0."""
    out = b''
    for f in fields:
        out += struct.pack('<' + {'u8': 'B', 'u16': 'H', 'u32': 'I', 'u64': 'Q', 'i32': 'i'}[f['type']],
                           int(values.get(f['name'], 0)))
    return out


class SeriesStream(FakeStream):
    """Series stream over Wi-Fi: description, frames (kind 5 + continuation as kind 0), end; ring/resend/interference — as FakeStream."""

    def __init__(self, dev, sid, blocks, **kw):
        super().__init__(dev, sid, P2.SRC_BUFFER, 0, 0, 0, **kw)
        self.pre_blocks = blocks

    def run(self):
        for kind, first, ns, payload in self.pre_blocks:
            self._block(kind, first, ns, payload)
        if self.held is not None:
            self._send(self.held)
            self.held = None
        self.state = 3


class FakeC1Test(FakeDevice2):
    """Fake C1TEST. Overrides for tests: design_kind (1…5), switch ('loader' — E_UNSUPPORTED 0x0100 as the device; 'ok' — switches),
    series_hooks — {frame index: {'flags': flags, 'bad_header': 1, 'skip': skipped numbers, 'fifo': 1}}, extra_tail — extra bytes
    at the end of SERIES_* replies, signal(i, n) — a custom frame."""

    def __init__(self, *a, design_kind=2, switch='loader', series_hooks=None, extra_tail=0, **kw):
        super().__init__(*a, caps=caps_for_kind(design_kind), **kw)
        self.kind, self.switch, self.hooks, self.extra_tail = design_kind, switch, dict(series_hooks or {}), extra_tail
        self.switches = []
        self.ser = None
        self.ser_id = 0
        self.ksps = 950000
        self.ch = {0: dict(on=1, vdiv=4, probe=1, ac=0, bw=0, offset=0, duty=2048)}
        self.signal = None
        self.trig = dict(slope=0, level=128, hyst=2, unit=0, applied=0)
        import threading
        self._tl = threading.local()
        self.admitted = {}                                   # connection → design admission: as in the app, it lives within the client
        self.gen_on = False
        self.admit_per_client = True
        self.usb_mode = 0
        self.signal_vdiv = 7                                 # V/div at which the generator signal is "on scale" (100 mV/div)
        self.input_snapshot = True                           # False — old app: series description without input
        self.live_check = False                              # True: the series "runs" only while the generator is on and CH1 is not in the coarsest range

    def _client(self, c):                                    # new connection: admission cleared, generator off if there is no series
        self._tl.conn = id(c)
        self.admitted[id(c)] = False
        self.client_reset()
        super()._client(c)

    def client_reset(self):
        """New client or client leaving (fpga_cmds_reset): without a series — generator off and the CH1 relays in the coarsest range (fpga_gen_safe, chan.c)."""
        if not (self.ser and self.ser.get('busy')):
            self.gen_on = False
            self.ch.setdefault(0, dict(on=1, vdiv=4, probe=1, ac=0, bw=0, offset=0, duty=2048))['vdiv'] = 0

    # ---- series frames
    def frame(self, i):
        s = self.ser
        n = (s['pre_w'] + s['post_w'] + 1) * 16
        h = self.hooks.get(i, {})
        x = np.full(n, 60, np.int32)
        x[s['pre_w'] * 16 + EDGE_AT:] = 200
        x = (x + (np.arange(n) * 7 + i) % 3).astype(np.uint8)
        if self.signal:
            x = np.asarray(self.signal(i, n), np.uint8)
        no = (s['no0'] + i + sum(self.hooks.get(j, {}).get('skip', 0) for j in range(i + 1))) & 0xFFFF
        hd = bytearray(Header(FRAME_FAST, h.get('flags', 0), no, s['stamp0'] + i * s['period_w'], EDGE_AT, 0,
                              s['pre_w']).to_bytes())
        if h.get('bad_header'):
            hd[15] ^= 0x5A
        return bytes(hd), x.tobytes()

    def series_blocks(self, first, count, mtu=1428):
        """[(kind, first sample, samples, data)]: description, frames (kind 5 [+ kind 0 ≤ mtu]), end. mtu 0 — a frame as one block (USB)."""
        s = self.ser
        count = count or (s['count'] - first)
        desc = dict(v=1, stream=1, source='series', bits=8, codec='raw', sample_rate=self.ksps * 1000, series=dict(
            id=self.ser_id, sample_rate_ksps=self.ksps, frame_bits=8, channels=1, pre=s['pre_w'] * 16, post=s['post_w'] * 16,
            pre_words=s['pre_w'], post_words=s['post_w'], frame_samples=(s['pre_w'] + s['post_w'] + 1) * 16, event_mode=1,
            ring=False, measure=False, frames=s['count'], first=first, count=count, missed_triggers=0, header_bytes=16,
            design=dict(kind='FAST', build='0xF2FA')))
        regs = bytearray(128)                                # 0x0400…0x047F as at arming: event on, rising edge, level 128, hysteresis 2, position thresholds
        regs[0], regs[0x11], regs[0x14], regs[0x16], regs[0x50] = 1, 0, 128, 2, 5
        for k in range(16):
            regs[0x60 + 2 * k] = 128 if k < 8 else 126
        desc['series']['regs'] = {'0400': bytes(regs).hex(), '0A30': struct.pack('<H', s.get('pause', 32)).hex()}
        desc['series']['frame_pause_sclk'] = s.get('pause', 32)
        if self.input_snapshot and s.get('input'):
            desc['series']['input'] = dict(ch1=s['input'])
        out = [(1, 0, 0, json.dumps(desc).encode())]
        cnt = dict(bit3=0, bit4=0, bit6=0, bad_header=0)
        for i in range(first, first + count):
            hd, x = self.frame(i)
            h = self.hooks.get(i, {})
            cnt['bit3'] += bool(h.get('flags', 0) & FLAG_MISSED)
            cnt['bit4'] += bool(h.get('flags', 0) & FLAG_LOCKLOST)
            cnt['bit6'] += bool(h.get('flags', 0) & FLAG_OVERFLOW)
            cnt['bad_header'] += bool(h.get('bad_header'))
            if h.get('skip'):
                out.append((3, 0, 0, struct.pack('<4I', 6, h['skip'], 0, 0)))
            if h.get('fifo'):
                out.append((4, 0, 0, struct.pack('<4I', 0x103, 0, i, 0)))
            ts = int.from_bytes(hd[6:11], 'little') * 16
            first_n = len(x) if not mtu else mtu - 16
            out.append((5, ts, min(first_n, len(x)), hd + x[:first_n]))
            for o in range(first_n, len(x), mtu or len(x)):
                out.append((0, ts + o, len(x[o:o + mtu]), x[o:o + mtu]))
        out.append((2, 0, 0, json.dumps(dict(v=1, end=True, series=dict(
            id=self.ser_id, result='ok', frames_sent=count, doubtful=0, gaps=0, stop_reason='count', **cnt))).encode()))
        return out

    def _tail(self, b):
        return b + (b'\xAA' * self.extra_tail)

    def _input(self):
        """CH1 input snapshot at arming (Ch-037 §8): index and mV/div, probe, coupling, bandwidth, PWM, settings_seq."""
        c = self.ch.get(0, dict(vdiv=4, probe=1, ac=0, bw=0, duty=2048))
        mv = [f for f in self.caps['commands']['CH_SET']['params'] if f['name'] == 'vdiv_mV'][0]['index_of']
        return dict(vdiv_idx=c['vdiv'], vdiv_mV=mv[c['vdiv']], probe=c['probe'], coupling='ac' if c['ac'] else 'dc',
                    bw_MHz=[350, 150, 20][c['bw']], duty=c['duty'], settings_seq=self.seq)

    def _live(self):
        """Triggers happen only if CH1 has a signal (generator on) and V/div is not the coarsest (the signal is not "at zero")."""
        return self.gen_on and self.ch.get(0, {}).get('vdiv', 0) == self.signal_vdiv

    def _stat(self, state=3):
        s = self.ser
        if s and state == 3 and not s.get('live', True):
            return self._tail(pack_fields(reply_of(self.caps, 'SERIES_STAT'), dict(id=self.ser_id, state=1, rate_ksps=self.ksps)))
        v = dict(id=self.ser_id, state=state if s else 0, stop_reason=(1 if state == 3 else 2) if s else 0,
                 ready=s['count'] if s else 0, accepted=s['count'] if s else 0, rate_ksps=self.ksps)
        if s:
            v.update(ts_first=s['stamp0'], ts_last=s['stamp0'] + (s['count'] - 1) * s['period_w'])
            for i in range(s['count']):
                h = self.hooks.get(i, {})
                v['bit3'] = v.get('bit3', 0) + bool(h.get('flags', 0) & FLAG_MISSED)
                v['bit4'] = v.get('bit4', 0) + bool(h.get('flags', 0) & FLAG_LOCKLOST)
                v['bit6'] = v.get('bit6', 0) + bool(h.get('flags', 0) & FLAG_OVERFLOW)
                v['bad_header'] = v.get('bad_header', 0) + bool(h.get('bad_header'))
        if s and s.get('input') and self.input_snapshot:
            i = s['input']
            v.update(ch1_vdiv_mV=i['vdiv_idx'], _ch1_mv16=i['vdiv_mV'], ch1_probe=i['probe'], ch1_duty=i['duty'], ch1_settings_seq=i['settings_seq'], input_valid=1)
        return self._tail(pack_fields(reply_of(self.caps, 'SERIES_STAT'), v))

    def _trig_out(self):
        t = self.trig
        return pack_fields(reply_of(self.caps, 'TRIG_GET'), dict(
            unit=t['unit'], a_slope=t['slope'], a_level=t['level'] * 256, a_hyst=t['hyst'] * 256, level_code_q8=t['level'] * 256,
            settings_seq=self.seq, applied=t['applied'], level_code=t['level'], hyst_code=t['hyst'], reg_0411=t['slope'] << 1))

    def _handle(self, f):
        p = f.payload or b''
        cmd = f.cmd
        rep = lambda n: reply_of(self.caps, n)                # noqa: E731 — reply fields are taken from GET_CAPS, as on the PC
        conn = getattr(self._tl, 'conn', None)                 # None — a call from the stand-in USB (FakeUsb): admitted
        ok_conn = conn is None or self.admitted.get(conn, False)
        if cmd == 0x0513:                                      # USB_MODE: 1 — enable USB mode, 0 — disable
            self.usb_mode = p[0] if p else 0
            return P.OK, b''
        if cmd == 0x0F50:                                      # FPGA_ARM: u32 build → admission in this connection
            if len(p) != 4 or struct.unpack_from('<I', p)[0] != 0xF2FA:
                return P.E_BAD_ARG, P.error_payload(0, 'usercode')
            if conn is not None:
                self.admitted[conn] = True
            return P.OK, struct.pack('<II', 1, 3) + bytes(8)
        if cmd == 0x0010 and conn is not None and self.kind == 2:       # GET_CAPS: design.admitted — for this connection
            c = copy.deepcopy(self.caps)
            c['design']['admitted'] = ok_conn
            return P.OK, json.dumps(c).encode()
        if cmd in (0x0100, 0x0101, 0x0105, 0x0110, 0x0120, 0x0123, 0x0240, 0x0241, 0x0242, 0x0243, 0x0244, 0x0F5D, 0x0F5B) and not ok_conn and self.kind == 2:
            return P.E_STATE, P.error_payload(0, 'no family design admitted: FPGA_ARM first')
        if cmd == 0x0F5D:                                      # GEN_SINE: CLK1, K
            self.gen_on = True
            return P.OK, bytes([1]) + struct.pack('<II', 5_000_000, 2048) + bytes(8)
        if cmd == 0x0F5B:
            self.gen_on = False
            return P.OK, b''
        if cmd in (0x0120, 0x0123, 0x0240, 0x0241, 0x0242, 0x0243, 0x0244) and self.kind != 2:
            return P.E_UNSUPPORTED, P.error_payload(0x0200 + 2, 'need design FAST: the series needs it; DESIGN_SWITCH changes it')
        if cmd == 0x0120:                                    # TRIG_SET (Ch-037 §2): 64 or 68 bytes
            if len(p) not in (64, 68):
                return P.E_BAD_LEN, b''
            if p[0] or p[4] or p[5] or p[32] or p[33] or p[34] > 2 or p[3] > 1:
                return P.E_BAD_ARG, P.error_payload(0, 'FAST: mode 0, edge, CH1, slope 0..2, unit 0/1')
            lvl = struct.unpack_from('<i', p, 40)[0]
            hy = struct.unpack_from('<I', p, 48)[0]
            if not 0 <= lvl <= 65280 or hy > 65280:
                return 13, P.error_payload(0, 'level 0..65280 (codes x256)')
            if len(p) == 68 and struct.unpack_from('<I', p, 64)[0] != self.seq:
                return 14, P.error_payload(0, 'settings_seq')
            if self.ser and self.ser.get('busy'):
                return P.E_BUSY, P.error_payload(0, 'series running: SERIES_STOP first')
            self.trig = dict(slope=p[34], level=(lvl + 128) >> 8, hyst=(hy + 128) >> 8, unit=p[3], applied=1)
            return P.OK, self._trig_out()
        if cmd == 0x0123:
            return (P.OK, self._trig_out()) if not p else (P.E_BAD_LEN, b'')
        if cmd == 0x0040:                                    # DESIGN_GET (Ch-034 §2)
            tbl = bytes.fromhex('010201641D01000C01010B010100007D')
            rec = struct.pack('<BBHIII', 0, 0, 0, 0, 0, 0)
            return P.OK, (struct.pack('<BBBBI', 2, self.kind, 0x10, 1, 0xF2FA) + tbl + b'\x53\x01' +
                          struct.pack('<H', len(self.switches)) + rec + rec + struct.pack('<I', self.ksps))
        if cmd == 0x0041:                                    # DESIGN_LIST: one design, source 3
            rec = struct.pack('<BBHIII', self.kind, 0x01, 0, 0xF2FA, 0, 0) + KIND_NAMES[self.kind].encode().ljust(12, b'\0') + bytes(4)
            return P.OK, bytes([1, 32, 3, 0]) + rec
        if cmd == 0x0042:                                    # DESIGN_SWITCH (Ch-034 §4)
            if len(p) != 8:
                return P.E_BAD_LEN, b''
            if self.switch == 'loader':
                return P.E_UNSUPPORTED, P.error_payload(0x0100, 'switching: power off, then choose the design in the loader menu')
            if p[1] != 0xA5 or not 1 <= p[0] <= 5:
                return P.E_BAD_ARG, P.error_payload(0, 'kind 1..5, consent 0xA5')
            self.switches.append(p[0])
            self.kind, self.caps = p[0], caps_for_kind(p[0])
            return P.OK, b''
        if cmd == 0x0101:                                    # CH_GET: u8 ch → 28 bytes, as the CH_SET reply
            ch = p[0] if p else 0
            c = self.ch.setdefault(ch, dict(on=1, vdiv=4, probe=1, ac=0, bw=0, offset=0, duty=2048))
            return P.OK, struct.pack('<8BIiIIi', ch, c['on'], c['vdiv'], c['probe'], c['ac'], c['bw'], c['bw'], 0,
                                     c['duty'], c['offset'], self.seq, 0, 0)
        if cmd == 0x0110:                                    # TB_SET in the C1TEST layout (c1_cmds.c): 12 bytes
            if len(p) != 12:
                return P.E_BAD_LEN, b''
            if p[4] != 0xFF or p[5] or p[7]:
                return P.E_BAD_ARG, P.error_payload(0, 'test app: rate only')
            r = struct.unpack_from('<I', p)[0]
            if not 800000 <= r <= 1000000:
                return P.E_RANGE, P.error_payload(0, 'rate 800000..1000000')
            self.ksps = r
            return P.OK, self._tb()
        if cmd == 0x0111:
            return P.OK, self._tb()
        if cmd == 0x0240:                                    # SERIES_ARM (Ch-036 §2): 32 bytes
            if len(p) not in (32, 36):
                return P.E_BAD_LEN, b''
            n, pre, post, ev, fl, bits, rsv, aw, lim, hold, per = struct.unpack_from('<IIIBBBBIIII', p)
            pause = struct.unpack_from('<I', p, 32)[0] if len(p) == 36 else 32
            if not 32 <= pause <= 65535:
                return P.E_BAD_ARG, P.error_payload(0, 'frame_pause_sclk 32..65535')
            if self.ser and self.ser.get('busy'):
                return P.E_BUSY, P.error_payload(0, 'series running: SERIES_STOP first')
            if bits in (4, 6):
                return P.E_UNSUPPORTED, P.error_payload(0, 'frame bits 6/4: S1-O9')
            if ev in (9, 10):                                # Ch-037 §7 No. 2: the timer/generator source is absent in FAST — "design required" 0x0200
                return P.E_UNSUPPORTED, P.error_payload(0x0200, 'event source timer/generator: needs a design with 0x003C bit 1/2')
            if ev not in (1, 2, 4, 5, 9, 10) or rsv or not 1 <= n <= 4000 or bits not in (0, 8):
                return P.E_BAD_ARG, P.error_payload(0, 'N 1..4000, event 1,2,4,5,9,10')
            pw, qw = -(-pre // 16), -(-post // 16)
            if (pw + qw + 1) * 16 > 48640:
                return P.E_BAD_ARG, P.error_payload(0, 'max frame 3040 words')
            self.ser_id += 1
            self.ser = dict(count=n, pre_w=pw, post_w=qw, no0=7, stamp0=1000, period_w=4000, ev=ev, flags=fl, pause=pause,
                            live=self._live() if self.live_check else True, input=self._input())
            return P.OK, self._tail(pack_fields(rep('SERIES_ARM'), dict(
                id=self.ser_id, pre=pw * 16, post=qw * 16, frame_samples=(pw + qw + 1) * 16, fit=938, n=n,
                pre_words=pw, post_words=qw, lines=(pw + qw + 1 + 383) // 384, channels=1, frame_bits=8,
                frame_bytes=((pw + qw + 1 + 383) // 384) * 6144, auto_wait_us=aw, frame_pause_sclk=pause)))
        if cmd == 0x0241:
            return P.OK, self._stat()
        if cmd == 0x0243:
            st = self._stat(5)
            if p and p[0] & 1:
                self.ser = None
            return P.OK, st
        if cmd == 0x0244:                                    # SERIES_TABLE: 8 or 9 bytes
            if len(p) not in (8, 9):
                return P.E_BAD_LEN, b''
            if not self.ser:
                return P.E_BAD_ARG, P.error_payload(0, 'no such frames: ready 0')
            first, cnt = struct.unpack_from('<II', p)
            fl = p[8] if len(p) == 9 else 0
            cnt = min(cnt or 4095, self.ser['count'] - first, 4095)
            e = 16 + (4 if fl & 1 else 0) + (16 if fl & 2 else 0)
            out = struct.pack('<IIIHBB', self.ser_id, first, cnt, self.ser['count'] & 0xFFFF, e, 0)
            for i in range(first, first + cnt):
                out += self.frame(i)[0]
                if fl & 1:
                    out += bytes([1 if self.hooks.get(i, {}).get('bad_header') else 0, 0]) + struct.pack('<H', i)
                if fl & 2:
                    out += bytes(16)
            return P.OK, out
        if cmd == 0x0242:                                    # SERIES_READ: 12 bytes; transport 1 — UDP via ESP, 2 — EP1 (usb_on_cmd)
            if len(p) != 12:
                return P.E_BAD_LEN, b''
            if not self.ser:
                return P.E_STATE, P.error_payload(0, 'no series')
            sid, tr, _, first, cnt = struct.unpack('<BBHII', p)
            if first + cnt > self.ser['count']:
                return P.E_BAD_ARG, P.error_payload(0, 'no such frames: ready %d' % self.ser['count'])
            if tr == 1:
                st = SeriesStream(self, sid, self.series_blocks(first, cnt, 1428), **self.stream_kw)
                self.streams[sid] = st
                st.start()
            return P.OK, P2.pack_open_reply(sid, 8, 11397, 0)
        return super()._handle(f)

    def _tb(self):
        return pack_fields(reply_of(self.caps, 'TB_GET'), dict(rate_ksps=self.ksps, clk0_hz=self.ksps * 100, r0040=0x53, r0041=1))

    def usb_on_cmd(self, cmd, payload, status):
        """on_cmd for FakeUsb: after SERIES_READ with transport 2 — blocks on EP1, each padded to 512."""
        if cmd == 0x0242 and status == 0 and len(payload) == 12 and payload[1] == 2:
            sid, _, _, first, cnt = struct.unpack('<BBHII', payload)
            out = b''
            for q, (k, fs, ns, pl) in enumerate(self.series_blocks(first, cnt, 0)):
                b = P2.pack_block(sid, k, 0, 8, q, fs, ns, pl)
                out += b + bytes((-len(b)) % 512)
            return out
        return None
