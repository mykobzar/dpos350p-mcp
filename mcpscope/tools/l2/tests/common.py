"""L2-V: shared test fixtures — image and gate record, fake loader and ESP module, running the installer with virtual time."""
import hashlib
import json
import os

from mcpscope.tools.l2 import esp_installer as EI
from mcpscope.tools.l2 import fake_loader as FL
from mcpscope.tools.m0 import fake_module as FM

PW = 'wifi-secret-Zq7!x'


def write_image(path, version='0.14.3', size=20000, **kw):
    data = FM.make_image(version, size=size, **kw)
    with open(path, 'wb') as f:
        f.write(data)
    return data


def write_gate(path, data, **over):
    e = {'file': 'dposesp.bin', 'sha256': hashlib.sha256(data).hexdigest(), 'pins_gate': 'pass', 'discrepancies': 0, 'report': 'test'}
    e.update(over)
    e = {k: v for k, v in e.items() if v is not None}
    with open(path, 'w') as f:
        json.dump({'gate': 'pins', 'entries': [e]}, f)


class Rig:
    """Fake loader with an ESP module + running the main of the ESP module firmware installer. Time — one (`loader.t`)."""

    def __init__(self, tmp_path, version='0.14.3', old='0.14.2', operator=None, loader_kw=None, mod_kw=None, img_kw=None, gate_over=None, size=20000):
        self.tmp = tmp_path
        os.makedirs(tmp_path, exist_ok=True)
        self.mod = FL.make_module(old, **(mod_kw or {}))
        self.loader = FL.FakeLoaderL2(module=self.mod, operator=operator or FL.Operator('confirm'), **(loader_kw or {}))
        self.img_path = str(tmp_path / 'dposesp.bin')
        self.data = write_image(self.img_path, version, size=size, **(img_kw or {}))
        self.gate_path = str(tmp_path / 'gate.json')
        write_gate(self.gate_path, self.data, **(gate_over or {}))
        self.out, self.err = [], []
        self.factory_calls = 0

    def argv(self, *extra, go=True):
        a = ['--image', self.img_path, '--gate-record', self.gate_path, '--rollback-dir', str(self.tmp / 'rb')]
        if go:
            a.append('--go')
        return a + list(extra)

    def run(self, *extra, go=True, env_ok=True, **kw):
        def link_factory():
            self.factory_calls += 1
            return self.loader
        if env_ok:
            os.environ['DPOS_ROLLOUT_OK'] = '1'
        else:
            os.environ.pop('DPOS_ROLLOUT_OK', None)
        try:
            return EI.main(self.argv(*extra, go=go), link_factory=link_factory, out=self.out.append, err=self.err.append,
                           sleep=self.loader.advance, now=lambda: self.loader.t, **kw)
        finally:
            os.environ.pop('DPOS_ROLLOUT_OK', None)

    def text(self):
        t = '\n'.join(self.out + self.err)
        rb = self.tmp / 'rb'
        for jf in rb.glob('*.log') if rb.exists() else []:
            t += '\n' + jf.read_text()
        return t

    def settle(self):
        self.loader.advance(700)
        return self.mod
