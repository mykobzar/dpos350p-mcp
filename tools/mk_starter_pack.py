#!/usr/bin/env python3
"""Build the starter pack: one zip archive whose content is copied to the root of the device's internal disk.

Usage: mk_starter_pack.py [--out-dir DIR]    build dpos350p-starter-<version>.zip in DIR (default: the current folder)
       mk_starter_pack.py --print            print the name, the size and the sha256 of the archive, write nothing

The archive holds the loader as DPOSMCP.BIN, the app folder apps/SERVICE/ and one text file, STARTER.TXT, with the
steps and the sha256 of every file. The paths in the archive are the paths on the device disk: there is no folder
around them.

The archive is reproducible: its bytes depend only on the input files. The files are stored without compression, in
a fixed order, with a fixed time and fixed attributes, and the archive is written by this script itself, not by a zip
library.

It refuses to build (exit code 1, no archive) if
  - a file it packs is missing, or its sha256 differs from release/SHA256SUMS;
  - release/SERVICE/ holds a file that release/SHA256SUMS does not list, or lacks one that it lists;
  - the loader file does not pass the checks stage 0 applies (tools/mkplugin.py check);
  - a file of the app folder does not have the length and the CRC-32 that its APP.INF states;
  - a file looks like a FNIRSI update file. No FNIRSI file and no .iso may ever be in the archive.
"""
import hashlib
import os
import struct
import sys
import zlib

TOOLS = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(TOOLS)
sys.path.insert(0, TOOLS)
import mkplugin  # noqa: E402

RELEASE = os.path.join(ROOT, 'release')
SUMS = os.path.join(RELEASE, 'SHA256SUMS')

# The version of the pack is the version of the loader in it. Change it together with LOADER_VERSION whenever
# release/loader/DPOSMCP.BIN changes; if only the app changes, add a suffix ("3.0.0-2"), so that a changed archive
# never keeps an old name.
VERSION = '3.0.0'
LOADER_VERSION = '3.0.0'
APP_DIR = 'SERVICE'
APP_TITLE = 'Service 1.0'
NAME = 'dpos350p-starter-%s.zip' % VERSION
README_NAME = 'STARTER.TXT'
PAGE_URL = 'https://mykobzar.github.io/dpos350p-mcp/'
URL = PAGE_URL + NAME
DOCS_URL = 'https://github.com/mykobzar/dpos350p-mcp/blob/main/docs/02-install/4-loader.md'
# One fixed time for every entry (a zip entry has no time zone). It is the day this version of the pack was defined.
ZIP_TIME = (2026, 12, 25, 0, 0, 0)
FILE_ATTR = 0o100644 << 16              # a regular file, rw-r--r--
UPDATE_FILE_PREFIX = b'DPOS350P'        # every FNIRSI update file of this device starts with it


class Refusal(Exception):
    """The reason no archive is built."""


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def read_sums(path=None):
    """release/SHA256SUMS as {path inside release/: sha256}."""
    sums = {}
    with open(path or SUMS, encoding='ascii') as f:
        for line in f:
            if line.strip():
                digest, name = line.split(None, 1)
                sums[name.strip()] = digest
    return sums


def checked(release, sums, rel):
    """The bytes of release/<rel>, only if they have the sha256 of SHA256SUMS."""
    if rel not in sums:
        raise Refusal('release/SHA256SUMS does not list %s' % rel)
    path = os.path.join(release, *rel.split('/'))
    if not os.path.isfile(path):
        raise Refusal('missing file: release/%s' % rel)
    with open(path, 'rb') as f:
        data = f.read()
    got = sha256(data)
    if got != sums[rel]:
        raise Refusal('release/%s has sha256 %s, but release/SHA256SUMS says %s' % (rel, got, sums[rel]))
    return data


def check_app(files):
    """The app folder is whole by the loader's own rule: every file has the length and CRC-32 of its sum. line in
    APP.INF, and no file is outside that list."""
    listed = {}
    for line in files['APP.INF'].decode('ascii').splitlines():
        if line.startswith('sum.'):
            name, value = line[4:].split('=', 1)
            size, crc = value.split(',')
            listed[name] = (int(size), int(crc, 16))
    if set(listed) != set(files) - {'APP.INF'}:
        raise Refusal('release/%s: APP.INF lists %s, the folder holds %s'
                      % (APP_DIR, sorted(listed), sorted(set(files) - {'APP.INF'})))
    for name, (size, crc) in sorted(listed.items()):
        if (len(files[name]), zlib.crc32(files[name]) & 0xffffffff) != (size, crc):
            raise Refusal('release/%s/%s does not have the length and CRC-32 that APP.INF states' % (APP_DIR, name))


def collect(release=None):
    """[(path on the device disk, bytes)] without the text file, in the order of the archive. Raises Refusal."""
    release = release or RELEASE
    sums = read_sums(os.path.join(release, 'SHA256SUMS'))
    loader = checked(release, sums, 'loader/DPOSMCP.BIN')
    problem = mkplugin.check(loader)
    if problem:
        raise Refusal('release/loader/DPOSMCP.BIN is not a loader file stage 0 accepts: %s' % problem)

    listed = sorted(p[len(APP_DIR) + 1:] for p in sums if p.startswith(APP_DIR + '/'))
    on_disk = []
    app_root = os.path.join(release, APP_DIR)
    for folder, _, names in os.walk(app_root):
        for name in names:
            on_disk.append(os.path.relpath(os.path.join(folder, name), app_root).replace(os.sep, '/'))
    extra = sorted(set(on_disk) - set(listed))
    if extra:
        raise Refusal('release/%s holds files that release/SHA256SUMS does not list: %s' % (APP_DIR, ', '.join(extra)))
    app = {name: checked(release, sums, APP_DIR + '/' + name) for name in listed}
    if 'APP.INF' not in app:
        raise Refusal('release/SHA256SUMS lists no %s/APP.INF' % APP_DIR)
    check_app(app)

    # The description of the app goes after its other files and the loader goes last: a copy that stops halfway
    # leaves an app the loader shows as not fully installed, or no loader file at all.
    names = sorted(n for n in app if n != 'APP.INF') + ['APP.INF']
    return no_update_file([('apps/%s/%s' % (APP_DIR, n), app[n]) for n in names] + [('DPOSMCP.BIN', loader)])


def no_update_file(entries):
    for path, data in entries:
        if path.lower().endswith('.iso') or data.startswith(UPDATE_FILE_PREFIX):
            raise Refusal('%s looks like a FNIRSI update file; it must never be in the archive' % path)
    return entries


def readme(entries):
    """STARTER.TXT: what to do and what the device shows. ASCII, CRLF line ends, so that every editor shows it right."""
    folder = NAME[:-4]
    lines = [
        'Starter pack %s of the dpos350p-mcp project' % VERSION,
        '',
        'The loader %s and the app %s for a FNIRSI DPOS350P that already' % (LOADER_VERSION, APP_TITLE),
        'has stage 0. Install the patched update file first and wait for the',
        'oscilloscope screen: %s' % PAGE_URL,
        'Nothing in this pack is a FNIRSI file.',
        '',
        'BEFORE YOU COPY',
        '',
        '- The battery must be at 40 % or more.',
        '- Back up the internal disk first: copy everything that is on it to the PC.',
        '- Do not delete, move or replace any other file or folder on the disk. They are',
        '  the device\'s own data and, in the folder apps, other apps and their',
        '  calibration files.',
        '- If the disk already has DPOSMCP.BIN or apps/%s from an earlier version:' % APP_DIR,
        '  the copy replaces them and keeps no copy of the old ones. Copy the old ones',
        '  to the PC first, or update with the installer instead',
        '  (docs/03-loader/update.md and docs/03-loader/apps.md of the project).',
        '',
        'COPY',
        '',
        '1. On the device open System -> "USB connect" and connect the cable. The disk',
        '   of the device appears on the PC.',
        '2. Copy the file DPOSMCP.BIN and the folder apps to the top level of that disk.',
        '   If your PC unpacked the archive into a folder named %s,' % folder,
        '   copy what is inside that folder, not the folder itself.',
        '   If the disk already has a folder apps, open it and copy the folder %s' % APP_DIR,
        '   into it. Never let the PC replace the whole folder apps.',
        '3. Eject the disk on the PC ("Eject", "Safely remove") and wait until the PC',
        '   says it is done. Only then everything is written to the device.',
        '4. Check the copy. Connect the disk again, open',
        '   %s' % PAGE_URL,
        '   and choose DPOSMCP.BIN from the device disk under "Check a file". The page',
        '   must answer: This is release/loader/DPOSMCP.BIN. Any other answer: copy the',
        '   file again and do not start the device with it. Eject the disk again.',
        '5. Unplug the cable. Switch the device off and on without touching the screen.',
        '',
        'WHAT YOU SEE',
        '',
        'The stock screen first. After about 1.6 s the loader menu appears, with',
        '"Loader %s" in its top left corner and the tiles Standard and Service.' % LOADER_VERSION,
        'Touch Standard for the stock oscilloscope, Service for the Service app.',
        '',
        'IF THE MENU DOES NOT APPEAR',
        '',
        'Switch the device off. Switch it on while you touch the screen: the stock',
        'oscilloscope starts without the loader. Open System -> "USB connect" and copy',
        'DPOSMCP.BIN again, or delete it from the disk to keep the plain stock behaviour.',
        '',
        'FILES (sha256)',
        '',
    ]
    lines += ['%s  %s' % (sha256(data), path) for path, data in sorted(entries)]
    lines += [
        '',
        'This text does not have to be on the device. It does no harm there.',
        'Full instructions: %s' % DOCS_URL,
    ]
    return ('\r\n'.join(lines) + '\r\n').encode('ascii')


def zip_stored(entries):
    """A zip archive of [(path, bytes)], every file stored without compression. Written here field by field, so that
    the bytes do not depend on the version of Python or of its zip library."""
    year, month, day, hour, minute, second = ZIP_TIME
    dos_time = hour << 11 | minute << 5 | second // 2
    dos_date = (year - 1980) << 9 | month << 5 | day
    body, directory = b'', b''
    for path, data in entries:
        name = path.encode('ascii')
        # version needed 2.0, no flags, method 0 (stored), time, date, CRC-32, packed size, size, name length, no extra
        common = struct.pack('<HHHHHIIIHH', 20, 0, 0, dos_time, dos_date, zlib.crc32(data) & 0xffffffff, len(data),
                             len(data), len(name), 0)
        # made by: Unix (3), version 2.0; no comment, disk 0, text flag 0, attributes, offset of the local header
        directory += b'PK\x01\x02' + struct.pack('<H', 3 << 8 | 20) + common + struct.pack('<HHHII', 0, 0, 0, FILE_ATTR,
                                                                                         len(body)) + name
        body += b'PK\x03\x04' + common + name + data
    end = b'PK\x05\x06' + struct.pack('<HHHHIIH', 0, 0, len(entries), len(entries), len(directory), len(body), 0)
    return body + directory + end


def build(release=None):
    """(bytes of the archive, [(path, bytes)] of everything in it). Raises Refusal."""
    entries = collect(release)
    entries = no_update_file([(README_NAME, readme(entries))]) + entries
    return zip_stored(entries), entries


def main(argv):
    out_dir, only_print = '.', False
    args = list(argv)
    while args:
        a = args.pop(0)
        if a == '--print':
            only_print = True
        elif a == '--out-dir' and args:
            out_dir = args.pop(0)
        else:
            print(__doc__)
            return 2
    try:
        data, entries = build()
    except Refusal as e:
        print('REFUSED, no archive is built: %s' % e)
        return 1
    if not only_print:
        os.makedirs(out_dir, exist_ok=True)
        with open(os.path.join(out_dir, NAME), 'wb') as f:
            f.write(data)
    print('%s: %d bytes, %d files, sha256 %s' % (NAME, len(data), len(entries), sha256(data)))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
