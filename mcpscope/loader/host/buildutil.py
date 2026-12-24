"""Build of model libraries for tests (rework 2 of L2-S, review D-5): one build per folder at a time and only from its own sources.

Before: "rebuild if the .so is older than the sources" (mtime) and gcc output into a shared `<so>.tmp`. Thus (1) a library with the same name built
from a DIFFERENT working copy or the L1-A export in the same folder (shared LDR_BUILD among parallel runs) was taken as fresh, and (2) two
processes wrote the same `<so>.tmp`: one could rename into `<so>` a file that the other was still writing — the loaded library
changed under a running process. Now: the file name carries a tag — sha256 of the content of all sources, flags and paths; a folder lock (fcntl.flock) for the duration of
the check and the build; gcc output goes to a temporary file of this process, then os.replace."""
import contextlib
import fcntl
import hashlib
import os


def stamp(deps, flags):
    h = hashlib.sha256()
    for p in sorted(set(deps)):
        h.update(os.path.abspath(p).encode() + b'\0')
        with open(p, 'rb') as f:
            h.update(f.read())
    h.update(repr(list(flags)).encode())
    return h.hexdigest()


@contextlib.contextmanager
def locked(build_dir):
    os.makedirs(build_dir, exist_ok=True)
    with open(os.path.join(build_dir, '.build.lock'), 'a+') as f:
        fcntl.flock(f, fcntl.LOCK_EX)
        try:
            yield
        finally:
            fcntl.flock(f, fcntl.LOCK_UN)


def ensure(so, deps, flags, make):
    """make(tmp_path) builds the library into tmp_path. → path of the library built from these sources with these flags.
    Rework 3: the file name carries a tag (`libX-<sha256[:16]>.so`) — a file with such a name is written once and never
    overwritten by anyone (the L1-A export `tools/l1` in the shared folder writes its own `libl1ldr.so` over it — that does not affect ours),
    so between the check and the load (ctypes.CDLL — already after the lock is released) nobody can swap it."""
    want = stamp(deps, flags)
    base, ext = os.path.splitext(so)
    real = '%s-%s%s' % (base, want[:16], ext)
    with locked(os.path.dirname(so)):
        if not os.path.exists(real):
            tmp = '%s.%d.tmp' % (real, os.getpid())
            make(tmp)
            os.replace(tmp, real)
    return real


KIT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'src', 'fnui'))   # style kit of the screens


def cflags():
    return os.environ.get('LDR_CFLAGS', '').split() + ['-DFN_LEVEL=3'] + [a for d in ('include', 'fonts', 'src')
                                                                           for a in ('-I', os.path.join(KIT, d))]
