"""L3-D item 1: the L3-B power-cut run (host/powercut_l3.py — the same 5 scenarios, the same snapshots and checks), but
the state of each folder at each snapshot is determined by the REAL loader parse: the APP_LIST command in the L3-A host build
(host/l3a: src/ldr_apps.c apps_scan → ap_check → apps_list, called via l3a_cmd like proto_cmd), not by its own check
appmodel.app_state per the app folder spec text. Disk writes — as before, by ldr_files.c commands (the same build).

    python mcpscope/loader/host/powercut_l3d.py --image COPY_disk.img --sizes real [--only …] --out …json
"""
import argparse
import hashlib
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, 'l3a'))
import appmodel as A  # noqa: E402
import appsmodel as AM  # noqa: E402
import ldrmodel as LM  # noqa: E402
import powercut_l3 as PC  # noqa: E402

# APP_LIST state (ldr_apps.c apps_list; mcpscope/tools/l3/applist.py) → names per the app folder spec, as in appmodel
STATES = {0: A.ST_WHOLE, 1: A.ST_NO_DESIGN, 2: A.ST_NO_INF, 3: A.ST_DAMAGED, 4: A.ST_OTHER}
calls = {'app_list': 0}


def loader_menu(d):
    """The menu as the loader builds it: APP_LIST (status OK is mandatory) → {folder: (state, reason code)}."""
    st, out, text, _ = d.acmd(AM.C_APP_LIST)
    if st != 0:
        raise RuntimeError('APP_LIST: %d %s' % (st, text))
    calls['app_list'] += 1
    _, items = AM.parse_app_list(out)
    return {it['path'].rsplit('/', 1)[1]: (STATES[it['state']], 'reason %d' % it['reason'])
            for it in items if it['path']}


def loader_state(d, folder):
    return loader_menu(d).get(folder, (A.ST_NO_INF, 'no folder'))


class Disk(AM.AppsDisk):
    """L3-A AppsDisk with the old file read: AppsDisk.get(folder) (scan info) shadows fsmodel.Disk.get(path),
    which the power-cut model uses to read files; here get is again a file read, the scan info is app_get."""
    get = LM.fsmodel.Disk.get
    app_get = AM.AppsDisk.get


def install():
    """Substitute in powercut_l3: disk — the L3-A host build, menu and state — the loader's APP_LIST."""
    A.menu = loader_menu
    A.app_state = loader_state
    LM.LdrDisk = Disk


def run(image, sizes='small', only=None, limit_s=540, every=1, log=print):
    install()
    return PC.run(image, sizes, only, limit_s, every, log)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--image', required=True)
    ap.add_argument('--sizes', default='small', choices=sorted(PC.SIZES))
    ap.add_argument('--only', nargs='*')
    ap.add_argument('--limit-s', type=int, default=540)
    ap.add_argument('--out')
    a = ap.parse_args()
    sha = hashlib.sha256(open(a.image, 'rb').read()).hexdigest()
    res = run(a.image, a.sizes, a.only, a.limit_s)
    if a.out:
        with open(a.out, 'w') as f:
            json.dump(dict(image_sha256=sha, sizes=a.sizes, state_by='APP_LIST ldr_apps.c', app_list_calls=calls['app_list'],
                           results=res), f, ensure_ascii=False, indent=1)


if __name__ == '__main__':
    main()
