#!/usr/bin/env python3
"""C1-V: first load of a new FPGA design build onto the device (steps 1–4 of the first-load procedure). Order and codes — `scenario.py`.

  DPOS_WIFI_PASS=… python3 -m mcpscope.tools.c1.firstload.firstload FILE.bin --gate GATE_RECORD.json --app FOLDER --kind KIND
        [--host dpos-esp] [--json RESULT.json]

Before running on the device — consent to the first load and to key presses: the scenario holds the key pressed
for the duration of the load and, on a failure after the load has started, presses the key for 400 ms to power the device off.
Device: on, in the loader menu, ESP module 0.15.0 on the network, battery ≥ 50 %. Password — only `DPOS_WIFI_PASS` (set and empty — a module
0.16.0+ that is set up without a password; not set — refused before contacting the module).
TRIAL builds (F0, tool tests) are not fit for the device: they have no gate record — the scenario refuses at step 0."""
import argparse
import json
import os
import sys

_ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..', '..'))
for _p in (_ROOT, os.path.join(_ROOT, 'host')):
    if _p not in sys.path:
        sys.path.insert(0, _p)

from mcpscope.tools.c1.firstload import gate as G          # noqa: E402
from mcpscope.tools.c1.firstload import module as M        # noqa: E402
from mcpscope.tools.c1.firstload import scenario as SC     # noqa: E402
from mcpscope.tools.m0 import modhttp as MH                # noqa: E402


def main(argv=None, env=None, module_factory=None, loader_factory=None, sleep=None, now=None, out=print):
    env = os.environ if env is None else env
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('design')
    ap.add_argument('--gate', required=True)
    ap.add_argument('--app', required=True)
    ap.add_argument('--kind', required=True)
    ap.add_argument('--host', default=env.get('DPOS_ESP_HOST', 'dpos-esp'))
    ap.add_argument('--json')
    a = ap.parse_args(argv)
    try:
        data = open(a.design, 'rb').read()
    except OSError as e:
        out('ERROR: FPGA design file not read: %s' % e)
        return SC.E_INPUT
    try:
        doc = G.load(a.gate)
    except G.GateError as e:
        out('[refused] %s — before contacting the module' % e)
        return SC.E_GATE
    pw = MH.env_password(env)                     # '' — set and empty: the module is set up without a password

    def need_pw():
        if pw is None:
            raise SC.Refuse(SC.E_GATE, '%s — before contacting the module' % MH.NO_PASS_HINT)

    if module_factory is None:
        def module_factory():
            need_pw()
            return M.Module(a.host, pw)
    if loader_factory is None:
        def loader_factory():
            need_pw()
            from mcpscope.tools.l4 import wifi_link as W
            return W.open_link('wifi:%s' % a.host, bytearray(pw.encode('utf-8')))
    kw = dict(sleep=sleep) if sleep else {}
    if now:
        kw['now'] = now
    fl = SC.FirstLoad(data, os.path.basename(a.design), doc, a.app, a.kind, module_factory, loader_factory, log=out, **kw)
    if pw is None:                                # the password is checked before the first connection: after the gate record, before step 1
        try:
            fl.check_gate()
            need_pw()
        except SC.Refuse as r:
            out('[refused] %s' % r.text)
            return r.code
    code = fl.run()
    if a.json:
        with open(a.json, 'w') as f:
            json.dump(dict(code=code, steps=fl.result['steps'], snapshot=fl.result.get('snapshot')), f, ensure_ascii=False, indent=1)
    out('code: %d' % code)
    return code


if __name__ == '__main__':
    sys.exit(main())
