"""L3-B: power cut after every sector write — write functions Zap-1, Zap-2, Zap-3 by the new loader code
(src/ldr_files.c via ldrmodel) over the L0-B disk image (per the app folder spec: "Power cut — on the disk model").

Preparation (no journal): a copy of the L0 image → the "after L1" state (Zap-6 files deleted by the FatFs model, as
r7j deleted them; /DPOSMCP.BIN — the L1-A build) → apps OTHER and MCP (v1) are installed by loader commands.
Scenario (with journal): one write function by loader commands, as the installer will send them (per the app folder spec, install order).
For each snapshot k = 0…J (after the first k sector writes):
  1) FatFs mounts the disk;
  2) the menu is built: each /apps entry gets a state per the app folder spec (appmodel.menu — own check per the spec text,
     the L3-A functions are not in this branch);
  3) the other apps are "whole", their files byte-for-byte unchanged; all files outside the scenario target byte-for-byte unchanged
     (including /DPOSMCP.BIN, the stock firmware files);
  4) a repeat of the same function (on a scratch layer over the snapshot) brings the target to a whole state: the app is "whole" with
     the files of the new release / the calibration is in place / the folder is deleted and then installation leads to "whole".
Standalone run (numbers for the report):
    python mcpscope/loader/host/powercut_l3.py --image COPY_disk.img --sizes real --out mcpscope/ref/l3/b/…json
"""
import argparse
import collections
import hashlib
import json
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import appmodel as A  # noqa: E402
import ldrmodel as M  # noqa: E402

L1_BUILD = os.path.join(M.ROOT, 'mcpscope', 'ref', 'l1', 'a', 'DPOSMCP.BIN')
SIZES = {
    'small': dict(fw_size=8000, designs=(('FAST', 6000),)),
    'real': dict(fw_size=226408 - 64, designs=(('FAST', 444426),)),     # app folder spec: example sum.APP.BIN; FPGA design size per the spec
}
CAL_NAME = 'CAL/12C00002940046207911891C202E12D0_0000C401.cal'
# Temporary calibration name: "NAME.new" (app folder spec, install) would give 49 characters — more than the name limit of 48, the loader
# would refuse. Here ".cal" is replaced with ".new" (45 characters); the naming is decided by the installer (L3-V) — a spec defect
# noted in L3-B.
CAL_TMP = CAL_NAME[:-4] + '.new'


def digest(files):
    return {p: hashlib.sha256(v).hexdigest() for p, v in files.items()}


def dirs(d, path='/'):
    """All disk folders (L3-B review no. 3: empty folders outside the target are compared too)."""
    out = []
    for is_dir, name in d.listdir(path) or []:
        if is_dir:
            p = path.rstrip('/') + '/' + name
            out.append(p)
            out += dirs(d, p)
    return out


def state(d, target):
    """Files (sha256) and folders outside the target."""
    st = digest({p: x for p, x in d.walk('/').items() if not in_target(p, target)})
    st.update({p + '/': 'DIR' for p in dirs(d) if not in_target(p, target)})
    return st


def prepare(image, sizes):
    d = M.LdrDisk()
    d.load_image(image)
    assert d.mount() == 0
    d.reset()
    d.set_batt(7)
    for p in list(d.walk('/')):                         # Zap-6 (L1): old files deleted, folders kept
        if p.startswith(('/apps/', '/fpga/', '/cal/')):
            assert d.unlink(p) == 0
    if os.path.exists(L1_BUILD):
        d.put(M.LDR_FILE, open(L1_BUILD, 'rb').read())  # L1: new loader
    apps = {'OTHER': A.make_app('Other', '1', seed=11, **sizes), 'MCP': A.make_app('MCP', '1', seed=21, **sizes)}
    for name, files in apps.items():
        assert A.install(d, name, files) is None
    assert d.mount() == 0
    return d, apps


def scenarios(sizes):
    """{name: (target — path prefixes, action, repeat, check after repeat)}."""
    mcp2 = A.make_app('MCP', '2', seed=22, **sizes)
    new1 = A.make_app('New one', '1', seed=31, **sizes)
    cal = bytes(range(256)) * 40

    def whole(name, files):
        def chk(d):
            st = A.app_state(d, name)
            if st[0] != A.ST_WHOLE:
                return 'state %s: %s' % st
            got = {p[len('/apps/%s/' % name):]: v for p, v in d.walk('/apps/' + name).items()}
            want = {p: v for p, v in files.items()}
            extra = {p for p in got if p not in want and not p.startswith(('CAL/', 'TMP/'))}
            if any(got.get(p) != v for p, v in want.items()) or extra:
                return 'wrong files: extra %s' % sorted(extra)
            return None
        return chk

    def cal_write(d):
        st, text = A.write_file(d, '/apps/MCP/' + CAL_TMP, cal)
        if st != M.OK:
            return text
        st, _, text, _ = d.ucmd(M.C_FILE_RENAME, A.pth('/apps/MCP/' + CAL_TMP) + A.pth('/apps/MCP/' + CAL_NAME))
        return None if st == M.OK else text

    def cal_chk(d):
        if d.get('/apps/MCP/' + CAL_NAME)[1] != cal:
            return 'no calibration'
        return None if A.app_state(d, 'MCP')[0] == A.ST_WHOLE else 'MCP not whole'

    def del_mcp(d):                                     # L2 (loader spec, guarded delete): APP_DELETE and confirmation on screen
        st, text = A.app_delete(d, '/apps/MCP')
        return None if st == M.OK else text

    def del_mcp_redo(d):
        st, text = A.app_delete(d, '/apps/MCP')
        if st != M.OK and not (st == M.E_BAD_ARG and '(detail 6)' in text):    # target already gone — done
            return text
        if d.listdir('/apps/MCP') is not None or d.get('/apps/MCP')[0] == 0:
            return 'folder remains'
        return A.install(d, 'MCP', mcp2)

    def del_old(d):
        for top in ('/doom', '/decoders'):
            st, text = A.delete_tree(d, top)
            if st != M.OK:
                return text
        return None

    def del_old_redo(d):
        for top in ('/doom', '/decoders'):
            st, text = A.delete_tree(d, top)
            if st not in (M.OK, M.E_STATE):
                return text
        return None

    def gone_old(d):
        names = {n for _, n in d.listdir('/')}
        return 'remains' if names & {'doom', 'decoders'} else None

    def mcp_cal_prep(d):                                # for deletion: MCP has CAL/ and TMP/ with files
        for p in ('/apps/MCP/CAL', '/apps/MCP/TMP'):
            assert d.ucmd(M.C_MKDIR, A.pth(p))[0] == M.OK
        assert cal_write(d) is None
        d.put('/apps/MCP/TMP/state.bin', b's' * 3000)  # TMP/ is written by the app itself (Zap-5) — by the model
        d.mkdir('/apps/MCP/TMP/sub')
        d.put('/apps/MCP/TMP/sub/deep.dat', b'q' * 900)

    def mcp_cal_dir(d):
        assert d.ucmd(M.C_MKDIR, A.pth('/apps/MCP/CAL'))[0] == M.OK

    return {
        'Zap-1 first install NEW1': (('/apps/NEW1',), None, lambda d: A.install(d, 'NEW1', new1),
                                     lambda d: A.install(d, 'NEW1', new1), whole('NEW1', new1)),
        'Zap-1 update MCP v1→v2': (('/apps/MCP',), None, lambda d: A.install(d, 'MCP', mcp2),
                                   lambda d: A.install(d, 'MCP', mcp2), whole('MCP', mcp2)),
        'Zap-2 MCP calibration': (('/apps/MCP/CAL/',), mcp_cal_dir, cal_write, cal_write, cal_chk),
        'Zap-3 delete MCP entirely': (('/apps/MCP',), mcp_cal_prep, del_mcp, del_mcp_redo, whole('MCP', mcp2)),
        'Zap-3 one-time /doom, /decoders': (('/doom', '/decoders'), None, del_old, del_old_redo, gone_old),
    }


def in_target(p, target):
    return any(p == t or p.startswith(t.rstrip('/') + '/') for t in target)


def run(image, sizes_name='small', only=None, limit_s=540, every=1, log=print):
    sizes = SIZES[sizes_name]
    out = {}
    t_all = time.time()
    for name, (target, prep, action, redo, check) in scenarios(sizes).items():
        if only and not any(o in name for o in only):
            continue
        d, apps = prepare(image, sizes)
        if prep:
            prep(d)
            assert d.mount() == 0
        keep = state(d, target)
        others = [n for n in apps if not any(t.rstrip('/') == '/apps/' + n for t in target)]    # for Zap-2 MCP — too
        d.journal_start()
        err = action(d)
        d.journal_stop()
        assert err is None, (name, err)
        J = d.journal_len()
        res = dict(writes=J, snapshots=0, violations=[], target_states=collections.Counter(), redo_ok=0,
                   fsck_lost_max=0, fsck_crosslinked_max=0, fsck_bad_chain_snapshots=0, checked=[])
        t0 = time.time()
        for k in range(0, J + 1, every) if every > 1 else range(J + 1):
            if time.time() - t_all > limit_s:
                res['stopped_at'] = k
                break
            d.goto(k)
            v = []
            if d.mount() != 0:
                v.append('does not mount')
            else:
                try:
                    m = A.menu(d)
                except Exception as e:                  # noqa: BLE001 — the menu is not built
                    m = None
                    v.append('menu is not built: %r' % e)
                if m is not None:
                    for n in others:
                        if m.get(n, (None,))[0] != A.ST_WHOLE:
                            v.append('%s: %s' % (n, m.get(n)))
                    for t in target:
                        if t.startswith('/apps/'):
                            n = t.split('/')[2]
                            res['target_states'][m.get(n, ('no folder', ''))[0]] += 1
                now = state(d, target)
                if now != keep:
                    bad = sorted(set(now.items()) ^ set(keep.items()))[:3]
                    v.append('files outside the target changed: %s' % bad)
                f = M.fsmodel.fsck(d)
                res['fsck_lost_max'] = max(res['fsck_lost_max'], f['lost'])
                res['fsck_crosslinked_max'] = max(res['fsck_crosslinked_max'], f['crosslinked'])
                res['fsck_bad_chain_snapshots'] += bool(f['bad_chain'])
                d.scratch_begin()
                try:
                    assert d.mount() == 0
                    e = redo(d)
                    e = e or check(d)
                    if e is None:
                        now2 = state(d, target)
                        e = None if now2 == keep else 'after repeat, files outside the target changed'
                finally:
                    d.scratch_rollback()
                if e is None:
                    res['redo_ok'] += 1
                else:
                    v.append('repeat: %s' % e)
            res['snapshots'] += 1
            res['checked'].append(k)
            if v:
                res['violations'].append((k, v))
        d.goto(J)
        assert d.mount() == 0
        e = check(d) if not name.startswith('Zap-3 delete') else (
            None if d.listdir('/apps/MCP') is None else 'folder remains')
        if e:
            res['violations'].append((J, ['final result without power cut: ' + e]))
        res['seconds'] = round(time.time() - t0, 1)
        res['target_states'] = dict(res['target_states'])
        res['checked'] = '%d…%d step %d' % (res['checked'][0], res['checked'][-1], every) if res['checked'] else ''
        log('%s: writes %d, snapshots %d, repeat succeeded %d, violations %d, %.1f s' % (
            name, J, res['snapshots'], res['redo_ok'], len(res['violations']), res['seconds']))
        out[name] = res
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--image', required=True)
    ap.add_argument('--sizes', default='small', choices=sorted(SIZES))
    ap.add_argument('--only', nargs='*')
    ap.add_argument('--limit-s', type=int, default=540)
    ap.add_argument('--every', type=int, default=1)
    ap.add_argument('--out')
    a = ap.parse_args()
    sha = hashlib.sha256(open(a.image, 'rb').read()).hexdigest()
    res = run(a.image, a.sizes, a.only, a.limit_s, a.every)
    if a.out:
        os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
        with open(a.out, 'w') as f:
            json.dump(dict(image_sha256=sha, sizes=a.sizes, every=a.every, results=res), f, ensure_ascii=False, indent=1)


if __name__ == '__main__':
    main()
