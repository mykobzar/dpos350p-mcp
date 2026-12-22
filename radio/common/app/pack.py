#!/usr/bin/env python3
"""RADIO: package the mk.sh build into the app folder using the base project's tools by absolute paths, without modifying them:
    tools/mkplugin.py          — v2 header, flag 1 "preempts" (as the base's build.py: pack_app + check)
    mcpscope/tools/l3/appinf.py — APP.INF, parse() check inside build()
APP.INF without design.* — no FPGA design is loaded, the app works with the one already in the chip; without the
RADIO design (type 6, 0xF6NN) the receiver writes nothing and shows NO DESIGN. The RADIO design goes into the folder only with a gate record (R4: no). Text —
Latin only. Files only: sends nothing to the device.

    python3 pack.py --build out/build --out out/RADIO"""
import argparse, hashlib, os, sys

# repository root (tools/, mcpscope/); a rebuild from a temporary copy (check/gate_radio.py) passes it in REPO_ROOT
BASE = os.environ.get('REPO_ROOT') or os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../..'))
sys.path.insert(0, os.path.join(BASE, 'tools'))
sys.path.insert(0, BASE)
import mkplugin  # noqa: E402
from mcpscope.tools.l3 import appinf  # noqa: E402

LOAD = 0x43800000
APP_NAME = 'fnirsi-fm RADIO'                      # name in the firmware header (up to 31 bytes)
INF = dict(name='RADIO', text='FM receiver - needs the RADIO FPGA design (F6xx)', version='0.1.0', firmware='APP.BIN',
           cal='optional', tmp=0)


def sha(b):
    return hashlib.sha256(b).hexdigest()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--build', required=True)
    ap.add_argument('--out', required=True)
    a = ap.parse_args()
    syms = mkplugin.read_syms(os.path.join(a.build, 'app.syms'))
    payload = open(os.path.join(a.build, 'app.bin'), 'rb').read()
    if syms['plugin_init'] != LOAD:
        raise SystemExit('plugin_init = 0x%08x, not 0x%08x (app.ld)' % (syms['plugin_init'], LOAD))
    image = mkplugin.pack_app(payload, syms['plugin_init'] - LOAD, LOAD, APP_NAME, flags=1)
    errs = mkplugin.check(image)
    if errs:
        raise SystemExit('APP.BIN invalid: %s' % errs)
    inf = appinf.build(files={'APP.BIN': image}, **INF)
    os.makedirs(a.out, exist_ok=True)
    open(os.path.join(a.out, 'APP.BIN'), 'wb').write(image)
    open(os.path.join(a.out, 'APP.INF'), 'wb').write(inf)
    lines = ['%s  %s' % (sha(open(os.path.join(a.out, f), 'rb').read()), 'RADIO/' + f) for f in ('APP.INF', 'APP.BIN')]
    for f in ('app.bin', 'app.syms', 'listing.lst', 'sections.txt'):
        lines.append('%s  build/%s' % (sha(open(os.path.join(a.build, f), 'rb').read()), f))
    open(os.path.join(os.path.dirname(os.path.abspath(a.out)), 'SHA256SUMS'), 'w').write('\n'.join(lines) + '\n')
    print('APP.BIN %d bytes (header + %d), APP.INF %d bytes' % (len(image), len(payload), len(inf)))
    print(inf.decode('ascii'), end='')
    print('\n'.join(lines))
    return 0


if __name__ == '__main__':
    sys.exit(main())
