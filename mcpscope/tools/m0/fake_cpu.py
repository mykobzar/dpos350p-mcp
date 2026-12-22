"""M0-V: fake CPU for frames 9-11 (`mcpscope/esp/FRAMES.md` 1.0). Builds DSL1 frames with CRC-32, passes them to the module model
(`upd_model.UpdModel.on_frame`, the same one the fake HTTP module sees), parses DSU1/DSC1 replies (CRC-32 of bytes 4…).
Losses and corruption - `loss=[(frame no., 'drop'|'dup'|'corrupt'|'lost_reply')]` (numbering - all sent frames from 1): drop, repeat,
corrupted checksum, lost reply. The CPU drives the transfer by "state" (`rx_next`): resends from where the module received in order."""
import os
import struct

from mcpscope.tools.m0 import upd_model as UM

SIZE_CHUNK = 4064
BURST = 8                               # pieces in a row (frame 9 without reply), then "state"


class CpuError(Exception):
    pass


def frame(seq, typ, data):
    body = struct.pack('<IIII', UM.MAGIC_L, seq, typ, len(data)) + data + struct.pack('<I', UM.crc32(data))
    return body.ljust((len(body) + 31) // 32 * 32, b'\0')


def parse_dsu1(raw):
    """-> dict per FRAMES.md §2; wrong magic or checksum - CpuError."""
    if raw is None or len(raw) < 144:
        raise CpuError('reply shorter than 144 bytes')
    if struct.unpack_from('<I', raw)[0] != UM.MAGIC_U or struct.unpack_from('<I', raw, 140)[0] != UM.crc32(raw[4:140]):
        raise CpuError('DSU1 reply: magic or CRC')
    w = struct.unpack_from('<36I', raw)
    return {'seq': w[1], 'op': w[2], 'result': w[3], 'state': w[4], 'rx_next': w[5], 'len': w[6], 'crc': w[7], 'flags': w[8],
            'run_len': w[9], 'run_crc': w[10], 'rollback_left': w[11], 'silent_s': w[12], 'ok': w[13], 'dup': w[14], 'gap': w[15],
            'foreign': w[16], 'last_err': w[17], 'source': w[18],
            'version': raw[76:108].split(b'\0')[0].decode(), 'run_version': raw[108:140].split(b'\0')[0].decode()}


def parse_dsc1(raw):
    if raw is None or len(raw) < 72:
        raise CpuError('reply shorter than 72 bytes')
    if struct.unpack_from('<I', raw)[0] != UM.MAGIC_C or struct.unpack_from('<I', raw, 68)[0] != UM.crc32(raw[4:68]):
        raise CpuError('DSC1 reply: magic or CRC')
    w = struct.unpack_from('<8I', raw)
    return {'seq': w[1], 'op': w[2], 'result': w[3], 'flags': w[4], 'net': w[7],
            'ssid': raw[32:68].split(b'\0')[0].decode('latin-1')}


class FakeCpu:
    def __init__(self, get_model, loss=(), chunk=SIZE_CHUNK):
        self.get_model = get_model
        self.loss = list(loss)
        self.chunk = chunk
        self.seq = 0
        self.n = 0                      # frames sent
        self.sent = []                  # (no., type)
        self.raw_replies = []           # all received replies - the test searches them for the password

    def send(self, typ, data):
        """One frame. -> reply (bytes) or None (frame without reply, lost, reply lost)."""
        self.seq += 1
        self.n += 1
        n = self.n
        self.sent.append((n, typ))
        fault = next((w for k, w in self.loss if k == n), None)
        raw = frame(self.seq, typ, data)
        if fault == 'drop':
            return None
        if fault == 'corrupt':
            b = bytearray(raw)
            b[16 + len(data) // 2] ^= 0x55 if data else 0
            if not data:
                b[-1] ^= 0x55
            raw = bytes(b)
        rep = self.get_model().on_frame(raw)
        if fault == 'dup':
            rep = self.get_model().on_frame(raw)
        if fault == 'lost_reply':
            return None
        if rep is not None:
            self.raw_replies.append(rep)
        return rep

    # ---- frame 10
    def cmd10(self, op, length=0, crc=0, flags=0, version='', tries=6):
        data = struct.pack('<IIII', op, length, crc, flags) + version.encode().ljust(32, b'\0')[:32]
        for _ in range(tries):
            rep = self.send(10, data)
            if rep is not None:
                try:
                    return parse_dsu1(rep)
                except CpuError:
                    continue
        raise CpuError('no valid reply to frame 10 (op %d) in %d attempts' % (op, tries))

    def state(self):
        return self.cmd10(UM.OP_STATE)

    def begin(self, length, crc, version='', probe=False):
        r = self.cmd10(UM.OP_BEGIN, length, crc, UM.FL_PROBE if probe else 0, version)
        if r['result'] != UM.OK:
            raise CpuError('begin: result %d' % r['result'])
        return r

    def apply(self, length, crc):
        return self.cmd10(UM.OP_APPLY, length, crc)

    def confirm(self):
        return self.cmd10(UM.OP_CONFIRM)

    def cancel(self):
        return self.cmd10(UM.OP_CANCEL)

    # ---- frame 9 and image transfer
    def send_chunk(self, total, offset, crc, data):
        self.send(9, struct.pack('<III', total, offset, crc) + data)

    def push(self, data, version='', probe=False, max_rounds=400):
        """Transfer the image: begin -> pieces with resend by `rx_next` -> wait for READY (or PROBE_OK). -> the last "state" reply."""
        total, crc = len(data), UM.crc32(data)
        self.begin(total, crc, version, probe)
        done = UM.PROBE_OK if probe else UM.READY
        for _ in range(max_rounds):
            st = self.state()
            if st['state'] == done:
                return st
            if st['state'] == UM.FAILED:
                raise CpuError('receive failed: last_err %d' % st['last_err'])
            if st['state'] not in (UM.RX, UM.PROBE_RX):
                self.begin(total, crc, version, probe)             # receive dropped (e.g. TIMEOUT): begin again
                continue
            off = st['rx_next']
            for _k in range(BURST):
                if off >= total:
                    break
                part = data[off:off + self.chunk]
                self.send_chunk(total, off, crc, part)
                off += len(part)
        raise CpuError('image not transferred in %d rounds' % max_rounds)

    def probe(self, n=4096, seed=1):
        import random
        data = bytearray(random.Random(seed).randbytes(n))
        st = self.push(bytes(data), probe=True)
        self.cancel()
        return st

    # ---- frame 11
    def cmd11(self, op, ssid=b'', pw=b''):
        data = struct.pack('<III', op, len(ssid), len(pw)) + ssid.ljust(32, b'\0') + pw.ljust(64, b'\0')
        rep = self.send(11, data)
        if rep is None:
            raise CpuError('no reply to frame 11')
        return parse_dsc1(rep)
