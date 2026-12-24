"""L3-V: parsing of `APP.INF` and app folder state, with the app folder naming rules.

This is an independent model of the spec text, not the L3-A loader code: the installer checks on the PC what the loader will check on the device,
and the fake loader (`fake_loader.py`) builds APP_LIST from it. Gaps in the spec text were listed separately.
"""
import os
import re
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import mkplugin  # noqa: E402
from mcpscope.tools.stockpatch import apply as SP  # noqa: E402

INF_MAX = 2048
ICON_SIZE = 4608
ICON96_SIZE, ABOUT_MAX = 4608, 4096                        # menu files of loader 3.0.0
NAME_MAX, PATH_MAX = 48, 128
APP_RE = re.compile(r'^[A-Z0-9_]{1,8}$')                  # naming rules
COMP_RE = re.compile(r'^[A-Za-z0-9_.\-]{1,48}$')
CHIP_RE = re.compile(r'^[0-9A-Fa-f]{32}$')
BUILD_RE = re.compile(r'^[0-9A-Fa-f]{8}$')
DESIGN_KIND_RE = re.compile(r'^[A-Z0-9_]{1,15}$')                # design kind (loader rule 11)
DESIGN_FILE_RE = re.compile(r'^[0-9A-Fa-f]{8}\.[Ff][Pp][Gg]$')
LENCRC_RE = re.compile(r'^([0-9]+),([0-9A-Fa-f]{8})$')
# loader 2.5.0: a folder with a variant of the factory firmware (docs/03-loader/patched-firmware.md)
STOCK_PATCH = 'stock-patch'
SP_EXE_MAX = 0x00100000                                          # ldr_apps.h: staging room for the base EXE

# app folder states (the numbers are the proposed APP_LIST layout, applist.py)
WHOLE, DESIGN_MISSING, NOT_FINISHED, DAMAGED, NOT_APP = range(5)
# mcpscope/tools/wifi (cmds.py output, checked by tests/test_read_cmds.py) prints and checks these names.
STATE_NAMES = {WHOLE: 'whole', DESIGN_MISSING: 'whole, FPGA design unavailable', NOT_FINISHED: 'not fully installed',
               DAMAGED: 'damaged', NOT_APP: 'not an app'}
# reasons (for DAMAGED and DESIGN_MISSING)
R_NONE, R_INF, R_FW_MISSING, R_FW_LEN, R_FW_CRC, R_FW_HDR, R_DESIGN = range(7)
REASONS = {R_NONE: '', R_INF: 'APP.INF does not parse', R_FW_MISSING: 'no firmware file', R_FW_LEN: 'firmware length does not match sum',
           R_FW_CRC: 'firmware CRC does not match sum', R_FW_HDR: 'firmware header invalid', R_DESIGN: 'design unavailable'}


def reason_text(reason, stock_patch=False):
    """APP_LIST reason code as text. The loader reports every bad file of a stock-patch folder with code 5."""
    if stock_patch and reason == R_FW_HDR:
        return 'stock-patch files invalid'
    return REASONS.get(reason, reason)


class InfError(Exception):
    pass


def crc32(data):
    return zlib.crc32(data) & 0xffffffff


def comp_ok(c):
    """One file or subfolder name: allowed characters, length, no trailing dot."""
    return bool(COMP_RE.match(c)) and c not in ('.', '..') and not c.endswith('.') and '.iso' not in c.lower()


RESERVED_TOP = ('cal', 'tmp')          # CAL/ is written only by Zap-2, TMP/ only by the app itself; case does not matter (FAT)


def rel_ok(rel):
    """Path of a RELEASE file inside the app folder: relative, made of allowed components; not in CAL/ or TMP/ (any case);
    the name does not end with `.new` (installer temporary names)."""
    if not rel or rel.startswith('/') or not all(comp_ok(c) for c in rel.split('/')) or len(rel) >= 100:
        return False
    parts = [c.lower() for c in rel.split('/')]
    return parts[0] not in RESERVED_TOP and not any(c.endswith('.new') for c in parts)


def tmp_name(name):
    """Temporary file name for `name` ("NAME.new"). If `name.new` is longer than 48 characters, the extension is replaced:
    `<name without the last extension>.new`. The rule lives in one place; the spec's name-length and temporary-name rules disagree here."""
    return name + '.new' if len(name) + 4 <= NAME_MAX else name.rsplit('.', 1)[0] + '.new'


def tmp_path(path):
    d, _, n = path.rpartition('/')
    return d + '/' + tmp_name(n)


class AppInf:
    def __init__(self):
        self.name = self.text = self.version = self.firmware = self.icon = None
        self.designs = {}                  # kind -> path
        self.design_default = None
        self.cal = 'optional'
        self.tmp = 0
        self.kind = 'app'                  # or STOCK_PATCH: then base/patch/blobs instead of firmware/designs
        self.base = self.patch = None      # base: (length, CRC-32) of the clean base EXE
        self.blobs = []
        self.extra = []                    # stock-patch: plain data files read by the started program (only a sum. line)
        self.sums = {}                     # path -> (length, CRC-32)
        self.icon96 = self.about = None    # menu files of loader 3.0.0; None: not named or not usable

    def files(self):
        """Paths of files listed in APP.INF (except itself), in install order: designs, icon, menu files, firmware
        (stock-patch: blocks, patch, icon, data files; the menu files are among the data files)."""
        if self.kind == STOCK_PATCH:
            return list(dict.fromkeys(self.blobs + [self.patch] + ([self.icon] if self.icon else []) + self.extra))
        out = sorted(set(self.designs.values()))
        if self.icon:
            out.append(self.icon)
        out += [p for p in (self.icon96, self.about) if p and p not in out and p != self.firmware]
        out.append(self.firmware)
        return out


SCREEN_CHARS, screen_text_errors = SP.SCREEN_CHARS, SP.screen_text_errors   # device font glyphs (stockpatch/apply.py)


def _plain_name(v):
    """firmware, icon: a file name without "/" (loader rule 9): allowed characters, 1...48, no trailing dot, no reflash extension."""
    return '/' not in v and rel_ok(v)


def about_errors(data):
    """Content of the text of the "i" panel -> None or the reason."""
    if not 1 <= len(data) <= ABOUT_MAX:
        return '%d bytes, 1..%d allowed' % (len(data), ABOUT_MAX)
    if any(not (0x20 <= b <= 0x7E or b == 10) for b in data.replace(b'\r\n', b'\n')):
        return 'only characters 0x20..0x7E and LF or CRLF line ends are allowed'
    return None


def _menu_file(kv, key):
    """icon96, about: the name if it is a plain data file name with its sum. line. Anything else only drops the field
    (the loader never calls the app damaged for it); the installer then refuses the file as an extra one."""
    v = kv.get(key)
    if not v or not _plain_name(v) or v.upper() == 'APP.INF' or v.lower().endswith('.bin') or 'sum.' + v not in kv:
        return None
    return v


def parse(data):
    """APP.INF text -> AppInf; InfError means "damaged". Rules: the 14 loader rules (L3-A, `ldr_apps.c`); the installer
    may be stricter than the loader, but never more lenient: everything the loader would show as "damaged" is an InfError here."""
    if len(data) > INF_MAX:                                                  # rule 1
        raise InfError('longer than %d bytes' % INF_MAX)
    if any(not (0x20 <= b <= 0x7e or b in (10, 13)) for b in data):          # rule 3
        raise InfError('characters outside 0x20…0x7E')
    kv = {}
    lines = data.decode('ascii').split('\n')
    if lines and lines[-1] == '':                                            # end of file after LF is not a line
        lines.pop()
    for i, ln in enumerate(lines):
        if ln.endswith('\r') and i < len(data.split(b'\n')) - 1:            # rule 2: CR only right before LF
            ln = ln[:-1]
        if '\r' in ln:
            raise InfError('CR not before LF')
        if ln.startswith('#'):                                               # rule 4
            continue
        k, eq, v = ln.partition('=')
        if not eq or not k:                                                  # rule 5: an empty line or an empty key means damaged
            raise InfError('line without "key=value" or with an empty key: %r' % ln[:30])
        if k in kv:                                                          # rule 6 (installer is stricter: repeat of any key)
            raise InfError('key %s repeated' % k)
        kv[k] = v
    a = AppInf()
    if kv.get('format') != '1':                                              # rule 7
        raise InfError('format is not 1')
    for key, hi in (('name', 31), ('text', 60), ('version', 16)):            # rule 8
        v = kv.get(key)
        if v is None or not 1 <= len(v) <= hi:
            raise InfError('%s: 1-%d characters required' % (key, hi))
        setattr(a, key, v)
    a.kind = kv.get('kind', 'app')
    a.icon96, a.about = _menu_file(kv, 'icon96'), _menu_file(kv, 'about')
    if a.kind == STOCK_PATCH:
        _parse_stock_patch(a, kv)
        return a
    if a.kind != 'app':
        raise InfError('unknown kind')
    a.firmware = kv.get('firmware')                                          # rule 9
    if not a.firmware or not _plain_name(a.firmware):
        raise InfError('firmware not set or name invalid')
    a.icon = kv.get('icon')
    if a.icon is not None and not _plain_name(a.icon):
        raise InfError('icon: name invalid')
    for k, v in kv.items():                                                  # rule 11
        if k.startswith('design.'):
            kind = k[7:]
            if not DESIGN_KIND_RE.match(kind) or not rel_ok(v) or not DESIGN_FILE_RE.match(v.rsplit('/', 1)[-1]):
                raise InfError('%s: invalid kind or path (kind 1-15 characters A-Z 0-9 _, file <8 hex>.FPG)' % k)
            a.designs[kind] = v
    if len(a.designs) > 8:
        raise InfError('more than 8 designs')
    a.design_default = kv.get('design_default')                              # rule 12
    if a.designs and a.design_default not in a.designs:
        raise InfError('design_default not named or not among the designs')
    if not a.designs and a.design_default is not None:
        raise InfError('design_default without designs is not allowed')
    if kv.get('cal', 'optional') not in ('required', 'optional'):            # rule 10
        raise InfError('cal: required or optional')
    a.cal = kv.get('cal', 'optional')
    if kv.get('tmp', '0') not in ('0', '1'):
        raise InfError('tmp: 0 or 1')
    a.tmp = int(kv.get('tmp', '0'))
    _parse_sums(a, kv)
    return a


def _len_crc(key, v):
    m = LENCRC_RE.match(v)
    if not m or int(m.group(1)) > 0xFFFFFFFF:
        raise InfError('%s: "length,CRC32" required (length <= 4294967295, 8 hex)' % key)
    return int(m.group(1)), int(m.group(2), 16)


def _parse_sums(a, kv):
    for k, v in kv.items():                                                  # rule 13
        if k.startswith('sum.'):
            a.sums[k[4:]] = _len_crc(k, v)
    for p in a.files():
        if p not in a.sums:
            raise InfError('no sum.%s' % p)


def _parse_stock_patch(a, kv):
    """Keys of kind=stock-patch, the rules of `ldr_stockpatch.c` sp_parse."""
    for k in kv:
        if k in SP.FORBIDDEN or k.startswith('design.'):
            raise InfError('%s: key not allowed for stock-patch' % k)
    blob_keys = {k for k in kv if k.startswith('blob.')}
    n = len(blob_keys)
    if n > SP.BLOBS_MAX or blob_keys != {'blob.%d' % i for i in range(n)}:
        raise InfError('blob.N: numbers 0...%d without gaps required' % (SP.BLOBS_MAX - 1))
    a.icon = kv.get('icon')
    if a.icon is not None and not _plain_name(a.icon):
        raise InfError('icon: name invalid')
    base = _len_crc('base', kv.get('base', ''))
    if not 0 < base[0] <= SP_EXE_MAX or base[0] % 4:
        raise InfError('base: invalid length')
    a.base = base
    a.patch = kv.get('patch')
    if not a.patch or not _plain_name(a.patch):
        raise InfError('patch not set or name invalid')
    a.blobs = [kv['blob.%d' % i] for i in range(n)]
    if not all(_plain_name(b) for b in a.blobs):
        raise InfError('blob: name invalid')
    # stricter than the loader: its FILE_RENAME takes any *.BIN in /apps/<NAME>/ for a program, so NAME.BIN.new -> NAME.BIN
    # is refused and such a data file cannot be installed
    if any(p.lower().endswith('.bin') for p in [a.patch] + a.blobs):
        raise InfError('patch, blob.N: the extension .BIN is not allowed (the loader installs *.BIN only as programs)')
    # data files of the folder that only the started program reads (*.chip of the MCP10 variant): a sum. line
    # names them; plain names in the folder itself (the loader admits no other subfolder than FPGA/, CAL/, TMP/), no .BIN
    named = set(a.blobs) | {a.patch} | ({a.icon} if a.icon else set())
    a.extra = sorted(k[4:] for k in kv if k.startswith('sum.') and k[4:] not in named)
    for p in a.extra:
        if not _plain_name(p) or p.lower().endswith('.bin') or p.upper() == 'APP.INF':
            raise InfError('sum.%s: data file name invalid (plain name in the folder, no .BIN)' % p)
    _parse_sums(a, kv)


def stock_errors(a, files):
    """Format checks of the blocks and PATCH.DAT of a stock-patch folder (the loader's sp_check, model `stockpatch/apply.py`).
    files: {name: bytes}, sums already checked. -> None or the reason. The rows are compared with the base only on the device."""
    try:
        blobs = []
        for name in a.blobs:
            d = files[name]
            dst, n, payload_crc = SP.parse_blob_hdr(d[:SP.BLOB_HDR], len(d))
            if crc32(d[SP.BLOB_HDR:]) != payload_crc:
                return '%s: block payload CRC differs' % name
            blobs.append((dst, n))
        SP.check_blobs(blobs)
        p = SP.parse_patch(files[a.patch], blobs)
    except SP.SpError as e:
        return e.text
    if (p['base_len'], p['base_crc']) != a.base:
        return 'PATCH.BIN: base differs from APP.INF'
    return None


def build(name, text, version, firmware, files, icon=None, designs=None, default=None, cal=None, tmp=None, extra=(), validate=True):
    """Build the APP.INF text for a set of files {path: bytes} (for tests and for preparing a release)."""
    ln = ['format=1', 'name=' + name, 'text=' + text, 'version=' + version, 'firmware=' + firmware]
    if icon:
        ln.append('icon=' + icon)
    for k, v in (designs or {}).items():
        ln.append('design.%s=%s' % (k, v))
    if default:
        ln.append('design_default=' + default)
    if cal:
        ln.append('cal=' + cal)
    if tmp is not None:
        ln.append('tmp=%d' % tmp)
    paths = ([firmware] + ([icon] if icon else []) + list((designs or {}).values()))
    for p in paths:
        ln.append('sum.%s=%d,%08X' % (p, len(files[p]), crc32(files[p])))
    ln += list(extra)
    out = ('\n'.join(ln) + '\n').encode('ascii')
    if validate:                       # the installer produces only what the loader will not call "damaged"
        parse(out)
        bad = screen_text_errors(name=name, text=text, version=version)
        if bad:                        # and only what the device can draw (menu design §4)
            raise InfError('characters without a glyph in the device font: ' + '; '.join(bad))
    return out


def fw_errors(data):
    """Firmware header check (like `mkplugin.check`; the spec's "firmware header valid")."""
    return mkplugin.check(data)


def _icon_ok(read, folder, a):
    if not a.icon:
        return False
    d = read('%s/%s' % (folder, a.icon))
    return d is not None and len(d) == ICON_SIZE and (len(d), crc32(d)) == a.sums[a.icon]


def classify(read, isdir, folder):
    """Folder state per the spec. read(path) -> bytes or None; isdir(path) -> bool. -> (state, reason, AppInf or None, icon present)."""
    base = folder.rstrip('/').rsplit('/', 1)[-1]
    if not APP_RE.match(base):
        return NOT_APP, R_NONE, None, False
    inf_raw = read(folder + '/APP.INF')
    if inf_raw is None:
        return NOT_FINISHED, R_NONE, None, False
    try:
        a = parse(inf_raw)
    except InfError:
        return DAMAGED, R_INF, None, False
    if a.kind == STOCK_PATCH:
        files = {}
        for name in a.blobs + [a.patch]:
            d = read('%s/%s' % (folder, name))
            if d is None or (len(d), crc32(d)) != a.sums[name]:
                return DAMAGED, R_FW_HDR, a, False                   # the loader's code for any bad file of this kind
            files[name] = d
        if stock_errors(a, files):
            return DAMAGED, R_FW_HDR, a, False
        return WHOLE, R_NONE, a, _icon_ok(read, folder, a)
    fw = read('%s/%s' % (folder, a.firmware))
    if fw is None:
        return DAMAGED, R_FW_MISSING, a, False
    want = a.sums[a.firmware]
    if len(fw) != want[0]:
        return DAMAGED, R_FW_LEN, a, False
    if crc32(fw) != want[1]:
        return DAMAGED, R_FW_CRC, a, False
    if fw_errors(fw):
        return DAMAGED, R_FW_HDR, a, False
    icon = _icon_ok(read, folder, a)
    for kind, rel in a.designs.items():
        d = read('%s/%s' % (folder, rel))
        if d is None or (len(d), crc32(d)) != a.sums[rel]:
            return DESIGN_MISSING, R_DESIGN, a, icon
    return WHOLE, R_NONE, a, icon
