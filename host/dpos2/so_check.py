"""Check `_dps2usb.so` against its sources (T-032): was the .so built from the current dps2usb.c, dps2udp.c, rice_dec.c, rk_dec.c and build_dps2usb.sh?
Case r5: a .so from 2026-11-09 crashed (SIGSEGV converting .dps2 → .npy) until it was rebuilt.
After building, build_dps2usb.sh writes `_dps2usb.so.srchash` (python3 -m dpos2.so_check stamp); before a bench run
`ensure()` checks the hash and rebuilds on mismatch (no .so, no stamp, foreign hash).
CLI: python -m dpos2.so_check [check|ensure|stamp]  (exit 0 — matched / rebuilt, 1 — mismatch (check) or the build failed)."""
import hashlib
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
SO = os.path.join(HERE, '_dps2usb.so')
STAMP = SO + '.srchash'
BUILD = os.path.join(HERE, 'build_dps2usb.sh')
SOURCES = ('dps2usb.c', 'dps2udp.c', 'rice_dec.c', os.path.join('..', '..', 'patch', 'fpga', 'scope9', 'blk', 'rk_dec.c'),
           'build_dps2usb.sh')


def source_hash(here=HERE, sources=SOURCES):
    """sha256 over the source names and contents (fixed order)."""
    h = hashlib.sha256()
    for s in sources:
        h.update(os.path.basename(s).encode() + b'\0')
        with open(os.path.join(here, s), 'rb') as f:
            h.update(f.read())
        h.update(b'\0')
    return h.hexdigest()


def so_hash(so=SO):
    with open(so, 'rb') as f:
        return hashlib.sha256(f.read()).hexdigest()


def _read_stamp(stamp):
    """Stamp: line 1 — source hash, line 2 — hash of the .so itself (may be missing in an old stamp)."""
    L = open(stamp).read().split()
    return (L[0] if L else ''), (L[1] if len(L) > 1 else '')


def status(so=SO, stamp=STAMP, here=HERE, sources=SOURCES):
    """→ (ok, reason): ok = the .so exists, the stamp exists and the stamp hash = hash of the current sources."""
    if not os.path.exists(so):
        return False, 'no %s' % so
    try:
        have, have_so = _read_stamp(stamp)
    except OSError:
        return False, 'no stamp %s (.so built from unknown sources)' % stamp
    now = source_hash(here, sources)
    if have != now:
        return False, 'source hash %s… ≠ .so stamp %s…' % (now[:8], have[:8])
    if have_so != so_hash(so):
        return False, 'hash of the .so itself does not match the stamp (built outside the script or replaced)'
    return True, 'matched (%s…)' % now[:8]


def write_stamp(stamp=STAMP, here=HERE, sources=SOURCES, so=SO):
    with open(stamp, 'w') as f:
        f.write(source_hash(here, sources) + '\n' + (so_hash(so) if os.path.exists(so) else '') + '\n')


def ensure(build=None, log=print, so=SO, stamp=STAMP, here=HERE, sources=SOURCES):
    """Check and rebuild on mismatch. build() → True/False (default build_dps2usb.sh). → (ok, message)."""
    ok, why = status(so, stamp, here, sources)
    if ok:
        return True, why
    log('_dps2usb.so is stale: %s — rebuilding' % why)
    if build is None:
        def build():
            r = subprocess.run(['sh', BUILD], capture_output=True, text=True)
            if r.returncode:
                log(r.stdout + r.stderr)
            return r.returncode == 0
    if not build():
        return False, 'rebuild failed (%s)' % why
    ok2, why2 = status(so, stamp, here, sources)
    return ok2, ('rebuilt: ' + why2) if ok2 else 'mismatch after build: ' + why2


if __name__ == '__main__':
    cmd = sys.argv[1] if len(sys.argv) > 1 else 'check'
    if cmd == 'stamp':
        write_stamp()
        sys.exit(0)
    if cmd == 'ensure':
        ok, msg = ensure()
    else:
        ok, msg = status()
    print(msg)
    sys.exit(0 if ok else 1)
