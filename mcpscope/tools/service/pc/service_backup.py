#!/usr/bin/env python3
"""PC side of the app "Service": save a backup of the firmware flash, compare two backups, save a report.

    service_backup.py save [--out DIR]     the device must show "Copy to PC"
    service_backup.py compare A B          what differs between two images, by area
    service_backup.py report [--out FILE]  device info and check results for a public issue (same screen)

The device is only read: the contract is ../app/src/sv_cmd.h.  Existing files are never overwritten.
Exit code of "save": 0 good copy, 1 copy saved but unreliable, 2 nothing saved.
Exit code of "compare": 0 equal, 1 different, 2 error.
"""
import argparse
import datetime
import hashlib
import json
import os
import re
import struct
import sys
import tempfile
import time

sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..', '..', '..', 'host')))
from dposlib import proto as P  # noqa: E402
from dposlib.client import Dpos, DposError, LinkError  # noqa: E402

VERSION = '1.0'
TRANSPORT = 'usb2-pyusb'            # control channel of the bare apps: EP2 of interface 0
SV_INFO, SV_REPORT, SV_RESULT = 0x0F30, 0x0F31, 0x0F32
CHUNK = 65536                       # largest NOR_READ of the contract
SECTOR = 4096                       # unit of the third read
MAX_SIZE = 0x1000000                # reach of a 3-byte address
STOCK_SIZE = 0x200000               # the flash size the stock firmware expects
CHUNK_TIMEOUT = 5.0
TRIES, BUSY_TRIES, BUSY_PAUSE = 3, 25, 0.2
LIST_LIMIT = 64                     # places listed in the text file
LINK_ERRORS = (LinkError, OSError)  # OSError covers ConnectionError and USB errors

AREAS = [                           # docs/09-reference/boot-and-flash.md
    (0x000000, 0x018000, 'boot code'),
    (0x018000, 0x058000, 'updater'),
    (0x058000, 0x0A8000, 'logo'),
    (0x0A8000, 0x13E856, 'firmware'),
    (0x13E856, 0x1EB000, 'unused space'),
    (0x1EB000, 0x1EC000, 'calibration: ADC clock phases'),
    (0x1EC000, 0x1F0000, 'calibration: spectrum analyzer'),
    (0x1F0000, 0x1F2000, 'calibration: by generator'),
    (0x1F2000, 0x1F3000, 'calibration: factory test, generator'),
    (0x1F3000, 0x1FB000, 'settings (language, presets, factory test flags)'),
    (0x1FB000, 0x200000, 'calibration: gain and offset'),
    (0x200000, MAX_SIZE, 'beyond 2 MB'),
]


class Stop(Exception):
    """Nothing to save; the text is the message for the user."""


# ---- device ----
def connect(spec=None):
    try:
        d = Dpos(spec or TRANSPORT, timeout=3.0)
    except (OSError, ImportError) as e:
        raise Stop('device not found (%s).\nOn the device choose Backup, "Copy to PC", and connect the USB cable.' % e)
    return d


def check_app(d):
    try:
        info = d.get_info()
    except (DposError,) + LINK_ERRORS as e:
        raise Stop('the device does not answer (%s). Is "Copy to PC" on the screen?' % e)
    if info.plugin_build.rstrip(b'\0') != b'SERVICE':
        raise Stop('the running app is not "Service". Start it and choose Backup, "Copy to PC".')
    return info


def get_json(d, cmd):
    try:
        j = json.loads(d.request(cmd).decode('ascii'))
        if not isinstance(j, dict) or not isinstance(j.get('flash'), dict):
            raise ValueError('no flash member')
    except (DposError, ValueError) + LINK_ERRORS as e:
        raise Stop('cannot read the device info (%s)' % e)
    return j


def read_chunk(d, addr, n):
    """One NOR_READ. → (bytes received, at most n; error text or None).  Link errors are raised."""
    best, err, tries, busy = b'', None, 0, 0
    while tries < TRIES:
        try:
            r = d.request(P.NOR_READ, struct.pack('<II', addr, n), timeout=CHUNK_TIMEOUT)
        except DposError as e:
            if e.status == P.E_BUSY and busy < BUSY_TRIES:
                busy += 1
                time.sleep(BUSY_PAUSE)
                continue
            err = str(e)
        else:
            if len(r) == n:
                return r, None
            err = 'answer of %d bytes instead of %d' % (len(r), n)
            if len(best) < len(r) < n:
                best = r
        tries += 1
    return best, err


class Pass:
    """One read of the flash: data (0xFF where not read), a mask of read bytes, the link error if it broke."""

    def __init__(self, size):
        self.data, self.got = bytearray(b'\xff' * size), bytearray(size)
        self.lost, self.errors = None, []


def read_pass(d, size, ranges, label, progress):
    p = Pass(size)
    total, done = sum(b - a for a, b in ranges), 0
    chunk = min(CHUNK, d.info.max_resp_payload or CHUNK)
    for a, b in ranges:
        for addr in range(a, b, chunk):
            n = min(chunk, b - addr)
            try:
                data, err = read_chunk(d, addr, n)
            except LINK_ERRORS as e:
                p.lost = str(e)
                return p
            p.data[addr:addr + len(data)] = data
            p.got[addr:addr + len(data)] = b'\1' * len(data)
            if err:
                p.errors.append('0x%06X: %s' % (addr, err))
            done += n
            if progress:
                progress(label, done, total)
    return p


# ---- evaluation of the reads ----
def ranges_of(positions):
    """Sorted positions → [(start, end), ...]."""
    out = []
    for i in positions:
        if out and out[-1][1] == i:
            out[-1][1] = i + 1
        else:
            out.append([i, i + 1])
    return [tuple(r) for r in out]


def differing_sectors(a, b):
    """Sectors that are not read and equal in both passes, merged to ranges."""
    size, out = len(a.data), []
    for s in range(0, size, SECTOR):
        e = min(s + SECTOR, size)
        if a.data[s:e] != b.data[s:e] or 0 in a.got[s:e] or 0 in b.got[s:e]:
            if out and out[-1][1] == s:
                out[-1][1] = e
            else:
                out.append([s, e])
    return [tuple(r) for r in out]


def merge(passes, sectors):
    """→ (image, unstable positions, unstable positions without two equal reads, never read, read only once)."""
    size = len(passes[0].data)
    image = bytearray(passes[0].data)
    unstable, undecided, missing, once = [], [], [], []
    for a, b in sectors:
        for i in range(a, b):
            v = [p.data[i] for p in passes if p.got[i]]
            if not v:
                missing.append(i)
                continue
            best = max(v, key=v.count)          # the value read most often; on a tie the first one
            image[i] = best
            if len(v) == 1:
                once.append(i)
            elif v.count(v[0]) != len(v):
                unstable.append(i)
                if v.count(best) < 2:
                    undecided.append(i)
    assert len(image) == size
    return bytes(image), unstable, undecided, missing, once


def read_flash(d, size, progress=None):
    """Two full reads and a third one where they differ. → (image, problems); problems are lines for the text file."""
    passes = [read_pass(d, size, [(0, size)], 'read 1 of 2', progress)]
    if not passes[0].lost:
        passes.append(read_pass(d, size, [(0, size)], 'read 2 of 2', progress))
    if len(passes) == 2:
        sectors = differing_sectors(*passes)
        if sectors and not passes[1].lost:
            passes.append(read_pass(d, size, sectors, 'read 3, differing places', progress))
    else:
        sectors = [(0, size)]
    if len(passes) == 1:
        end = passes[0].got.rfind(1) + 1
        image = bytes(passes[0].data[:end])
        unstable, undecided, once = [], [], []
        missing = [i for i in range(size) if not passes[0].got[i]]
    else:
        image, unstable, undecided, missing, once = merge(passes, sectors)
    if not any(1 in p.got for p in passes):
        why = [p.lost for p in passes if p.lost] or passes[0].errors[:1]
        raise Stop('nothing could be read from the flash (%s)' % (why[0] if why else 'no data'))
    if missing and missing[-1] == size - 1:     # an unread tail is cut off, not filled
        cut = ranges_of(missing)[-1][0]
        image = image[:cut]

    problems = []
    lost = [p.lost for p in passes if p.lost]
    if lost:
        problems.append('The link broke during read %d: %s' % (len(passes), lost[0]))
    if len(passes) == 1 or (len(passes) == 2 and passes[1].lost and once):
        problems.append('The flash was not read twice: the copy is not verified.')
    for title, pos in (('Unstable places (the reads differ)', unstable),
                       ('Unstable places without two equal reads (the first value is in the image)', undecided),
                       ('Places never read (filled with FF, or cut off at the end)', missing),
                       ('Places read only once (not verified)', once)):
        if pos:
            r = ranges_of(pos)
            problems.append('%s: %d bytes in %d places' % (title, len(pos), len(r)))
            problems += ['  0x%06X-0x%06X' % (a, b - 1) for a, b in r[:LIST_LIMIT]]
            if len(r) > LIST_LIMIT:
                problems.append('  ... %d more places not listed' % (len(r) - LIST_LIMIT))
    errors = [e for p in passes for e in p.errors]
    if errors and problems:
        problems += ['Device errors:'] + ['  ' + e for e in errors[:LIST_LIMIT]]
    return image, problems


# ---- files ----
def write_new(path, data):
    """Write through a temporary name; never replaces an existing file (FileExistsError)."""
    fd, tmp = tempfile.mkstemp(prefix='.', suffix='.tmp', dir=os.path.dirname(path) or '.')
    try:
        with os.fdopen(fd, 'wb') as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        try:
            os.link(tmp, path)
        except FileExistsError:
            raise
        except OSError:                              # a file system without hard links
            os.close(os.open(path, os.O_CREAT | os.O_EXCL | os.O_WRONLY))
            os.replace(tmp, path)
    finally:
        if os.path.exists(tmp):
            os.unlink(tmp)


def free_stem(directory, stem):
    k, name = 1, stem
    while any(os.path.lexists(os.path.join(directory, name + x)) for x in ('.bin', '.sha256', '.txt')):
        k += 1
        name = '%s-%d' % (stem, k)
    return name


def clean(text, limit=200):
    """Device text for a file: printable ASCII; a CPU serial number (4 words of 8 hex digits) is hidden."""
    s = ''.join(c if 0x20 <= ord(c) < 0x7f else ' ' for c in str(text))

    def hide(m):
        return '[hidden]' if len(re.sub(r'0x|[^0-9a-fA-F]', '', m[0])) == 32 else m[0]
    word = r'(?:0x)?[0-9a-fA-F]{8}'
    return re.sub(r'(?<![0-9a-fA-F])%s(?:[-:_, ]{0,2}%s)*(?![0-9a-fA-F])' % (word, word), hide, s)[:limit]


def mb(n):
    if not isinstance(n, int) or n <= 0:
        return 'not known'
    return '%g MB' % (n / 1048576) if n >= 1048576 else '%g KB' % (n / 1024)


def chip_line(flash):
    j = clean(flash.get('jedec', '')).upper()
    j = ' '.join(j[i:i + 2] for i in range(0, len(j), 2))
    return '%s (%s)' % (clean(flash.get('name') or 'Unknown'), j or 'no code')


def size_sources(flash):
    return 'SFDP table: %s; JEDEC code: %s; repeat of the data: %s' % tuple(
        mb(flash.get(k)) for k in ('sfdp_bytes', 'jedec_bytes', 'wrap_bytes'))


def check_word(v):
    return {True: 'OK', False: 'FAIL'}.get(v, 'not checked')


# ---- save ----
def save(d, out_dir, progress=None, now=None):
    """→ (exit code, path of the image)."""
    check_app(d)
    info = get_json(d, SV_INFO)
    try:
        return save_copy(d, info, out_dir, progress, now)
    except (Stop, OSError) as e:                     # the device screen is waiting: tell it that the copy failed
        send_result(d, False)
        if isinstance(e, Stop):
            raise
        raise Stop('cannot write the files: %s' % e)


def save_copy(d, info, out_dir, progress, now):
    flash = info['flash']
    claimed = flash.get('bytes')
    if flash.get('silent'):
        raise Stop('the flash chip does not answer: no backup is possible')
    if not isinstance(claimed, int) or claimed <= 0:
        raise Stop('the device could not find the flash size: no backup is possible')
    size = min(claimed, MAX_SIZE)
    os.makedirs(out_dir, exist_ok=True)

    image, problems = read_flash(d, size, progress)
    if image.count(0xFF) == len(image) or image.count(0) == len(image):
        raise Stop('all bytes read are %02X: the flash chip does not answer, no backup saved' % image[0])
    if flash.get('undetermined'):
        problems.insert(0, 'The size of the flash chip is not determined.')
    if flash.get('incomplete') or claimed > MAX_SIZE:
        problems.insert(0, 'The copy is INCOMPLETE: the chip is larger than what was copied.')

    warnings = []
    if len({flash.get(k) for k in ('sfdp_bytes', 'jedec_bytes', 'wrap_bytes') if flash.get(k)}) > 1:
        warnings.append('The sources of the flash size disagree.')
    if size < STOCK_SIZE:
        warnings.append('The flash is smaller than 2 MB; the stock firmware expects 2 MB.')
    if info.get('firmware_ok') is False:
        warnings.append('The firmware check of the device failed.')

    now = now or datetime.datetime.now()
    mark = '-UNRELIABLE' if problems else ''
    stem = free_stem(out_dir, 'dpos-flash-%s%s' % (now.strftime('%Y%m%d-%H%M%S'), mark))
    path = os.path.join(out_dir, stem + '.bin')
    digest = hashlib.sha256(image).hexdigest()
    text = ['DPOS350P flash backup (service_backup %s)' % VERSION,
            'Result: %s' % ('UNRELIABLE, see Problems' if problems else 'GOOD, two equal reads'),
            'Date: %s' % now.strftime('%Y-%m-%d %H:%M:%S'),
            'Image: %s.bin, %d bytes' % (stem, len(image)),
            'SHA-256: %s' % digest,
            'Flash chip: %s' % chip_line(flash),
            'Flash size: %s (%d bytes)' % (mb(claimed), claimed),
            'How the size was found: ' + size_sources(flash),
            'Firmware: %s, check %s' % (clean(info.get('firmware', 'unknown')), check_word(info.get('firmware_ok'))),
            '', 'Problems:'] + (problems or ['none']) + ['', 'Warnings:'] + (warnings or ['none']) + [
            '', 'This image holds FNIRSI firmware and the calibration of this unit.',
            'Do not publish it and do not write it to another unit.', '']
    write_new(path, image)
    write_new(os.path.join(out_dir, stem + '.sha256'), ('%s  %s.bin\n' % (digest, stem)).encode())
    write_new(os.path.join(out_dir, stem + '.txt'), '\n'.join(text).encode('ascii', 'replace'))
    send_result(d, not problems)
    for w in warnings:
        print('Warning: ' + w)
    if problems:
        print('\n'.join(problems))
        print('UNRELIABLE copy saved: ' + path)
        return 1, path
    print('Good copy saved: ' + path)
    return 0, path


def send_result(d, good):
    try:
        d.request(SV_RESULT, bytes([0 if good else 1]), timeout=2.0)
    except (DposError,) + LINK_ERRORS as e:
        print('Note: the device was not told the result (%s).' % e)


# ---- compare ----
def compare(a, b):
    """Lines describing the difference of two images → (lines, equal)."""
    lines, equal = [], a == b
    if len(a) != len(b):
        lines.append('Sizes differ: %d and %d bytes.' % (len(a), len(b)))
    for start, end, name in AREAS:
        x, y = a[start:end], b[start:end]
        if not x and not y:
            continue
        n = min(len(x), len(y))
        diff = [start + i for s in range(0, n, SECTOR) if x[s:s + SECTOR] != y[s:s + SECTOR]
                for i in range(s, min(s + SECTOR, n)) if x[i] != y[i]]
        what = []
        if diff:
            what.append('%d bytes differ, 0x%06X-0x%06X' % (len(diff), diff[0], diff[-1]))
        if len(x) != len(y):
            what.append('%d bytes only in %s' % (abs(len(x) - len(y)), 'A' if len(x) > len(y) else 'B'))
        lines.append('%-50s %s' % (name, '; '.join(what) if what else 'equal'))
    lines.append('The images are equal.' if equal else 'The images are DIFFERENT.')
    return lines, equal


# ---- report ----
def report_text(j):
    """Text for a public issue.  Built only from the named members of SV_REPORT: nothing from the PC, no serial number."""
    flash = j['flash']
    version = lambda v: clean(v) if v else 'not known'
    out = ['DPOS350P report (app Service %s, service_backup %s)' % (version(j.get('app_version')), VERSION), '',
           'Firmware: %s' % version(j.get('firmware')),
           'Firmware check: %s' % check_word(j.get('firmware_ok')),
           'Loader: %s' % version(j.get('loader')),
           'Flash chip: %s' % chip_line(flash),
           'Flash size: %s (%s)' % (mb(flash.get('bytes')), size_sources(flash))]
    flags = [k for k in ('undetermined', 'incomplete', 'silent') if flash.get(k)]
    if flags:
        out.append('Flash size flags: ' + ', '.join(flags))
    batt = j.get('battery_pct')
    out += ['Battery: %s' % ('%d %%' % batt if isinstance(batt, int) else 'not known'),
            'Charging: %s' % ('yes' if j.get('charging') else 'no'),
            'Wi-Fi module: %s' % (clean(j['wifi']) if j.get('wifi') else 'not installed'), '', 'Checks:']
    words = {'ok': 'OK', 'fail': 'FAIL', 'not_installed': 'Not installed', 'not_run': 'not run'}
    checks = [c for c in j.get('checks') or [] if isinstance(c, dict)]
    for c in checks:
        line = '- %s: %s' % (clean(c.get('name', '?')), words.get(c.get('result'), 'not known'))
        if c.get('detail'):
            line += ' (%s)' % clean(c['detail'])
        out.append(line)
    if not checks:
        out.append('- none')
    return '\n'.join(out) + '\n'


def report(d, out=None, now=None):
    check_app(d)
    text = report_text(get_json(d, SV_REPORT))
    if out is None:
        stamp = (now or datetime.datetime.now()).strftime('%Y%m%d-%H%M%S')
        out, k = 'dpos-report-%s.txt' % stamp, 1
        while os.path.lexists(out):
            k += 1
            out = 'dpos-report-%s-%d.txt' % (stamp, k)
    try:
        write_new(out, text.encode('ascii', 'replace'))
    except FileExistsError:
        raise Stop('%s already exists; choose another name' % out)
    except OSError as e:
        raise Stop('cannot write %s: %s' % (out, e))
    print(text + '\nSaved: ' + out)
    return out


# ---- command line ----
def show_progress(label, done, total):
    print('\r%s: %d / %d KB' % (label, done // 1024, total // 1024), end='\n' if done >= total else '', flush=True)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--port', help='transport (default: the USB link of the app)')
    sub = ap.add_subparsers(dest='action', required=True)
    s = sub.add_parser('save', help='save a backup of the flash')
    s.add_argument('--out', default='dpos-backups', help='folder (default: %(default)s)')
    c = sub.add_parser('compare', help='compare two images')
    c.add_argument('a')
    c.add_argument('b')
    r = sub.add_parser('report', help='save a report for a public issue')
    r.add_argument('--out', help='file (default: dpos-report-<date>.txt)')
    args = ap.parse_args(argv)
    try:
        if args.action == 'compare':
            data = []
            for p in (args.a, args.b):
                with open(p, 'rb') as f:
                    data.append(f.read(MAX_SIZE + 1))
                if len(data[-1]) > MAX_SIZE or not data[-1]:
                    raise Stop('%s is not a flash image' % p)
                if 'UNRELIABLE' in os.path.basename(p):
                    print('Warning: %s is marked as an unreliable copy.' % os.path.basename(p))
            lines, equal = compare(*data)
            print('\n'.join(lines))
            return 0 if equal else 1
        d = connect(args.port)
        try:
            if args.action == 'save':
                return save(d, args.out, show_progress)[0]
            report(d, args.out)
            return 0
        finally:
            try:
                d.close()
            except LINK_ERRORS:
                pass
    except (Stop, OSError) as e:
        print('Error: %s' % e, file=sys.stderr)
        return 2


if __name__ == '__main__':
    sys.exit(main())
