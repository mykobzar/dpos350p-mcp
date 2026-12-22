"""DPOS-PC v1 client: request/response with seq, retries and the device duplicate cache (21_protocol §3)."""
import collections
import struct
import threading
import time
import zlib
from dataclasses import dataclass, field

import numpy as np

from . import proto as P
from .transport import open_transport


# stock firmware addresses for reading via MEM_READ (docs 13 §2.3, §3.1, §4.2; 11 §3.6)
MEAS_BASE, MEAS_LEN = 0x405456e8, 0x1e8             # s16 selected[24] … CH1 avg 0x40545810, CH2 0x40545870 (12 × i64)
MEAS_CH1, MEAS_CH2 = 0x40545810, 0x40545870
SA_MODE = 0x405453b6                                 # u8: spectrum analyzer mode
WIN_TABLE, WIN_REC = 0x42e64520, 14                  # windows: +0 open (window 5 — oscilloscope, 36 — frequency response)
SA_BLOCK, SA_BLOCK_LEN, SA_MAG = 0x42e68668, 0x198, 0x42d364b4
FRA_BLOCK, FRA_BLOCK_LEN = 0x42e180c8, 0x60
FRA_GAIN, FRA_GAIN_DB, FRA_PHASE = 0x42e18130, 0x42e1bfb0, 0x42e1fe30

class DposError(Exception):
    def __init__(self, cmd, status, detail=0, text=''):
        self.cmd, self.status, self.detail, self.text = cmd, status, detail, text
        super().__init__('%s → %s (detail %d): %s' % (P.CMD_NAMES.get(cmd, hex(cmd)),
                                                      P.STATUS_NAMES.get(status, status), detail, text))


class LinkError(Exception):
    pass


@dataclass
class Trace:
    """TRACE snapshot (21_protocol §5.2): u16 samples (Y pixel × 64) and the settings they were taken with."""
    hdr: P.TraceHeader
    chans: list                      # 2 × TraceChannel
    codes: dict = field(default_factory=dict)   # 'CH1'/'CH2' → np.uint16[n]

    @property
    def fs(self):
        return self.hdr.srate_mSa / 1000.0

    def t(self):
        return np.arange(self.hdr.n) / self.fs

    def vdiv(self, ch):
        c = self.chans[ch]
        return P.VDIV_UV[c.vdiv_idx] * 1e-6 * P.PROBE_MUL[c.probe]

    def volts(self, name):
        """V = (y/64 − pos_px)/63 × Vdiv × probe — 00_OVERVIEW §3; Y axis sign 🟡 (not verified on the device)."""
        ch = 0 if name == 'CH1' else 1
        y = self.codes[name].astype(np.float64) / 64.0
        return (y - self.chans[ch].pos_px) / 63.0 * self.vdiv(ch)

    def clipped(self, name):
        """Points at the edge of the waveform area (503 px high, 13 §7) — likely clipping. 🟡 limits."""
        y = self.codes[name] / 64.0
        return (y <= 1) | (y >= 502)


class Dpos:
    def __init__(self, spec='auto', timeout=1.0, retries=3):
        self.tr = open_transport(spec) if isinstance(spec, str) else spec
        self.timeout, self.retries = timeout, retries
        self.parser = P.Parser(max_payload=64 << 20)          # large replies are allowed by the device (GET_INFO.max_resp_payload)
        self.seq = 0
        self.lock = threading.RLock()
        self.info = None
        self.ver = P.PROTO_MAJOR                      # protocol number in request frames: 2 for a v2 device (get_info)
        self.events = collections.deque(maxlen=4096)  # event frames (docs/45 §0.5) that arrived between replies

    def close(self):
        self.tr.close()

    def __enter__(self):
        return self

    def __exit__(self, *a):
        self.close()

    # ---- frames ----
    def _next_seq(self):
        self.seq = self.seq % 0xFFFF + 1           # 0 is skipped (§3.2)
        return self.seq

    def _recv(self, cmd, seq, deadline):
        while time.monotonic() < deadline:
            for f in self.parser.feed(self.tr.read(min(0.05, max(0.001, deadline - time.monotonic())))):
                if f.flags & P.F_EVENT and not f.flags & P.F_RESPONSE:
                    self._event(f)
                    continue
                if f.flags & P.F_RESPONSE and f.seq == seq and f.cmd == cmd:
                    if not f.crc_ok:
                        raise LinkError('bad reply CRC')
                    return f
        return None

    def _event(self, f):
        if f.crc_ok:
            self.events.append((time.time(), f.cmd, f.payload or b''))

    def poll_events(self, timeout=0.0):
        """Read what arrived unsolicited (events) within timeout s; → list of (PC time, code, payload) and clear it."""
        with self.lock:
            end = time.monotonic() + timeout
            while True:
                for f in self.parser.feed(self.tr.read(max(0.001, min(0.05, end - time.monotonic())))):
                    if f.flags & P.F_EVENT and not f.flags & P.F_RESPONSE:
                        self._event(f)
                if time.monotonic() >= end:
                    break
            out = list(self.events)
            self.events.clear()
            return out

    def request(self, cmd, payload=b'', timeout=None, check=True):
        """→ reply payload; on status≠0 — DposError. A retry with the same seq is safe (§3.3)."""
        if len(payload) > self.max_req():
            raise ValueError('payload > %d' % self.max_req())
        with self.lock:
            seq = self._next_seq()
            frame = P.encode(cmd, seq, payload, ver=self.ver)
            last = None
            for _ in range(self.retries):
                self.tr.write(frame)
                try:
                    f = self._recv(cmd, seq, time.monotonic() + (timeout or self.timeout))
                except LinkError as e:
                    last = e
                    continue
                if f is None:
                    last = LinkError('no reply to %s within %.1f s' % (P.CMD_NAMES.get(cmd, hex(cmd)),
                                                                    timeout or self.timeout))
                    continue
                if f.status == P.E_BAD_CRC:          # our request got corrupted — retry
                    last = DposError(cmd, f.status)
                    continue
                if f.status == P.E_VERSION and f.payload and len(f.payload) >= 2:
                    v = struct.unpack_from('<H', f.payload)[0]
                    if v in P.SUPPORTED_MAJORS and v != self.ver:   # a device with another protocol: continue with its number
                        self.ver = v
                        seq = self._next_seq()
                        frame = P.encode(cmd, seq, payload, ver=self.ver)
                        last = LinkError('protocol switched to %d' % v)
                        continue
                if f.status and check:
                    d = f.payload or b''
                    detail = struct.unpack_from('<H', d)[0] if len(d) >= 2 else 0
                    raise DposError(cmd, f.status, detail, d[2:].decode('ascii', 'replace'))
                return f.payload
            raise last

    def request_many(self, items, timeout=None, window=8):
        """Several requests "in flight" at once (24 LATER item 6): up to window frames are sent back to back, replies are collected by seq —
        the device answers them within one of its frames rather than one per frame. Only for repeatable requests (reads):
        replies that did not arrive are re-requested one by one. items = [(cmd, payload), …] → [payload, …] in the same order."""
        out = [None] * len(items)
        with self.lock:
            for start in range(0, len(items), window):
                part = list(range(start, min(start + window, len(items))))
                want, want_again = {}, []
                for i in part:
                    cmd, payload = items[i]
                    seq = self._next_seq()
                    want[seq] = (i, cmd)
                    self.tr.write(P.encode(cmd, seq, payload, ver=self.ver))
                deadline = time.monotonic() + (timeout or self.timeout)
                while want and time.monotonic() < deadline:
                    for f in self.parser.feed(self.tr.read(min(0.05, max(0.001, deadline - time.monotonic())))):
                        if f.flags & P.F_EVENT and not f.flags & P.F_RESPONSE:
                            self._event(f)
                            continue
                        if not (f.flags & P.F_RESPONSE) or f.seq not in want or want[f.seq][1] != f.cmd or not f.crc_ok:
                            continue
                        i, cmd = want.pop(f.seq)
                        if f.status == P.E_VERSION and f.payload and len(f.payload) >= 2:
                            v = struct.unpack_from('<H', f.payload)[0]
                            if v in P.SUPPORTED_MAJORS:
                                self.ver = v                  # a device with another protocol: this request is redone below
                                want_again.append((i, cmd))
                                continue
                        if f.status:
                            d = f.payload or b''
                            detail = struct.unpack_from('<H', d)[0] if len(d) >= 2 else 0
                            raise DposError(cmd, f.status, detail, d[2:].decode('ascii', 'replace'))
                        out[i] = f.payload
                for i, cmd in list(want.values()) + want_again:   # not delivered / protocol switch — one by one, with retries
                    out[i] = self.request(cmd, items[i][1], timeout=timeout)
        return out

    def mem_read_many(self, regions):
        """[(addr, n), …] → [bytes, …] as one batch of requests (each n ≤ chunk())."""
        items = [(P.MEM_READ, struct.pack('<II', a, n)) for a, n in regions]
        return self.request_many(items, timeout=self._big_timeout(max(n for _, n in regions)))

    # ---- files on the device disk and the launcher (files.c, launcher.c; 23 L8) ----
    @staticmethod
    def _path(path):
        b = path.encode('utf-8')
        if not b.startswith(b'/') or len(b) >= 128:
            raise ValueError('path from the disk root, shorter than 128 bytes: %r' % path)
        return b + b'\0'

    def file_list(self, path='/'):
        d = self.request(P.FILE_LIST, self._path(path))
        n, k, out = struct.unpack_from('<H', d)[0], 2, []
        for _ in range(n):
            size, attr, ln = struct.unpack_from('<IBB', d, k)
            out.append(dict(name=d[k + 6:k + 6 + ln].decode('utf-8', 'replace'), size=size, dir=bool(attr & 0x10)))
            k += 6 + ln
        return out

    def file_crc(self, path):
        return struct.unpack('<II', self.request(P.FILE_CRC, self._path(path)))

    def file_read(self, path):
        size, crc = self.file_crc(path)
        out, step = bytearray(), self.chunk()
        while len(out) < size:
            part = self.request(P.FILE_READ, struct.pack('<II', len(out), min(step, size - len(out))) + self._path(path),
                                timeout=self._big_timeout(step))
            if not part:
                break
            out += part
        if zlib.crc32(bytes(out)) != crc:
            raise LinkError('read %s: checksum mismatch' % path)
        return bytes(out)

    def file_write(self, path, data):
        """Write a whole file and verify the CRC with the device. The first chunk recreates the file; the rest go in batches (repeating the same
        chunk at the same offset is safe)."""
        pb = self._path(path)
        step = self.max_req() - 5 - len(pb)
        first = data[:step]
        self.request(P.FILE_WRITE, struct.pack('<IB', 0, 1) + pb + first)
        items = [(P.FILE_WRITE, struct.pack('<IB', o, 0) + pb + data[o:o + step]) for o in range(len(first), len(data), step)]
        if items:
            self.request_many(items, timeout=5.0)
        size, crc = self.file_crc(path)
        if size != len(data) or crc != zlib.crc32(data):
            raise LinkError('write %s: device has %d bytes, CRC %08x — expected %d, %08x' % (path, size, crc, len(data),
                                                                                           zlib.crc32(data)))
        return size

    def file_delete(self, path):
        self.request(P.FILE_DELETE, self._path(path))

    def mkdir(self, path):
        self.request(P.MKDIR, self._path(path))

    def file_rename(self, src, dst):
        """Copy + delete. For /DPOSMCP.BIN and /apps/*.BIN the device renames only a valid plugin / app."""
        self.request(P.FILE_RENAME, self._path(src) + self._path(dst), timeout=10.0)

    def app_list(self):
        d = self.request(P.APP_LIST)
        n, state, k, out = d[0], d[1], 2, []
        for i in range(n):
            flags, ln = d[k], d[k + 1]
            name = d[k + 2:k + 2 + ln].decode('utf-8', 'replace')
            k += 2 + ln
            pl = d[k]
            path = d[k + 1:k + 1 + pl].decode('utf-8', 'replace')
            k += 1 + pl
            out.append(dict(index=i, name=name, path=path, flags=flags))
        return ['menu', 'standard', 'app', 'app refused', 'load error'][min(state, 4)], out

    def app_start(self, index):
        self.request(P.APP_START, bytes([index]))
        self.info = None                          # from here on the app answers (or the launcher in Standard)

    def usb_mode(self, on):
        """USB channel: 1 enable now, 0 disable and do not enable (the plugin itself distinguishes charger from PC, dpos350p/docs/39). → usb_type."""
        return self.request(P.USB_MODE, bytes([1 if on else 0]))[0]

    def reboot(self):
        self.request(P.REBOOT)
        self.info = None

    # ---- protocol analyzer on the device (decview.c; 28 UI5) ----
    DEC_KINDS = {0: 'pulse', 1: 'uart_byte', 2: 'i2c_start', 3: 'i2c_restart', 4: 'i2c_stop', 5: 'i2c_address', 6: 'i2c_data',
                 7: 'spi_byte', 8: 'ir_frame', 9: 'ir_repeat', 10: 'onewire_reset', 11: 'onewire_byte',
                 12: 'led', 13: 'dht', 14: 'midi', 15: 'dmx_break', 16: 'dmx_slot', 17: 'modbus_frame', 18: 'can_frame',
                 19: 'can_data', 20: 'ook_code', 21: 'ps2_byte', 22: 'swd_transfer', 23: 'swd_line_reset',
                 24: 'tm1637_byte'}
    MIDI_NAMES = {0x8: 'note_off', 0x9: 'note_on', 0xA: 'poly_pressure', 0xB: 'control', 0xC: 'program', 0xD: 'channel_pressure',
                  0xE: 'pitch_bend'}
    SWD_ACK = {1: 'OK', 2: 'WAIT', 4: 'FAULT'}

    @classmethod
    def bus_fields(cls, kind, data, aux, flags):
        """Event fields of buses 14..23 (decode.h) for dpos_decode_read."""
        if kind == 14:
            st, d1, d2 = data & 0xff, data >> 8 & 0x7f, data >> 16 & 0x7f
            if st == 0xF0:
                return dict(message='sysex', length=aux)
            if st >= 0xF0:
                return dict(message='system', status='0x%02X' % st)
            name = cls.MIDI_NAMES[st >> 4]
            if name == 'note_on' and d2 == 0:
                name = 'note_off'
            r = dict(message=name, channel=(st & 15) + 1, status='0x%02X' % st, running_status=bool(aux >> 8))
            if st >> 4 in (0x8, 0x9, 0xA):
                r.update(note=d1, velocity=d2)
            elif st >> 4 == 0xB:
                r.update(controller=d1, value=d2)
            elif st >> 4 == 0xE:
                r.update(value=d1 | d2 << 7)
            else:
                r.update(value=d1)
            return r
        if kind == 15:
            return {}
        if kind == 16:
            return dict(slot=None if aux == 0xffff else aux, value=data, framing_error=bool(flags & 1))
        if kind == 17:
            b = [aux >> (8 * k) & 0xff for k in range(4)]
            return dict(address=data & 0xff, function=data >> 8 & 0xff, length=data >> 16, bytes_2_5=['0x%02X' % x for x in b],
                        crc_ok=not flags & 8, char_error=bool(flags & 1), exception=bool(data & 0x8000))
        if kind == 18:
            return dict(id='0x%X' % data, extended=bool(aux >> 4 & 1), remote=bool(aux >> 5 & 1), dlc=aux & 15,
                        crc_ok=not flags & 8, ack=not flags & 2, stuff_error=bool(flags & 1))
        if kind == 19:
            n = aux & 0xff
            return dict(bytes=['0x%02X' % (data >> (24 - 8 * k) & 0xff) for k in range(n)], part=aux >> 8)
        if kind == 20:
            bits = aux & 0xff
            return dict(code='0x%0*X' % ((bits + 3) // 4, data), bits=bits, t_us=aux >> 8)
        if kind == 21:
            return dict(value='0x%02X' % data, parity_ok=not flags & 8, stop_ok=not flags & 1)
        if kind == 22:
            ack = aux >> 8
            return dict(ap=bool(aux >> 1 & 1), read=bool(aux >> 2 & 1), a='0x%X' % (aux >> 1 & 0xc), ack=cls.SWD_ACK.get(ack, ack),
                        value='0x%08X' % data, parity_ok=not flags & 8)
        return {}

    IR_PROTOS = {1: 'NEC', 2: 'Samsung', 3: 'Sony', 4: 'RC5'}

    @classmethod
    def event_fields(cls, start, end, kind, line, flags, data, aux, d0=0, fs=1.0):
        """Analyzer event (DECODE_EVENTS) → dictionary for MCP and the log: time from the start of the snapshot window, duration, fields."""
        fs = fs or 1.0
        e = dict(t_s=round((start - d0) / fs, 9), dur_s=round((end - start) / fs, 9), event=cls.DEC_KINDS.get(kind, kind),
                 ch=line + 1)
        if kind == 0:
            e.update(level=data, partial=bool(flags & 4))
            return e
        if kind == 8:
            e.update(cls.ir_fields(data, aux, flags))
        elif kind == 10:
            e['presence'] = bool(aux)
        elif kind == 12:
            e.update(led=aux, color='#%02X%02X%02X' % (data >> 8 & 0xff, data >> 16 & 0xff, data & 0xff))
        elif kind == 13:
            e.update(cls.dht_fields(data, aux, flags))
        elif kind >= 14:
            e.update(cls.bus_fields(kind, data, aux, flags))
        elif kind not in (2, 3, 4, 9):
            e['value'] = '0x%02X' % data
        if kind == 5:
            e['rw'] = 'R' if aux else 'W'
        if kind in (5, 6):
            e['ack'] = not flags & 2
        if kind == 7:
            e['frame'] = aux & 0xFFFFFF
            if aux >> 24:
                e['bits'] = aux >> 24                        # a short last byte of the frame (HX711: 1–3 extra clocks)
        if kind == 11:
            e['index'] = aux
        if flags & 1:
            e['framing_error'] = True
        if flags & 4:
            e['cut'] = True
        return e

    @staticmethod
    def dht_fields(data, aux, flags):
        """DHT reading (EV_DHT): both interpretations — DHT22 (tenths, sign in bit 15) and DHT11 (integers in bytes 0 and 2)."""
        b = [data >> 24 & 0xff, data >> 16 & 0xff, data >> 8 & 0xff, data & 0xff]
        t22 = (data & 0x7fff) / 10 * (-1 if data & 0x8000 else 1)
        dht11 = b[1] == 0 and b[3] == 0 and b[0] <= 100
        return dict(bytes=['0x%02X' % x for x in b + [aux]], checksum_ok=not flags & 8, model_guess='DHT11' if dht11 else 'DHT22',
                    dht22=dict(rh=(data >> 16) / 10, temp_c=t22), dht11=dict(rh=b[0] + b[1] / 10, temp_c=b[2] + b[3] / 10))

    @classmethod
    def ir_data(cls, protocol, address, command, bits=None, toggle=0):
        """Address and command → (protocol code, bits, data) in the form the decoder gives them (inverse of ir_fields)."""
        name = {v.lower(): k for k, v in cls.IR_PROTOS.items()}
        proto = name.get(str(protocol).lower())
        if proto is None:
            raise ValueError('protocol: NEC, Samsung, Sony, RC5')
        if proto == 1:                                         # NEC: address ≤ 0xFF — with inversion, larger — extended 16-bit
            a = address & 0xff | (~address & 0xff) << 8 if address <= 0xff else address & 0xffff
            return proto, 32, a | (command & 0xff) << 16 | (~command & 0xff) << 24
        if proto == 2:
            return proto, 32, (address & 0xff) * 0x101 | (command & 0xff) << 16 | (~command & 0xff) << 24
        if proto == 3:
            bits = bits or (12 if address < 0x20 else 15 if address < 0x100 else 20)
            if bits not in (12, 15, 20):
                raise ValueError('Sony: 12, 15 or 20 bits')
            return proto, bits, command & 0x7f | address << 7
        return proto, 14, 1 << 13 | (0 if command & 0x40 else 1) << 12 | (toggle & 1) << 11 | (address & 0x1f) << 6 | command & 0x3f

    def ook_send(self, code=0, bits=0, t_us=0, repeats=8, record_lead_us=0):
        """433 MHz code to the DATA input of a transmitter module (0 / 3 V, Send of the OOK analyzer): bits 0 — the code selected on screen /
        the last one shown. Repeats back to back (as with a held button), then the output goes low — the transmitter is silent."""
        b = struct.pack('<IBBH', code & 0xffffffff, bits, repeats, t_us)
        if record_lead_us:
            b += struct.pack('<I', record_lead_us)
        r = self.request(P.OOK_SEND, b)
        code, bits, rep, t, on, f = struct.unpack_from('<IBBHII', r, 0)
        return dict(code='0x%X' % code, bits=bits, repeats=rep, t_us=t, on_ms=round(on / 1000, 2), frame_rate_hz=f,
                    queued=bool(record_lead_us))

    IR_MODES = {'carrier': 0, 'tsop': 1, 'high': 2, 'auto': 0xff}

    def ir_send(self, protocol=0, data=0, bits=0, carrier_khz=0, record_lead_us=0, mode='carrier'):
        """IR frame via the device generator (analyzer Send): protocol 0 — the one selected on screen / the last one shown.
        record_lead_us — not immediately but in the next recording (for self-check), then the device goes to STOP."""
        b = struct.pack('<BBBBI', protocol, bits, carrier_khz, self.IR_MODES[mode], data & 0xffffffff)
        if record_lead_us:
            b += struct.pack('<I', record_lead_us)
        r = self.request(P.IR_SEND, b)
        n, = struct.unpack_from('<H', r, 4)
        total, late = struct.unpack_from('<II', r, 8)
        return dict(protocol=self.IR_PROTOS.get(r[0], r[0]), bits=r[1], carrier_khz=r[2] or None, durations=n,
                    total_us=None if record_lead_us else total, max_late_us=None if record_lead_us else late,
                    queued=bool(record_lead_us))

    @classmethod
    def ir_fields(cls, data, aux, flags):
        """IR frame (EV_IR_FRAME, decode.h) → protocol, address, command."""
        proto, bits, khz = aux & 0xff, aux >> 8 & 0xff, aux >> 16 & 0xff
        r = dict(protocol=cls.IR_PROTOS.get(proto, proto), bits=bits, raw='0x%0*X' % ((bits + 3) // 4, data))
        if khz:
            r['carrier_khz'] = khz                              # received with a carrier (no TSOP), the analyzer extracted the envelope
        if proto in (1, 2):
            ext = proto == 1 and (data ^ data >> 8) & 0xff != 0xff
            r.update(address=data & (0xffff if ext else 0xff), command=data >> 16 & 0xff, extended_address=ext)
        elif proto == 3:
            r.update(address=data >> 7, command=data & 0x7f)
        else:
            r.update(address=data >> 6 & 0x1f, command=data & 0x3f, toggle=data >> 11 & 1)
        r['check_ok'] = not flags & 8
        return r
    DEC_TABS = ['table', 'values', 'terminal', 'stats']

    def decode_protocols(self):
        d = self.request(P.DECODE_PROTOS)
        out, k = [], 1
        for i in range(d[0]):
            kind, src, ln = d[k], d[k + 1], d[k + 2]
            out.append(dict(index=i, name=d[k + 3:k + 3 + ln].decode('ascii', 'replace'), ready=kind != 0, channels=src))
            k += 3 + ln
        return out

    @staticmethod
    def _decode_state(d):
        proto, tab, view, synced, seq, snap, n, d0, ln, fs_lo, fs_hi, b1, b2 = struct.unpack_from('<4B9I', d)
        r = dict(protocol_index=proto, tab=Dpos.DEC_TABS[tab] if tab < 4 else tab, view_on=bool(view), synced=bool(synced),
                 state_seq=seq, snapshot_seq=snap, events=n, window_start=d0, window_len=ln,
                 sample_rate_hz=(fs_lo | fs_hi << 32) / 1000.0, uart_baud=[b1, b2])
        if len(d) >= 48:                                    # since 2026-10-28: which recording the snapshot is from and which recording is the latest
            r['snapshot_capture'], r['capture_seq'] = struct.unpack_from('<II', d, 40)
        return r

    def decode_get(self):
        return self._decode_state(self.request(P.DECODE_GET))

    def decode_set(self, protocol=None, tab=None, view=None):
        mask = (1 if protocol is not None else 0) | (2 if tab is not None else 0) | (4 if view is not None else 0)
        t = self.DEC_TABS.index(tab) if isinstance(tab, str) else (tab or 0)
        return self._decode_state(self.request(P.DECODE_SET, bytes([mask, protocol or 0, t, 1 if view else 0])))

    def decode_events(self, start=0, limit=4096):
        """Events of the displayed snapshot: [(start, end, kind, line, flags, data, aux)], snapshot_seq, total, snapshot window start."""
        out, snap, total, d0 = [], None, 0, 0
        while len(out) < limit:
            d = self.request(P.DECODE_EVENTS, struct.pack('<IH', start + len(out), min(limit - len(out), 3000)))
            snap_seq, total, cnt, _, d0 = struct.unpack_from('<IIHHI', d)
            if snap is not None and snap_seq != snap:  # the snapshot changed in the middle of reading — start over
                out, snap = [], None
                continue
            snap = snap_seq
            out += [struct.unpack_from('<IIBBBxII', d, 16 + 20 * i) for i in range(cnt)]
            if not cnt or start + len(out) >= total:
                break
        return out, snap, total, d0

    @staticmethod
    def parse_values(text):
        """ch_values_text lines (chips.h) → [{address, chip, confirmed, age_s, transactions, values|rows|bitmap}]."""
        out = []
        for line in text.splitlines():
            f = line.split('\t')
            if len(f) < 5:
                continue
            d = dict(address=f[0], chip=f[1], confirmed=f[2] == '1', age_s=int(f[3]) / 1000, transactions=int(f[4]))
            items = f[5:]
            rows = [x[4:] for x in items if x.startswith('row=')]
            bmp = [x[7:] for x in items if x.startswith('bitmap=')]
            if rows:
                d['display_rows'] = rows
            elif bmp:
                d['bitmap_hex'] = bmp[0]
            else:
                d['values'] = {x.split(' ', 1)[0]: (x.split(' ', 1)[1] if ' ' in x else '') for x in items}
            out.append(d)
        return out

    def decode_values(self):
        """Values of recognized chips (28 UI6): (number of loaded descriptions, [devices])."""
        d = self.request(P.DECODE_VALUES)
        n = struct.unpack_from('<H', d)[0]
        return n, self.parse_values(d[4:].decode('utf-8', 'replace'))

    def decode_chips_reload(self):
        """Reload /decoders/chips on the device → (loaded, error "file:line" or None, [names])."""
        d = self.request(P.DECODE_CHIPS)
        n, line = struct.unpack_from('<HH', d)
        rest = d[4:]
        z = rest.index(0)
        err = rest[:z].decode() or None
        names = [x for x in rest[z + 1:].decode('utf-8', 'replace').split('\n') if x]
        return n, ('%s:%d' % (err, line)) if err else None, names

    LCR_FREQ = [100, 1000, 10000, 100000, 1000000]
    LCR_RREF = [10, 100, 1000, 10000, 100000]
    LCR_KINDS = ['auto', 'R', 'C', 'L', 'Z']
    LCR_MODELS = ['auto', 'series', 'parallel']
    LCR_TABS = ['meter', 'sweep', 'cal', 'wiring']

    @classmethod
    def parse_lcr(cls, d):
        view, kind, model, fi, ri, hold, tab, valid = d[:8]
        seq, meas, rref_mohm, f_set = struct.unpack_from('<IIII', d, 8)
        zr, zi, a, b, f_mhz, err = struct.unpack_from('<6q', d, 24)
        return dict(view_on=bool(view), kind=cls.LCR_KINDS[kind], model=cls.LCR_MODELS[model], freq_set_hz=f_set,
                    rref_ohm=rref_mohm / 1000, hold=bool(hold), tab=cls.LCR_TABS[tab], valid=bool(valid), state_seq=seq,
                    measurements=meas, z=complex(zr, zi) * 1e-9, a_peak_v=a * 1e-9, b_peak_v=b * 1e-9, freq_hz=f_mhz / 1000,
                    est_error=err * 1e-6, clipped=bool(d[72]), job=cls.LCR_JOBS[d[73]], job_point=d[74], jobs_done=d[75])

    LCR_JOBS = ['none', 'sweep', 'open', 'short']

    def lcr_job(self, action):
        """stop / sweep / open / short / clear (calibration of the current Rref) → state as lcr_get."""
        a = ['stop', 'sweep', 'open', 'short', 'clear'].index(action)
        return self.parse_lcr(self.request(P.LCR_JOB, bytes([a])))

    def lcr_sweep(self):
        """Sweep points: [{'f_hz', 'ok', 'z_raw', 'z'}] (z — with the device calibration), marker, whether a sweep is running."""
        d = self.request(P.LCR_DATA, b'\x00')
        pts = []
        for i in range(d[0]):
            f, ok = struct.unpack_from('<IB', d, 4 + 40 * i)
            rr, ri, cr, ci = struct.unpack_from('<4q', d, 12 + 40 * i)
            pts.append(dict(f_hz=f, ok=bool(ok), z_raw=complex(rr, ri) * 1e-9, z=complex(cr, ci) * 1e-9))
        return dict(points=pts, marker=None if d[1] == 0xff else d[1], running=d[2] == 1)

    @staticmethod
    def parse_lcr_cal(d):
        out = []
        for k in range(5):
            have = d[4 + 36 * k]
            o_r, o_i, s_r, s_i = struct.unpack_from('<4q', d, 8 + 36 * k)
            out.append(dict(f_hz=Dpos.LCR_FREQ[k], open=complex(o_r, o_i) * 1e-9 if have & 1 else None,
                            short=complex(s_r, s_i) * 1e-9 if have & 2 else None, open_above_range=bool(have & 4)))
        return dict(slot=d[0], points=out)

    def lcr_cal(self):
        """Calibration of the current Rref: slot (Rref index, 5 — custom) and 5 frequencies with open / short (or None)."""
        return self.parse_lcr_cal(self.request(P.LCR_DATA, b'\x01'))

    def lcr_cal_set(self, slot, freq_idx, open_z=None, short_z=None, open_above_range=False):
        have = (1 if open_z is not None else 0) | (2 if short_z is not None else 0) | (4 if open_above_range else 0)
        o, s_ = open_z or 0j, short_z or 0j
        b = bytes([slot, freq_idx, have, 0]) + struct.pack('<4q', *(int(round(v * 1e9)) for v in (o.real, o.imag, s_.real, s_.imag)))
        return self.parse_lcr_cal(self.request(P.LCR_CAL_SET, b))

    def lcr_get(self):
        return self.parse_lcr(self.request(P.LCR_GET))

    def lcr_set(self, view=None, kind=None, model=None, freq_hz=None, rref_ohm=None, hold=None, tab=None):
        """LCR view of the LCR.BIN app; rref_ohm outside the 10…100 kΩ series — a "custom" reference (mΩ)."""
        mask, b = 0, [0] * 8
        custom = 0
        if view is not None:
            mask |= 1; b[1] = int(bool(view))
        if kind is not None:
            mask |= 2; b[2] = self.LCR_KINDS.index(kind)
        if model is not None:
            mask |= 4; b[3] = self.LCR_MODELS.index(model)
        if freq_hz is not None:
            mask |= 8; b[4] = self.LCR_FREQ.index(int(freq_hz))
        if rref_ohm is not None:
            if rref_ohm in self.LCR_RREF:
                mask |= 16; b[5] = self.LCR_RREF.index(rref_ohm)
            else:
                mask |= 128; custom = int(round(rref_ohm * 1000))
        if hold is not None:
            mask |= 32; b[6] = int(bool(hold))
        if tab is not None:
            mask |= 64; b[7] = self.LCR_TABS.index(tab)
        b[0] = mask
        return self.parse_lcr(self.request(P.LCR_SET, bytes(b) + struct.pack('<I', custom)))

    def probe(self, timeout=0.5):
        """#VER ASCII probe (§2.2) → reply string or None."""
        with self.lock:
            self.tr.write(b'#VER\r\n')
            deadline = time.monotonic() + timeout
            while time.monotonic() < deadline:
                self.parser.feed(self.tr.read(0.05))
                if self.parser.ascii:
                    return self.parser.ascii.pop(0)
        return None

    # ---- phase 0 ----
    def ping(self, data=b'dpos'):
        return self.request(P.PING, data)

    def get_info(self):
        """GET_INFO. A device with another protocol answers E_VERSION with its number in detail (fw/core/proto.c) — if that is
        a supported number (1 or 2: the frame is the same), further requests use it."""
        try:
            raw = self.request(P.GET_INFO)
        except DposError as e:
            if e.status != P.E_VERSION or e.detail not in P.SUPPORTED_MAJORS or e.detail == self.ver:
                raise
            self.ver = e.detail
            raw = self.request(P.GET_INFO)
        self.info = P.Info.unpack(raw)
        if self.info.proto_major not in P.SUPPORTED_MAJORS:
            raise LinkError('incompatible protocol %d.%d' % (self.info.proto_major, self.info.proto_minor))
        return self.info

    def chunk(self):
        """The largest reply chunk the device returns (64 KiB for old plugins, 2 MiB for mcp6+)."""
        return self.info.max_resp_payload if self.info else P.MAX_RESP_PAYLOAD

    def _big_timeout(self, n):
        return max(self.timeout, 1.0 + n / 300e3)                 # ~300 KB/s in the worst case

    def max_req(self):
        """The largest request length: from GET_INFO (plugins with files — 4 KiB), before it — 1 KiB."""
        return self.info.max_req_payload if self.info else P.MAX_REQ_PAYLOAD

    def has(self, cap):
        if self.info is None:
            self.get_info()
        return bool(self.info.caps & cap)

    def get_status(self):
        """GET_STATUS: layout by the device protocol version (1 — `21`, 2 — StatusV2)."""
        raw = self.request(P.GET_STATUS)
        return (P.StatusV2 if self.ver == 2 else P.Status).unpack(raw)

    def link_stats(self):
        d = self.request(P.GET_LINK_STATS)
        vals = struct.unpack_from('<%dI' % (len(d) // 4), d)
        return dict(zip(P.LINK_STATS, vals))

    def burst(self, shots, every=1, arm_after=8, gap_us=0):
        """Fast capture (plugin burst.c): → (raw lanes u8[captures, 8, L], marks u32[captures, 8], info)."""
        r = self.request(P.BURST, struct.pack('<IIII', shots, arm_after, gap_us, every),
                         timeout=shots * 2.2 + 8.0 if every == 1 else shots * 0.01 + 20.0)
        data, stamps, lane, stored, per_ms, done, timeouts, trig, cmin, cmax, total = struct.unpack('<11I', r[:44])
        st = np.frombuffer(self.mem_read(stamps, max(stored, 1) * 32), '<u4').reshape(-1, 8).astype(np.int64)
        raw = np.frombuffer(self.mem_read(data, stored * lane * 8), 'u1').reshape(stored, 8, lane)
        return raw, st, dict(stored=stored, done=done, timeouts=timeouts, triggered=trig, per_ms=per_ms,
                             cycle_min_us=cmin * 1000.0 / per_ms, cycle_max_us=cmax * 1000.0 / per_ms,
                             total_s=total / per_ms / 1000.0)

    def mem_read(self, addr, n):
        out = bytearray()
        while n > 0:
            k = min(n, self.chunk())
            out += self.request(P.MEM_READ, struct.pack('<II', addr, k), timeout=self._big_timeout(k))
            addr += k
            n -= k
        return bytes(out)

    def nor_read(self, addr=0, n=None, progress=None):
        """SPI NOR read (read only, firmware function spi_flash_read) in 64 KiB chunks."""
        n = P.NOR_SIZE - addr if n is None else n
        out = bytearray()
        while len(out) < n:
            k = min(self.chunk(), n - len(out), 1 << 20)          # flash — no more than 1 MiB at a time
            out += self.request(P.NOR_READ, struct.pack('<II', addr + len(out), k), timeout=3.0 + self._big_timeout(k))
            if progress:
                progress(len(out), n)
        return bytes(out)

    def mem_write(self, addr, data):
        for o in range(0, len(data), P.MAX_REQ_PAYLOAD - 8):
            self.request(P.MEM_WRITE, struct.pack('<I', addr + o) + data[o:o + P.MAX_REQ_PAYLOAD - 8])

    # ---- phase 1 ----
    def snapshot(self, kind):
        """The whole snapshot (§5.2) → (Snapshot, bytes). The whole exchange is under one lock: the device has one snapshot at a time,
        and a foreign SNAPSHOT in the middle (e.g. a parallel tool call) would make this snapshot stale."""
        with self.lock:
            s = P.Snapshot.unpack(self.request(P.SNAPSHOT, struct.pack('<BBH', kind, 0, 0), timeout=3.0))
            out = bytearray()
            while len(out) < s.total_size:
                k = min(self.chunk(), s.total_size - len(out))
                d = self.request(P.READ_SNAPSHOT, struct.pack('<III', s.snap_id, len(out), k),
                                 timeout=self._big_timeout(k))
                if not d:
                    raise LinkError('empty snapshot chunk at offset %d' % len(out))
                out += d
            return s, bytes(out)

    def screen_rgb565(self):
        """→ np.uint16[h, w] (RGB565, colour order 🟡)."""
        info = self.info or self.get_info()
        _, d = self.snapshot(P.SNAP_SCREEN)
        a = np.frombuffer(d, '<u2').reshape(info.screen_h, info.screen_stride // 2)
        return a[:, :info.screen_w]

    def screenshot_png(self):
        import io
        from PIL import Image
        a = self.screen_rgb565().astype(np.uint32)
        rgb = np.stack([(a >> 11 & 31) * 255 // 31, (a >> 5 & 63) * 255 // 63, (a & 31) * 255 // 31], -1)
        buf = io.BytesIO()
        Image.fromarray(rgb.astype(np.uint8), 'RGB').save(buf, 'PNG')
        return buf.getvalue()

    def wave_file(self):
        """Full state in .wav format (big-endian inside; parsing — tools/dpos_wav.py)."""
        return self.snapshot(P.SNAP_WAVE)[1]

    def trace(self):
        _, d = self.snapshot(P.SNAP_TRACE)
        return parse_trace(d)

    def trigger_info(self, n):
        """Where the trigger point is in the recording (12 §4.2, worked out 2026-10-26 🟡): the firmware puts the level crossing (after
        software refinement 0x40545104) into index 0x40545108 of a work buffer of length 0x4054511c; a recording of N points is its
        middle (buffers of any length are centred in the same area, workbuf_set 0x4003ffe4) → index = 0x40545108 − (0x4054511c − N) / 2.
        → dict(index, offset_raw (0x405453d8: ps × 95), allowed) or None (no MEM_READ)."""
        if not self.has(P.CAP_MEM_READ):
            return None
        d = self.mem_read(0x40545104, 0x1c)
        corr, _, idx_ext, _, _, _, n_fw, n_ext = struct.unpack('<hhIIIIII', d)
        off_ps = struct.unpack('<q', self.mem_read(0x405453d8, 8))[0]   # the set offset, ps × 95 ✅ (2026-10-26)
        flags = self.mem_read(0x405450dc, 2)
        return dict(index=idx_ext - (n_ext - n) // 2, offset_raw=off_ps, allowed=bool(flags[0] and flags[1]), correction=corr,
                    n_fw=n_fw)

    CCU = 0x01C20000                                       # V3s clock control unit (MEM_READ, read-only, word access)

    @staticmethod
    def decode_ccu(w):
        """CCU registers (offset → u32) → frequencies, MHz (Allwinner V3s manual, CCU chapter 🟡):
        PLL_CPU = 24·N·K/(M·P); PLL_DDR0 = 24·N·K/M; PLL_PERIPH0 = 24·N·K/2; CPU — by CPU_AXI_CFG (LOSC / 24 MHz / PLL_CPU)."""
        def nkm(r):
            return (r >> 8 & 0x1f) + 1, (r >> 4 & 3) + 1, (r & 3) + 1
        out = {}
        r = w[0x000]
        n, k, m = nkm(r)
        p = 1 << (r >> 16 & 3)
        out['pll_cpu_mhz'] = 24 * n * k / (m * p) if r >> 31 else 0.0
        out['pll_cpu'] = dict(enabled=bool(r >> 31), locked=bool(r >> 28 & 1), n=n, k=k, m=m, p=p, raw='0x%08X' % r)
        r = w[0x020]
        n, k, m = nkm(r)
        out['pll_ddr_mhz'] = 24 * n * k / m if r >> 31 else 0.0
        r = w[0x028]
        n, k, _ = nkm(r)
        out['pll_periph0_mhz'] = 24 * n * k / 2 if r >> 31 else 0.0
        r = w[0x050]
        src = r >> 16 & 3
        cpu = [0.032768, 24.0, out['pll_cpu_mhz'], out['pll_cpu_mhz']][src]
        out['cpu_mhz'] = cpu
        out['cpu_source'] = ['LOSC 32 kHz', 'OSC 24 MHz', 'PLL_CPU', 'PLL_CPU'][src]
        out['axi_mhz'] = cpu / ((r & 3) + 1)
        r = w[0x054]
        asrc = r >> 12 & 3
        pre = (r >> 6 & 3) + 1
        ahb_in = [0.032768, 24.0, out['axi_mhz'], out['pll_periph0_mhz'] / pre][asrc]
        out['ahb1_mhz'] = ahb_in / (1 << (r >> 4 & 3))
        out['apb1_mhz'] = out['ahb1_mhz'] / [2, 2, 4, 8][r >> 8 & 3]
        out['raw'] = {'0x%03X' % k2: '0x%08X' % v for k2, v in sorted(w.items())}
        return out

    def clocks(self):
        """CPU and bus frequencies from the CCU registers (requires an app with the CCU window in MEM_READ, mcp10 since 2026-10-26)."""
        d = self.mem_read(self.CCU, 0x60)
        return self.decode_ccu({i: struct.unpack_from('<I', d, i)[0] for i in range(0, 0x60, 4)})

    def read_meas(self):
        """12 device auto-measurements per channel (averaged, as on screen; int64: µV, mHz, ps, 0.01 %) and the list of those selected
        in the Measure menu (s16: +id CH1, −id CH2). Via MEM_READ in one request — consistent (13 §4.2 ✅), otherwise READ_MEAS."""
        if self.has(P.CAP_MEM_READ):
            d = self.mem_read(MEAS_BASE, MEAS_LEN)
            shown = []
            for x in struct.unpack_from('<24h', d):
                if x == 0:
                    break
                shown.append(x)
            return {'CH1': list(struct.unpack_from('<12q', d, MEAS_CH1 - MEAS_BASE)),
                    'CH2': list(struct.unpack_from('<12q', d, MEAS_CH2 - MEAS_BASE)), 'shown': shown}
        d = self.request(P.READ_MEAS)
        v = struct.unpack_from('<24q', d)
        mask = struct.unpack_from('<I', d, 192)[0] if len(d) >= 196 else None
        return {'CH1': list(v[:12]), 'CH2': list(v[12:]), 'mask': mask}

    # ---- spectrum and frequency response modes: stock firmware blocks via MEM_READ (13 §2.3, §3) ----
    def mode(self):
        """'scope' | 'spectrum' | 'fra' | 'other' by the open windows and the spectrum flag (11 §3.6, mode table)."""
        sa, fra, scope = self.mem_read_many([(SA_MODE, 1), (WIN_TABLE + 36 * WIN_REC, 1), (WIN_TABLE + 5 * WIN_REC, 1)])
        return 'spectrum' if sa[0] else 'fra' if fra[0] else 'scope' if scope[0] else 'other'

    def spectrum(self):
        """The latest analyzer spectrum: block 0x42e68668 + magnitudes |X| (float, N/2) + channel scale. → dict (raw quantities)."""
        n = struct.unpack('<I', self.mem_read(SA_BLOCK + 0xf8, 4))[0]
        if n not in (4096, 8192, 16384, 32768):
            raise DposError(P.E_STATE, 'spectrum: N = %d' % n)
        # block and array in one batch: the device answers it within one frame — the block peak and the array come from the same computation
        b, m, gb, vb, sb = self.mem_read_many([(SA_BLOCK, SA_BLOCK_LEN), (SA_MAG, n // 2 * 4), (0x40544e88, 2),
                                               (0x40544eb8, 8), (0x405453a0, 8)])
        mag = np.frombuffer(m, '<f4').astype(np.float64)
        g, vdiv, srate = struct.unpack('<H', gb)[0], struct.unpack('<q', vb)[0], struct.unpack('<Q', sb)[0]
        f64 = lambda off: struct.unpack_from('<d', b, off)[0]
        i64 = lambda off: struct.unpack_from('<q', b, off)[0]
        return dict(n=n, mag=mag, g=g, vdiv=vdiv, fs=srate / 1000.0, valid=b[4], paused=b[0],
                    peak_hz=struct.unpack_from('<i', b, 8)[0], peak_dbmv=f64(0x10), avg_db=f64(0x20), min_db=f64(0x28),
                    start_hz=i64(0x120), stop_hz=i64(0x128), center_hz=i64(0x130), span_hz=i64(0x138),
                    db_per_div=f64(0x140), ref_dbmv=f64(0x148))

    def fra(self):
        """The latest frequency response sweep: parameters 0x42e180c8.. + gain (double, dB and ratio) and phase (s16, degrees)."""
        b = self.mem_read(FRA_BLOCK, FRA_BLOCK_LEN)
        i32 = lambda a: struct.unpack_from('<i', b, a - FRA_BLOCK)[0]
        count = i32(0x42e18124)
        if not 1 <= count <= 1999:
            raise DposError(P.E_STATE, 'fra: count = %d' % count)
        k = count + 1
        start, stop = i32(0x42e1811c), i32(0x42e18120)
        g, gd, ph = self.mem_read_many([(FRA_GAIN, 8 * k), (FRA_GAIN_DB, 8 * k), (FRA_PHASE, 2 * k)])
        return dict(count=count, start_hz=start, stop_hz=stop, ampl_mv=i32(0x42e18114), offset_mv=i32(0x42e18118),
                    single=b[0x42e1810c - FRA_BLOCK], paused=b[0x42e1810d - FRA_BLOCK], valid=b[0x42e1810f - FRA_BLOCK],
                    freq_hz=np.logspace(np.log10(max(start, 1)), np.log10(max(stop, 1)), k),
                    **dict(zip(('gain', 'gain_db', 'phase_deg'), (
                        np.frombuffer(g, '<f8').copy(), np.frombuffer(gd, '<f8').copy(),
                        np.frombuffer(ph, '<i2').astype(np.float64)))))

    def touch(self, x, y, action=P.TOUCH_TAP, hold_frames=2, settle_frames=4, timeout_s=2.0):
        """Touch; return when the device has processed the press, the release and redrawn the screen: the plugin feeds the event
        in the following frames, so a snapshot right after the reply showed the state before the touch (checked 2026-10-25)."""
        start = self.get_status().frame
        self.request(P.TOUCH, struct.pack('<BBHHH', action, 0, x, y, hold_frames))
        deadline = time.monotonic() + timeout_s
        while (self.get_status().frame - start) & 0xffffffff < hold_frames + settle_frames and time.monotonic() < deadline:
            time.sleep(0.02)

    # ---- phase 2 ----
    def set_acq(self, action, timeout=None):
        return P.Status.unpack(self.request(P.SET_ACQ, struct.pack('<B', action),
                                            timeout=timeout or (10.0 if action == P.ACQ_AUTOSET else None)))

    def wait_capture(self, timeout_frames=100, timeout_s=5.0, since=None):
        """Wait for a new capture: poll GET_STATUS until capture_seq changes (relative to since or the current one)
        or timeout_s expires. → the last Status. The device needs no deferred replies (21 §5.3)."""
        start = since if since is not None else self.get_status().capture_seq
        deadline = time.monotonic() + timeout_s
        while True:
            s = self.get_status()
            if s.capture_seq != start or time.monotonic() >= deadline:
                return s
            time.sleep(0.05)

    def get_channel(self, ch):
        return P.Channel.unpack(self.request(P.GET_CHANNEL, struct.pack('<B', ch)))

    def set_channel(self, ch, **kw):
        c, mask = self._masked(P.Channel(), kw, {'enabled': P.CH_ENABLED, 'vdiv_idx': P.CH_VDIV,
                                                 'coupling': P.CH_COUPLING, 'probe': P.CH_PROBE, 'bw': P.CH_BW,
                                                 'fft': P.CH_FFT, 'pos_px': P.CH_POS})
        return P.Channel.unpack(self.request(P.SET_CHANNEL, struct.pack('<BBH', ch, 0, mask) + c.pack()))

    def get_timebase(self):
        return P.Timebase.unpack(self.request(P.GET_TIMEBASE, struct.pack('<HBx', 0, 0)))

    def set_timebase(self, idx):
        return P.Timebase.unpack(self.request(P.SET_TIMEBASE, struct.pack('<HBx', 1, idx)))

    def get_trigger(self):
        return P.Trigger.unpack(self.request(P.GET_TRIGGER, struct.pack('<H', 0) + P.Trigger().pack()))

    def set_trigger(self, **kw):
        t, mask = self._masked(P.Trigger(), kw, {'mode': P.TRIG_MODE, 'edge': P.TRIG_EDGE, 'source': P.TRIG_SOURCE,
                                                 'hf_reject': P.TRIG_HF, 'level_px': P.TRIG_LEVEL})
        if kw.get('flags', 0) & P.TRIG_FLAG_50PCT:
            t.flags, mask = P.TRIG_FLAG_50PCT, mask | P.TRIG_LEVEL
        return P.Trigger.unpack(self.request(P.SET_TRIGGER, struct.pack('<H', mask) + t.pack()))

    # ---- phase 3 ----
    def get_gen(self):
        return P.Gen.unpack(self.request(P.GET_GEN, struct.pack('<H', 0) + P.Gen().pack()))

    def set_gen(self, **kw):
        g, mask = self._masked(P.Gen(), kw, {'wave': P.GEN_WAVE, 'enabled': P.GEN_ENABLED, 'freq_hz': P.GEN_FREQ,
                                             'ampl_mV': P.GEN_AMPL, 'offset_mV': P.GEN_OFFSET,
                                             'duty_permille': P.GEN_DUTY})
        return P.Gen.unpack(self.request(P.SET_GEN, struct.pack('<H', mask) + g.pack()))

    def set_gen_arb(self, freq_hz, levels):
        """Custom generator period: levels — levels in ‰ of full swing (−1000…1000), freq_hz — frequency of the whole period (integer).
        Amplitude and offset — as set by set_gen."""
        if not 2 <= len(levels) <= 2000:
            raise ValueError('2..2000 points')
        d = struct.pack('<IHH', int(freq_hz), len(levels), 0) + struct.pack('<%dh' % len(levels), *[int(v) for v in levels])
        return P.Gen.unpack(self.request(P.SET_GEN_ARB, d))

    def gen_key(self, durations_us=(), method=0, end_on=False, irq_off=False, now=False, off_code=0, lead_us=1000, park_low=False, stop_after=False, poll_done=False,
                restart_low=False):
        """Generator output keying (experiment, 24 INSTR 6): durations_us — on, off, on… (µs); method 0 — FPGA 0x3d
        (stop/start playback), 1 — amplitude code 0x31 (off = off_code). Without now — on the next wait for a recording.
        An empty list — status only: {pending, runs, total_us, max_late_us}."""
        d = list(durations_us)
        if len(d) > 512 or any(not 0 <= int(v) <= 65535 for v in d):
            raise ValueError('≤ 512 durations of 0…65535 µs')
        flags = (1 if end_on else 0) | (2 if irq_off else 0) | (4 if now else 0) | (8 if park_low else 0) | (16 if stop_after else 0) | (32 if poll_done else 0) | (64 if restart_low else 0)
        b = struct.pack('<BBHHI', method, flags, len(d), off_code, lead_us) + struct.pack('<%dH' % len(d), *[int(v) for v in d])
        r = self.request(P.GEN_KEY, b)
        runs, total, late = struct.unpack_from('<III', r, 4)
        done = struct.unpack_from('<I', r, 16)[0] if len(r) >= 20 else None
        skips = struct.unpack_from('<I', r, 20)[0] if len(r) >= 24 else None
        return dict(pending=bool(r[0]), runs=runs, total_us=total, max_late_us=late, done_seen_us=done, skips=skips)

    @staticmethod
    def _masked(obj, kw, bits):
        mask = 0
        for k, v in kw.items():
            if v is None or k == 'flags':
                continue
            if k not in bits:
                raise TypeError('unknown field %s' % k)
            setattr(obj, k, v)
            mask |= bits[k]
        return obj, mask


def parse_trace(d):
    h = P.TraceHeader.unpack(d)
    o = P.TraceHeader.size()
    chans = [P.TraceChannel.unpack(d[o + 10 * i:o + 10 * i + 10]) for i in range(2)]
    tr, o = Trace(h, chans), P.TRACE_HDR_LEN
    for i, name in enumerate(('CH1', 'CH2')):
        if h.ch_mask >> i & 1:
            tr.codes[name] = np.frombuffer(d, '<u2', h.n, o).copy()
            o += 2 * h.n
    return tr
