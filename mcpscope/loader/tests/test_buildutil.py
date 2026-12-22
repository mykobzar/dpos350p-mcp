"""L2-C rework 2 (review D-5): models are built by a stamp of source contents and flags, under a folder lock, via a per-process temporary
file. Another working copy with the same library name in the same folder does not replace it; parallel processes build once."""
import multiprocessing as mp
import os

import buildutil as BU


def _make_writer(tag):
    def make(out):
        with open(out, 'w') as f:
            f.write(tag)
    return make


def test_stamp_by_content_not_mtime(tmp_path):
    src = tmp_path / 'a.c'
    src.write_text('one')
    so = str(tmp_path / 'b' / 'lib.so')
    os.makedirs(os.path.dirname(so))
    r1 = BU.ensure(so, [str(src)], ['-O1'], _make_writer('v1'))
    assert open(r1).read() == 'v1'
    assert BU.ensure(so, [str(src)], ['-O1'], _make_writer('v2')) == r1 and open(r1).read() == 'v1'   # not rebuilt
    with open(so, 'w') as f:
        f.write('foreign library with the same name')              # (an L1-A dump in a shared folder) — does not affect ours
    os.utime(r1, (1, 1))                                          # "older than the source" — by mtime it would be rebuilt
    assert BU.ensure(so, [str(src)], ['-O1'], _make_writer('v3')) == r1 and open(r1).read() == 'v1'
    src.write_text('two')                                         # different contents (another copy) — its own library
    os.utime(str(src), (1, 1))
    r4 = BU.ensure(so, [str(src)], ['-O1'], _make_writer('v4'))
    assert r4 != r1 and open(r4).read() == 'v4' and open(r1).read() == 'v1'
    r5 = BU.ensure(so, [str(src)], ['-O2'], _make_writer('v5'))   # other flags — its own
    assert r5 not in (r1, r4) and open(r5).read() == 'v5'


def _worker(args):
    so, src, n = args
    import time

    def make(out):
        with open(so + '.count', 'a') as f:
            f.write('x')
        with open(out, 'w') as f:
            for _ in range(200):
                f.write('y' * 100)
                time.sleep(0.0005)
    real = BU.ensure(so, [src], ['-O1'], make)
    return open(real).read() == 'y' * 20000


def test_parallel_build_once(tmp_path):
    src = tmp_path / 'a.c'
    src.write_text('x')
    so = str(tmp_path / 'lib.so')
    with mp.get_context('fork').Pool(6) as p:
        ok = p.map(_worker, [(so, str(src), i) for i in range(6)])
    assert all(ok)
    assert open(so + '.count').read() == 'x'                     # built once
    assert not [f for f in os.listdir(tmp_path) if f.endswith('.tmp')]
