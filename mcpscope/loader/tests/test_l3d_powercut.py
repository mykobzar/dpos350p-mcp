"""L3-D item 1: power cut after every sector write (5 L3-B scenarios, small files, every snapshot), the folder state is
the real loader parser (APP_LIST ldr_apps.c, host/powercut_l3d.py). Compared with the earlier run, where
the state was determined by appmodel's own check per the app-state rules: the distribution of target states matches in every
scenario. Numbers with real-size files — by running powercut_l3d.py."""
import os
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'host'))
sys.path.insert(0, os.path.join(HERE, '..', 'host', 'l3a'))
import appmodel as A  # noqa: E402
import ldrmodel as LM  # noqa: E402
import powercut_l3 as PC  # noqa: E402
import powercut_l3d as PD  # noqa: E402

REAL = os.path.expanduser('patch/build/rollback/20261121-L0-disk/disk.img')    # L0 image (read only)


@pytest.fixture(scope='module')
def image(tmp_path_factory):
    if not os.path.exists(REAL):
        pytest.skip('no L0 disk image')
    p = tmp_path_factory.mktemp('l0d') / 'disk.img'
    with open(REAL, 'rb') as f, open(p, 'wb') as g:
        while True:
            b = f.read(1 << 20)
            if not b:
                break
            g.write(b)
    return str(p)


@pytest.fixture(scope='module')
def both(image):
    own = PC.run(image, 'small', limit_s=400, log=lambda *a: None)
    mp = pytest.MonkeyPatch()
    try:
        mp.setattr(A, 'menu', PD.loader_menu)
        mp.setattr(A, 'app_state', PD.loader_state)
        mp.setattr(LM, 'LdrDisk', PD.Disk)
        n0 = PD.calls['app_list']
        ldr = PC.run(image, 'small', limit_s=400, log=lambda *a: None)
        calls = PD.calls['app_list'] - n0
    finally:
        mp.undo()
    return own, ldr, calls


@pytest.mark.parametrize('name', list(PC.scenarios(PC.SIZES['small'])))
def test_loader_menu_every_snapshot(both, name):
    own, ldr, calls = both
    r = ldr[name]
    assert calls > 0                                    # the state was really requested from the loader
    assert 'stopped_at' not in r and r['snapshots'] == r['writes'] + 1
    assert r['violations'] == [], r['violations'][:3]
    assert r['redo_ok'] == r['snapshots']
    assert r['target_states'] == own[name]['target_states']     # matches the check per the app-state rules
    assert r['writes'] == own[name]['writes']
