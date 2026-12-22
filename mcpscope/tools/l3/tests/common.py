"""Common fixtures for the L3-V tests: an app release, a fake loader, an installer context."""
import os
import random

from mcpscope.tools.l1 import link as L
from mcpscope.tools.l3 import appinf as A
from mcpscope.tools.l3 import fake_loader as FK
from mcpscope.tools.l3 import installer as I
from mcpscope.tools.l3.guard import AppPolicy

import mkplugin  # noqa: E402  (sys.path is added by the appinf module)

CHIP = '0200C012204600941C891179D0122E20'


def firmware(seed, size=3000):
    return mkplugin.pack_app(random.Random(seed).randbytes(size & ~3), entry=0, load=0x43800000, name='T%d' % seed)


def make_release(root, seed=1, version='1.0', designs=('FAST',), icon=True, tmp=0, name_text='Test app'):
    """Release folder on the PC; -> path."""
    files = {'APP.BIN': firmware(seed, 3000 + seed * 100)}
    des = {}
    for i, k in enumerate(designs):
        rel = 'FPGA/0000C4%02X.FPG' % (i + 1)
        files[rel] = random.Random(seed * 10 + i).randbytes(1500 + 100 * i)
        des[k] = rel
    if icon:
        files['ICON.565'] = random.Random(seed + 77).randbytes(A.ICON_SIZE)
    inf = A.build(name_text, 'short text', version, 'APP.BIN', files, icon='ICON.565' if icon else None, designs=des,
                  default=designs[0] if designs else None, cal='optional', tmp=tmp)
    files['APP.INF'] = inf
    for rel, d in files.items():
        p = os.path.join(root, *rel.split('/'))
        os.makedirs(os.path.dirname(p), exist_ok=True)
        open(p, 'wb').write(d)
    return str(root)


def new_fake(**kw):
    return FK.FakeLoader(FK.Disk(), **kw)


def mk_ctx(fake, tmp_path, name='MCP', policy=None, stamp='t'):
    logs = []
    ctx = I.make_ctx(fake, policy or AppPolicy(name), str(tmp_path / 'rb'), log=logs.append, sleep=lambda dt: None,
                     now=lambda: 0.0, stamp=stamp)
    ctx.logs = logs
    return ctx


def install(fake, tmp_path, src, name='MCP', stamp='t'):
    """Plan and execute an install on the given fake loader. -> result."""
    ctx = mk_ctx(fake, tmp_path, name, stamp=stamp)
    s = I.load_source(src, name)
    return I.execute(ctx, I.plan_install(ctx, s, str(tmp_path / 'rb'))), ctx


def state(fake, name='MCP'):
    it = next((i for i in fake.app_items() if i.folder == name), None)
    return it.state if it else None


def app_files(fake, name='MCP'):
    """{path inside the folder (without *.new): bytes}: what is on the fake loader's disk."""
    pre = ('/apps/%s/' % name).lower()
    return {v[0][len(pre):]: v[1] for k, v in fake.disk.files.items() if k.startswith(pre)}


def read_release(src):
    out = {}
    for dp, dn, fn in os.walk(src):
        for f in fn:
            out[os.path.relpath(os.path.join(dp, f), src).replace(os.sep, '/')] = open(os.path.join(dp, f), 'rb').read()
    return out
