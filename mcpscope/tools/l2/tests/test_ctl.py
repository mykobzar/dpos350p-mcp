"""L2-V: esp_ctl — state, network, restart; the password never gets into the journal, the output or exceptions; it is wiped on the PC."""
import os

import pytest

from mcpscope.tools.l1 import link as L
from mcpscope.tools.l2 import esp_ctl as EC
from mcpscope.tools.l2 import esp_lib as EL
from mcpscope.tools.l2 import esp_proto as P
from mcpscope.tools.l2 import fake_loader as FL
from mcpscope.tools.l2.tests.common import PW


class Rig:
    def __init__(self, tmp_path, **kw):
        self.tmp = tmp_path
        os.makedirs(tmp_path, exist_ok=True)
        self.ld = FL.FakeLoaderL2(**kw)
        self.out, self.err = [], []
        self.pwfile = str(tmp_path / 'pw')
        with open(self.pwfile, 'w') as f:
            f.write(PW + '\n')
        os.chmod(self.pwfile, 0o600)
        self.getpass_calls = []

    def run(self, *args, env=True, go=True, getpass_pw=None, rb=True, **kw):
        a = list(args)
        if rb:
            a += ['--rollback-dir', str(self.tmp / 'rb')]
        if go:
            a.append('--go')
        if env:
            os.environ['DPOS_ROLLOUT_OK'] = '1'
        else:
            os.environ.pop('DPOS_ROLLOUT_OK', None)

        def gp(prompt):
            self.getpass_calls.append(prompt)
            return getpass_pw
        try:
            return EC.main(a, link_factory=lambda: self.ld, out=self.out.append, err=self.err.append, sleep=self.ld.advance,
                           now=lambda: self.ld.t, getpass_fn=gp, **kw)
        finally:
            os.environ.pop('DPOS_ROLLOUT_OK', None)

    def text(self):
        t = '\n'.join(self.out + self.err)
        rb = self.tmp / 'rb'
        for jf in rb.glob('*.log') if rb.exists() else []:
            t += '\n' + jf.read_text()
        return t


def test_state_and_fw_stat_read_only(tmp_path):
    r = Rig(tmp_path)
    assert r.run('state', go=False, rb=False) == 0
    t = r.text()
    assert 'version 0.14.2' in t and 'button key: not pressed' in t and 'lines: levels' in t and 'home not set' in t
    assert r.run('fw-stat', go=False, rb=False) == 0 and 'no request' in r.text()
    assert r.ld.writes == [] and {c for c, _, _ in r.ld.cmd_log} <= {P.ESP_STATE, P.ESP_FW_STAT}


def test_state_shows_missing_blocks(tmp_path):
    r = Rig(tmp_path)
    orig = r.ld._synth
    r.ld._synth = lambda typ, seq: bytes(256) if typ == 5 else orig(typ, seq)
    assert r.run('state', go=False, rb=False) == 0 and 'NOT received from the ESP module: lines' in r.text()


def test_state_refusals(tmp_path):
    r = Rig(tmp_path, esp=False)
    assert r.run('state', go=False, rb=False) == 1 and 'bit 19' in r.text() and r.ld.frames == []
    r = Rig(tmp_path / 'f', factory=True)
    assert r.run('state', go=False, rb=False) == 1 and P.DETAIL[1] in r.text()
    r = Rig(tmp_path / 'b')
    r.ld.mod.run['broken'] = True
    assert r.run('state', go=False, rb=False) == 1 and P.DETAIL[16] in r.text()


@pytest.mark.parametrize('cmd,extra', [('net-set', ['--ssid', 'HomeNet']), ('ap-pass', []), ('net-forget', []), ('restart', []), ('app-delete', ['--name', 'MCP'])])
def test_actions_dry_run_and_env(tmp_path, cmd, extra):
    r = Rig(tmp_path)
    r.run(cmd, *extra, go=False)
    assert r.ld.n == 0 and r.getpass_calls == []                       # without --go: the device was not accessed, the password was not asked
    r2 = Rig(tmp_path / 'e')
    assert r2.run(cmd, *extra, env=False, getpass_pw=PW) == 4 and r2.ld.n == 0 and r2.getpass_calls == []
    r3 = Rig(tmp_path / 'p')
    assert r3.run(cmd, *extra, '--usb-port', 'wifi', getpass_pw=PW) == 1 and r3.ld.n == 0


def test_arg_errors(tmp_path):
    r = Rig(tmp_path)
    assert r.run('net-set') == 4 and r.ld.n == 0                          # no --ssid
    assert r.run('app-delete') == 4
    assert r.run('net-forget', rb=False) == 4                            # no --rollback-dir
    assert r.run('state', '--pass', 'x', go=False, rb=False) == 4         # there is no such option for a password on the command line
    assert r.run('nonsense', go=False) == 4


def test_net_set_from_file_no_leak(tmp_path, capsys):
    r = Rig(tmp_path)
    packed = []
    orig = P.pack_net_set
    P.pack_net_set = lambda *a: packed.append(orig(*a)) or packed[-1]
    try:
        assert r.run('net-set', '--ssid', 'HomeNet', '--pass-file', r.pwfile) == 0
    finally:
        P.pack_net_set = orig
    assert PW.encode() in r.ld.seen_passwords                            # reached the ESP module
    t = r.text() + capsys.readouterr().out + capsys.readouterr().err
    assert PW not in t and 'HomeNet' in t
    assert packed and all(b == bytearray(len(b)) for b in packed), 'PC copies of the password were not wiped'
    jl = [p.read_text() for p in (tmp_path / 'rb').glob('*net-set-journal.log')]
    assert jl and PW not in jl[0] and 'HomeNet' not in jl[0] and 'name length 7' in jl[0]
    assert r.getpass_calls == []
    assert r.ld.mod.upd.cfg_json().count('HomeNet') == 1


def test_net_set_keyboard_and_ap_pass(tmp_path):
    r = Rig(tmp_path)
    assert r.run('net-set', '--ssid', 'Open Net', getpass_pw='') == 0         # open network: the password is empty
    assert r.getpass_calls == ['Network password: ']
    assert r.run('ap-pass', getpass_pw=PW) == 0 and r.getpass_calls[-1] == 'Own access point password: ' and PW not in r.text()
    assert r.ld.mod.upd.cfg_json().count('"ap_pass_set":true') == 1


@pytest.mark.parametrize('cmd,pw,ssid', [('net-set', 'short', 'Home'), ('net-set', PW, 'x' * 33), ('ap-pass', 'tiny', None), ('net-set', 'bad\x01pass99', 'Home')])
def test_bad_password_or_name_refused_on_pc(tmp_path, cmd, pw, ssid):
    r = Rig(tmp_path)
    extra = ['--ssid', ssid] if ssid else []
    assert r.run(cmd, *extra, getpass_pw=pw) == 1
    assert r.ld.n == 0 and pw not in r.text()


def test_missing_pass_file(tmp_path):
    r = Rig(tmp_path)
    assert r.run('net-set', '--ssid', 'H', '--pass-file', str(tmp_path / 'nope')) == 1 and r.ld.n == 0


def test_net_set_lost_reply_is_exit2_not_retried(tmp_path):
    r = Rig(tmp_path)
    r.ld.drops = [(2, 'after')]                                         # 1 GET_INFO, 2 — ESP_NET_SET
    rc = r.run('net-set', '--ssid', 'HomeNet', '--pass-file', r.pwfile)
    assert rc == 2 and 'OUTCOME NOT VERIFIED' in r.text() and PW not in r.text()
    assert sum(1 for c in r.ld.cmd_log if c[0] == P.ESP_NET_SET) == 1


def test_net_set_detail23_and_busy_texts(tmp_path):
    r = Rig(tmp_path)
    r.ld.mod.upd.set('flash_ok_nvs', 1)
    assert r.run('net-set', '--ssid', 'HomeNet', '--pass-file', r.pwfile) == 1 and P.DETAIL[23] in r.text() and PW not in r.text()
    r2 = Rig(tmp_path / 'u')
    e = EL.Esp(r2.ld, L.get_info(r2.ld))
    e.fw_begin(1000, 5, False, '')
    assert r2.run('net-forget') == 1 and 'BUSY_UPDATE' in r2.text()


def test_forget_and_restart(tmp_path):
    r = Rig(tmp_path)
    assert r.run('net-set', '--ssid', 'HomeNet', '--pass-file', r.pwfile) == 0
    assert r.run('net-forget') == 0 and 'forgotten' in r.text()
    assert r.run('restart') == 1
    assert P.DETAIL[21] in r.text() and '0.14.3' in P.DETAIL[21]
    assert 'does not support restart' in r.text()
    r.ld.restart_ok = True
    assert r.run('restart') == 0 and r.ld.restarted == 1 and 'no earlier than in 0.5 s' in r.text()


def test_no_extra_commands_through_ctl(tmp_path):
    r = Rig(tmp_path)
    r.run('net-set', '--ssid', 'H1', '--pass-file', r.pwfile)
    r.run('net-forget')
    r.run('restart')
    r.run('state', go=False, rb=False)
    assert {c for c, _, _ in r.ld.cmd_log} <= set(EL.CTL_CMDS)
    assert not any(w[0] in ('write', 'delete', 'rename', 'mkdir') for w in r.ld.writes)


def test_unexpected_error_is_code2(tmp_path):
    r = Rig(tmp_path)
    r.ld._net_forget = lambda: (_ for _ in ()).throw(KeyError('x'))
    assert r.run('net-forget') == 2 and 'UNEXPECTED' in r.text()


def test_fw_cancel_drops_waiting_image(tmp_path):
    """L2-S merge (review "update"): a drop on APPLY left the image READY (src = 1) without a timeout — `fw-cancel` discards it;
    without --go — only the list; the command is in the CTL_CMDS list."""
    r = Rig(tmp_path)
    e = EL.Esp(r.ld, L.get_info(r.ld))
    from mcpscope.tools.m0 import fake_module as FM
    import zlib
    img = FM.make_image('0.14.3', size=20000)
    e.send_image(img, zlib.crc32(img) & 0xffffffff, '0.14.3')
    assert e.fw_stat()['dsu']['state'] == P.M_READY
    assert r.run('fw-cancel', go=False) == 0 and 'ESP_FW_CANCEL' in r.text()
    assert e.fw_stat()['dsu']['state'] == P.M_READY
    assert r.run('fw-cancel') == 0 and 'image discarded' in r.text()
    assert e.fw_stat()['dsu']['state'] == P.M_IDLE
    assert P.ESP_FW_CANCEL in EL.CTL_CMDS and r.run('fw-cancel') == 0     # repeatable
