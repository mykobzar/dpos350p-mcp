"""Fake "Service" device, written from the contract app/src/sv_cmd.h and not from the PC program."""
import json
import random
import struct

from dposlib import proto as P

SID = '32c05000-0c806948-1c0e4e3c-02a40c58'          # a made-up CPU serial number
CHECKS = ['Firmware', 'Calibration', 'Internal disk', 'Memory', 'FPGA', 'Battery', 'Wi-Fi module']


def image(size, seed=1):
    return random.Random(seed).randbytes(size)


class Device:
    """A transport (write/read) with the device behind it.  Faults are set by attributes."""

    def __init__(self, flash=None, build=b'SERVICE', **info):
        self.flash = image(0x200000) if flash is None else flash
        self.build = build
        n = len(self.flash)
        self.flash_info = dict(jedec='ef4015', name='Winbond W25Q16JV', bytes=n, sfdp_bytes=n, jedec_bytes=n, wrap_bytes=n,
                               undetermined=False, incomplete=False, silent=False)
        self.flash_info.update(info)
        self.extra = {}                      # members added to the JSON answers
        self.details = {}                    # check name -> detail text
        self.parser = P.Parser(max_payload=P.MAX_REQ_PAYLOAD)
        self.out = bytearray()
        self.reads = []                      # (address, length) of every NOR_READ
        self.results = []                    # SV_RESULT bytes
        self.flips = {}                      # address -> {number of the read of that address: value}
        self.short = {}                      # address -> list of answer lengths for its next reads
        self.busy = 0                        # answer this many NOR_READs with E_BUSY
        self.break_after = None              # the cable is pulled after this many NOR_READs
        self.mute_after = None               # or the device stops answering
        self.broken = False
        self.seen = {}

    # ---- transport ----
    def write(self, b):
        if self.broken:
            raise ConnectionError('USB: no such device')
        for f in self.parser.feed(b):
            if self.mute_after is not None and len(self.reads) >= self.mute_after:
                continue
            if f.ver != 2:
                status, rp = P.E_VERSION, P.error_payload(2, 'protocol major version')
            else:
                status, rp = self.handle(f.cmd, f.payload)
            if not self.broken:
                self.out += P.encode(f.cmd, f.seq, rp, P.F_RESPONSE, status, ver=2)

    def read(self, timeout):
        if self.broken:
            raise ConnectionError('USB: no such device')
        r, self.out = bytes(self.out), bytearray()
        return r

    def close(self):
        pass

    # ---- commands ----
    def handle(self, cmd, p):
        if cmd == 0x0001:
            return P.OK, p
        if cmd == 0x0002:
            return P.OK, P.Info(proto_major=2, caps=1 << 15, max_resp_payload=65536, plugin_build=self.build).pack()
        if cmd == 0x0F12:
            return self.nor_read(p)
        if cmd in (0x0F30, 0x0F31):
            j = dict(app='Service', app_version='1.0', level=2, firmware='2025-06-19', firmware_ok=True, loader='2.6.0',
                     flash=self.flash_info, battery_pct=82, charging=False, wifi=None)
            if cmd == 0x0F31:
                j['checks'] = [dict(name=n, result='not_installed' if n == 'Wi-Fi module' else 'ok',
                                    detail=self.details.get(n, '')) for n in CHECKS]
            j.update(self.extra)
            return P.OK, json.dumps(j).encode('ascii')
        if cmd == 0x0F32:
            if len(p) != 1:
                return P.E_BAD_LEN, b''
            if p[0] > 1:
                return P.E_BAD_ARG, b''
            self.results.append(p[0])
            return P.OK, b''
        return P.E_UNKNOWN_CMD, P.error_payload(0, 'unknown command')

    def nor_read(self, p):
        if len(p) != 8:
            return P.E_BAD_LEN, b''
        addr, n = struct.unpack('<II', p)
        if not 1 <= n <= 65536 or addr + n > self.flash_info['bytes']:
            return P.E_RANGE, b''
        if self.busy:
            self.busy -= 1
            return P.E_BUSY, b''
        if self.break_after is not None and len(self.reads) >= self.break_after:
            self.broken = True
            return P.OK, b''
        self.reads.append((addr, n))
        data = bytearray(self.flash[addr:addr + n])
        for a, values in self.flips.items():
            if addr <= a < addr + n:
                k = self.seen[a] = self.seen.get(a, 0) + 1
                if k in values:
                    data[a - addr] = values[k]
        if self.short.get(addr):
            data = data[:self.short[addr].pop(0)]
        return P.OK, bytes(data)
