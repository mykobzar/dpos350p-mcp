#!/usr/bin/env python3
"""L1-V: installer of the new loader (loader spec: update procedure; Zap-4, Zap-6; transition steps 2-3; safety rules).

Three actions (each a separate subcommand, there are no "skip" checks):
  zap6    delete the files of the current system from the disk (exactly 10 paths) with the current r7j loader's FILE_DELETE command;
          before that every file on the device is compared with the copy on the PC (the L0 copy); if even one check fails, nothing is deleted.
  first   first transition: the current r7j loader installs the new one with its old procedure (/DPOSMCP.BIN.new -> FILE_CRC ->
          FILE_RENAME), without a question on the screen ("first transition" in the loader spec). Only after zap6.
  update  later updates: /DPOSMCP.BIN.new -> LOADER_UPDATE -> question on the screen -> LOADER_UPDATE_STAT.
In all of them: the battery is read (BATTERY) and below 40 % means refusal; not read means refusal (safety rules); the old loader is first copied
to the PC and verified (update step 2); REBOOT only after "replaced and verified" AND after our own checksum check of the file
read from the device in full.
Exit codes: 0 done; 1 refused — nothing changed on the device; 2 stop or failure AFTER the first change (the message says what
changed and what is unknown); 3 the operator refused or did not answer — nothing replaced (the message says whether the temporary file remains);
4 not started (arguments, no DPOS_ROLLOUT_OK or --person-present) — the device was not accessed.
Run journal (battery before every step, steps) — a file in the rollback folder (safety rules).
The device was not run as part of this task.
"""
import argparse
import hashlib
import os
import struct
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
_ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
if _ROOT not in sys.path:
    sys.path.insert(0, _ROOT)

from mcpscope.tools.l1 import link as L  # noqa: E402
from mcpscope.tools.l1 import loader_proto as LP  # noqa: E402
from mcpscope.tools.l1 import manifest as M  # noqa: E402

sys.path.insert(0, os.path.join(M.ROOT, 'tools'))
import mkplugin  # noqa: E402

BATT_EVERY_S = 600.0         # safety rules: check every 10 minutes
ASK_GUARD_S = 90.0           # how long to wait for the end of the question (60 s per the loader spec + margin), by the installer clock


class Refused(Exception):
    """Refusal before any change on the device."""


class Failed(Exception):
    """Failure after work started; the text says what is on the device and how to go back."""


class Declined(Exception):
    """The operator refused or did not answer: nothing replaced."""


TMP_NOTE = 'temporary file /DPOSMCP.BIN.new created'
# Result values: mcpscope/tools/l4/tests/test_drops.py compares them.
RESULT_DONE = 'replaced and verified'
RESULT_ALREADY = 'already installed'
# mcpscope/tools/l3/tests/test_install.py matches it and mcpscope/tools/l4/tests/test_drops.py matches 'on the device'.
CHANGED_PREFIX = 'already changed on the device'


class Ctx:
    """Run state. changed — what has already been changed on the device (in order); inflight — a command was sent, but whether it arrived is
    unknown (link drop). From them the message and the exit code say exactly what was done. journal — the run journal file (battery,
    steps): safety rules."""

    def __init__(self, link, rollback_dir, log=print, sleep=None, now=None, stamp=None, journal=None):
        self.link, self.rollback_dir = link, rollback_dir
        self.sleep = sleep or (lambda dt: time.sleep(dt))          # time is taken at call time (clock substitution in tests)
        self.now = now or (lambda: time.monotonic())
        self._log, self.journal = log, journal
        self.stamp = stamp or time.strftime('%Y%m%d-%H%M%S')
        self.t_batt = None
        self.info = None
        self.battery_log = []
        self.changed = []
        self.inflight = None

    def log(self, text):
        self._log(text)
        if self.journal:
            with open(self.journal, 'a') as f:
                f.write('%s %s\n' % (time.strftime('%Y-%m-%dT%H:%M:%S'), text))
                f.flush()
                os.fsync(f.fileno())

    def note(self, what):
        self.changed.append(what)

    def unnote(self, what):
        if what in self.changed:
            self.changed.remove(what)

    def state(self):
        s = '%s: %s' % (CHANGED_PREFIX, '; '.join(self.changed) if self.changed else 'nothing')
        if self.inflight:
            s += '; command sent, whether it arrived is unknown: %s' % self.inflight
        return s


def guarded(fn):
    """The message and the exception say exactly what has already been changed on the device: before the first change — Refused ("nothing changed"),
    after it — Failed with a list (S-1 of the L1-V review). Link errors, device errors and reply parsing errors do not escape as a traceback."""
    def run(ctx, *a, **k):
        try:
            return fn(ctx, *a, **k)
        except Declined:
            raise
        except Failed as e:
            raise Failed('%s. %s' % (e, ctx.state())) from None
        except Refused as e:
            if ctx.changed or ctx.inflight:
                raise Failed('stopped: %s. %s' % (e, ctx.state())) from None
            raise
        except (L.LinkLost, L.DeviceError, ValueError, OSError, struct.error) as e:
            if ctx.changed or ctx.inflight:
                raise Failed('link or device: %s. %s' % (e, ctx.state())) from None
            raise Refused('link or device: %s (nothing changed on the device)' % e) from None
    run.__name__, run.__doc__ = fn.__name__, fn.__doc__
    return run


def sha(data):
    return hashlib.sha256(data).hexdigest()


# ---------------------------------------------------------------- battery (safety rules)
def need_battery(ctx, where):
    b = L.battery(ctx.link, wait=ctx.sleep)
    ctx.battery_log.append((where, b))
    ctx.t_batt = ctx.now()
    if b is None:
        raise Refused('battery not read (%s): stop (safety rules)' % where)
    if b < M.BATT_MIN:
        raise Refused('battery %d %% < %d %% (%s): stop (safety rules: installing files and updating require >= 40 %%)' % (b * 10, M.BATT_MIN * 10, where))
    ctx.log('battery %d %% (%s)' % (b * 10, where))
    return b


def batt_tick(ctx, where):
    """During long work — again at least once every 10 minutes."""
    if ctx.t_batt is None or ctx.now() - ctx.t_batt >= BATT_EVERY_S:
        need_battery(ctx, where)


# ---------------------------------------------------------------- image checks on the PC
def check_image(data):
    """The initial stage checks and, beyond them, what it does not check (L0-A: odd entry point). -> list of problems."""
    errs = list(mkplugin.check(data))
    if len(data) >= mkplugin.HDR.size:
        h = dict(zip(mkplugin.FIELDS, mkplugin.HDR.unpack_from(data)))
        if h['entry'] & 1:
            errs.append('entry %#x is odd: the processor would switch to another instruction set (L0-A, FINDINGS no. 1)' % h['entry'])
        if h['flags'] != 0:
            errs.append('flags %#x != 0 (the stage does not check it; the current loader has 0)' % h['flags'])
    return errs


def save_rollback(ctx, data, name='DPOSMCP.BIN'):
    """Copy of the old file on the PC, verified by reading it back (update step 2)."""
    os.makedirs(ctx.rollback_dir, exist_ok=True)
    path = os.path.join(ctx.rollback_dir, '%s-%s' % (ctx.stamp, name))
    if os.path.exists(path):
        raise Refused('%s already exists — not overwriting' % path)
    with open(path, 'xb') as f:
        f.write(data)
        f.flush()
        os.fsync(f.fileno())
    if open(path, 'rb').read() != data:
        raise Refused('copy %s did not match when read back' % path)
    return path


def read_loader(ctx, what):
    """Running loader -> PC: read the whole file, checked against the device CRC-32. -> bytes."""
    try:
        d = L.file_read_all(ctx.link, M.LOADER)
    except (L.DeviceError, ValueError, L.LinkLost) as e:
        raise Refused('%s: loader not read (%s) — no copy, changing nothing' % (what, e)) from None
    ctx.log('%s: /DPOSMCP.BIN read, %d B, sha256 %s' % (what, len(d), sha(d)[:16]))
    return d


# ---------------------------------------------------------------- Zap-6: deleting the files of the current system
@guarded
def zap6(ctx, copy=None):
    """-> dict(deleted, absent, extras). Any doubt before the first deletion — Refused; a failure midway — Failed."""
    try:
        data = M.check_embedded(copy)
    except M.ManifestError as e:
        raise Refused('the L0 copy on the PC is not valid: %s' % e) from None
    info = L.get_info(ctx.link)
    ctx.info = info
    if info.build != M.R7J_BUILD or info.version != M.R7J_VERSION:
        raise Refused('%r answers, but only the verified current r7j loader (%s, version %#x) can delete: the model run '
                      'was done only for it' % (info, M.R7J_BUILD, M.R7J_VERSION))
    need_battery(ctx, 'before deletion')
    cur = read_loader(ctx, 'zap6')
    if sha(cur) != M.R7J_SHA256:
        raise Refused('/DPOSMCP.BIN on the device is not r7j (sha256 %s)' % sha(cur))
    plan, absent = [], []
    for p in M.ZAP6:
        c = L.file_crc(ctx.link, p)
        if c is None:
            absent.append(p)
            continue
        if c != (len(data[p]), L.crc32(data[p])):
            raise Refused('%s on the device (length %d, CRC %08x) does not equal the L0 copy (%d, %08x): deleting nothing' % (
                p, c[0], c[1], len(data[p]), L.crc32(data[p])))
        got = L.file_read_all(ctx.link, p)            # the whole file (about 1 MB for all ten) and sha256 — not only the device CRC-32
        if sha(got) != M.ZAP6[p]:
            raise Refused('%s on the device read in full: sha256 %s does not equal the L0 copy %s: deleting nothing' % (
                p, sha(got)[:16], M.ZAP6[p][:16]))
        plan.append(p)
    extras = []
    for d in M.ZAP6_DIRS:
        lst = L.file_list(ctx.link, d)
        if lst is None:
            continue
        have = {(d + '/' + n).lower() for n, _, at in lst if not at & 0x10}
        extras += sorted(have - {p.lower() for p in M.ZAP6})
    if extras:
        ctx.log('/apps, /fpga, /cal contain files beyond the Zap-6 list (not deleted): %s' % ', '.join(extras))
    ctx.log('zap6: %d files to delete, %d already absent' % (len(plan), len(absent)))
    deleted = []
    for p in plan:
        need_battery(ctx, 'before deleting ' + p)
        ctx.inflight = 'FILE_DELETE ' + p
        gone = False
        for attempt in range(2):                      # deletion is idempotent: after a drop, check whether the file is still there; one repeat
            try:
                ctx.link.request(L.FILE_DELETE, L.p_path(p))
            except L.LinkLost:
                ctx.link.reconnect()
            except L.DeviceError as e:
                if e.status != L.E_STATE:
                    raise Failed('FILE_DELETE %s: %s' % (p, e)) from None
            if L.file_crc(ctx.link, p) is None:
                gone = True
                break
        if not gone:
            raise Failed('%s still in place after two FILE_DELETE' % p)
        ctx.inflight = None
        ctx.note('deleted ' + p)
        deleted.append(p)
        ctx.log('deleted %s' % p)
    left = [p for p in M.ZAP6 if L.file_crc(ctx.link, p) is not None]
    if left:
        raise Failed('left after deletion: %s' % left)
    cur2 = L.file_crc(ctx.link, M.LOADER)
    if cur2 != (len(cur), L.crc32(cur)):
        raise Failed('/DPOSMCP.BIN changed after deletion: %s' % (cur2,))
    return dict(deleted=deleted, absent=absent, extras=extras)


def zap6_done(link):
    """-> list of Zap-6 files still on the disk (empty — deletion done)."""
    return [p for p in M.ZAP6 if L.file_crc(link, p) is not None]


# ---------------------------------------------------------------- first transition via r7j
def place(ctx, new):
    """/DPOSMCP.BIN.new -> /DPOSMCP.BIN by the r7j rename (copy, check, delete the source) with a check; one more
    attempt from .new while it is intact (like tools/install_q1.py place). -> (success, reason)."""
    want = (len(new), L.crc32(new))
    why = ''
    for k in range(2):
        try:
            ctx.link.request(L.FILE_RENAME, L.p_path(M.LOADER_NEW) + L.p_path(M.LOADER), 10.0)
        except L.LinkLost as e:
            why = 'link: %s' % e
            ctx.link.reconnect()
        except L.DeviceError as e:
            why = str(e)
        if L.file_crc(ctx.link, M.LOADER) == want:
            return True, ''
        if L.file_crc(ctx.link, M.LOADER_NEW) != want:
            return False, '%s; %s is not intact either — nothing to repeat' % (why or 'wrong CRC after rename', M.LOADER_NEW)
        ctx.log('rename did not produce the file (%s) — repeat %d from .new' % (why or 'wrong CRC', k + 1))
    return False, why or 'wrong CRC after repeats'


@guarded
def install_first(ctx, new, reboot=True):
    """First transition (loader spec; transition steps 2-3). -> dict with the result."""
    errs = check_image(new)
    if errs:
        raise Refused('new loader image is invalid: %s' % '; '.join(errs))
    info = L.get_info(ctx.link)
    ctx.info = info
    if info.build != M.R7J_BUILD or info.version != M.R7J_VERSION:
        raise Refused('%r answers: the first transition is done only by the verified current r7j loader' % (info,))
    need_battery(ctx, 'before start')
    left = zap6_done(ctx.link)
    if left:
        raise Refused('files of the current system are still on the disk (Zap-6 not done): %s' % left)
    old = read_loader(ctx, 'first transition')
    if sha(old) != M.R7J_SHA256:
        raise Refused('/DPOSMCP.BIN on the device is not r7j (sha256 %s): the replacement model is verified only for it' % sha(old))
    want = (len(new), L.crc32(new))
    if L.file_crc(ctx.link, M.LOADER) == want:
        return dict(result=RESULT_ALREADY, sha256=sha(new))
    backup = save_rollback(ctx, old)
    ctx.log('old loader saved on the PC: %s' % backup)
    max_req = info.max_req
    need_battery(ctx, 'before writing .new')
    ctx.note(TMP_NOTE)
    try:
        L.file_write_all(ctx.link, M.LOADER_NEW, new, max_req)
    except (L.DeviceError, ValueError, L.LinkLost) as e:
        if _drop_tmp(ctx):
            raise Refused('writing %s: %s; .new deleted, /DPOSMCP.BIN untouched (nothing changed on the device)' % (M.LOADER_NEW, e)) from None
        raise Failed('writing %s: %s; .new remains on the disk, /DPOSMCP.BIN untouched' % (M.LOADER_NEW, e)) from None
    need_battery(ctx, 'before replacement')
    ctx.inflight = 'replacing /DPOSMCP.BIN (FILE_RENAME)'
    ok, why = place(ctx, new)
    if not ok:
        raise Failed('replacement failed: %s. The device is NOT rebooted. %s' % (why, _restore(ctx, old)))
    ctx.inflight = None
    ctx.note('/DPOSMCP.BIN replaced')
    if L.file_crc(ctx.link, M.LOADER_NEW) is not None:
        _drop_tmp(ctx)
    else:
        ctx.unnote(TMP_NOTE)
    # own check: the whole file from the device to the PC, not a checksum reported by the device
    try:
        back = L.file_read_all(ctx.link, M.LOADER)
    except (L.DeviceError, ValueError, L.LinkLost) as e:
        raise Failed('after replacement /DPOSMCP.BIN was not read (%s). The device is NOT rebooted.' % e) from None
    if back != new:
        raise Failed('after replacement /DPOSMCP.BIN (sha256 %s) does not equal the new one (%s). The device is NOT rebooted. %s' % (
            sha(back)[:16], sha(new)[:16], _restore(ctx, old)))
    res = dict(result=RESULT_DONE, sha256=sha(new), rollback=backup)
    if reboot:
        res['after'] = reboot_and_watch(ctx)
    return res


def _drop_tmp(ctx):
    """Delete the temporary file. -> whether it was deleted (with battery < 40 % the loader accepts neither writes nor deletes)."""
    try:
        L.retry(ctx.link, L.FILE_DELETE, L.p_path(M.LOADER_NEW), tries=2)
        ctx.unnote(TMP_NOTE)
        return True
    except (L.DeviceError, L.LinkLost):
        return False


def _tmp_text(dropped):
    return 'temporary file deleted' if dropped else 'temporary file REMAINS on the disk (delete it on the next run)'


def _restore(ctx, old):
    """Put the old loader back from the PC copy the same way (.new + rename)."""
    try:
        L.file_write_all(ctx.link, M.LOADER_NEW, old, ctx.info.max_req)
        ok, why = place(ctx, old)
        if ok and L.file_crc(ctx.link, M.LOADER) == (len(old), L.crc32(old)):
            _drop_tmp(ctx)
            return 'old loader restored from the PC copy.'
        return 'restoring the old one failed (%s); recovery per the loader spec: "USB connect" and the PC copy.' % why
    except (L.DeviceError, ValueError, L.LinkLost) as e:
        return 'restoring the old one failed (%s); recovery per the loader spec: "USB connect" and the PC copy.' % e


def reboot_and_watch(ctx, wait_s=60.0, expect_version=None):
    """REBOOT and wait for a reply. -> string for the journal. Without a reply — a hint per the loader spec (nothing is done)."""
    before = ctx.info
    try:
        ctx.link.request(L.REBOOT)
    except L.LinkLost:
        pass
    except L.DeviceError as e:
        raise Failed('REBOOT refused: %s' % e) from None
    try:
        ctx.link.reconnect(wait_s)
        info = L.get_info(ctx.link)
    except (L.LinkLost, L.DeviceError):
        return ('after reboot the loader did not answer: the device is probably in the stock firmware: "USB connect" -> '
                'put the old file from the PC (the copy is in the rollback folder)')
    msg = 'after reboot %r answers' % (info,)
    if before is not None and repr(before) == repr(info):
        msg += '; the reply is the same as before REBOOT: the reboot may not have happened'
    if expect_version is not None and expect_version not in info.build:
        msg += '; version %r was expected — does NOT match' % expect_version
    return msg


# ---------------------------------------------------------------- later updates: LOADER_UPDATE
@guarded
def update(ctx, new, expect_version=None, reboot=True, announce=None):
    """Loader spec update procedure. announce(text) — what to tell the person at the device (by default to the journal)."""
    announce = announce or ctx.log
    errs = check_image(new)
    if errs:
        raise Refused('new loader image is invalid: %s' % '; '.join(errs))
    info = L.get_info(ctx.link)
    ctx.info = info
    if info.build == M.R7J_BUILD:
        raise Refused('the current r7j loader answers: it has no LOADER_UPDATE — the first transition is done by the subcommand first')
    need_battery(ctx, 'before start')                                       # step 1
    want = (len(new), L.crc32(new))
    old = read_loader(ctx, 'update')                                         # step 2
    if L.file_crc(ctx.link, M.LOADER) == want:
        return dict(result=RESULT_ALREADY, sha256=sha(new))
    backup = save_rollback(ctx, old)
    ctx.log('old loader saved on the PC: %s' % backup)
    need_battery(ctx, 'before writing .new')                                # step 3
    ctx.note(TMP_NOTE)
    try:
        L.file_write_all(ctx.link, M.LOADER_NEW, new, info.max_req)
    except (L.DeviceError, ValueError, L.LinkLost) as e:
        if _drop_tmp(ctx):
            raise Refused('writing %s: %s; temporary file deleted, loader untouched (nothing changed on the device)' % (
                M.LOADER_NEW, e)) from None
        raise Failed('writing %s: %s; temporary file remains on the disk, loader untouched' % (M.LOADER_NEW, e)) from None
    need_battery(ctx, 'before request')
    ctx.inflight = 'LOADER_UPDATE (the question may have appeared on the device screen)'
    try:                                                                    # step 4
        shown = _ask(ctx)
    except L.DeviceError as e:
        ctx.inflight = None
        if e.status != L.E_BUSY:
            _drop_tmp(ctx)
        raise Refused('LOADER_UPDATE refused: %s%s' % (e, ' — %s' % LP.REFUSE[e.detail] if e.detail in LP.REFUSE else '')) from None
    if (shown['length'], shown['crc']) != want:
        _drop_tmp_safe(ctx)
        raise Refused('the loader shows length %d, CRC %08x on the screen — not what was sent (%d, %08x)' % (
            shown['length'], shown['crc'], *want))
    t0 = ctx.now()
    announce('QUESTION ON THE DEVICE SCREEN "update loader": version %#x (%s), length %d, CRC-32 %08x — check and confirm: '
             'hold "update" for 2 s (waits %d s)' % (shown['version'], shown['build'], shown['length'], shown['crc'],
                                                          shown['secs']))
    st = _wait_end(ctx, t0)                                                 # steps 5-6
    ctx.inflight = None
    if st['state'] in (LP.DECLINED, LP.TIMEOUT):
        raise Declined('%s: nothing replaced, %s' % (LP.NAMES[st['state']], _tmp_text(_drop_tmp(ctx))))
    if st['state'] == LP.FAILED_COND:
        raise Failed('failed: condition not met after confirmation (reason %d, battery at request %d %%); nothing replaced, %s. '
                     'The device is NOT rebooted.' % (st['cond'], st['batt'] * 10, _tmp_text(_drop_tmp(ctx))))
    if st['state'] == LP.FAILED_COPY:
        fl = st['flags']
        raise Failed('failed: copy mismatch. Loader file on the disk: %s; temporary file %s. The device is NOT rebooted: '
                     'the loader runs from memory, a repeat is done with a new question (update step 6); if the file is not intact, after '
                     'a reboot the device will stay in the stock firmware' % (
                         'old' if fl & LP.F_DST_OLD else ('new' if fl & LP.F_DST_NEW else 'NOT INTACT'),
                         'intact' if fl & LP.F_TMP_OK else 'not intact'))
    # state "replaced and verified": we check it ourselves (step 8). Method limit: the file is read by the same loader (there is no other way before a reboot)
    ctx.note('/DPOSMCP.BIN replaced by the loader')
    try:
        back = L.file_read_all(ctx.link, M.LOADER)
    except (L.DeviceError, ValueError, L.LinkLost) as e:
        raise Failed('the loader reported "replaced and verified", but /DPOSMCP.BIN is not readable (%s). The device is NOT rebooted.' % e) from None
    if back != new:
        raise Failed('the loader reported "replaced and verified", but /DPOSMCP.BIN (sha256 %s) does not equal the new one (%s). The device is NOT '
                     'rebooted.' % (sha(back)[:16], sha(new)[:16]))
    if L.file_crc(ctx.link, M.LOADER_NEW) is not None:
        _drop_tmp(ctx)                                                      # step 7 was not done by the loader — clean up ourselves
    else:
        ctx.unnote(TMP_NOTE)
    res = dict(result=RESULT_DONE, sha256=sha(new), rollback=backup)
    if reboot:
        res['after'] = reboot_and_watch(ctx, expect_version=expect_version)
    return res


def _drop_tmp_safe(ctx):
    _drop_tmp(ctx)


def _ask(ctx):
    """LOADER_UPDATE (no data). -> parsed state "waiting for operator". Link drop: find out the state, on "no request" — repeat."""
    try:
        return LP.parse_stat(ctx.link.request(L.LOADER_UPDATE))
    except L.LinkLost:
        ctx.link.reconnect()
        st = LP.parse_stat(L.retry(ctx.link, L.LOADER_UPDATE_STAT))
        if st['state'] == LP.WAITING:                                       # the command arrived
            return st
        if st['state'] == LP.NONE:                                          # did not arrive — one repeat
            return LP.parse_stat(ctx.link.request(L.LOADER_UPDATE))
        raise Failed('after the link drop the request is in state "%s"' % LP.NAMES[st['state']]) from None


def _wait_end(ctx, t0):
    """Poll LOADER_UPDATE_STAT until a terminal state. Link drop — reconnect and keep polling."""
    last = None
    while True:
        try:
            st = LP.parse_stat(ctx.link.request(L.LOADER_UPDATE_STAT))
        except L.LinkLost:
            try:
                ctx.link.reconnect()
            except L.LinkLost as e:
                raise Failed('the link dropped during the update and did not come back (%s). We did NOT reboot the device; '
                             'the loader file state is unknown — see the loader spec recovery' % e) from None
            continue
        if st['state'] != last:
            ctx.log('state: %s' % LP.NAMES[st['state']] + (' (%d s left)' % st['secs'] if st['state'] == LP.WAITING else ''))
            last = st['state']
        if st['state'] in LP.TERMINAL:
            return st
        if st['state'] == LP.NONE:
            raise Failed('the loader forgot the request (state "no request"). The device is NOT rebooted; check /DPOSMCP.BIN.')
        if ctx.now() - t0 > ASK_GUARD_S:
            raise Failed('no terminal state within %d s. The device is NOT rebooted.' % ASK_GUARD_S)
        ctx.sleep(1.0)
        batt_tick(ctx, 'while waiting')


# ---------------------------------------------------------------- command line
class ArgError(Exception):
    pass


class _Parser(argparse.ArgumentParser):
    """An argument error is not code 2 (2 means "after writing started") but ArgError -> code 4 (P1-4 of the review)."""

    def error(self, message):
        raise ArgError(message)


def main(argv=None):
    ap = _Parser(description=__doc__.split('\n')[0])
    sub = ap.add_subparsers(dest='cmd', required=True)
    for name in ('zap6', 'first', 'update'):
        p = sub.add_parser(name)
        p.add_argument('--port', default='auto')
        p.add_argument('--rollback-dir', required=True, help='rollback folder on the PC (absolute path)')
        p.add_argument('--l0-copy', help='the L0 copy (by default patch/build/rollback/20261121-L0-disk of the main tree)')
        p.add_argument('--dry-run', action='store_true', help='only checks on the PC, do not access the device')
        if name != 'zap6':
            p.add_argument('--new', required=True, help='new loader file')
        if name == 'update':
            p.add_argument('--expect-version')
        if name == 'first':
            p.add_argument('--person-present', action='store_true', help='first transition — only with a person at the device (safety rules)')
    try:
        a = ap.parse_args(argv)
    except ArgError as e:
        print('argument error: %s (the device was not accessed)' % e, file=sys.stderr)
        return 4
    if not os.path.isabs(a.rollback_dir):
        print('--rollback-dir: an absolute path is required', file=sys.stderr)
        return 4
    try:
        if a.cmd == 'zap6' or a.cmd == 'first':
            M.check_embedded(a.l0_copy)
        new = None
        if a.cmd != 'zap6':
            new = open(a.new, 'rb').read()
            errs = check_image(new)
            if errs:
                print('image is invalid: ' + '; '.join(errs), file=sys.stderr)
                return 1
            print('new loader: %d B, sha256 %s' % (len(new), sha(new)))
    except (OSError, M.ManifestError) as e:
        print('refused before accessing the device: %s' % e, file=sys.stderr)
        return 1
    if a.dry_run:
        print('--dry-run: checks on the PC passed, the device was not accessed')
        return 0
    if os.environ.get('DPOS_ROLLOUT_OK') != '1':
        print('DPOS_ROLLOUT_OK=1 is required as explicit confirmation (safety rules): the device was not accessed', file=sys.stderr)
        return 4
    if a.cmd == 'first' and not a.person_present:
        print('first transition — only with a person at the device (safety rules): --person-present is required; the device was not accessed', file=sys.stderr)
        return 4
    os.makedirs(a.rollback_dir, exist_ok=True)
    stamp = time.strftime('%Y%m%d-%H%M%S')
    ctx = Ctx(L.DposLink(a.port), a.rollback_dir, stamp=stamp, journal=os.path.join(a.rollback_dir, '%s-%s-journal.log' % (stamp, a.cmd)))
    print('run journal (battery, steps): %s' % ctx.journal)
    try:
        if a.cmd == 'zap6':
            r = zap6(ctx, a.l0_copy)
        elif a.cmd == 'first':
            r = install_first(ctx, new)
        else:
            r = update(ctx, new, a.expect_version)
    except Refused as e:                       # guarded: only a refusal before the first change gets here
        print('REFUSED (nothing changed on the device): %s' % e, file=sys.stderr)
        return 1
    except Declined as e:
        print('OPERATOR REFUSED: %s. %s' % (e, ctx.state()), file=sys.stderr)
        return 3
    except Failed as e:
        print('FAILED: %s' % e, file=sys.stderr)
        return 2
    except Exception as e:                     # noqa: BLE001 — the unexpected does not escape as a traceback without the state
        print('UNEXPECTED ERROR %s: %s. %s' % (type(e).__name__, e, ctx.state()), file=sys.stderr)
        return 2
    finally:
        ctx.link.close()
    print('result: %s' % r)
    return 0


if __name__ == '__main__':
    sys.exit(main())
