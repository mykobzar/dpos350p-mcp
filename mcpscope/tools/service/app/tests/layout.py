"""The address space of the test processes.  The models put the memory of the device at its real addresses, 0x40000000...0x43FFFFFF.  The
heap of a python without PIE starts at a random place up to about 0x41000000, so in about 3 of 100 processes it lay in that range.
Without randomization it starts right behind the program.  This is a property of the process given at its start: a process started
without it starts itself again, and the parallel test processes (xdist) take it over from their parent."""
import ctypes
import os
import sys

NO_RANDOMIZE, ASK = 0x0040000, 0xFFFFFFFF
LO, HI = 0x40000000, 0x44000000
_libc = ctypes.CDLL(None, use_errno=True)


def pytest_configure(config):
    now = _libc.personality(ctypes.c_ulong(ASK))
    if now == -1 or now & NO_RANDOMIZE or os.environ.get('PYTEST_XDIST_WORKER'):
        return
    if _libc.personality(ctypes.c_ulong(now | NO_RANDOMIZE)) == -1:
        return
    capture = config.pluginmanager.getplugin('capturemanager')
    if capture:
        capture.stop_global_capturing()          # gives the real output back
    sys.stdout.flush(), sys.stderr.flush()
    os.execv(sys.executable, [sys.executable] + sys.orig_argv[1:])


def taken():
    """What lies in the range of the device memory, as lines of /proc/self/maps"""
    out = []
    for ln in open('/proc/self/maps'):
        a, b = (int(x, 16) for x in ln.split()[0].split('-'))
        if a < HI and b > LO:
            out.append(ln.strip())
    return out
