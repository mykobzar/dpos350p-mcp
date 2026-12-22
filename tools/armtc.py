"""ARM toolchain and build work folders on this machine (pin gate: mcpscope/loader/check/gate.py, mcpscope/tools/c1/app/build.py).

The build runs right here: the toolchain is at the absolute path `~/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi` (the same one
as before; this machine is the only build machine), the work folder is a separate one per run under `~/dpos-data/scratch/build/`
(several simultaneous builds do not interfere with each other) and is always deleted after the build. The caller's TC environment
variable has no effect on the gate: the build gets the TC of this toolchain explicitly.
"""
import contextlib, os, shutil, socket, subprocess, tempfile, time

TC_ROOT = os.path.expanduser(os.environ.get('ARM_TC', '~/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi'))   # ARM_TC: toolchain root
TC = os.path.join(TC_ROOT, 'bin', 'arm-none-eabi-')     # prefix: TC + 'gcc', TC + 'objdump'
BUILD_ROOT = os.path.join(os.path.expanduser(os.environ.get('DPOS_DATA', '~/dpos-data')), 'scratch/build')


def env():
    """Build environment: TC is only this toolchain (build.sh/mk.sh take it from TC)."""
    e = dict(os.environ)
    e['TC'] = TC
    return e


def version():
    """First line of `arm-none-eabi-gcc --version` (OSError if the toolchain is missing)."""
    r = subprocess.run([TC + 'gcc', '--version'], capture_output=True, text=True, check=True)
    return r.stdout.splitlines()[0] if r.stdout else '?'


def where():
    """Line for the gate summary: where the rebuild ran and with which toolchain."""
    try:
        v = version()
    except (OSError, subprocess.CalledProcessError) as e:
        v = 'toolchain unavailable: %s' % e
    return 'local, machine %s; toolchain %s (%s)' % (socket.gethostname(), TC_ROOT, v)


@contextlib.contextmanager
def build_dir(prefix):
    """New empty folder under BUILD_ROOT for the duration of the build; always deleted (also on failure)."""
    os.makedirs(BUILD_ROOT, exist_ok=True)
    d = tempfile.mkdtemp(prefix='%s-%s-%d-' % (prefix, time.strftime('%Y%m%d-%H%M%S'), os.getpid()), dir=BUILD_ROOT)
    try:
        yield d
    finally:
        shutil.rmtree(d, ignore_errors=True)
