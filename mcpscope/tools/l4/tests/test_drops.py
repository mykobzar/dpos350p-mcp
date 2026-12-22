"""TCP drop at every step of file installation (L3) and loader update (L1) over Wi-Fi: the installer reports the result and spoils nothing."""
import pytest

from mcpscope.tools.l1 import fake_loader as F1
from mcpscope.tools.l1 import installer as I1
from mcpscope.tools.l1 import link as L
from mcpscope.tools.l1 import manifest as M
from mcpscope.tools.l3 import appinf as A
from mcpscope.tools.l3 import installer as I3
from mcpscope.tools.l3.guard import AppPolicy
from mcpscope.tools.l3.tests import common as C3
from mcpscope.tools.l4 import fake_module as FM
from mcpscope.tools.l4 import wifi_link as W

from .l4common import PW, Clock, relay3, wifi

OLD = F1.make_image('1.0.0-old', 6000, 1)
NEW = F1.make_image('2.0.0-new', 9000, 2)
EXPECTED = (I3.Failed, I3.Refused)


def run_install(tmp_path, rel, drops, stamp):
    """→ (fake, relay_n, outcome: 'ok' | exception text, connections)"""
    fake = C3.new_fake()
    clk = Clock()
    r = FM.WifiRelay(fake, PW, sleep=lambda dt: None, tcp_drops=drops).start()
    link = wifi(r, sleep=clk.sleep, now=clk)
    link.now = clk
    logs = []
    ctx = I3.make_ctx(link, AppPolicy('MCP'), str(tmp_path / ('rb' + stamp)), log=logs.append, sleep=r.sleep, now=clk, stamp=stamp)
    try:
        src = I3.load_source(rel, 'MCP')
        out = 'ok' if I3.execute(ctx, I3.plan_install(ctx, src, str(tmp_path / ('rb' + stamp)))) else 'ok'
    except EXPECTED as e:
        out = str(e)
    n, conns = r.n, r.connections
    link.close()
    r.stop()
    return fake, n, out, conns, logs


@pytest.fixture(scope='module')
def rel(tmp_path_factory):
    return C3.make_release(tmp_path_factory.mktemp('rel'), seed=1, version='1.0', designs=('FAST', 'STREAM'))


def test_install_clean_over_wifi(tmp_path, rel):
    fake, n, out, conns, _ = run_install(tmp_path, rel, [], 'c')
    assert out == 'ok' and conns == 1 and n > 10
    assert C3.state(fake) == A.WHOLE
    assert all(p.lower().startswith('/apps/mcp') for _, p in fake.writes)


@pytest.mark.parametrize('mode', ['before', 'after'])
def test_install_drop_at_every_step(tmp_path, rel, mode):
    ref, total, _, _, _ = run_install(tmp_path, rel, [], 'r')
    ref_tree = ref.disk.tree()
    ok = failed = 0
    for k in range(1, total + 1):
        fake, n, out, conns, logs = run_install(tmp_path, rel, [(k, mode)], 'd%s%d' % (mode[0], k))
        # nothing outside /apps/MCP, not a single write outside the admission rules went through
        assert all(p.lower().startswith('/apps/mcp') for _, p in fake.writes), (k, fake.writes)
        assert fake.refused == [], (k, fake.refused)
        assert conns >= 2, k                                   # there was a drop and the link was restored
        if out == 'ok':
            ok += 1
            assert C3.state(fake) == A.WHOLE and fake.disk.tree() == ref_tree, k
        else:
            failed += 1
            assert 'on the device' in out, (k, out)              # the installer names what has already been done
            assert PW.decode() not in out
    assert ok + failed == total and ok > 0


def run_update(tmp_path, drops, stamp, operator=None):
    clock = F1.Clock()
    st = F1.MemStorage({M.LOADER: OLD})
    fake = F1.FakeLoader(st, clock, operator or F1.Operator('confirm'))
    r = FM.WifiRelay(fake, PW, sleep=clock.sleep, tcp_drops=drops).start()
    link = wifi(r, sleep=lambda dt: None, now=clock)
    logs = []
    ctx = I1.Ctx(link, str(tmp_path / ('rb' + stamp)), log=logs.append, sleep=r.sleep, now=clock, stamp=stamp)
    try:
        res = I1.update(ctx, NEW, expect_version='2.0.0-new')
        out = res['result']
    except (I1.Failed, I1.Refused, I1.Declined) as e:
        out = '%s: %s' % (type(e).__name__, e)
    n, conns = r.n, r.connections
    link.close()
    r.stop()
    return fake, st, n, out, conns


def test_update_clean_over_wifi(tmp_path):
    fake, st, n, out, conns = run_update(tmp_path, [], 'c')
    assert out == 'replaced and verified' and st.data(M.LOADER) == NEW and st.data(M.LOADER_NEW) is None
    assert fake.reboots == 1 and conns >= 2             # after REBOOT — a new connection (the loader restarted)


@pytest.mark.parametrize('mode', ['before', 'after'])
def test_update_drop_at_every_step(tmp_path, mode):
    _, _, total, _, _ = run_update(tmp_path, [], 'r')
    for k in range(1, total + 1):
        fake, st, n, out, conns = run_update(tmp_path, [(k, mode)], 'u%s%d' % (mode[0], k))
        cur = st.data(M.LOADER)
        assert cur in (OLD, NEW), (k, mode, out)            # the loader is intact: the previous or the new one, never a mix and never empty
        if out == 'replaced and verified':
            assert cur == NEW and st.data(M.LOADER_NEW) is None, k
        else:
            assert out.startswith(('Failed', 'Refused', 'Declined')), (k, out)
            assert 'on the device' in out or 'Declined' in out, (k, out)
        if cur == NEW:
            assert fake.reboots <= 1
        assert PW.decode() not in out


# ---------------------------------------------------------------- the ESP module disappeared after a drop: the link was not restored
def run_install_dead(tmp_path, rel, k, mode):
    fake = C3.new_fake()
    clk = Clock()
    r = FM.WifiRelay(fake, PW, sleep=lambda dt: None, tcp_drops=[(k, mode)], die_on_drop=True).start()
    link = wifi(r, sleep=clk.sleep, now=clk)
    ctx = I3.make_ctx(link, AppPolicy('MCP'), str(tmp_path / 'rbd'), log=lambda s: None, sleep=r.sleep, now=clk, stamp='d%d' % k)
    try:
        I3.execute(ctx, I3.plan_install(ctx, I3.load_source(rel, 'MCP'), str(tmp_path / 'rbd')))
        out = 'ok'
    except EXPECTED as e:
        out = '%s: %s' % (type(e).__name__, e)
    link.close()
    r.stop()
    return fake, out


@pytest.mark.parametrize('mode', ['before', 'after'])
def test_install_module_gone_then_resume(tmp_path, rel, mode):
    ref, total, _, _, _ = run_install(tmp_path, rel, [], 'r')
    failed = 0
    for k in range(1, total + 1):
        fake, out = run_install_dead(tmp_path, rel, k, mode)
        assert out != 'ok', k
        failed += 1
        assert all(p.lower().startswith('/apps/mcp') for _, p in fake.writes) and fake.refused == [], k
        assert PW.decode() not in out
        if out.startswith('Refused'):                               # before the first change: nothing on the disk
            assert not fake.writes, (k, out)
        else:
            assert 'on the device' in out, (k, out)                   # after: the result names what has already been done
        # the ESP module came back: a repeated installation on THE SAME disk brings it to the finished state, like a clean one
        clk = Clock()
        r = FM.WifiRelay(fake, PW, sleep=lambda dt: None).start()
        link = wifi(r, sleep=clk.sleep, now=clk)
        ctx = I3.make_ctx(link, AppPolicy('MCP'), str(tmp_path / 'rbe'), log=lambda s: None, sleep=r.sleep, now=clk, stamp='e%d' % k)
        I3.execute(ctx, I3.plan_install(ctx, I3.load_source(rel, 'MCP'), str(tmp_path / 'rbe')))
        link.close()
        r.stop()
        assert C3.state(fake) == A.WHOLE and fake.disk.tree() == ref.disk.tree(), k
    assert failed == total


@pytest.mark.parametrize('mode', ['before', 'after'])
def test_update_module_gone_loader_intact_then_resume(tmp_path, mode):
    _, _, total, _, _ = run_update(tmp_path, [], 'r')
    for k in range(1, total + 1):
        clock = F1.Clock()
        st = F1.MemStorage({M.LOADER: OLD})
        fake = F1.FakeLoader(st, clock, F1.Operator('confirm'))
        r = FM.WifiRelay(fake, PW, sleep=clock.sleep, tcp_drops=[(k, mode)], die_on_drop=True).start()
        link = wifi(r, sleep=clock.sleep, now=clock)
        ctx = I1.Ctx(link, str(tmp_path / 'rbu'), log=lambda s: None, sleep=r.sleep, now=clock, stamp='g%d' % k)
        try:
            I1.update(ctx, NEW, expect_version='2.0.0-new')
            out = 'ok'
        except (I1.Failed, I1.Refused, I1.Declined) as e:
            out = '%s: %s' % (type(e).__name__, e)
        link.close()
        r.stop()
        assert st.data(M.LOADER) in (OLD, NEW), (k, out)
        assert PW.decode() not in out
        if out.startswith('Refused'):                              # refusal before the first change: nothing new on the disk
            assert st.data(M.LOADER) == OLD and st.data(M.LOADER_NEW) is None, (k, out)
        elif out != 'ok':
            assert 'on the device' in out, (k, out)
        # the ESP module came back: the update is completed or reports "already installed"
        clock2 = fake.clock
        r2 = FM.WifiRelay(fake, PW, sleep=clock2.sleep).start()
        link2 = wifi(r2, sleep=clock2.sleep, now=clock2)
        ctx2 = I1.Ctx(link2, str(tmp_path / 'rbu2'), log=lambda s: None, sleep=r2.sleep, now=clock2, stamp='h%d' % k)
        fake.state = 0
        res = I1.update(ctx2, NEW, expect_version='2.0.0-new')
        link2.close()
        r2.stop()
        assert res['result'] in ('replaced and verified', 'already installed') and st.data(M.LOADER) == NEW, (k, res)
