"""L2-B: deletion after confirmation (APP_DELETE) with a power cut after every sector write —
the L0-B disk model on a copy of the L0 image, snapshot checks — host/powercut_l3.py (like test_l3_powercut.py): the disk mounts,
the menu is built, other apps and files outside the target are intact, a repeat completes the operation. Target 1 (the whole app folder)
runs as the "delete the whole MCP" scenario of powercut_l3.py itself (L2-B moved it to APP_DELETE); here — targets 2 and 3
(a file in CAL/, the whole CAL/) and a check that without confirmation the write log is empty."""
import os

import pytest
from conftest import M

import appmodel as A
import powercut_l3 as PC

REAL = os.path.expanduser('patch/build/rollback/20261121-L0-disk/disk.img')    # L0 image (read only)
CAL = '/apps/MCP/' + PC.CAL_NAME
CAL_DEV = '/apps/MCP/CAL/12C00002940046207911891C202E12D0_DEVICE.cal'


@pytest.fixture(scope='module')
def image(tmp_path_factory):
    if not os.path.exists(REAL):
        pytest.skip('no L0 disk image')
    p = tmp_path_factory.mktemp('l0b') / 'disk.img'
    with open(REAL, 'rb') as f, open(p, 'wb') as g:
        while True:
            b = f.read(1 << 20)
            if not b:
                break
            g.write(b)
    return str(p)


def prep(d):
    assert d.ucmd(M.C_MKDIR, A.pth('/apps/MCP/CAL'))[0] == M.OK
    for p, data in ((CAL, bytes(range(256)) * 40), (CAL_DEV, b'D' * 5000)):
        tmp = p + '.new' if len(p.rsplit('/', 1)[1]) + 4 <= 48 else p[:-4] + '.new'
        st, text = A.write_file(d, tmp, data)
        assert st == M.OK, text
        assert d.ucmd(M.C_FILE_RENAME, A.pth(tmp) + A.pth(p))[0] == M.OK


def scen(_sizes):
    def act(path, tree):
        def f(d):
            st, text = A.app_delete(d, path, tree=tree)
            return None if st == M.OK else text
        return f

    def redo(path, tree):
        def f(d):
            st, text = A.app_delete(d, path, tree=tree)
            if st != M.OK and not (st == M.E_BAD_ARG and '(detail 6)' in text):
                return text
            return None
        return f

    def gone(path, keep=None):
        def f(d):
            if d.get(path)[0] == 0 or d.listdir(path) is not None:
                return 'left over: %s' % path
            if keep and d.get(keep)[1] != b'D' * 5000:
                return 'touched: %s' % keep
            return None if A.app_state(d, 'MCP')[0] == A.ST_WHOLE else 'MCP not whole'
        return f

    return {
        'L2 target 2: file in CAL/': ((CAL,), prep, act(CAL, False), redo(CAL, False), gone(CAL, CAL_DEV)),
        'L2 target 3: whole CAL/': (('/apps/MCP/CAL',), prep, act('/apps/MCP/CAL', True), redo('/apps/MCP/CAL', True),
                                    gone('/apps/MCP/CAL')),
    }


@pytest.fixture(scope='module')
def results(image):
    mp = pytest.MonkeyPatch()
    try:
        mp.setattr(PC, 'scenarios', scen)
        return PC.run(image, 'small', limit_s=400, log=lambda *a: None)
    finally:
        mp.undo()


@pytest.mark.parametrize('name', list(scen(None)))
def test_every_snapshot(results, name):
    r = results[name]
    assert 'stopped_at' not in r
    assert r['writes'] > 0 and r['snapshots'] == r['writes'] + 1
    assert r['violations'] == [], r['violations'][:3]
    assert r['redo_ok'] == r['snapshots']
    assert r['fsck_crosslinked_max'] == 0 and r['fsck_bad_chain_snapshots'] == 0


@pytest.mark.parametrize('answer', ['decline', 'silent'])
def test_no_writes_without_confirmation(image, answer):
    """Request, question and decline / silence write not a single sector to disk (the log is empty)."""
    d, _apps = PC.prepare(image, PC.SIZES['small'])
    prep(d)
    for path, tree in (('/apps/MCP', True), (CAL, False), ('/apps/MCP/CAL', True)):
        d.journal_start()
        st, text = A.app_delete(d, path, tree=tree, answer=answer)
        d.journal_stop()
        assert st == M.E_STATE and d.journal_len() == 0, (path, text)
        d._t += 61000                                      # "not earlier than in 60 s"
