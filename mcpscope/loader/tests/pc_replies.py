"""Every reply for the PC over one long command sequence (questions, refusals, the held key), as JSON: test_pc_replies_260.py runs it on
loader 2.6.0 and on the working copy and compares. Only what both have is used; the screen is touched by the models' own OK_XY / NO_XY."""
import json
import os
import sys
import tempfile

LDR = os.environ['LDR_DIR']
sys.path[:0] = [os.path.join(LDR, 'tests'), os.path.join(LDR, 'host'), os.path.join(LDR, 'host', 'l4b')]
import conftest as C  # noqa: E402
import test_l2b as B  # noqa: E402
import test_l4b_key as Y  # noqa: E402

M, K, A = C.M, Y.K, Y.A
LOG = []


def rec(name, r):
    LOG.append([name, r.hex() if isinstance(r, bytes) else [x.hex() if isinstance(x, bytes) else x for x in r] if isinstance(r, tuple) else r])


def polls(v, name):
    rec(name + ' upd', v.cmd(M.C_LOADER_UPDATE_STAT))
    rec(name + ' del', v.cmd(M.C_APP_DELETE_STAT))
    rec(name + ' esp', v.d.fw_block(v.now))
    rec(name + ' files', repr([(p, v.d.listdir(p)) for p in ('/', '/apps', '/apps/MCP', '/apps/MCP/CAL')]).encode())


def device(image):
    d = M.LdrDisk()
    d.load_image(image)
    assert d.mount() == 0
    d.reset()
    d.set_batt(7)
    d.set_self(0x02000000, 'mcpscope-ldr1')
    v = C.Dev(d)
    d.set_now(v.now)
    return B.q._get_wrapped_function()(v)


ANSWERS = dict(
    hold=lambda v: B.confirm(v), cancel=lambda v: B.decline(v), silent=lambda v: v.run(62000, step=100),
    short=lambda v: (B.show(v), v.run(1500, 1, M.OK_XY), v.run(48)),
    early=lambda v: (v.run(400), v.run(3000, 1, M.OK_XY), v.run(48)),
    outside=lambda v: (B.show(v), v.run(3000, 1, M.OUTSIDE_XY), v.run(48)),
    battery=lambda v: (B.show(v), v.d.set_batt(3), v.run(2100, 1, M.OK_XY), v.run(100)))


def ask(v, kind):
    if kind == 'upd':
        for r in v.write_file(M.LDR_NEW, M.make_image(30000, seed=2)):
            rec('write', r)
        return v.update()
    if kind == 'esp':
        return B.ask_esp(v)
    return B.ask_del(v, *{'del': (), 'cal': ('/apps/MCP/CAL/' + B.CAL2, False), 'cals': ('/apps/MCP/CAL', True)}[kind])


def questions(image):
    for kind in ('upd', 'esp', 'del', 'cal', 'cals'):
        for how, act in ANSWERS.items():
            v = device(image)
            name = kind + ' ' + how
            for b in (0xFF, 2):
                v.d.set_batt(b)
                rec('%s battery %d' % (name, b), ask(v, kind))
            v.d.set_batt(7)
            rec(name, ask(v, kind))
            v.run(32)
            for k2 in ('upd', 'esp', 'del'):                       # a second request, a write and an app start during the question
                rec(name + ' second ' + k2, ask(v, k2))
            rec(name + ' mkdir', v.cmd(M.C_MKDIR, B.P('/apps/Q')))
            polls(v, name + ' asked')
            act(v)
            polls(v, name + ' answered')
            rec(name + ' again', ask(v, kind))
            v.run(61000, step=100)
            rec(name + ' later', ask(v, kind))
            polls(v, name + ' end')


def key_polls(k, name):
    rec(name + ' status', [k.status_detail(), k.list_status(), k.msg()])
    rec(name + ' state', k.acmd(K.C_ESP_STATE))
    rec(name + ' list', k.acmd(A.C_APP_LIST))
    rec(name + ' key', [k.key()[f] for f in ('on', 'origin', 'q', 'off_res')])


def held_key():
    for mode in (A.E_FAIL_KEY, A.E_FAIL_KEY_NOSTOCK):
        for module in (0, 1):
            for touch in (0, 1):
                name = 'key %d %d %d' % (mode, module, touch)
                k = Y.k._get_wrapped_function()()
                k.mod_cfg(K.M_V0150, module)
                (Y.menu_fail if touch else Y.pc_fail)(k, mode)
                Y.run(k, 1100)
                key_polls(k, name)
                k.esp(A.E_OK)
                rec(name + ' standard', Y.start(k, 'NONE'))
                if touch:
                    rec(name + ' start', Y.start(k))
                    Y.run(k, 1900, 1, Y.OK_XY)                     # a short hold does nothing
                    Y.run(k, 48)
                    key_polls(k, name + ' short')
                rec(name + ' release', Y.key_release(k))
                Y.run(k, 1100)
                key_polls(k, name + ' after')
                rec(name + ' start', Y.start(k))
                rec(name + ' pending', k.run_pending())
                key_polls(k, name + ' end')


def refusals():
    """Every outcome of a start from the PC (host/l3a scenarios of the module)."""
    for mode in range(13):
        for batt in (7, 4, 1, 0xFF):
            k = Y.k._get_wrapped_function()()
            k.set_batt(batt)
            k.esp(mode)
            name = 'start %d %d' % (mode, batt)
            rec(name, Y.start(k))
            rec(name + ' pending', k.run_pending())
            key_polls(k, name)
    k = Y.k._get_wrapped_function()()
    k.put('/apps/MCP/APP.BIN', Y.FW[:-4] + b'\0\0\0\0')
    for f, kind in (('MCP', ''), ('MCP', 'NOPE'), ('NONE', ''), ('MCP', 'FAST')):
        rec('start %s %s' % (f, kind), Y.start(k, f, kind))
        rec('pending', k.run_pending())
        key_polls(k, f + kind)


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(dir=os.environ['LDR_BUILD']) as t:
        d = M.LdrDisk()
        C.SC.make_disk(d, C.SC.CLEAN)
        img = os.path.join(t, 'base.img')
        with open(img, 'wb') as f:
            f.write(d.raw(0, d.sectors()))
        questions(img)
    held_key()
    refusals()
    json.dump(LOG, sys.stdout)
