"""Common test fixtures of M0-V: fake module and loader, gate record, installer run."""
import json
import os

from mcpscope.tools.l3 import fake_loader as FK
from mcpscope.tools.m0 import fake_module as FM
from mcpscope.tools.m0 import installer as I
from mcpscope.tools.m0 import modhttp as MH

PW = 'pw-secret-Zq7'
OLD_ELF = 'aa' * 32


def write_image(path, version='0.14.0', **kw):
    data = FM.make_image(version, **kw)
    with open(path, 'wb') as f:
        f.write(data)
    return data


def write_gate(path, data, **over):
    import hashlib
    e = {'file': 'dposesp.bin', 'sha256': hashlib.sha256(data).hexdigest(), 'pins_gate': 'pass', 'discrepancies': 0,
         'report': 'test', 'exception_model_test': True}
    e.update(over)
    e = {k: v for k, v in e.items() if v is not None}
    with open(path, 'w') as f:
        json.dump({'gate': 'pins', 'entries': [e]}, f)


class Rig:
    """Fake module (HTTP on 127.0.0.1) + fake loader + run of the installer main with virtual time."""

    def __init__(self, tmp_path, version='0.14.0', run_version='0.13.11', m0_running=False, battery=8, faults=(), loader_kw=None,
                 gate_over=None, img_kw=None):
        self.tmp = tmp_path
        os.makedirs(tmp_path, exist_ok=True)
        self.mod = FM.FakeModule(version=run_version, elf=OLD_ELF, password=PW, m0=m0_running, faults=faults).start()
        self.loader = FK.FakeLoader(FK.Disk(), battery=battery, **dict({'build': 'mcpscope-ldr3'}, **(loader_kw or {})))
        self.img_path = str(tmp_path / 'dposesp.bin')
        self.data = write_image(self.img_path, version, **(img_kw or {}))
        self.gate_path = str(tmp_path / 'gate.json')
        write_gate(self.gate_path, self.data, **(gate_over or {}))
        self.pwfile = str(tmp_path / 'pw')
        with open(self.pwfile, 'w') as f:
            f.write(PW + '\n')
        os.chmod(self.pwfile, 0o600)
        self.factory_calls = []
        self.out, self.err = [], []

    def stop(self):
        self.mod.stop()

    def argv(self, *extra, target='m0', go=True, pass_file=True):
        a = ['--image', self.img_path, '--gate-record', self.gate_path, '--host', '127.0.0.1', '--rollback-dir', str(self.tmp / 'rb'),
             '--target', target] + (['--pass-file', self.pwfile] if pass_file else [])
        if go:
            a.append('--go')
        return a + list(extra)

    def run(self, *extra, target='m0', go=True, env_ok=True, pass_file=True, **kw):
        def link_factory():
            self.factory_calls.append('usb')
            return self.loader

        def client_factory(host, pw, port):
            self.factory_calls.append('http')
            return MH.Client('127.0.0.1', pw, self.mod.port, timeout=3.0)
        if env_ok:
            os.environ['DPOS_ROLLOUT_OK'] = '1'
        else:
            os.environ.pop('DPOS_ROLLOUT_OK', None)
        try:
            rc = I.main(self.argv(*extra, target=target, go=go, pass_file=pass_file), link_factory=link_factory, client_factory=client_factory,
                        out=self.out.append, err=self.err.append, sleep=self.mod.advance, now=lambda: self.mod.t, **kw)
        finally:
            os.environ.pop('DPOS_ROLLOUT_OK', None)
        return rc

    def text(self):
        t = '\n'.join(self.out + self.err)
        for jf in (self.tmp / 'rb').glob('*.log') if (self.tmp / 'rb').exists() else []:
            t += '\n' + jf.read_text()
        return t

    def settle(self):
        """Give the module time (self-rollback) and return the final state."""
        self.mod.advance(700)
        return self.mod
