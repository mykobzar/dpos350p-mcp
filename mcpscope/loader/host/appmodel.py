"""L3-B: folder apps on the disk model — folder build, installation by loader commands, state check per the app folder spec.

Everything that changes the disk goes through the new loader's commands (ldrmodel.LdrDisk.ucmd → files_cmd from src/ldr_files.c) —
the way the PC installer will send them per the app folder spec (install order). The state function below is an OWN check per the spec text (the loader's
APP.INF parsing functions are the L3-A task, not in this branch): it decides "the menu is built" on the power-cut snapshots.
The firmware header is checked by the loader code (valid_program from ldr_files.c, v2 — like the r7j launcher).
"""
import struct
import zlib

import ldrmodel as M

MAX_REQ = 4096                                          # loader.c MAX_REQ (like r7j)
APP_RE_CHARS = set('ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_')
INF_MAX = 2048                                          # S4 §2.2
REQUIRED = ('format', 'name', 'text', 'version', 'firmware')

ST_WHOLE = 'whole'
ST_NO_DESIGN = 'whole, design unavailable'
ST_NO_INF = 'not fully installed'
ST_DAMAGED = 'damaged'
ST_OTHER = 'not an app'


def crc(b):
    return zlib.crc32(b) & 0xffffffff


def _rnd(n, seed):
    import random
    r = random.Random(seed)
    return bytes(r.getrandbits(8) for _ in range(n))


def make_app(title='Test app', version='1', fw_size=8000, designs=(('FAST', 6000),), icon=True, seed=1):
    """App folder: {path inside the folder: data}; APP.INF — with the checksums of all files (per the app folder spec)."""
    files = {}
    payload = _rnd(fw_size - fw_size % 4, seed)
    files['APP.BIN'] = M.mkplugin.pack_app(payload, 0, 0x43800000, title[:31])
    lines = ['format=1', 'name=%s' % title, 'text=model app %s' % version, 'version=%s' % version, 'firmware=APP.BIN']
    if icon:
        files['ICON.565'] = _rnd(4608, seed + 100)
        lines.append('icon=ICON.565')
    for i, (kind, size) in enumerate(designs):
        p = 'FPGA/0000C4%02X.FPG' % (i + 1)
        files[p] = _rnd(size, seed + 200 + i)
        lines.append('design.%s=%s' % (kind, p))
    if designs:
        lines.append('design_default=%s' % designs[0][0])
    for p in sorted(files):
        lines.append('sum.%s=%d,%08X' % (p, len(files[p]), crc(files[p])))
    files['APP.INF'] = ('\n'.join(lines) + '\n').encode()
    assert len(files['APP.INF']) <= INF_MAX
    return files


# ------------------------------------------------------------------ state per the app folder spec (own check)
def parse_inf(raw):
    """→ dict of keys or None (does not parse: length, characters, mandatory keys, checksums, design_default)."""
    if raw is None or len(raw) == 0 or len(raw) > INF_MAX:
        return None
    try:
        text = raw.decode('ascii')
    except UnicodeDecodeError:
        return None
    kv = {}
    for line in text.split('\n'):
        if line.endswith('\r'):
            line = line[:-1]
        if any(not (0x20 <= ord(c) <= 0x7e) for c in line):
            return None
        if not line or line.startswith('#'):
            continue
        if '=' not in line:
            return None
        k, v = line.split('=', 1)
        kv[k] = v
    if any(k not in kv for k in REQUIRED) or kv['format'] != '1':
        return None
    if not (1 <= len(kv['name']) <= 31 and len(kv['text']) <= 60 and len(kv['version']) <= 16):
        return None
    sums = {}
    for k, v in kv.items():
        if k.startswith('sum.'):
            try:
                n, c = v.split(',')
                sums[k[4:]] = (int(n), int(c, 16))
            except ValueError:
                return None
    designs = {k[7:]: v for k, v in kv.items() if k.startswith('design.')}
    need = [kv['firmware']] + ([kv['icon']] if 'icon' in kv else []) + list(designs.values())
    if any(p not in sums for p in need):
        return None
    if designs and kv.get('design_default') not in designs:
        return None
    kv['_sums'], kv['_designs'] = sums, designs
    return kv


def app_state(d, folder):
    """State of the folder /apps/<folder> per the app folder spec → (state, reason)."""
    if not (1 <= len(folder) <= 8 and set(folder) <= APP_RE_CHARS):
        return ST_OTHER, 'name does not follow the naming rule'
    base = '/apps/' + folder + '/'
    r, raw, size = d.get(base + 'APP.INF')
    if r != 0:
        return ST_NO_INF, 'no descriptor'
    kv = parse_inf(raw if len(raw) == size else None)
    if kv is None:
        return ST_DAMAGED, 'descriptor does not parse'

    def match(p):
        r, data, size = d.get(base + p)
        n, c = kv['_sums'][p]
        return r == 0 and len(data) == size == n and crc(data) == c

    fw = kv['firmware']
    if not match(fw):
        return ST_DAMAGED, 'firmware missing or does not match sum.'
    if not d.valid_program(base + fw, 1):
        return ST_DAMAGED, 'invalid firmware header'
    dd = kv['_designs'].get(kv.get('design_default'))
    if dd is not None and not match(dd):
        return ST_NO_DESIGN, 'default design unavailable'
    return ST_WHOLE, ''


def menu(d):
    """Menu build: all /apps entries → {name: (state, reason)}. An exception = the menu is not built."""
    out = {}
    for is_dir, name in d.listdir('/apps') or []:
        out[name] = app_state(d, name) if is_dir else (ST_OTHER, 'a file, not a folder')
    return out


# ------------------------------------------------------------------ installation by loader commands (app folder spec, install order)
def pth(p):
    return p.encode() + b'\0'


def cmd(d, code, payload=b''):
    return d.ucmd(code, payload)


def write_file(d, path, data):
    for p in M.fsmodel.file_write_payloads(path, data, MAX_REQ):
        st, _, text, _ = cmd(d, M.C_FILE_WRITE, p)
        if st != M.OK:
            return st, text
    return M.OK, ''


def file_crc(d, path):
    st, out, _, _ = cmd(d, M.C_FILE_CRC, pth(path))
    return struct.unpack('<II', out) if st == M.OK else None


def install(d, folder, files, log=None):
    """Install order per the app folder spec, by loader commands: 1) all files as NAME.new with verification; 2) delete the old APP.INF; 3) replace
    one by one (FILE_RENAME = copy, verify, delete .new); 4) APP.INF last; 5) the check — outside (app_state).
    Also suitable for a repeat after a power cut: existing folders, unfinished .new and working files are overwritten.
    → None on success, otherwise an error text (command, status)."""
    base = '/apps/' + folder
    st, _, text, _ = cmd(d, M.C_MKDIR, pth(base))
    if st != M.OK:
        return 'mkdir %s: %d %s' % (base, st, text)
    for sub in sorted({p.split('/')[0] for p in files if '/' in p}):
        st, _, text, _ = cmd(d, M.C_MKDIR, pth(base + '/' + sub))
        if st != M.OK:
            return 'mkdir %s: %d %s' % (sub, st, text)
    order = sorted(p for p in files if p != 'APP.INF') + ['APP.INF']
    for p in order:                                         # step 1
        st, text = write_file(d, base + '/' + p + '.new', files[p])
        if st != M.OK:
            return 'write %s.new: %d %s' % (p, st, text)
        if file_crc(d, base + '/' + p + '.new') != (len(files[p]), crc(files[p])):
            return 'crc %s.new' % p
    st, _, text, _ = cmd(d, M.C_FILE_DELETE, pth(base + '/APP.INF'))     # step 2 (no file — E_STATE, not an error)
    if st not in (M.OK, M.E_STATE):
        return 'delete APP.INF: %d %s' % (st, text)
    for p in order:                                         # steps 3, 4
        st, _, text, _ = cmd(d, M.C_FILE_RENAME, pth(base + '/' + p + '.new') + pth(base + '/' + p))
        if st != M.OK:
            return 'rename %s: %d %s' % (p, st, text)
    return None


def delete_tree(d, path):
    """FILE_DELETE with flag 1 (whole folder). → status, text."""
    st, _, text, _ = cmd(d, M.C_FILE_DELETE, pth(path) + b'\x01')
    return st, text


def app_delete(d, path, tree=True, answer='confirm'):
    """L2 (loader spec, guarded delete): deleting a guarded target — APP_DELETE and the operator's answer on screen (menu ticks with touch):
    'confirm' — hold DELETE for 2 s, 'decline' — CANCEL, 'silent' — 60 s without touches. → (status, text): OK — deleted and
    verified (state 5); a request refusal — its status and text; otherwise E_STATE and 'state N reason R'."""
    t = getattr(d, '_t', 1000000)
    d.set_now(t)
    st, _, text, det = cmd(d, M.C_APP_DELETE, pth(path) + (b'\x01' if tree else b''))
    if st != M.OK:
        return st, '%s (detail %d)' % (text, det)

    def run(ms, down=0, xy=(0, 0)):
        nonlocal t
        end = t + ms
        while t < end:
            t += 16
            d.tick(t, down, xy)

    run(48)                                              # the question appears (finger not on the screen)
    run(1100)                                            # first second — touches are not accepted
    if answer == 'confirm':
        run(2100, 1, M.OK_XY)
        run(48)
    elif answer == 'decline':
        run(100, 1, M.NO_XY)
        run(48)
    else:
        run(61000)
    d._t = t + 1000
    d.set_now(d._t)
    st, out, _, _ = cmd(d, M.C_APP_DELETE_STAT)
    assert st == M.OK and len(out) == 136
    if out[0] == 5:
        return M.OK, ''
    return M.E_STATE, 'state %d reason %d' % (out[0], out[4])
