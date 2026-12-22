"""L2-V: `installer.py remove` via APP_DELETE (loader with bit 20; Zap-3) against the L2 fake loader (`tools/l2/fake_loader.py`).
The old path, a loader without bit 20, is checked by the old tests (`test_cal_remove_purge.py`, the L3 fake loader without the bit) and once more here."""
import os

import pytest

from mcpscope.tools.l1 import link as L
from mcpscope.tools.l2 import esp_proto as P
from mcpscope.tools.l2 import fake_loader as FL
from mcpscope.tools.l3 import installer as I
from mcpscope.tools.l3 import guard as G
from mcpscope.tools.l3.tests.common import CHIP, make_release

CAL1 = '%s_DEVICE.cal' % CHIP
CAL2 = '%s_0000C401.cal' % CHIP


def fresh(tmp_path, operator=None, **kw):
    fake = FL.FakeLoaderL2(operator=operator or FL.Operator('confirm'), **kw)
    # app install through the same fake loader (writes outside CAL/ are not affected by the protection)
    from mcpscope.tools.l3.tests.common import mk_ctx
    ctx = mk_ctx(fake, tmp_path / 'inst', 'MCP', stamp='i')
    src = I.load_source(make_release(tmp_path / 'rel', seed=1, designs=('FAST',), tmp=1), 'MCP')
    I.execute(ctx, I.plan_install(ctx, src, str(tmp_path / 'inst-rb')))
    fake.disk.put('/apps/MCP/CAL/' + CAL1, b'dev-cal-' * 10)
    fake.disk.put('/apps/MCP/CAL/' + CAL2, b'build-cal-' * 7)
    fake.cmd_log.clear()
    fake.writes.clear()
    fake.n = 0
    return fake


def ctx_for(fake, tmp_path, stamp='r'):
    logs = []
    ctx = I.make_ctx(fake, G.AppPolicy('MCP'), str(tmp_path / 'rb'), log=logs.append, sleep=fake.advance, now=lambda: fake.t, stamp=stamp)
    ctx.logs = logs
    return ctx


def remove(fake, tmp_path, stamp='r', drop_tmp=True):
    ctx = ctx_for(fake, tmp_path, stamp)
    plan = I.plan_remove(ctx, 'MCP', str(tmp_path / 'rb'), drop_tmp)
    return I.execute(ctx, plan), ctx, plan


def test_remove_via_app_delete_one_request_copy_first(tmp_path):
    fake = fresh(tmp_path)
    r, ctx, plan = remove(fake, tmp_path)
    assert r['via'] == 'APP_DELETE' and not fake.disk.isdir('/apps/MCP')
    cp = tmp_path / 'rb' / 'r-MCP-CAL'
    assert (cp / CAL1).read_bytes() == b'dev-cal-' * 10 and (cp / CAL2).read_bytes() == b'build-cal-' * 7
    assert [c for c, _, _ in fake.cmd_log if c == P.APP_DELETE] == [P.APP_DELETE]
    assert ('app_delete', '/apps/MCP') in fake.writes
    assert fake.refused == [] and not [x for x in fake.log if x[1] == L.FILE_DELETE]               # no byte-level FILE_DELETE
    # the copy is made BEFORE the request: the last file read in the request log is earlier than APP_DELETE
    order = [c for _, c, _ in fake.log]
    assert max(i for i, c in enumerate(order) if c == L.FILE_READ) < order.index(P.APP_DELETE)
    assert any('DELETE APPLICATION' in t for t in ctx.logs) and any('deleted and verified' in t for t in ctx.logs)
    assert 'APP_DELETE' in plan.steps[2][0]


@pytest.mark.parametrize('action,reason', [('cancel', 'declined'), ('none', 'did not answer')])  # reason texts come from tools/l2/esp_lib.py
def test_remove_operator_declines_or_silent(tmp_path, action, reason):
    fake = fresh(tmp_path, FL.Operator(action, delay=1.0))
    with pytest.raises(I.Declined) as e:
        remove(fake, tmp_path)
    assert reason in str(e.value) and 'nothing deleted' in str(e.value)
    assert fake.disk.isdir('/apps/MCP') and fake.disk.data('/apps/MCP/CAL/' + CAL1) is not None
    assert (tmp_path / 'rb' / 'r-MCP-CAL' / CAL1).exists()                                          # the copy on the PC remains
    assert ('app_delete', '/apps/MCP') not in fake.writes
    # a repeat later: exactly after the 60 s pause, and then the operator can agree
    fake.advance(61)
    fake.op = FL.Operator('confirm')
    remove(fake, tmp_path, stamp='r2')
    assert not fake.disk.isdir('/apps/MCP')


def test_remove_declined_again_too_early_detail3(tmp_path):
    fake = fresh(tmp_path, FL.Operator('cancel', delay=1.0))
    with pytest.raises(I.Declined):
        remove(fake, tmp_path)
    with pytest.raises(I.Failed) as e:
        remove(fake, tmp_path, stamp='r2')
    assert P.DETAIL[3] in str(e.value) and fake.disk.isdir('/apps/MCP')


def test_remove_condition_changed_after_confirm(tmp_path):
    fake = fresh(tmp_path, FL.Operator('confirm', battery_at_ask=3))
    with pytest.raises(I.Failed) as e:
        remove(fake, tmp_path)
    assert 'condition changed' in str(e.value) and fake.disk.isdir('/apps/MCP')


def test_remove_delete_failed_part_remains(tmp_path):
    fake = fresh(tmp_path)
    fake.fail_delete = True
    with pytest.raises(I.Failed) as e:
        remove(fake, tmp_path)
    assert 'some files may remain' in str(e.value) and (tmp_path / 'rb' / 'r-MCP-CAL' / CAL1).exists()


def test_remove_loader_says_done_but_folder_remains(tmp_path):
    fake = fresh(tmp_path)
    orig = fake._confirm_delete
    fake._confirm_delete = lambda: (fake._finish(5), None)[1]                           # "deleted", but nothing on the disk is touched
    with pytest.raises(I.Failed) as e:
        remove(fake, tmp_path)
    assert 'still on the disk' in str(e.value) and fake.disk.isdir('/apps/MCP')
    del orig


def test_remove_never_requests_without_valid_copy(tmp_path):
    fake = fresh(tmp_path)
    ctx = ctx_for(fake, tmp_path)
    plan = I.plan_remove(ctx, 'MCP', str(tmp_path / 'rb'), True)
    plan.steps = [s for s in plan.steps if not s[0].startswith('copy of CAL')]
    with pytest.raises(I.Refused):
        I.execute(ctx, plan)
    assert P.APP_DELETE not in {c for c, _, _ in fake.cmd_log} and fake.disk.isdir('/apps/MCP')
    # the copy is corrupted on the PC after it was taken
    fake2 = fresh(tmp_path / 'b')
    ctx = ctx_for(fake2, tmp_path / 'b')
    plan = I.plan_remove(ctx, 'MCP', str(tmp_path / 'b' / 'rb'), True)
    next(f for t, f, m in plan.steps if f and t.startswith('copy of CAL'))()
    open(os.path.join(str(tmp_path / 'b' / 'rb'), 'r-MCP-CAL', CAL1), 'wb').write(b'tampered')
    plan.steps = [s for s in plan.steps if not s[0].startswith('copy of CAL')]
    with pytest.raises(I.Refused):
        I.execute(ctx, plan)
    assert P.APP_DELETE not in {c for c, _, _ in fake2.cmd_log}


def test_remove_tmp_needs_flag_with_app_delete(tmp_path):
    fake = fresh(tmp_path)
    fake.disk.put('/apps/MCP/TMP/data.bin', b'1234')
    ctx = ctx_for(fake, tmp_path)
    with pytest.raises(I.Refused, match='drop-tmp'):
        I.plan_remove(ctx, 'MCP', str(tmp_path / 'rb'), False)
    assert P.APP_DELETE not in {c for c, _, _ in fake.cmd_log}


def test_without_bit20_remove_refuses_and_touches_nothing(tmp_path):
    """Finding No. 96: without bit 20 the app delete is not done (the old byte-level path was removed)."""
    fake = fresh(tmp_path, app_delete=False)
    ctx = ctx_for(fake, tmp_path)
    with pytest.raises(I.Refused, match='without the on-screen question'):
        I.plan_remove(ctx, 'MCP', str(tmp_path / 'rb'), True)
    assert fake.disk.isdir('/apps/MCP') and not [x for x in fake.log if x[1] in (L.FILE_DELETE, P.APP_DELETE)]
    os.environ['DPOS_ROLLOUT_OK'] = '1'
    out = []
    try:
        rc = I.main(['remove', '--name', 'MCP', '--rollback-dir', str(tmp_path / 'rb2'), '--yes', '--drop-tmp'], link_factory=lambda: fake,
                    out=out.append, err=out.append, sleep=fake.advance, now=lambda: fake.t)
    finally:
        os.environ.pop('DPOS_ROLLOUT_OK')
    assert rc == 1 and 'bit 20' in '\n'.join(out) and fake.disk.isdir('/apps/MCP')


@pytest.mark.parametrize('tmpdir_name,caldir_name', [('tmp', 'cal'), ('Tmp', 'Cal'), ('TMP', 'CAL')])
def test_remove_case_insensitive_tmp_and_cal(tmp_path, tmpdir_name, caldir_name):
    fake = fresh(tmp_path)
    fake.disk.dirs.pop('/apps/mcp/tmp', None)
    fake.disk.files = {k: v for k, v in fake.disk.files.items() if '/tmp/' not in k and '/cal/' not in k}
    fake.disk.mkdirs('/apps/MCP/' + tmpdir_name)
    fake.disk.put('/apps/MCP/%s/data.bin' % tmpdir_name, b'userdata')
    fake.disk.put('/apps/MCP/%s/%s' % (caldir_name, CAL1), b'calib' * 9)
    ctx = ctx_for(fake, tmp_path)
    with pytest.raises(I.Refused, match='drop-tmp'):
        I.plan_remove(ctx, 'MCP', str(tmp_path / 'rb'))
    remove(fake, tmp_path, stamp='q')
    assert (tmp_path / 'rb' / 'q-MCP-CAL' / CAL1).read_bytes() == b'calib' * 9 and not fake.disk.isdir('/apps/MCP')


def test_loader_with_bit20_refuses_per_file_delete_of_cal(tmp_path):
    fake = fresh(tmp_path)
    with pytest.raises(L.DeviceError) as e:
        fake.request(L.FILE_DELETE, b'/apps/MCP/CAL/' + CAL1.encode() + b'\0')
    assert e.value.detail == 22 and fake.disk.data('/apps/MCP/CAL/' + CAL1) is not None


def test_guard_app_delete_only_own_folder_whole(tmp_path):
    fake = fresh(tmp_path)
    ctx = ctx_for(fake, tmp_path)
    for payload in (b'/apps/OTHER\0\x01', b'/apps/MCP\0', b'/apps/MCP\0\x00', b'/apps/MCP/CAL\0\x01', b'/apps/MCP/CAL/%s\0' % CAL1.encode(),
                    b'/\0\x01', b'/apps\0\x01', b'/apps/MCP/../X\0\x01', b'/DPOSMCP.BIN\0\x01', b'/doom\0\x01'):
        with pytest.raises(G.GuardRefused):
            ctx.link.request(P.APP_DELETE, payload)
    assert fake.n == 0
    # the one-time delete policy (/doom, /decoders) does not let APP_DELETE through at all
    ctx2 = I.make_ctx(fake, G.OneShotPolicy(), str(tmp_path / 'rb'), log=lambda s: None)
    with pytest.raises(G.GuardRefused):
        ctx2.link.request(P.APP_DELETE, b'/apps/MCP\0\x01')
    ctx.link.request(P.APP_DELETE_STAT)                                                                   # the read is let through
    assert fake.n == 1
    # other ESP_* commands are not allowed through the app installer
    for cmd in (P.ESP_NET_SET, P.ESP_RESTART, P.ESP_FW_APPLY, P.ESP_STATE):
        with pytest.raises(G.GuardRefused):
            ctx.link.request(cmd, b'')


@pytest.mark.parametrize('mode', ['before', 'after'])
@pytest.mark.parametrize('die', [False, True])
def test_remove_link_drop_every_request(tmp_path, mode, die):
    f0 = fresh(tmp_path / 'z')
    n0 = f0.n
    remove(f0, tmp_path / 'z0', stamp='z')
    total = f0.n - n0
    assert total > 10
    for k in range(1, total + 1):
        t = tmp_path / ('k%d' % k)
        fake = fresh(t)
        fake.drops = [(k, mode)]
        fake.reconnect_fail = None if die else 0
        try:
            remove(fake, t, stamp='a')
            died = False
        except (I.Failed, I.Refused):
            died = True
        assert died == die, (k, mode, die)
        # a calibration that disappeared from the device exists as a copy on the PC (the copy was taken and verified before the delete request)
        for n, data in ((CAL1, b'dev-cal-' * 10), (CAL2, b'build-cal-' * 7)):
            if fake.disk.data('/apps/MCP/CAL/' + n) is None:
                assert (t / 'rb' / 'a-MCP-CAL' / n).read_bytes() == data, (k, n)
        assert fake.refused == []
        fake.drops, fake.down, fake.reconnect_fail = [], False, 0
        fake.advance(61)
        remove(fake, t, stamp='b')                                    # a repeat completes the job
        assert fake.disk.listdir('/apps') == [], k


def test_main_exit_codes(tmp_path):
    cnt = [0]

    def run(fake, *extra):
        cnt[0] += 1
        os.environ['DPOS_ROLLOUT_OK'] = '1'
        out, err = [], []
        try:
            rc = I.main(['remove', '--name', 'MCP', '--rollback-dir', str(tmp_path / ('rb%d' % cnt[0])), '--yes', *extra], link_factory=lambda: fake, out=out.append,
                        err=err.append, sleep=fake.advance, now=lambda: fake.t)
        finally:
            os.environ.pop('DPOS_ROLLOUT_OK', None)
        return rc, '\n'.join(out + err)
    fake = fresh(tmp_path / 'a', FL.Operator('cancel', delay=1.0))
    rc, t = run(fake, '--drop-tmp')
    assert rc == 3 and 'OPERATOR DECLINED' in t and fake.disk.isdir('/apps/MCP')
    fake = fresh(tmp_path / 'b')
    rc, t = run(fake, '--drop-tmp')
    assert rc == 0 and not fake.disk.isdir('/apps/MCP')
    fake = fresh(tmp_path / 'c', FL.Operator('confirm', battery_at_ask=3))
    rc, t = run(fake, '--drop-tmp')
    assert rc == 2 and 'condition changed' in t
    fake = fresh(tmp_path / 'd')
    fake.disk.put('/apps/MCP/TMP/data.bin', b'1234')
    rc, t = run(fake)                                                                         # TMP without --drop-tmp
    assert rc == 1 and 'drop-tmp' in t


def test_plan_without_yes_does_not_request(tmp_path):
    fake = fresh(tmp_path)
    os.environ['DPOS_ROLLOUT_OK'] = '1'
    out = []
    try:
        rc = I.main(['remove', '--name', 'MCP', '--rollback-dir', str(tmp_path / 'rb'), '--drop-tmp'], link_factory=lambda: fake, out=out.append,
                    err=out.append, sleep=fake.advance, now=lambda: fake.t)
    finally:
        os.environ.pop('DPOS_ROLLOUT_OK')
    assert rc == 0 and P.APP_DELETE not in {c for c, _, _ in fake.cmd_log} and fake.disk.isdir('/apps/MCP')
    assert any('APP_DELETE' in x and 'DELETE APPLICATION' in x for x in out)
