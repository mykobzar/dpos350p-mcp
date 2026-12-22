#!/usr/bin/env python3
"""F2-U: receive calibration of a FAST FPGA design variant — a copy of the 0xF2EA file under the variant number (same RTL, different placement and USERCODE).

The FPGA design calibration file (`CAL/<SID>_<build>.cal`, layout — tools/c1/app/core/rxcal_calc.c: 64-byte header, usercode u32 at
offset 32, zlib CRC-32 at offset 60 — over the file with the crc field = 0) is bound to the build number (rxcal_file_check: RXFC_USERCODE).
The F2-U variants are builds of the same RTL as 0xF2EA with a different number: the positions of data lines and lane clocks sit in the I/O cells
(IODELAY, IDDR, OSER8/OSER4 at the pins) — the same for all placements, so the calibration is not captured again (the F2-U task), but the
0xF2EA file is taken. Validity on the device is checked by f2_lanes in `--f2` (|fraction| ≤ 0.1 sample, whole cycles 0).

  cal_rekey.py fetch --out FOLDER [--port wifi] [--build 0xF2EA]
      read-only: /apps/C1TEST/CAL/*_0000<build>.cal -> FOLDER (check of the device CRC-32 and the file header); the device is in the loader;
  cal_rekey.py make FILE.cal --usercode 0xF2F0 --out FOLDER
      PC: a new file <SID>_0000F2F0.cal — the header is the same except usercode and CRC; sections byte for byte. Installed by the installer
      (`tools/l3/installer.py cal --name C1TEST ...`, with --yes and DPOS_ROLLOUT_OK=1).
Exit: 0 — done; 1 — file not valid (format, CRC, number); 2 — argument or read error."""
import argparse
import hashlib
import os
import re
import struct
import sys
import zlib

MAGIC = (0x534F5044, 0x004C4143)
HDR, H_TOTAL, H_SID, H_UC, H_NSEC, H_CRC = 64, 12, 16, 32, 40, 60
NAME_RE = re.compile(r'^([0-9A-F]{32})_([0-9A-F]{8})\.cal$')
APP = 'C1TEST'


class Bad(Exception):
    pass


def file_crc(f, total):
    c = zlib.crc32(f[:H_CRC])
    c = zlib.crc32(b'\0\0\0\0', c)
    return zlib.crc32(f[HDR:total], c) & 0xFFFFFFFF


def check(f):
    """Like rxcal_file_check without SID: -> (sid hex, usercode, total). Otherwise Bad."""
    if len(f) < HDR or struct.unpack_from('<II', f) != MAGIC or struct.unpack_from('<HH', f, 8) != (1, HDR):
        raise Bad('not a calibration file (header)')
    total = struct.unpack_from('<I', f, H_TOTAL)[0]
    if total < HDR or total > len(f) or total & 3:
        raise Bad('length in the header %d with file %d' % (total, len(f)))
    if file_crc(f, total) != struct.unpack_from('<I', f, H_CRC)[0]:
        raise Bad('CRC mismatch')
    pos, n = HDR, struct.unpack_from('<H', f, H_NSEC)[0]
    for _ in range(n):
        if total - pos < 8:
            raise Bad('sections do not fit')
        ln = struct.unpack_from('<I', f, pos + 4)[0]
        pos += 8
        if ((ln + 3) & ~3) > total - pos:
            raise Bad('section longer than the file')
        pos += (ln + 3) & ~3
    if pos != total:
        raise Bad('extra data after the sections')
    sid = ''.join('%08X' % struct.unpack_from('<I', f, H_SID + 4 * i)[0] for i in range(4))
    return sid, struct.unpack_from('<I', f, H_UC)[0], total


def rekey(f, usercode):
    """-> new file: usercode and CRC replaced, the rest byte for byte."""
    sid, uc0, total = check(f)
    g = bytearray(f[:total])
    struct.pack_into('<I', g, H_UC, usercode)
    struct.pack_into('<I', g, H_CRC, 0)
    struct.pack_into('<I', g, H_CRC, file_crc(bytes(g), total))
    g = bytes(g)
    if check(g) != (sid, usercode, total) or g[:H_UC] != f[:H_UC] or g[H_UC + 4:H_CRC] != f[H_UC + 4:H_CRC] or g[HDR:] != f[HDR:total]:
        raise Bad('the new file does not match the old one outside the usercode/CRC fields')
    return sid, uc0, g


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    sub = ap.add_subparsers(dest='cmd', required=True)
    p = sub.add_parser('fetch')
    p.add_argument('--out', required=True)
    p.add_argument('--port', default='wifi')
    p.add_argument('--build', type=lambda s: int(s, 0), default=0xF2EA)
    p = sub.add_parser('make')
    p.add_argument('src')
    p.add_argument('--usercode', type=lambda s: int(s, 0), required=True)
    p.add_argument('--out', required=True)
    a = ap.parse_args(argv)
    os.makedirs(a.out, exist_ok=True)
    try:
        if a.cmd == 'make':
            f = open(a.src, 'rb').read()
            m = NAME_RE.match(os.path.basename(a.src))
            sid, uc0, g = rekey(f, a.usercode)
            if m and (m.group(1) != sid or int(m.group(2), 16) != uc0):
                raise Bad('file name (%s) does not match the header (SID %s, build %08X)' % (os.path.basename(a.src), sid, uc0))
            if not 0 < a.usercode <= 0xFFFF:
                raise Bad('build number is 16 bits')
            dst = os.path.join(a.out, '%s_%08X.cal' % (sid, a.usercode))
            open(dst, 'wb').write(g)
            print('%s: build %08X -> %08X, SID %s, %d bytes, sha256 %s' % (dst, uc0, a.usercode, sid, len(g), hashlib.sha256(g).hexdigest()))
            return 0
        here = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..'))
        if here not in sys.path:
            sys.path.insert(0, here)
        from mcpscope.tools.l1 import link as L
        link = L.DposLink(a.port)
        root = '/apps/%s/CAL' % APP
        lst = L.file_list(link, root) or []
        got = 0
        for n, size, attr in lst:
            m = NAME_RE.match(n)
            if attr & 0x10 or not m or int(m.group(2), 16) != a.build:
                continue
            d = L.file_read_all(link, root + '/' + n)            # with the device CRC-32 check
            sid, uc, total = check(d)
            if sid != m.group(1) or uc != a.build:
                raise Bad('%s: header (SID %s, build %08X) does not match the name' % (n, sid, uc))
            open(os.path.join(a.out, n), 'wb').write(d)
            print('%s -> %s (%d bytes, sha256 %s)' % (root + '/' + n, a.out, len(d), hashlib.sha256(d).hexdigest()))
            got += 1
        if not got:
            print('no file of build %08X in %s' % (a.build, root))
            return 1
        return 0
    except Bad as e:
        print('NOT VALID: %s' % e)
        return 1
    except OSError as e:
        print('error: %s' % e)
        return 2


if __name__ == '__main__':
    sys.exit(main())
