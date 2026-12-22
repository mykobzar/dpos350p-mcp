"""L3-B: power cut after every sector write — Wr-1, Wr-2, Wr-3 with the new loader code on
a copy of the L0-B disk image; snapshot checks — host/powercut_l3.py (the menu is built per the app-state rules — own check, other
apps and files outside the target are intact, a repeat brings it to intact). Here — small files (every snapshot, all scenarios);
numbers with real-size files — by running powercut_l3.py."""
import os

import pytest
from conftest import M

import appmodel as A
import powercut_l3 as PC

REAL = os.path.expanduser('patch/build/rollback/20261121-L0-disk/disk.img')    # L0 image (read only)


@pytest.fixture(scope='module')
def image(tmp_path_factory):
    """A copy of the L0 image in its own folder (the original is not opened for writing)."""
    if not os.path.exists(REAL):
        pytest.skip('no L0 disk image')
    p = tmp_path_factory.mktemp('l0') / 'disk.img'
    with open(REAL, 'rb') as f, open(p, 'wb') as g:
        while True:
            b = f.read(1 << 20)
            if not b:
                break
            g.write(b)
    return str(p)


@pytest.fixture(scope='module')
def results(image):
    return PC.run(image, 'small', limit_s=480, log=lambda *a: None)


@pytest.mark.parametrize('name', list(PC.scenarios(PC.SIZES['small'])))
def test_every_snapshot(results, name):
    r = results[name]
    assert 'stopped_at' not in r, 'time limit'
    assert r['writes'] > 0 and r['snapshots'] == r['writes'] + 1
    assert r['violations'] == [], r['violations'][:3]
    assert r['redo_ok'] == r['snapshots']
    assert r['fsck_crosslinked_max'] == 0 and r['fsck_bad_chain_snapshots'] == 0


def test_app_never_whole_while_deleted(results):
    """Folder deletion removes APP.INF first: on intermediate snapshots the app is not "intact"."""
    st = results['Zap-3 delete MCP entirely']['target_states']
    assert st.get(A.ST_WHOLE) == 1 and A.ST_NO_DESIGN not in st      # "intact" — only snapshot 0 (before the first write)


def test_control_checker_catches_damage(image, monkeypatch):
    """Model control: an action touching another app, and a repeat that does not bring it to intact, are detected."""
    sizes = PC.SIZES['small']
    new1 = A.make_app('New one', '1', seed=31, **sizes)

    def bad_action(d):
        d.unlink('/apps/OTHER/ICON.565')                # another app's file (by the model FatFs — a log entry), first
        e = A.install(d, 'NEW1', new1)
        assert d.unlink('/fpga') == 0                   # an empty folder outside the target (L3-B review No. 3)
        return e

    def bad_redo(d):
        return None                                     # does nothing

    def scen(_sizes):
        return {'control': (('/apps/NEW1',), None, bad_action, bad_redo, lambda d: None if A.app_state(
            d, 'NEW1')[0] == A.ST_WHOLE else 'not whole')}

    monkeypatch.setattr(PC, 'scenarios', scen)
    r = PC.run(image, 'small', log=lambda *a: None)['control']
    texts = ' '.join(' '.join(v) for _, v in r['violations'])
    assert 'files outside the target changed' in texts and 'repeat: not whole' in texts
    last = ' '.join(r['violations'][-2][1])             # snapshot J: the /fpga folder is already gone
    assert "'/fpga/'" in last
