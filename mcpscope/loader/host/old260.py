"""Loader 2.6.0 on the PC beside the working copy: its src/, host/ and tests/ are taken from git (src/ is checked against
mcpscope/ref/l60/SOURCES.sha256) and so is mcpscope/esp/main, everything else (tools, FatFs, fw/core) is the working copy. For comparisons old - new.
Its modules have the same names as the present ones, so it always runs in a process of its own."""
import hashlib
import io
import os
import subprocess
import sys
import tarfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
COMMIT = '83553f3'                                            # the sources of mcpscope/ref/l60


def tree(dst):
    """-> folder of the 2.6.0 loader inside dst, or None when the commit is not in git."""
    r = subprocess.run(['git', '-C', os.path.join(ROOT, 'mcpscope', 'loader'), 'archive', COMMIT, 'host', 'src', 'tests'], capture_output=True)
    if r.returncode:
        return None
    ldr = os.path.join(dst, 'mcpscope', 'loader')
    os.makedirs(ldr)
    tarfile.open(fileobj=io.BytesIO(r.stdout)).extractall(ldr, filter='data')
    for p in ('fw', 'tools', 'patch', 'mcpscope/tools', 'mcpscope/ref'):
        os.symlink(os.path.join(ROOT, p), os.path.join(dst, p))
    # T8: the logic of the ESP module that the 2.6.0 models build is the one of the same commit (cfg_logic.c of 0.16.0 needs
    # auth_logic.c, which the 2.6.0 models do not list)
    r = subprocess.run(['git', '-C', ROOT, 'archive', COMMIT, 'mcpscope/esp/main'], capture_output=True)
    if r.returncode:
        return None
    tarfile.open(fileobj=io.BytesIO(r.stdout)).extractall(dst, filter='data')
    for line in open(os.path.join(ROOT, 'mcpscope', 'ref', 'l60', 'SOURCES.sha256')):
        h, p = line.split()
        if p.startswith('src/'):
            assert hashlib.sha256(open(os.path.join(ldr, p), 'rb').read()).hexdigest() == h, p
    return ldr


def run(script, ldr, build, *args):
    """script in a new process; ldr - the loader folder its models come from; -> stdout."""
    env = dict(os.environ, LDR_BUILD=str(build), LDR_DIR=str(ldr))
    r = subprocess.run([sys.executable, str(script), *args], capture_output=True, text=True, env=env)
    assert r.returncode == 0, r.stderr[-3000:]
    return r.stdout
