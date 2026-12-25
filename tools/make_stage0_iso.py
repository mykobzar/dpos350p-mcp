#!/usr/bin/env python3
"""Make the patched DPOS350P update file (stage 0 added) and prove it, in one command.

Usage: make_stage0_iso.py STOCK.iso [OUT.iso]

  STOCK.iso  your own copy of the official update file DPOS350P-FNIRSI-2025619.iso
  OUT.iso    where to write the result; default: patch/build/DPOS350P-MCP-loader-v2.iso in the repository, where the
             other tools of the project look for it

Every step must succeed:
  1. the official file and the two project files in release/stage0/ have their published sha256;
  2. tools/mkpatch.py adds stage 0 to a copy of the official file;
  3. the result has the published sha256;
  4. the stage-0 emulation (host/tests/test_stage0_emu.py) runs on that very result: the expected number of tests
     pass, none fails, none is skipped.

The last line printed is the verdict:
  PASS: ...   exit code 0, OUT.iso is written
  FAIL: ...   exit code 1, there is no OUT.iso (the result of an earlier run at that path is removed; any other file
              found there is left alone and is itself a reason to fail)

Run it with the Python that has the packages of docs/02-install/1-pc-setup.md:
  .venv/bin/python tools/make_stage0_iso.py dpos350p/fw/DPOS350P-FNIRSI-2025619.iso
"""
import contextlib
import hashlib
import io
import os
import shutil
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

TOOLS = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(TOOLS)
sys.path.insert(0, TOOLS)
import mkpatch  # noqa: E402

STAGE0_DIR = os.path.join(ROOT, 'release', 'stage0')
LOADER_SHA256 = 'c380a06af0f337dc68e6c64ebf84b4663d15273ccaa49c69518bd37d46215fcf'    # release/stage0/loader.bin
DUMMY_SHA256 = '31359571b43f1442a10c9c63b23e3ed6721ee69d3e69340cb2859b086fb92021'     # release/stage0/DPOSMCP-dummy.BIN
PATCHED_SHA256 = '64de5791ba7f700455ecbc56298c3f289e6a7af0059b8eccfefdea4a72cbfc38'   # the only result this tool accepts
DEFAULT_OUT = os.path.join(ROOT, 'patch', 'build', 'DPOS350P-MCP-loader-v2.iso')

EMU_TEST = os.path.join(ROOT, 'host', 'tests', 'test_stage0_emu.py')
# Two tests compare with an earlier patched image that is not in the repository.
EMU_DESELECT = ('test_v2_differs_from_flashed_v1_only_in_descriptors',
                'test_v2_descriptors_vendor_class_endpoints_unchanged')
# How many tests of EMU_TEST must run and pass (all of them except EMU_DESELECT). A run with another number is not
# the proof this tool promises, so it is a failure. Change the number together with the test file.
EMU_TESTS = 24
EMU_TIMEOUT_S = 600


class Refusal(Exception):
    """The reason of a FAIL verdict."""


def sha256_of(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


def check_python():
    for name in ('unicorn', 'pytest'):
        try:
            __import__(name)
        except ImportError as e:
            raise Refusal('this Python (%s) cannot import the package "%s" (%s), so the stage-0 emulation cannot run. '
                          'Use the Python of docs/02-install/1-pc-setup.md: .venv/bin/python tools/make_stage0_iso.py ...'
                          % (sys.executable, name, e))


def check_file(path, want, what, hint):
    if not os.path.isfile(path):
        raise Refusal('%s not found: %s' % (what, path))
    got = sha256_of(path)
    if got != want:
        raise Refusal('%s is not the expected file: %s has sha256 %s, expected %s. %s' % (what, path, got, want, hint))


def patch(stock, loader, candidate):
    """tools/mkpatch.py on a copy; its own refusals (sys.exit with a text) become the reason of the verdict."""
    try:
        with contextlib.redirect_stdout(io.StringIO()):
            mkpatch.main(stock, loader, candidate)
    except SystemExit as e:
        raise Refusal('tools/mkpatch.py refused: %s' % (e.code,))
    got = sha256_of(candidate)
    if got != PATCHED_SHA256:
        raise Refusal('the patched file has sha256 %s, expected %s' % (got, PATCHED_SHA256))


def emulate(candidate, stock, loader, dummy, work):
    """Run the stage-0 emulation on `candidate` in a separate Python; return the number of passed tests."""
    report = os.path.join(work, 'emulation.xml')
    env = dict(os.environ, DPOS_STAGE0_ISO=candidate, DPOS_STAGE0_STOCK=stock, DPOS_STAGE0_LOADER=loader,
               DPOS_STAGE0_DUMMY=dummy, PYTHONDONTWRITEBYTECODE='1')
    env.pop('PYTEST_ADDOPTS', None)
    test = os.path.relpath(EMU_TEST, ROOT).replace(os.sep, '/')     # test names are relative to the repository root
    cmd = [sys.executable, '-m', 'pytest', test, '-q', '-p', 'no:cacheprovider', '--rootdir', ROOT,
           '--basetemp', os.path.join(work, 'pytest'), '--junitxml', report]
    for name in EMU_DESELECT:
        cmd += ['--deselect', '%s::%s' % (test, name)]
    try:
        run = subprocess.run(cmd, cwd=ROOT, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                             timeout=EMU_TIMEOUT_S)
    except subprocess.TimeoutExpired:
        raise Refusal('the stage-0 emulation did not end in %d s' % EMU_TIMEOUT_S)
    try:
        suites = list(ET.parse(report).getroot().iter('testsuite'))
        count = {k: sum(int(s.get(k, 0)) for s in suites) for k in ('tests', 'failures', 'errors', 'skipped')}
    except (OSError, ET.ParseError, ValueError):
        count = None
    passed = count['tests'] - count['failures'] - count['errors'] - count['skipped'] if count else 0
    ok = (run.returncode == 0 and count is not None and count['failures'] == 0 and count['errors'] == 0
          and count['skipped'] == 0 and passed == EMU_TESTS)
    if not ok:
        print(run.stdout.rstrip()[-4000:])
        summary = ('%d passed, %d failed, %d errors, %d skipped'
                   % (passed, count['failures'], count['errors'], count['skipped'])) if count else 'no test report'
        raise Refusal('the stage-0 emulation did not pass on the patched file: %s, exit code %d; expected %d passed '
                      'and nothing else (the output of the run is above)' % (summary, run.returncode, EMU_TESTS))
    return passed


def make(stock, out):
    """Return the text of the PASS verdict or raise Refusal. On Refusal there is no file at `out`."""
    stock, out = os.path.abspath(stock), os.path.abspath(out)
    if os.path.isdir(out):
        raise Refusal('the output path is a folder: %s' % out)
    if os.path.lexists(out):
        # Only a result of an earlier run is replaced. Anything else (the official file given as the second argument
        # by mistake, for example) is left alone.
        if os.path.islink(out) or sha256_of(out) != PATCHED_SHA256:
            raise Refusal('the output path already holds another file, which was left as it is: %s. Give another '
                          'output name or move that file away' % out)
        os.remove(out)                      # the result of an earlier run must not survive a failed run
    check_python()
    loader, dummy = os.path.join(STAGE0_DIR, 'loader.bin'), os.path.join(STAGE0_DIR, 'DPOSMCP-dummy.BIN')
    hint = 'Take the file again from the repository (release/SHA256SUMS lists it).'
    check_file(loader, LOADER_SHA256, 'the stage-0 code', hint)
    check_file(dummy, DUMMY_SHA256, 'the test program of the emulation', hint)
    check_file(stock, mkpatch.STOCK_SHA256, 'the official update file',
               'Only DPOS350P-FNIRSI-2025619.iso (stock firmware of 2025-06-19) is accepted.')
    print('official file and stage-0 files: sha256 as published')

    os.makedirs(os.path.dirname(out), exist_ok=True)
    work = tempfile.mkdtemp(prefix='.stage0-work-', dir=os.path.dirname(out))
    try:
        candidate = os.path.join(work, 'candidate.iso')
        patch(stock, loader, candidate)
        print('patched file: sha256 as published')
        passed = emulate(candidate, stock, loader, dummy, work)
        print('stage-0 emulation on the patched file: %d passed, 0 failed, 0 skipped' % passed)
        os.replace(candidate, out)
        if sha256_of(out) != PATCHED_SHA256:        # the file that stays is the file that was emulated
            os.remove(out)
            raise Refusal('the written file does not read back with the expected sha256: %s' % out)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return '%s  sha256 %s  (stage-0 emulation passed on this file: %d tests)' % (out, PATCHED_SHA256, passed)


def main(argv):
    if len(argv) not in (1, 2) or argv[0] in ('-h', '--help'):
        print(__doc__)
        return 2
    out = argv[1] if len(argv) == 2 else DEFAULT_OUT
    try:
        verdict = make(argv[0], out)
    except Refusal as e:
        reason = str(e)
    except Exception as e:                  # noqa: BLE001  (any surprise is a FAIL, never a traceback that hides the verdict)
        reason = 'unexpected error: %s: %s' % (type(e).__name__, e)
    else:
        print('PASS: ' + verdict)
        return 0
    print('FAIL: %s. No patched file was written; do not flash anything.' % reason.rstrip('.'))
    return 1


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
