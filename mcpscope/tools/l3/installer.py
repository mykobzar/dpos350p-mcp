#!/usr/bin/env python3
"""L3-V: app installer for the new loader (Zap-1/2/3, path admission, temporary names, the "Installer" part of the loader spec).

Subcommands (each first prints an ACTION LIST built from what was read from the device; writes only with --yes and DPOS_ROLLOUT_OK=1):
  install   app folder from the PC -> /apps/<NAME>/ (Zap-1): all files as `*.new` with verification, the old APP.INF is deleted,
            files are replaced one by one, APP.INF last, at the end APP_LIST must show "whole". A repeat after a link drop
            completes the new whole app; at any step the app is the old whole one, "not fully installed", or the new whole one.
  cal       calibration files from the PC -> /apps/<NAME>/CAL/ (Zap-2); the old file is copied to the PC.
  remove    delete an app (Zap-3): `CAL/` is first copied to the PC and verified; without the copy the delete is not done. Only a loader with bit 20
            (in GET_INFO caps): one APP_DELETE with a question on the screen (L2-V); without the bit: refusal (the delete is not done).
  purge     one-time delete of /doom, /decoders (Zap-3): every file on the device is checked against the L0 copy on the PC (length, CRC-32, sha256)
            before the first delete; on any mismatch nothing is deleted. The log goes to the rollback folder.
Writes only inside /apps/<NAME>/ (`guard.AppPolicy`); purge only deletes /doom, /decoders (`guard.OneShotPolicy`).
Exit codes as in L1: 0 done; 1 refused, nothing changed on the device; 2 failure after the first change; 3 (remove via APP_DELETE) the operator declined
or did not answer, nothing deleted; 4 not started.
The device was not used in this task: everything was checked on the fake loader (`fake_loader.py`)."""
import argparse
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
_ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
if _ROOT not in sys.path:
    sys.path.insert(0, _ROOT)

from mcpscope.tools.l1 import link as L  # noqa: E402
from mcpscope.tools.l1 import manifest as M  # noqa: E402
from mcpscope.tools.l1.installer import Ctx, Declined, Failed, Refused, batt_tick, guarded, need_battery, sha  # noqa: E402,F401
from mcpscope.tools.l3 import appinf as A  # noqa: E402
from mcpscope.tools.l3 import applist as AL  # noqa: E402
from mcpscope.tools.l2 import esp_lib as EL  # noqa: E402
from mcpscope.tools.l2 import esp_proto as EP  # noqa: E402
from mcpscope.tools.l3.guard import AppPolicy, GuardedLink, GuardRefused, OneShotPolicy, _path as _guard_path  # noqa: E402

CAL_MAX = 256 * 1024                  # per the loader spec
DESIGN_MIN, DESIGN_MAX = 1024, 1 << 20


# ---------------------------------------------------------------- plan
class Plan:
    """Action list: (text, function or None, changes_device). Built only by reading the device; run by execute()."""

    def __init__(self, title):
        self.title = title
        self.steps = []
        self.result = {}

    def add(self, text, fn=None, mutates=True):
        self.steps.append((text, fn, mutates))

    def texts(self):
        return ['%s%s' % (t, '' if m or f is None else '  [read]') for t, f, m in self.steps]

    def writes(self):
        return [t for t, f, m in self.steps if f is not None and m]


class DeleteGuardLink(GuardedLink):
    """GuardedLink + APP_DELETE/APP_DELETE_STAT (L2-V; `guard.py` was outside the task, so the extension is here). APP_DELETE only for target 1:
    exactly `/apps/<NAME>` of this app with the "whole folder" flag (other targets and OneShotPolicy are refused before sending); STAT is a read."""

    def request(self, cmd, payload=b'', timeout=None):
        if cmd == EP.APP_DELETE_STAT:
            return self.link.request(cmd, payload, timeout)
        if cmd == EP.APP_DELETE:
            path, e = _guard_path(payload)
            root = getattr(self.policy, 'root', None)
            if root is None or path != root or payload[e:] != b'\x01':
                raise GuardRefused('APP_DELETE %s: only `%s` with the "whole folder" flag is allowed (Zap-3, second line of defence)' % (path, root))
            self.sent.append(('app_delete', path))
            return self.link.request(cmd, payload, timeout)
        return super().request(cmd, payload, timeout)


def make_ctx(link, policy, rollback_dir, log=print, sleep=None, now=None, stamp=None, journal=None):
    return Ctx(DeleteGuardLink(link, policy), rollback_dir, log=log, sleep=sleep, now=now, stamp=stamp, journal=journal)


@guarded
def execute(ctx, plan):
    """Run the list in order. Messages as in L1: after the first change any refusal is Failed with the list of what was done."""
    for text, fn, mutates in plan.steps:
        if fn is None:
            continue
        batt_tick(ctx, text)
        ctx.log(text)
        if mutates:
            ctx.inflight = text
        fn()
        ctx.inflight = None
        if mutates:
            ctx.note(text)
    return plan.result


# ---------------------------------------------------------------- common device operations
def gate_loader(ctx, need_apps=True):
    info = L.get_info(ctx.link)
    ctx.info = info
    if info.build == M.R7J_BUILD:
        raise Refused('the current r7j loader answers: it does not know app folders')
    need_battery(ctx, 'before start')                      # step 1: >= 40 % (safety rules)
    if need_apps and L.file_list(ctx.link, '/apps') is None:
        raise Refused('no /apps on the disk (the installer is not allowed to create it)')


def walk(link, root, depth=0):
    """Everything under root -> (files {path: length}, folders [path]); root missing -> None."""
    lst = L.file_list(link, root)
    if lst is None:
        return None
    if depth > 6:
        raise Refused('nesting deeper than 6: %s' % root)
    files, dirs = {}, []
    for n, size, at in lst:
        p = root.rstrip('/') + '/' + n
        if at & 0x10:
            sub = walk(link, p, depth + 1)
            dirs.append(p)
            if sub:
                files.update(sub[0])
                dirs += sub[1]
        else:
            files[p] = size
    return files, dirs


def crc_of(ctx, p):
    return L.file_crc(ctx.link, p)


def mkdir_idem(ctx, p):
    L.retry(ctx.link, L.MKDIR, L.p_path(p))              # an existing folder is not an error


def delete_idem(ctx, p, is_dir=False):
    """Delete with retries: after a link drop check whether it is still there; up to three attempts."""
    def gone():
        return L.file_list(ctx.link, p) is None if is_dir else L.file_crc(ctx.link, p) is None
    if gone():
        return
    for _ in range(3):
        try:
            ctx.link.request(L.FILE_DELETE, L.p_path(p))
        except L.LinkLost:
            ctx.link.reconnect()
        except L.DeviceError as e:
            if e.status != L.E_STATE:
                raise Failed('FILE_DELETE %s: %s' % (p, e)) from None
        if gone():
            return
    raise Failed('%s still there after three FILE_DELETE' % p)


def write_tmp(ctx, tmp, data):
    want = (len(data), L.crc32(data))
    if L.file_crc(ctx.link, tmp) == want:
        ctx.log('%s: already written and matched, not rewriting' % tmp)
        return
    for k in range(2):
        try:
            L.file_write_all(ctx.link, tmp, data, ctx.info.max_req)
            return
        except ValueError as e:                            # the sum after the write did not match: one repeated write
            ctx.log('%s (retry %d)' % (e, k + 1))
    raise Failed('write of %s did not match after two attempts' % tmp)


def place(ctx, tmp, dst, data):
    """tmp -> dst (temporary-name steps 5-6): loader FILE_RENAME, verification, one more attempt while tmp is intact; then tmp is deleted."""
    want = (len(data), L.crc32(data))
    for k in range(2):
        try:
            ctx.link.request(L.FILE_RENAME, L.p_path(tmp) + L.p_path(dst), 10.0)
        except L.LinkLost:
            ctx.link.reconnect()
        except L.DeviceError as e:
            ctx.log('FILE_RENAME %s: %s' % (dst, e))
        if L.file_crc(ctx.link, dst) == want:
            delete_idem(ctx, tmp)
            return
        if L.file_crc(ctx.link, tmp) != want:
            raise Failed('replacement of %s failed and %s is not intact: nothing to retry (the old file is in the rollback folder)' % (dst, tmp))
    raise Failed('replacement of %s did not match after two attempts; %s is intact' % (dst, tmp))


def save_copy(ctx, base, rel, data):
    """Copy of a device file to the PC and verification by reading it back (step 2)."""
    path = os.path.join(base, *rel.split('/'))
    os.makedirs(os.path.dirname(path), exist_ok=True)
    if os.path.exists(path):
        raise Refused('%s already exists, not overwriting' % path)
    with open(path, 'xb') as f:
        f.write(data)
        f.flush()
        os.fsync(f.fileno())
    if open(path, 'rb').read() != data:
        raise Refused('copy %s did not match when read back' % path)
    return path


def check_absent(ctx, p):
    if L.file_list(ctx.link, p) is not None:
        raise Failed('%s is still there' % p)


def app_item(ctx, name):
    status, items = AL.parse(L.retry(ctx.link, AL.APP_LIST))
    return next((i for i in items if i.folder == name), None)


def check_state(ctx, name, want=A.WHOLE):
    try:
        it = app_item(ctx, name)
    except ValueError as e:
        raise Failed('APP_LIST not parsed: %s' % e) from None
    if it is None:
        raise Failed('APP_LIST does not show folder %s' % name)
    if it.state != want:
        raise Failed('APP_LIST: %s has state "%s" (%s), expected "%s"' % (
            name, A.STATE_NAMES.get(it.state, it.state), A.reason_text(it.reason, it.flags & AL.F_STOCK_PATCH), A.STATE_NAMES[want]))
    return it


# ---------------------------------------------------------------- Zap-1: app install
class Source:
    def __init__(self, name, inf, files):
        self.name, self.inf, self.files = name, inf, files          # files: {path inside the folder: bytes}, including APP.INF


def load_source(src_dir, name):
    """Release folder on the PC -> Source. All checks before contacting the device (Refused)."""
    if not A.APP_RE.match(name):
        raise Refused('app name %r does not follow the naming rules (1-8 characters A-Z 0-9 _, upper case)' % name)
    files = {}
    for dp, dn, fn in os.walk(src_dir):
        for f in fn:
            full = os.path.join(dp, f)
            rel = os.path.relpath(full, src_dir).replace(os.sep, '/')
            if not os.path.isfile(full) or os.path.islink(full):
                raise Refused('%s: not a regular file' % rel)
            files[rel] = open(full, 'rb').read()
    if 'APP.INF' not in files:
        raise Refused('no APP.INF in %s' % src_dir)
    try:
        inf = A.parse(files['APP.INF'])
    except A.InfError as e:
        raise Refused('APP.INF does not parse: %s' % e) from None
    listed = set(inf.files()) | {'APP.INF'}
    extra = sorted(set(files) - listed)
    if extra:
        raise Refused('extra files in the release folder (not in APP.INF): %s. CAL/ is installed separately (Zap-2), TMP/ is created when tmp=1' % extra)
    for rel in inf.files():
        if rel not in files:
            raise Refused('APP.INF names %s, the file is missing' % rel)
        if (len(files[rel]), A.crc32(files[rel])) != inf.sums[rel]:
            raise Refused('%s does not match sum in APP.INF' % rel)
    if inf.kind == A.STOCK_PATCH:
        why = A.stock_errors(inf, files)
        if why:
            raise Refused('stock-patch folder invalid: %s' % why)
    else:
        errs = A.fw_errors(files[inf.firmware])
        if errs:
            raise Refused('firmware header invalid: %s' % '; '.join(errs))
    if inf.icon and len(files[inf.icon]) != A.ICON_SIZE:
        raise Refused('icon is %d bytes, %d required' % (len(files[inf.icon]), A.ICON_SIZE))
    if inf.icon96 and len(files[inf.icon96]) != A.ICON96_SIZE:
        raise Refused('icon96 is %d bytes, %d required' % (len(files[inf.icon96]), A.ICON96_SIZE))
    if inf.about:
        why = A.about_errors(files[inf.about])
        if why:
            raise Refused('%s: %s' % (inf.about, why))
    for rel in set(inf.designs.values()):
        if not DESIGN_MIN <= len(files[rel]) <= DESIGN_MAX:
            raise Refused('design %s: %d bytes, allowed %d…%d' % (rel, len(files[rel]), DESIGN_MIN, DESIGN_MAX))
    seen = {}
    for rel in files:
        p = '/apps/%s/%s' % (name, rel)
        if len(A.tmp_path(p)) >= 127 or not A.rel_ok(rel):
            raise Refused('%s: path or name outside the naming rules (CAL/, TMP/ and *.new are forbidden in a release)' % rel)
    for rel in files:                                        # temporary names must not coincide with each other or with release files
        for q in (rel, A.tmp_path('/' + rel)[1:]):
            k = q.lower()
            if k in seen and seen[k] != rel:
                raise Refused('%s and %s give the same name %s (temporary name)' % (seen[k], rel, q))
            seen[k] = rel
    return Source(name, inf, files)


@guarded
def plan_install(ctx, src, rollback_dir):
    gate_loader(ctx)
    name, root = src.name, '/apps/' + src.name
    order = src.inf.files() + ['APP.INF']
    P = Plan('install %s (%s %s)' % (name, src.inf.name, src.inf.version))
    inf_p = root + '/APP.INF'
    old_inf = crc_of(ctx, inf_p)
    cur, tmpc = {}, {}
    for rel in order:
        cur[rel] = crc_of(ctx, '%s/%s' % (root, rel))
        tmpc[rel] = crc_of(ctx, A.tmp_path('%s/%s' % (root, rel)))
    want = {rel: (len(src.files[rel]), A.crc32(src.files[rel])) for rel in order}
    changed = [rel for rel in order if cur[rel] != want[rel]]
    inf_replace = bool(changed)                               # any change goes through deleting the old APP.INF
    if inf_replace and 'APP.INF' not in changed:
        changed.append('APP.INF')
    stamp_dir = os.path.join(rollback_dir, '%s-%s' % (ctx.stamp, name))

    # 0. folders
    dirs = [root] + sorted({root + '/' + rel.rsplit('/', 1)[0] for rel in order if '/' in rel})
    if src.inf.tmp:
        dirs.append(root + '/TMP')
    for d in dirs:
        if L.file_list(ctx.link, d) is None:
            P.add('create folder %s' % d, lambda d=d: mkdir_idem(ctx, d))
    # 1. all new files as temporary ones
    for rel in order:                                         # step 2: any old file with different contents goes to the PC (APP.INF too)
        if rel in changed and cur[rel] is not None and cur[rel] != want[rel]:
            def save(rel=rel):
                save_copy(ctx, stamp_dir, rel, L.file_read_all(ctx.link, '%s/%s' % (root, rel)))
            P.add('copy of the old %s to the PC (rollback) -> %s' % (rel, stamp_dir), save, mutates=False)
    for rel in order:
        if rel not in changed:
            continue
        tp = A.tmp_path('%s/%s' % (root, rel))
        if tmpc[rel] == want[rel]:
            P.add('%s already written and matched earlier, reused' % tp, None)
        else:
            P.add('write %s (%d bytes), verify the sum' % (tp, len(src.files[rel])),
                  lambda tp=tp, rel=rel: write_tmp(ctx, tp, src.files[rel]))
    # 2. the old APP.INF goes away
    if inf_replace and old_inf is not None:
        P.add('delete the old %s (from this moment the app is "not fully installed")' % inf_p,
              lambda: delete_idem(ctx, inf_p))
    # 3-4. replace one by one, APP.INF last
    for rel in changed:
        dst, tp = '%s/%s' % (root, rel), A.tmp_path('%s/%s' % (root, rel))
        P.add('replace %s with %s' % (dst, os.path.basename(tp)) + (' (LAST)' if rel == 'APP.INF' else ''),
              lambda dst=dst, tp=tp, rel=rel: place(ctx, tp, dst, src.files[rel]))
    # leftovers

    def cleanup():                                           # any *.new in the app folder and FPGA/ are leftovers of earlier runs
        for d in sorted({root} | {root + '/' + rel.rsplit('/', 1)[0] for rel in order if '/' in rel}):
            for n, _, at in L.file_list(ctx.link, d) or []:
                if not at & 0x10 and n.lower().endswith('.new'):
                    delete_idem(ctx, d + '/' + n)
    P.add('remove leftover temporary *.new files in the app folder', cleanup)
    P.add('APP_LIST: the state of folder %s must be "whole"' % name, lambda: check_state(ctx, name), mutates=False)
    P.result.update(name=name, changed=changed, already=not changed)
    return P


# ---------------------------------------------------------------- Zap-2: calibrations
def cal_name_ok(n):
    """`<chip number 32 digits>_<build number 8 digits>.cal` or `<chip number>_DEVICE.cal` (naming rules)."""
    if not n.endswith('.cal'):
        return False
    stem = n[:-4]
    chip, _, tail = stem.partition('_')
    return bool(A.CHIP_RE.match(chip)) and (tail == 'DEVICE' or bool(A.BUILD_RE.match(tail)))


def load_cal_files(paths):
    out = {}
    for p in paths:
        n = os.path.basename(p)
        if not cal_name_ok(n):
            raise Refused('%s: name does not follow the naming rules (<32 digits>_<8 digits>.cal or <32 digits>_DEVICE.cal)' % n)
        if n.lower() in {k.lower() for k in out}:
            raise Refused('%s repeated' % n)
        d = open(p, 'rb').read()
        if not 0 < len(d) <= CAL_MAX:
            raise Refused('%s: %d bytes, allowed 1…%d' % (n, len(d), CAL_MAX))
        out[n] = d
    if not out:
        raise Refused('no calibration files')
    return out


@guarded
def plan_cal(ctx, name, cals, rollback_dir):
    """Install calibrations into /apps/<NAME>/CAL/. File contents are not checked (the format is defined separately; an open gap)."""
    gate_loader(ctx)
    root = '/apps/%s' % name
    if L.file_list(ctx.link, root) is None:
        raise Refused('folder %s does not exist: calibration goes into an existing app folder' % root)
    cdir = root + '/CAL'
    P = Plan('calibrations %s: %d files' % (name, len(cals)))
    if L.file_list(ctx.link, cdir) is None:
        P.add('create folder %s' % cdir, lambda: mkdir_idem(ctx, cdir))
    stamp_dir = os.path.join(rollback_dir, '%s-%s-CAL-before' % (ctx.stamp, name))
    n_new = 0
    for n, data in sorted(cals.items()):
        dst = '%s/%s' % (cdir, n)
        tp = A.tmp_path(dst)
        want = (len(data), L.crc32(data))
        have = crc_of(ctx, dst)
        if have == want:
            P.add('%s already in place and matched' % dst, None)
            continue
        n_new += 1
        if have is not None:
            P.add('copy of the old %s to the PC (rollback) -> %s' % (n, stamp_dir),
                  lambda dst=dst, n=n: save_copy(ctx, stamp_dir, n, L.file_read_all(ctx.link, dst)), mutates=False)
        P.add('write %s (%d bytes), verify the sum' % (tp, len(data)), lambda tp=tp, data=data: write_tmp(ctx, tp, data))
        P.add('replace %s with %s' % (dst, os.path.basename(tp)), lambda dst=dst, tp=tp, data=data: place(ctx, tp, dst, data))
    P.result.update(name=name, files=sorted(cals), already=not n_new)
    return P


# ---------------------------------------------------------------- Zap-3: app delete
class CalBackup:
    """Copy of the app's CAL/ on the PC. verify() is the delete condition: every file on the PC reads and matches, there are no files on the device beyond
    the copy, and the ones that are there equal the copy in length and CRC-32."""

    def __init__(self, name, base, files):
        self.name, self.base, self.files = name, base, files        # files: {path on the device: (length, CRC, sha256)}

    def local(self, path):
        return os.path.join(self.base, *path.split('/CAL/', 1)[1].split('/'))

    def verify(self, ctx):
        if not os.path.isdir(self.base):
            raise Refused('no calibration copy folder on the PC: the delete is not done')
        for p, (n, c, h) in self.files.items():
            try:
                d = open(self.local(p), 'rb').read()
            except OSError as e:
                raise Refused('copy %s on the PC does not read: %s; the delete is not done' % (p, e)) from None
            if (len(d), A.crc32(d), sha(d)) != (n, c, h):
                raise Refused('copy %s on the PC has changed; the delete is not done' % p)
        cal = walk(ctx.link, '/apps/%s/CAL' % self.name)
        if cal:
            for p in cal[0]:
                got = L.file_crc(ctx.link, p)
                exp = self.files.get(p)
                if exp is None:
                    raise Refused('%s is on the device but not in the copy; the delete is not done' % p)
                if got != (exp[0], exp[1]):
                    raise Refused('%s on the device is not equal to the copy on the PC; the delete is not done' % p)


def backup_cal(ctx, name, rollback_dir):
    """The app's CAL/ -> PC, verification. -> CalBackup (empty but valid if CAL/ is missing or empty on the device)."""
    base = os.path.join(rollback_dir, '%s-%s-CAL' % (ctx.stamp, name))
    os.makedirs(base, exist_ok=True)
    cal = walk(ctx.link, '/apps/%s/CAL' % name)
    files = {}
    for p in sorted(cal[0] if cal else {}):
        d = L.file_read_all(ctx.link, p)                          # with the device CRC-32 check
        save_copy(ctx, base, p.split('/CAL/', 1)[1], d)
        files[p] = (len(d), A.crc32(d), sha(d))
    ctx.log('calibrations %s: %d files copied to the PC and verified: %s' % (name, len(files), base))
    return CalBackup(name, base, files)


@guarded
def plan_remove(ctx, name, rollback_dir, drop_tmp=False):
    gate_loader(ctx)
    if not ctx.info.caps & EP.CAP_APP_DELETE:
        raise Refused('loader without the on-screen question: the app delete is not done (no bit 20 in GET_INFO)')
    root = '/apps/%s' % name
    tree = walk(ctx.link, root)
    P = Plan('delete app %s' % name)
    if tree is None:
        P.add('folder %s does not exist: nothing to delete' % root, None)
        P.result.update(name=name, already=True)
        return P
    files, dirs = tree
    low = root.lower()
    tmp_files = [p for p in files if p.lower().startswith(low + '/tmp/')]
    if tmp_files and not drop_tmp:
        raise Refused('%s/TMP/ has %d files (app data, no copy is made): delete only with --drop-tmp' % (root, len(tmp_files)))
    cal_files = [p for p in files if p.lower().startswith(low + '/cal/')]
    state = {}

    def do_backup():
        state['b'] = backup_cal(ctx, name, rollback_dir)

    def verify():
        b = state.get('b')
        if b is None:
            raise Refused('no calibration copy: the delete is not done (Zap-3)')
        b.verify(ctx)
    P.add('copy of CAL/ (%d files) to the PC and verification -> %s' % (len(cal_files), os.path.join(rollback_dir, '%s-%s-CAL' % (ctx.stamp, name))),
          do_backup, mutates=False)
    P.add('check of the delete condition: the copy on the PC reads and equals the files on the device', verify, mutates=False)
    # loader with bit 20: the whole folder in ONE APP_DELETE request for target 1 with a question on the screen; byte-level FILE_DELETE
    # of protected targets is refused by it (detail 22), and every CAL/ file would need its own question
    def do_delete():
        try:
            r = EL.remove_app(ctx, root)
        except EL.DeleteDeclined as e:
            raise Declined('%s: nothing deleted on the device (calibrations, copy on the PC: %s)' % (
                e, os.path.join(rollback_dir, '%s-%s-CAL' % (ctx.stamp, name)))) from None
        except EL.DeleteFailed as e:
            raise Failed(str(e)) from None
        except EP.NoCapability as e:
            raise Refused(e.text) from None
        ctx.log(r)
    P.add('APP_DELETE %s (whole folder): ON THE DEVICE SCREEN the question "DELETE APPLICATION"; the person at the device holds "DELETE" for 2 s, '
          '60 s to answer; no answer or a refusal: nothing is deleted' % root, do_delete)
    P.add('check: %s is not on the device' % root, lambda: check_absent(ctx, root), mutates=False)
    P.result.update(name=name, files=len(files), cal=len(cal_files), already=False, via='APP_DELETE')
    return P


# ---------------------------------------------------------------- Zap-3: one-time delete of /doom, /decoders
def load_l0_tree(copy):
    """L0 copy on the PC -> ({path on the device (as in the copy): (bytes, sha256)}, {folders}). Checked against the copy's SHA256SUMS; Refused on mismatch."""
    try:
        sums = M.read_sums(copy)
    except M.ManifestError as e:
        raise Refused('L0 copy invalid: %s' % e) from None
    files, dirs = {}, set()
    for top in ('doom', 'decoders'):
        base = os.path.join(copy, 'files', top)
        if not os.path.isdir(base):
            continue
        dirs.add('/' + top)
        for dp, dn, fn in os.walk(base):
            for d in dn:
                dirs.add('/' + os.path.relpath(os.path.join(dp, d), os.path.join(copy, 'files')).replace(os.sep, '/'))
            for f in fn:
                full = os.path.join(dp, f)
                p = '/' + os.path.relpath(full, os.path.join(copy, 'files')).replace(os.sep, '/')
                d = open(full, 'rb').read()
                if sums.get(p) != sha(d):
                    raise Refused('%s in the L0 copy does not match SHA256SUMS' % full)
                files[p] = (d, sha(d))
    if not files:
        raise Refused('no /doom, /decoders in the L0 copy (%s)' % copy)
    return files, dirs


@guarded
def plan_purge(ctx, copy, rollback_dir):
    """One-time delete of /doom, /decoders. Condition: every file on the device is in the copy and matched (length, CRC-32, sha256 over a full
    read); any mismatch, extra file or extra folder means Refused, nothing deleted."""
    gate_loader(ctx, need_apps=False)
    lfiles, ldirs = load_l0_tree(copy)
    low = {p.lower(): p for p in lfiles}
    ldirs_low = {d.lower() for d in ldirs}
    P = Plan('one-time delete of /doom, /decoders (L0 copy: %s)' % copy)
    dfiles, ddirs = {}, []
    for top in ('/doom', '/decoders'):
        t = walk(ctx.link, top)
        if t:
            dfiles.update(t[0])
            ddirs += t[1] + [top]
        elif L.file_list(ctx.link, top) is not None:
            ddirs.append(top)
    for p in sorted(dfiles):
        k = low.get(p.lower())
        if k is None:
            raise Refused('%s is on the device, but the L0 copy has no such file: deleting nothing' % p)
        d, h = lfiles[k]
        c = L.file_crc(ctx.link, p)
        if c != (len(d), L.crc32(d)):
            raise Refused('%s on the device (%s) is not equal to the L0 copy (length %d, CRC %08x): deleting nothing' % (p, c, len(d), L.crc32(d)))
        got = L.file_read_all(ctx.link, p)                       # the whole file and sha256 ("verification")
        if sha(got) != h:
            raise Refused('%s read in full: sha256 is not equal to the L0 copy: deleting nothing' % p)
    for d in ddirs:
        if d.lower() not in ldirs_low:
            raise Refused('folder %s is on the device, but the L0 copy has no such folder: deleting nothing' % d)
    ctx.log('purge: %d files on the device (all matched the L0 copy), %d folders; in the copy but no longer on the device: %d' % (
        len(dfiles), len(ddirs), len(set(low) - {p.lower() for p in dfiles})))
    for p in sorted(dfiles):
        P.add('delete %s' % p, lambda p=p: delete_idem(ctx, p))
    for d in sorted(set(ddirs), key=lambda x: -x.count('/')):
        P.add('delete folder %s' % d, lambda d=d: delete_idem(ctx, d, True))
    P.add('check: /doom and /decoders are not on the device', lambda: [check_absent(ctx, t) for t in ('/doom', '/decoders')], mutates=False)
    P.result.update(files=len(dfiles), dirs=len(set(ddirs)), already=not dfiles and not ddirs)
    return P


# ---------------------------------------------------------------- command line
class ArgError(Exception):
    pass


class _Parser(argparse.ArgumentParser):
    def error(self, message):
        raise ArgError(message)


def build_parser():
    ap = _Parser(description=__doc__.split('\n')[0])
    sub = ap.add_subparsers(dest='cmd', required=True)
    for name in ('install', 'cal', 'remove', 'purge'):
        p = sub.add_parser(name)
        p.add_argument('--port', default='auto')
        p.add_argument('--rollback-dir', required=True, help='rollback and log folder on the PC (absolute path)')
        p.add_argument('--yes', action='store_true', help='execute; without it only the action list (device reads)')
        p.add_argument('--dry-run', action='store_true', help='only checks on the PC, do not contact the device')
        if name != 'purge':
            p.add_argument('--name', required=True, help='app folder name (naming rules)')
        if name == 'install':
            p.add_argument('--src', required=True, help='release folder: APP.INF, firmware, icon, FPGA/ (stock-patch: PATCH.DAT, blocks, icon)')
        if name == 'cal':
            p.add_argument('files', nargs='+', help='*.cal files')
        if name == 'remove':
            p.add_argument('--drop-tmp', action='store_true', help='also delete the contents of TMP/ (no copy is made)')
        if name == 'purge':
            p.add_argument('--l0-copy', default=M.L0_COPY, help='L0 copy (read only)')
    return ap


def main(argv=None, link_factory=None, out=print, err=None, sleep=None, now=None):
    err = err or (lambda s: print(s, file=sys.stderr))
    try:
        a = build_parser().parse_args(argv)
    except ArgError as e:
        err('argument error: %s (did not contact the device)' % e)
        return 4
    if not os.path.isabs(a.rollback_dir):
        err('--rollback-dir: an absolute path is required')
        return 4
    try:
        if a.cmd == 'install':
            src = load_source(a.src, a.name)
            policy = AppPolicy(a.name)
        elif a.cmd == 'cal':
            cals = load_cal_files(a.files)
            policy = AppPolicy(a.name) if A.APP_RE.match(a.name) else None
            if policy is None:
                raise Refused('app name %r does not follow the naming rules' % a.name)
        elif a.cmd == 'remove':
            policy = AppPolicy(a.name) if A.APP_RE.match(a.name) else None
            if policy is None:
                raise Refused('app name %r does not follow the naming rules' % a.name)
        else:
            load_l0_tree(a.l0_copy)
            policy = OneShotPolicy()
    except (Refused, OSError) as e:
        err('refused before contacting the device: %s' % e)
        return 1
    if a.dry_run:
        out('--dry-run: PC checks passed, did not contact the device')
        return 0
    if os.environ.get('DPOS_ROLLOUT_OK') != '1':
        err('DPOS_ROLLOUT_OK=1 is required as explicit confirmation (safety rules): did not contact the device')
        return 4
    os.makedirs(a.rollback_dir, exist_ok=True)
    stamp = time.strftime('%Y%m%d-%H%M%S')
    link = link_factory() if link_factory else L.DposLink(a.port)
    ctx = make_ctx(link, policy, a.rollback_dir, stamp=stamp, log=out, sleep=sleep, now=now,
                   journal=os.path.join(a.rollback_dir, '%s-%s-journal.log' % (stamp, a.cmd)))
    out('run log: %s' % ctx.journal)
    try:
        if a.cmd == 'install':
            plan = plan_install(ctx, src, a.rollback_dir)
        elif a.cmd == 'cal':
            plan = plan_cal(ctx, a.name, cals, a.rollback_dir)
        elif a.cmd == 'remove':
            plan = plan_remove(ctx, a.name, a.rollback_dir, a.drop_tmp)
        else:
            plan = plan_purge(ctx, a.l0_copy, a.rollback_dir)
        out('ACTION LIST — %s:' % plan.title)
        for i, t in enumerate(plan.texts(), 1):
            out('  %2d. %s' % (i, t))
        if not a.yes:
            out('without --yes nothing is written (nothing changed on the device)')
            return 0
        r = execute(ctx, plan)
    except Refused as e:
        err('REFUSED (nothing changed on the device): %s' % e)
        return 1
    except Declined as e:
        err('OPERATOR DECLINED OR DID NOT ANSWER: %s' % e)
        return 3
    except Failed as e:
        err('FAILURE: %s' % e)
        return 2
    except Exception as e:                       # noqa: BLE001
        err('UNEXPECTED ERROR %s: %s. %s' % (type(e).__name__, e, ctx.state()))
        return 2
    finally:
        ctx.link.close()
    out('result: %s' % r)
    return 0


if __name__ == '__main__':
    sys.exit(main())
