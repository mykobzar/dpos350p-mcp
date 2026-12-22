#!/usr/bin/env python3
"""L1-V: script to return to the current system via "USB connect" of the stock firmware (rollback steps 3-5; Zap-7).

It has NOT been run on the device and is not run without an explicit command from a person (R-39): the L0-B disk model and
a dummy directory are the only targets it was checked on.

What it does (only with --apply; without it — checks and the plan, nothing is written):
  1. Checks the sources on the PC: 11 files of the L0 copy (`patch/build/rollback/20261121-L0-disk/files/...`) against the checksums embedded in
     manifest.py and recorded in the copy's SHA256SUMS. A mismatch means refusal.
  2. Checks that the mount point is the device disk: vfat file system, mounted read-write, the block device is USB 0483:5720
     (V3S Disk), disk and partition size as in the L0 image (245 760 and 245 697 sectors), the root has the stock firmware folders.
     THE SCRIPT DOES NOT MOUNT THE DISK: the person selects System -> "USB connect" in the stock firmware, mounts the disk on the PC and names the mount point.
  3. Takes the battery level read by the person from the device screen (the PC has no way to read it in "USB connect"): >= 40 % (safety rules; the screen shows percent, in 10 % steps).
  3a. Before writing (read only): integrity of the volume file system and free space for the set (precheck). It does NOT require the other
     files to equal the L0 copy: after L3 (/doom deleted) and stock firmware use (/Screenshots) the disk is legitimately different.
  4. Writes files in the order: /apps/..., /fpga/..., /cal/..., /DPOSMCP.BIN LAST; after each one — flush to the disk, read back, checksum.
     The first mismatched checksum means stop: it writes nothing further (the loader, being last, stays as it was).
  5. Checks that the other disk files (names and lengths) did not change; prints what the person should do next (rollback steps 5-6).
Set: --set min — the files from the rollback table (Bare, FPGA design 0xC2DA, calibration 654110d5..., r7j loader); --set all — all ten
Zap-6 files and the loader. Default is min: exactly what the spec names.
Exit codes: 0 done; 1 refused before writing; 2 stopped after writing started (checksum mismatch or error); 4 startup error.
"""
import argparse
import os
import sys

_ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..'))
if _ROOT not in sys.path:
    sys.path.insert(0, _ROOT)

from mcpscope.tools.l1 import manifest as M  # noqa: E402

sys.path.insert(0, os.path.join(M.ROOT, 'mcpscope', 'tools', 'l0'))
import safety  # noqa: E402

DISK_SECTORS, PART_SECTORS = 245760, 245697     # L0 image: 125 829 120 B; partition type 0x06 from sector 63 (L0-B)
FS_TYPES = ('vfat', 'msdos')
STOCK_DIRS = ('captures', 'screenshots', 'waveform')
CONFIRM = 'RESTORE'


class Refuse(Exception):
    """Refusal before writing."""


class Stop(Exception):
    """Stop after writing started."""


def plan(which='min', copy=None):
    """-> [(path, data)] in write order, the loader last. Checksums verified (ManifestError -> Refuse)."""
    try:
        data = M.check_embedded(copy)
    except M.ManifestError as e:
        raise Refuse('sources on the PC are not valid: %s' % e) from None
    if which == 'min':
        paths = list(M.RETURN_MIN)
    elif which == 'all':
        paths = [p for p in M.ZAP6]
    else:
        raise Refuse('--set: min or all')
    paths.sort(key=lambda p: (not p.startswith('/apps/'), not p.startswith('/fpga/'), p))   # /apps, /fpga, /cal
    return [(p, data[p]) for p in paths] + [(M.LOADER, data[M.LOADER])]


# ---------------------------------------------------------------- targets
class Target:
    def identify(self):
        raise NotImplementedError

    def inventory(self):
        """{path: length} of all disk files."""
        raise NotImplementedError

    def read(self, path):
        raise NotImplementedError

    def write(self, path, data):
        """Write the whole file (folders as needed), flush to the medium."""
        raise NotImplementedError

    def integrity(self):
        """File system integrity, read only. -> list of problems (empty — intact)."""
        raise NotImplementedError

    def free_bytes(self):
        raise NotImplementedError


class DirTarget(Target):
    """A volume mounted on the PC (the mount point is a directory). sysfs/proc are substituted in tests."""

    def __init__(self, root, sysfs='/sys', proc='/proc'):
        self.root, self.sysfs, self.proc = os.path.realpath(root), sysfs, proc

    def _mount_entry(self):
        txt = safety._rd('%s/self/mountinfo' % self.proc) or ''
        best = None
        for line in txt.splitlines():
            f = line.split()
            if len(f) < 10 or '-' not in f:
                continue
            i = f.index('-')
            mp = f[4].replace('\\040', ' ')
            if mp == self.root:
                best = dict(majmin=f[2], opts=f[5].split(','), fstype=f[i + 1], source=f[i + 2], superopts=f[i + 3:i + 4])
        return best

    def identify(self):
        e = self._mount_entry()
        if e is None:
            raise Refuse('%s is not a mount point (not in mountinfo): the script does not mount the disk, mount it yourself' % self.root)
        if e['fstype'] not in FS_TYPES:
            raise Refuse('file system %s, vfat required' % e['fstype'])
        if 'rw' not in e['opts']:
            raise Refuse('volume is not mounted read-write (%s)' % ','.join(e['opts']))
        part = os.path.basename(e['source'])
        pdir = os.path.realpath('%s/class/block/%s' % (self.sysfs, part))
        if not os.path.isdir(pdir):
            raise Refuse('no partition %s in sysfs' % part)
        disk = os.path.basename(os.path.dirname(pdir)) if os.path.exists(pdir + '/partition') else part
        ids = safety.usb_ids(disk, self.sysfs)
        if ids != safety.USB_ID:
            raise Refuse('USB ID %s, required %s:%s (V3S Disk): this is not the device disk' % (ids, *safety.USB_ID))
        dsz = safety._rd('%s/block/%s/size' % (self.sysfs, disk))
        psz = safety._rd('%s/size' % pdir) if disk != part else dsz
        if dsz != str(DISK_SECTORS):
            raise Refuse('disk size %s sectors, the device disk has %d (L0 image)' % (dsz, DISK_SECTORS))
        if disk != part and psz != str(PART_SECTORS):
            raise Refuse('partition size %s sectors, the device partition has %d' % (psz, PART_SECTORS))
        names = {n.lower() for n in os.listdir(self.root) if os.path.isdir(os.path.join(self.root, n))}
        if len(names & set(STOCK_DIRS)) < 2:
            raise Refuse('the root has no stock firmware folders %s: this is not the right volume (present: %s)' % (
                '/'.join(STOCK_DIRS), sorted(names)))
        return dict(mount=self.root, device=e['source'], disk=disk, usb_id=ids, sectors=dsz, fstype=e['fstype'])

    def _p(self, path):
        return os.path.join(self.root, path.lstrip('/'))

    def inventory(self):
        out = {}
        for d, _, fs in os.walk(self.root):
            for n in fs:
                p = os.path.join(d, n)
                out['/' + os.path.relpath(p, self.root)] = os.path.getsize(p)
        return out

    def read(self, path):
        fd = os.open(self._p(path), os.O_RDONLY)
        try:
            try:
                os.posix_fadvise(fd, 0, 0, os.POSIX_FADV_DONTNEED)      # not from the page cache, if the kernel complies
            except (AttributeError, OSError):
                pass
            with os.fdopen(fd, 'rb', closefd=False) as f:
                return f.read()
        finally:
            os.close(fd)

    def write(self, path, data):
        p = self._p(path)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, 'wb') as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        try:
            fd = os.open(os.path.dirname(p), os.O_RDONLY)
            os.fsync(fd)
            os.close(fd)
        except OSError:
            pass


def _dir_integrity(self):
    bad = []

    def onerr(e):
        bad.append('folder is not readable: %s' % e)
    for d, _, fs in os.walk(self.root, onerror=onerr):
        for n in fs:
            p = os.path.join(d, n)
            rel = '/' + os.path.relpath(p, self.root)
            try:
                size = os.path.getsize(p)
                got = self.read(rel)
            except OSError as e:
                bad.append('%s: not readable (%s)' % (rel, e))
                continue
            if len(got) != size:
                bad.append('%s: read %d B, directory says %d B' % (rel, len(got), size))
    return bad


def _dir_free(self):
    try:
        st = os.statvfs(self.root)
    except OSError:
        return None
    return st.f_bavail * st.f_frsize


DirTarget.integrity = _dir_integrity
DirTarget.free_bytes = _dir_free


def run_fsck_fat(device, runner=None):
    """At the person's option (--fsck): `fsck.fat -n DEVICE` — read only; the script does not open the device itself. -> (code, output, version).
    Warning: checking a mounted volume may give false findings; refusing on them is the script's decision, not the kernel's."""
    import shutil
    import subprocess
    exe = shutil.which('fsck.fat') or shutil.which('fsck.vfat')
    if not exe:
        return None, 'fsck.fat is not installed', ''
    run = runner or (lambda argv: subprocess.run(argv, capture_output=True, text=True, timeout=300))
    v = run([exe, '--version'])
    r = run([exe, '-n', device])
    return r.returncode, (r.stdout + r.stderr).strip()[-400:], (v.stdout + v.stderr).strip()


class ModelTarget(Target):
    """L0-B disk model (fsmodel.Disk): writing via FatFs (this is how L0-B modelled writing by the PC driver, `l0_put_file`)."""

    def __init__(self, disk):
        self.disk = disk

    def identify(self):
        names = {n.lower() for is_dir, n in (self.disk.listdir('/') or []) if is_dir}
        if len(names & set(STOCK_DIRS)) < 2:
            raise Refuse('the root has no stock firmware folders %s: this is not the right volume (present: %s)' % ('/'.join(STOCK_DIRS), sorted(names)))
        return dict(mount='<L0-B model>', device='fsmodel.Disk', fstype='FAT16 (FatFs R0.13c)')

    def integrity(self):
        import fsmodel
        fs = fsmodel.fsck(self.disk)
        bad = ['FAT chain: %s' % (x,) for x in fs['bad_chain']] + ['cross-linked clusters: %d' % fs['crosslinked']] * bool(fs['crosslinked']) \
            + ['length does not match the chain: %s' % (x,) for x in fs['size_mismatch']]
        for p, n in self.inventory().items():
            r, d, size = self.disk.get(p)
            if r or len(d) != size:
                bad.append('%s: not readable or length does not match the directory' % p)
        return bad

    def free_bytes(self):
        import struct
        i = self.disk.info()
        fat = self.disk.raw(i['fatbase'], i['fsize'])
        n = i['n_fatent']
        free = sum(1 for c in range(2, n) if struct.unpack_from('<H', fat, 2 * c)[0] == 0) if i['fs_type'] == 2 else 0
        return free * i['csize'] * 512

    def inventory(self):
        return {p: len(d) for p, d in self.disk.walk('/').items()}

    def read(self, path):
        r, d, size = self.disk.get(path)
        if r or len(d) != size:
            raise OSError('read %s: FatFs %d' % (path, r))
        return d

    def write(self, path, data):
        if '/' in path[1:]:
            self.disk.mkdir(path.rsplit('/', 1)[0])
        self.disk.put(path, data)


# ---------------------------------------------------------------- return
FREE_MARGIN = 1 << 20          # free space margin on top of the set
INTEGRITY = ('reading every volume file in full and checking its length against the directory, reading all folders; for the L0-B model also '
             'checking FAT chains, cross-linked clusters, lengths against chains (fsmodel.fsck); for a real volume optionally fsck.fat -n (read only, --fsck)')


def precheck(target, before, items, copy=None):
    """Before writing (P1-1 of the L1-V review; the former sha256 comparison with L0 is dropped — after L3 and after stock firmware use the disk
    legitimately differs from L0). Checked: (1) volume file system integrity — by reading only (INTEGRITY); (2) free space for the set;
    (3) whether it is the right volume — stock firmware folders (>= 2 of 3) are checked in identify(). What the script writes is `items`; what the
    stock firmware start depends on is not established in the sources ❓ (the rollback table names only four files), so the script does not
    require the other files to equal the L0 copy. A refusal does not fix the device: what the person should do is in the text."""
    bad = target.integrity()
    if bad:
        raise Refuse('before writing: the volume file system is not intact (%d): %s. Writing the return set into such a file system may corrupt more files — '
                     'the script writes nothing. The person decides: put /DPOSMCP.BIN from the L0 copy manually (rollback step 4) or '
                     'report to the author' % (len(bad), '; '.join(bad[:6])))
    need = sum(max(0, len(d) - before.get(p.lower(), 0)) for p, d in items) + FREE_MARGIN
    free = target.free_bytes()
    if free is None or free < need:
        raise Refuse('before writing: free space %s B, at least %d B needed (set + margin)' % (free, need))


def _steps(pct):
    """Percent from the screen (0..100) -> steps 0..10 for the internal check; out of range — as is (run will refuse)."""
    return pct // 10 if isinstance(pct, int) and 0 <= pct <= 100 else pct


def run(target, battery, which='min', copy=None, apply=False, log=print, confirm=None, fsck=None):
    """-> result dict. Refuse — before writing; Stop — after it started."""
    if not isinstance(battery, int) or isinstance(battery, bool) or not 0 <= battery <= 10:
        raise Refuse('battery not read (a number 0..100 from the device screen is needed, 10 % steps): stop (safety rules)')
    if battery < M.BATT_MIN:
        raise Refuse('battery %d %% < %d %%: stop (safety rules: installing files requires >= 40 %%)' % (battery * 10, M.BATT_MIN * 10))
    if apply and confirm is None:
        raise Refuse('writing without the person\'s confirmation is not done (apply=True requires confirm)')
    items = plan(which, copy)
    ident = target.identify()
    log('disk identified: %s' % ident)
    before = {p.lower(): n for p, n in target.inventory().items()}
    if fsck is not None:                              # (code, output, version) from run_fsck_fat — the person decides with the --fsck flag
        code, out, ver = fsck
        log('fsck.fat -n (%s): code %s' % (ver or 'version not obtained', code))
        if code is None:
            raise Refuse('--fsck given, but fsck.fat is not installed: %s' % out)
        if code != 0:
            raise Refuse('before writing: fsck.fat -n found problems (code %s): %s' % (code, out))
    precheck(target, before, items, copy)
    log('the disk now has %d files; to write %d: %s' % (len(before), len(items), ', '.join(p for p, _ in items)))
    if not apply:
        return dict(result='checks passed, nothing written (--apply not given)', identified=ident, plan=[p for p, _ in items])
    if confirm is not None and confirm(ident) != CONFIRM:
        raise Refuse('confirmation from the person not received')
    done = []
    for p, data in items:
        try:
            have = target.read(p) if p.lower() in before else None
        except OSError:
            have = None
        if have == data:
            log('%s: already equals the source, not writing' % p)
            done.append((p, 'already in place'))
            continue
        try:
            target.write(p, data)
            back = target.read(p)
        except OSError as e:
            raise Stop('%s: write or read error: %s. Writing nothing further; done: %s' % (p, e, done)) from None
        if back != data:
            raise Stop('%s: checksum mismatch after writing (%s vs %s). Writing nothing further; done: %s' % (
                p, M.sha256(back)[:16], M.sha256(data)[:16], done))
        log('%s: written and read back, sha256 %s' % (p, M.sha256(data)[:16]))
        done.append((p, 'written'))
    after = {p.lower(): n for p, n in target.inventory().items()}
    mine = {q.lower() for q, _ in items}
    changed = sorted(p for p in set(before) | set(after) if before.get(p) != after.get(p) and p not in mine)
    if changed:
        raise Stop('after writing, files outside the set changed: %s' % changed)
    log('safely eject the disk on the PC, power the device off and on; then check: the old loader menu, starting Bare, '
        'loading FPGA design 0xC2DA, counter without errors (rollback steps 5-6)')
    return dict(result='written and verified', files=done, identified=ident)


class ArgError(Exception):
    pass


class _Parser(argparse.ArgumentParser):
    """An argument error is not code 2 (2 means "after writing started") but ArgError -> code 4 (P1-4 of the review)."""

    def error(self, message):
        raise ArgError(message)


def main(argv=None, confirm_fn=input):
    ap = _Parser(description=__doc__.split('\n')[0])
    ap.add_argument('--target', required=True, help='mount point of the device disk (mount it yourself; the script does not mount)')
    ap.add_argument('--battery', type=int, required=True, help='battery level in percent 0..100 from the device screen (measured in 10 %% steps)')
    ap.add_argument('--set', default='min', choices=('min', 'all'))
    ap.add_argument('--copy', help='the L0 copy on the PC')
    ap.add_argument('--apply', action='store_true', help='write; without it — only checks and the plan')
    ap.add_argument('--fsck', action='store_true', help='additionally fsck.fat -n on the volume device (read only; if installed)')
    ap.add_argument('--journal', help='run journal file (battery, steps); safety rules')
    try:
        a = ap.parse_args(argv)
    except ArgError as e:
        print('argument error: %s (the device was not accessed)' % e, file=sys.stderr)
        return 4
    import time as _t
    def logf(text):
        print(text)
        if a.journal:
            with open(a.journal, 'a') as f:
                f.write('%s %s\n' % (_t.strftime('%Y-%m-%dT%H:%M:%S'), text))
    logf('battery as reported by the person: %s %%' % a.battery)
    try:
        tgt = DirTarget(a.target)
        fk = run_fsck_fat(tgt.identify()['device']) if a.fsck else None
        r = run(tgt, _steps(a.battery), a.set, a.copy, a.apply, log=logf, fsck=fk,
                confirm=(lambda ident: confirm_fn('Disk %(device)s is mounted at %(mount)s. To write, type %(c)s: ' % dict(
                    ident, c=CONFIRM)).strip()) if a.apply else None)
    except Refuse as e:
        print('REFUSED (nothing written): %s' % e, file=sys.stderr)
        return 1
    except Stop as e:
        print('STOP: %s' % e, file=sys.stderr)
        return 2
    print('result: %s' % r['result'])
    return 0


if __name__ == '__main__':
    sys.exit(main())
