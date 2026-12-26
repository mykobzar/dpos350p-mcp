#!/usr/bin/env python3
"""Search of a built ESP module image and of a release directory for the owner's passwords.

T8 task A6, the T8 specification §5 ("by scan"), model M8.

The values come only from private files named by the person who runs the script. Nothing read from those files is ever
printed, logged or written: the output is "value N: hit" / "value N: no hit" plus the file and the form of each hit.

Forms searched for each value, each one separately:
  ascii           the bytes of the value
  utf-16le/be     the value as UTF-16
  hex             hex text of the bytes, any letter case: plain, "61 62", "61:62", "0x61, 0x62", "0x61,0x62"
  base64(user:value)   base64 of "<user>:<value>" (HTTP Basic), user "admin" unless --user is given
  base64 +0/+1/+2      the value inside a longer base64 text, at each of the three byte alignments; only the
                       characters that do not depend on the neighbouring bytes are compared
Every base64 form is searched in the standard and in the URL-safe alphabet.

Exit code: 0 = searched everything, no hit; 1 = at least one hit; 2 = refusal (nothing can be concluded).
"""
import argparse
import base64
import gzip
import hashlib
import io
import json
import os
import re
import struct
import sys
import tarfile
import zipfile

MIN_LEN = 8          # WPA2 passphrase minimum; a shorter value gives chance hits and is refused, not skipped
BUILD_FILES = ('dposesp.bin', 'dposesp.elf', 'dposesp.map', 'bootloader/bootloader.bin')
DEFAULT_DEFINES = ('SECRET_AP_PASS', 'SECRET_ADMIN_PASS')
MAX_MEMBER = 256 << 20


class Refusal(Exception):
    """The scan cannot give an answer. The message never contains a value."""


# ---------------------------------------------------------------- values

def values_from_lines(path):
    """One value per line, taken exactly (only the line end is removed). An empty line is a refusal."""
    try:
        raw = open(path, 'rb').read()
    except OSError as e:
        raise Refusal('cannot read the values file %s (%s)' % (path, type(e).__name__))
    if not raw:
        raise Refusal('values file %s is empty' % path)
    lines = raw.split(b'\n')
    if lines[-1] == b'':
        lines.pop()
    out = []
    for i, ln in enumerate(lines, 1):
        if ln.endswith(b'\r'):
            ln = ln[:-1]
        out.append((ln, '%s line %d' % (os.path.basename(path), i)))
    return out


_DEFINE = re.compile(rb'^[ \t]*#[ \t]*define[ \t]+([A-Za-z_][A-Za-z0-9_]*)[ \t]+"((?:[^"\\\n]|\\.)*)"[ \t]*(?://.*|/\*.*)?\r?$',
                     re.M)


def values_from_header(path, names):
    """String values of the named #define lines of a C header. A missing name or an escape other than \\" and \\\\ is a
    refusal: the script must not guess what the compiler would have made of it."""
    try:
        raw = open(path, 'rb').read()
    except OSError as e:
        raise Refusal('cannot read the header %s (%s)' % (path, type(e).__name__))
    found = {}
    for m in _DEFINE.finditer(raw):
        name = m.group(1).decode('ascii')
        if name in found:
            raise Refusal('header %s defines %s more than once' % (path, name))
        found[name] = m.group(2)
    out = []
    for name in names:
        if name not in found:
            raise Refusal('header %s has no string #define %s' % (path, name))
        body = found[name]
        val = bytearray()
        i = 0
        while i < len(body):
            c = body[i:i + 1]
            if c == b'\\':
                n = body[i + 1:i + 2]
                if n not in (b'"', b'\\'):
                    raise Refusal('header %s: %s uses a C escape this script does not interpret' % (path, name))
                val += n
                i += 2
            else:
                val += c
                i += 1
        out.append((bytes(val), '%s %s' % (os.path.basename(path), name)))
    return out


def check_values(values):
    """Refusal for an empty or short value. Says which value by number and source, never by content."""
    if not values:
        raise Refusal('no values given: nothing to search for')
    for n, (v, src) in enumerate(values, 1):
        if len(v) == 0:
            raise Refusal('value %d (%s) is empty' % (n, src))
        if len(v) < MIN_LEN:
            raise Refusal('value %d (%s) is shorter than %d bytes: a search for it proves nothing' % (n, src, MIN_LEN))


# ---------------------------------------------------------------- forms

def _b64_core(prefix_len, v):
    """Characters of base64(<prefix_len unknown bytes> + v + <unknown bytes>) that depend on v alone."""
    enc = base64.b64encode(b'\0' * prefix_len + v)
    start = (0, 2, 3)[prefix_len]
    total = prefix_len + len(v)
    end = (total // 3) * 4 + (0, 1, 2)[total % 3]
    return enc[start:end]


_URLSAFE = bytes.maketrans(b'+/', b'-_')


def forms(v, user=b'admin'):
    """List of (form name, pattern bytes, fold) for one value; fold=True means compare without letter case."""
    out = [('ascii', v, False)]
    try:
        text = v.decode('utf-8')
    except UnicodeDecodeError:
        text = v.decode('latin-1')
    out.append(('utf-16le', text.encode('utf-16-le'), False))
    out.append(('utf-16be', text.encode('utf-16-be'), False))
    hx = ['%02x' % b for b in v]
    out.append(('hex', ''.join(hx).encode(), True))
    out.append(('hex spaced', ' '.join(hx).encode(), True))
    out.append(('hex colons', ':'.join(hx).encode(), True))
    out.append(('hex 0x list', ', '.join('0x' + h for h in hx).encode(), True))
    out.append(('hex 0x list tight', ','.join('0x' + h for h in hx).encode(), True))
    b64 = [('base64(user:value)', base64.b64encode(user + b':' + v).rstrip(b'='))]
    for k in range(3):
        b64.append(('base64 +%d' % k, _b64_core(k, v)))
    for name, pat in b64:
        out.append((name, pat, False))
        alt = pat.translate(_URLSAFE)
        if alt != pat:
            out.append((name + ' url-safe', alt, False))
    return out


def search(data, value_forms):
    """Names of the forms of one value present in data."""
    hits = []
    folded = None
    for name, pat, fold in value_forms:
        if fold:
            if folded is None:
                folded = data.lower()
            if folded.find(pat.lower()) >= 0:
                hits.append(name)
        elif data.find(pat) >= 0:
            hits.append(name)
    return hits


# ---------------------------------------------------------------- targets

def elf_compressed(data):
    """True when an ELF file has a compressed section: its text would not be visible to a byte search."""
    if data[:4] != b'\x7fELF' or len(data) < 52:
        return False
    is64 = data[4] == 2
    end = '<' if data[5] == 1 else '>'
    try:
        if is64:
            shoff, = struct.unpack_from(end + 'Q', data, 0x28)
            shentsize, shnum, shstrndx = struct.unpack_from(end + 'HHH', data, 0x3A)
        else:
            shoff, = struct.unpack_from(end + 'I', data, 0x20)
            shentsize, shnum, shstrndx = struct.unpack_from(end + 'HHH', data, 0x2E)
        secs = []
        for i in range(shnum):
            o = shoff + i * shentsize
            if is64:
                name, _typ, flags, _addr, off, size = struct.unpack_from(end + 'IIQQQQ', data, o)
            else:
                name, _typ, flags, _addr, off, size = struct.unpack_from(end + 'IIIIII', data, o)
            secs.append((name, flags, off, size))
        if not secs:
            return False
        stroff, strsize = secs[shstrndx][2], secs[shstrndx][3]
        strtab = data[stroff:stroff + strsize]
        for name, flags, _off, _size in secs:
            if flags & 0x800:                       # SHF_COMPRESSED
                return True
            if strtab[name:name + 7] == b'.zdebug':
                return True
    except (struct.error, IndexError):
        raise Refusal('ELF file with a damaged section table')
    return False


def _members(name, data, depth=0):
    """The file itself and, for zip / gzip / tar, what is packed inside (two levels)."""
    yield name, data
    if depth >= 2:
        return
    try:
        if data[:2] == b'\x1f\x8b':
            inner = gzip.GzipFile(fileobj=io.BytesIO(data)).read(MAX_MEMBER + 1)
            if len(inner) > MAX_MEMBER:
                raise Refusal('%s: packed content is too large to search' % name)
            yield from _members(name + '!gunzip', inner, depth + 1)
        elif data[:4] == b'PK\x03\x04':
            with zipfile.ZipFile(io.BytesIO(data)) as z:
                for info in z.infolist():
                    if info.is_dir():
                        continue
                    if info.file_size > MAX_MEMBER:
                        raise Refusal('%s: packed content is too large to search' % name)
                    yield from _members(name + '!' + info.filename, z.read(info), depth + 1)
        elif len(data) > 262 and data[257:262] == b'ustar':
            with tarfile.open(fileobj=io.BytesIO(data)) as t:
                for m in t:
                    if not m.isfile():
                        continue
                    if m.size > MAX_MEMBER:
                        raise Refusal('%s: packed content is too large to search' % name)
                    yield from _members(name + '!' + m.name, t.extractfile(m).read(), depth + 1)
    except Refusal:
        raise
    except Exception as e:                          # a damaged archive must not pass as "searched"
        raise Refusal('%s: cannot unpack (%s)' % (name, type(e).__name__))


def collect_targets(build_dir, release_dir, extra):
    """Ordered list of (label, path). Every file named by the specification must exist."""
    targets = []
    if build_dir is not None:
        for rel in BUILD_FILES:
            p = os.path.join(build_dir, rel)
            if not os.path.isfile(p):
                raise Refusal('build directory has no %s' % rel)
            targets.append(('build/' + rel, p))
    if release_dir is not None:
        if not os.path.isdir(release_dir):
            raise Refusal('release directory %s does not exist' % release_dir)
        n = 0
        for root, dirs, files in os.walk(release_dir):
            dirs.sort()
            for f in sorted(files):
                p = os.path.join(root, f)
                if os.path.islink(p) and not os.path.exists(p):
                    raise Refusal('release directory has a broken link %s' % os.path.relpath(p, release_dir))
                targets.append(('release/' + os.path.relpath(p, release_dir), p))
                n += 1
        if n == 0:
            raise Refusal('release directory %s has no files' % release_dir)
    for p in extra:
        if not os.path.isfile(p):
            raise Refusal('no file %s' % p)
        targets.append((os.path.basename(p), p))
    if not targets:
        raise Refusal('nothing to search in')
    return targets


def scan(values, targets, user=b'admin', out=None):
    """Search every target for every value. Returns (hit numbers, per-file sha256). Prints one verdict per value."""
    out = out or sys.stdout
    check_values(values)
    all_forms = [forms(v, user) for v, _src in values]
    hits = {n: [] for n in range(1, len(values) + 1)}
    sums = {}
    for label, path in targets:
        try:
            data = open(path, 'rb').read()
        except OSError as e:
            raise Refusal('cannot read %s (%s)' % (label, type(e).__name__))
        sums[label] = hashlib.sha256(data).hexdigest()
        if elf_compressed(data):
            raise Refusal('%s has compressed sections: a byte search cannot see inside them' % label)
        # the name of the file is searched too: a value must not leak through a file name
        for name, blob in list(_members(label, data)) + [(label + ' (file name)', os.fsencode(label))]:
            for n, vf in enumerate(all_forms, 1):
                for form in search(blob, vf):
                    hits[n].append((name, form))
    for n in sorted(hits):
        if hits[n]:
            print('value %d: hit' % n, file=out)
            for name, form in hits[n]:
                print('    in %s as %s' % (name, form), file=out)
        else:
            print('value %d: no hit' % n, file=out)
    return [n for n in sorted(hits) if hits[n]], sums


def main(argv=None):
    ap = argparse.ArgumentParser(description='Search a built image and a release directory for the owner\'s passwords. '
                                             'Values are read from private files and are never printed.')
    ap.add_argument('--values-file', action='append', default=[], metavar='PATH',
                    help='private text file, one value per line, taken exactly; may be given more than once')
    ap.add_argument('--header', action='append', default=[], metavar='PATH',
                    help='private C header (the former secrets.h); the string #define values named by --define are taken')
    ap.add_argument('--define', action='append', default=[], metavar='NAME',
                    help='#define names to take from each --header (default: %s)' % ', '.join(DEFAULT_DEFINES))
    ap.add_argument('--user', default='admin', help='user name of the HTTP Basic form (default admin)')
    ap.add_argument('--build-dir', metavar='DIR', help='IDF build directory: %s' % ', '.join(BUILD_FILES))
    ap.add_argument('--release-dir', metavar='DIR', help='release directory, searched whole')
    ap.add_argument('--file', action='append', default=[], metavar='PATH', help='one more file to search')
    ap.add_argument('--partial', action='store_true',
                    help='allow a search without --build-dir and --release-dir; such a run is not the release gate')
    ap.add_argument('--record', metavar='JSON', help='release record to add the result of a full, clean search to')
    a = ap.parse_args(argv)
    try:
        full = a.build_dir is not None and a.release_dir is not None
        if not full and not a.partial:
            raise Refusal('the release gate needs both --build-dir and --release-dir (or say --partial)')
        if a.record and not full:
            raise Refusal('--record is written only by a full search')
        values = []
        for p in a.values_file:
            values += values_from_lines(p)
        for p in a.header:
            values += values_from_header(p, a.define or DEFAULT_DEFINES)
        check_values(values)
        targets = collect_targets(a.build_dir, a.release_dir, a.file)
        hit, sums = scan(values, targets, a.user.encode())
    except Refusal as e:
        print('REFUSED: %s' % e, file=sys.stderr)
        return 2
    except Exception as e:                          # no traceback: it could carry a value
        print('REFUSED: internal error (%s)' % type(e).__name__, file=sys.stderr)
        return 2
    print('searched %d files for %d values%s' % (len(targets), len(values), '' if full else ' (PARTIAL: not the release gate)'))
    if hit:
        print('RESULT: HIT, the release is blocked')
        return 1
    if a.record:
        try:
            with open(a.record) as f:
                rec = json.load(f)
            rec['secret_scan'] = {
                'values': len(values), 'hits': 0, 'files': sums,
                'scanner_sha256': hashlib.sha256(open(os.path.abspath(__file__), 'rb').read()).hexdigest(),
            }
            with open(a.record, 'w') as f:
                json.dump(rec, f, indent=2, sort_keys=True)
                f.write('\n')
        except (OSError, ValueError) as e:
            print('REFUSED: cannot update the record %s (%s)' % (a.record, type(e).__name__), file=sys.stderr)
            return 2
    print('RESULT: no hit')
    return 0


if __name__ == '__main__':
    sys.exit(main())
