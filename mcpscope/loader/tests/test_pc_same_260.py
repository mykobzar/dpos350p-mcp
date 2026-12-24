"""For the PC nothing changed. The same folders, module scenarios and command sequences on two models — the sources of loader
2.6.0 (commit 83553f3, checked against mcpscope/ref/l60/SOURCES.sha256) and the working copy — give equal answers (status, detail, text,
bytes), equal al_msg / code, and the same order of accesses to the module, the FPGA lock and the identification (host/l3a journal)."""
import hashlib
import json
import os
import random
import subprocess
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(HERE)))
sys.path[:0] = [HERE]
COMMIT_260 = '83553f3'


def scenario():
    import appsmodel as A
    import test_apps as T
    import test_stockpatch as SP
    import test_rev_l4r1 as R
    out = []

    def world(seed):
        d = A.AppsDisk()
        d.new(65536)
        d.mkfs()
        assert d.mount() == 0
        d.mkdir('/apps')
        d.reset()
        d.set_batt(7)
        d.set_now(40000 + seed)
        R.install(d, 'MCP')
        R.install(d, 'NODES', designs=False)
        R.install(d, 'BROKEN', designs=False)
        d.put('/apps/BROKEN/APP.BIN', b'x' * 77)
        R.install(d, 'NODSN')
        d.put('/apps/NODSN/FPGA/0000C401.FPG', b'y' * 77)
        d.mkdir('/apps/EMPTY')
        T.install(d, 'ICON', T.whole_inf())
        return d

    def note(d, what, r):
        out.append([what, r, d.msg(), d.code(), d.log(), d.lock_pending(), d.lock_on(), d.jumped(), d.L.l3a_status_detail(), d.L.l3a_std_request(),
                    d.L.l3a_other_busy()])

    names = [b'MCP', b'NODES', b'BROKEN', b'NODSN', b'EMPTY', b'ICON', b'STOCK', b'NOPE', b'', b'../x', b'mcp']
    kinds = [b'', b'FAST', b'SLOW']
    for esp in range(13):
        for kind, lset, lclr, after in ((0, 0, 0, 0xffffffff), (1, 0, 0, 0xffffffff), (2, 0, 0, 0xffffffff), (0, -1, 0, 0xffffffff),
                                        (1, -1, 0, 0xffffffff), (0, 0, -1, 0xffffffff), (0, 0, 0, 0x1234)):
            d = world(esp)
            rnd = random.Random(esp * 100 + kind * 10 + lset * 3 + lclr)
            d.esp(esp)
            d.design(kind, 0, lset, lclr, after)
            for i, name in enumerate([b'MCP'] + [rnd.choice(names) for _ in range(5)]):
                d.set_batt(rnd.choice((7, 7, 7, 4, 1, 255)) if i else 7)
                k = rnd.choice(kinds) if i else b''
                st, o, text, det = d.acmd(A.C_APP_START, name + b'\0' + (k + b'\0' if k else b''))
                note(d, 'start %s %s' % (name.decode(), k.decode()), [st, o.hex(), text, det])
                st, o, text, det = d.acmd(rnd.choice((A.C_APP_LIST, A.C_APP_START, 0x0510)), b'')
                note(d, 'cmd', [st, o.hex(), text, det])
                note(d, 'run', d.run_pending())
                note(d, 'poll', d.lock_poll(50000 + i * 1000))
                st, o, text, det = d.acmd(A.C_APP_LIST)
                note(d, 'list', [st, o.hex(), text, det])
                d.L.l1_set_mode(0)
    if os.path.exists(SP.BASE_ISO) and os.path.isdir(SP.FOLDER):           # a variant of the factory firmware: every refusal and the start
        iso = open(SP.BASE_ISO, 'rb').read()
        files = {f: open(os.path.join(SP.FOLDER, f), 'rb').read() for f in os.listdir(SP.FOLDER)}
        for kind, batt, nor, state, live, disk in ((0, 7, 0, 0, 1, ''), (1, 7, 0, 0, 1, ''), (2, 7, 0, 0, 1, ''), (0, 1, 0, 0, 1, ''),
                                                   (0, 255, 0, 0, 1, ''), (0, 7, 1, 0, 1, ''), (0, 7, 0, 1, 1, ''), (0, 7, 0, 0, 0, ''),
                                                   (0, 7, 0, 0, 1, 'iso'), (0, 7, 0, 0, 1, 'fail'), (0, 7, 0, 0, 1, 'patch'), (0, 7, 0, 0, 1, 'nor')):
            d = world(0)
            d.esp(A.E_SILENT)
            SP.load_nor(d, iso, live=bool(live))
            if disk == 'nor':
                d.L.l3a_nor_put(0x58000, b'\0' * 64, 64)
            SP.install(d, dict(files, **({'PATCH.DAT': files['PATCH.DAT'][:-1] + b'\1'} if disk == 'patch' else {})))
            if disk == 'iso':
                d.put('/X.ISO', b'1')
            d.L.l3a_root_readdir_fail(disk == 'fail')
            d.design(kind)
            d.set_batt(batt)
            d.L.l3a_sp_set(nor, state)
            st, o, text, det = d.acmd(A.C_APP_START, b'STOCK\0')
            note(d, 'stock', [st, o.hex(), text, det])
            note(d, 'stock run', [d.run_pending(), list(SP.restarted(d))])
    return out


def run_side(loader, build):
    sys.path[:0] = [os.path.join(loader, 'host'), os.path.join(loader, 'host', 'l3a')]
    import appsmodel as A                                   # before the test modules: they take the one that is loaded
    assert os.path.realpath(A.__file__).startswith(os.path.realpath(loader)), A.__file__
    A.lib(build)
    print(json.dumps(scenario()))


def test_answers_equal_260(tmp_path):
    """The old side is the whole loader folder of that commit (sources and PC adapter) beside the tools of the working copy."""
    old = tmp_path / 'r' / 'mcpscope' / 'loader'
    old.parent.mkdir(parents=True)
    r = subprocess.run(['git', '-C', ROOT, 'archive', COMMIT_260, 'mcpscope/loader/src', 'mcpscope/loader/host'], capture_output=True)
    if r.returncode:
        pytest.skip('no commit %s in git' % COMMIT_260)
    subprocess.run(['tar', 'x', '-C', str(tmp_path / 'r')], input=r.stdout, check=True)
    for d in ('fw', 'tools', 'patch', 'host', 'mcpscope/tools', 'mcpscope/esp'):
        os.symlink(os.path.join(ROOT, d), tmp_path / 'r' / d)
    for line in open(os.path.join(ROOT, 'mcpscope', 'ref', 'l60', 'SOURCES.sha256')):
        h, p = line.split()
        if p.startswith('src/'):
            assert hashlib.sha256((old / p).read_bytes()).hexdigest() == h, p
    ps = [subprocess.Popen([sys.executable, '-B', __file__, s, str(tmp_path / b)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
          for s, b in ((str(old), 'b260'), (os.path.dirname(HERE), 'b300'))]
    res = []
    for p in ps:
        o, e = p.communicate()
        assert p.returncode == 0, e[-3000:]
        res.append(json.loads(o))
    assert len(res[0]) == len(res[1]) > 2000
    for a, b in zip(*res):
        assert a == b
    codes = {r[3] for r in res[0]}
    assert len(codes) >= 10, codes                                        # the scenarios reach many different refusals


if __name__ == '__main__':
    run_side(*sys.argv[1:])
