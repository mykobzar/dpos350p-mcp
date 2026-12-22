#!/usr/bin/env python3
"""Processor-program "pins" gate for RADIO — using the base project's tool gate_c1.py WITHOUT modifying it.

    python3 check/gate_radio.py --folder out/RADIO --out FOLDER [--manual REVIEW.txt] [--json FILE]

gate_c1.py (mcpscope/tools/c1/app/check/gate_c1.py) is written for C1TEST: inside main() it does
`import build as B` and rebuilds C1TEST, and porte_run.run() takes the bus from its own app/core folder. Here:
  - the RADIO `build` module (this file) is injected into sys.modules: build() copies the RADIO sources into a temporary folder
    (~/dpos-data/scratch/build/, the base's armtc.build_dir), runs mk.sh there and puts into --out the same as the base's build.py:
    app.bin, app.syms, app.elf, listing.lst, sections.txt, SOURCES.sha256, RADIO/;
  - porte_run.APP -> the RADIO folder: the port E test (pemodel.c, host gcc) runs on a copy of this app's bus core/fpga_bus.c.
Everything else (pincheck on the listing, cross-check against the pins_s0 table, manual review, classes of unreviewed items, result) is the
gate_c1.py code as is. The tools only read files and build a model on the PC: the device, network, ESP and JTAG are not touched."""
import hashlib, os, shutil, subprocess, sys, types

HERE = os.path.dirname(os.path.abspath(__file__))
APP = os.path.dirname(HERE)
BASE = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../../..'))
GATE = os.path.join(BASE, 'mcpscope/tools/c1/app/check')
sys.path.insert(0, GATE)
sys.path.insert(0, os.path.join(BASE, 'tools'))
import armtc  # noqa: E402
import gate_c1  # noqa: E402
import porte_run  # noqa: E402

SRC_DIRS = ('core', 'radio', 'dsp', 'ui', 'fm', 'cal', 'link', 'text', 'dabmode', 'dabmode/third_party/tjpgd')
# cal/skew_cal.c includes dab/c/dab_math.c, dab_fft.c via ../../../dab/c — the same project layout in the temporary folder
DAB_FILES = ('dab_math.c', 'dab_math.h', 'dab_fft.c', 'dab_fft.h', 'dab_cfg.h')
DAB = os.path.join(os.path.dirname(os.path.dirname(APP)), 'dab', 'c')     # radio/dab/c
SRC_FILES = ('mk.sh', 'pack.py')


def sha(b):
    return hashlib.sha256(b).hexdigest()


def sources():
    names = list(SRC_FILES)
    for d in SRC_DIRS:
        names += sorted('%s/%s' % (d, f) for f in os.listdir(os.path.join(APP, d))
                        if not f.endswith('.md') and os.path.isfile(os.path.join(APP, d, f)))
    return names


def build(out, design=None, design_gate=None, test_base=None, gate_stage='full', kind='BASE'):
    if design or design_gate or test_base:
        raise SystemExit('RADIO: there is no FPGA design in the folder (skeleton) — --design/--test-base-build do not apply')
    sums = {}
    with armtc.build_dir('radio') as root:
        d = os.path.join(root, 'common', 'app')           # project layout: <root>/common/app, <root>/dab/c
        for n in sources():
            os.makedirs(os.path.join(d, os.path.dirname(n)), exist_ok=True)
            shutil.copyfile(os.path.join(APP, n), os.path.join(d, n))
            sums[n] = sha(open(os.path.join(APP, n), 'rb').read())
        # R6: DAB path (dab/c, dab/pipe, dab/aac — sources and headers, without build/ and test/) — the same layout
        for sub in ('c', 'pipe', 'aac'):
            srcd = os.path.join(os.path.dirname(DAB), sub)
            for dp, dn, fn in os.walk(srcd):
                dn[:] = [x for x in dn if x not in ('build', 'test', '__pycache__', 'emu')]
                for f in fn:
                    if f.endswith(('.c', '.h')):
                        src = os.path.join(dp, f)
                        rel = os.path.relpath(src, os.path.dirname(DAB))
                        os.makedirs(os.path.join(root, 'dab', os.path.dirname(rel)), exist_ok=True)
                        shutil.copyfile(src, os.path.join(root, 'dab', rel))
                        sums['../../dab/' + rel] = sha(open(src, 'rb').read())
        os.makedirs(os.path.join(root, 'dab', 'c'), exist_ok=True)
        for f in DAB_FILES:
            src = os.path.normpath(os.path.join(DAB, f))
            if os.path.exists(src):
                shutil.copyfile(src, os.path.join(root, 'dab', 'c', f))
                sums['../../dab/c/' + f] = sha(open(src, 'rb').read())
        env = armtc.env()
        env['REPO_ROOT'] = os.path.normpath(os.path.join(APP, '../../..'))   # pack.py: tools/ and mcpscope/ of this repository
        r = subprocess.run(['sh', 'mk.sh'], cwd=d, env=env, capture_output=True, timeout=900)
        if r.returncode:
            raise SystemExit('build failed:\n%s' % (r.stdout + r.stderr).decode(errors='replace')[-3000:])
        os.makedirs(out, exist_ok=True)
        for f in ('app.bin', 'app.syms', 'app.elf', 'listing.lst', 'sections.txt'):
            shutil.copyfile(os.path.join(d, 'out/build', f), os.path.join(out, f))
        shutil.rmtree(os.path.join(out, APP_DIR), ignore_errors=True)
        shutil.copytree(os.path.join(d, 'out', APP_DIR), os.path.join(out, APP_DIR))
    with open(os.path.join(out, 'SOURCES.sha256'), 'w') as f:
        for n in sorted(sums):
            f.write('%s  %s\n' % (sums[n], n))
        f.write('# flags: —\n')                     # no calibration write (RF-5): no CAL_WRITE_MARK line
    return {}


APP_DIR = 'RADIO'
CAL_WRITE_MARK = '# calibration write: yes (Ch-015, PF0…PF5 = SDC0)'


def main():
    me = types.ModuleType('build')
    me.build, me.APP_DIR, me.CAL_WRITE_MARK, me.armtc = build, APP_DIR, CAL_WRITE_MARK, armtc
    sys.modules['build'] = me
    porte_run.APP = APP                            # port E test — on a copy of the RADIO bus (core/fpga_bus.c, .h)
    print('RADIO gate using %s (unmodified), bus for the port E test: %s' % (
        os.path.join(GATE, 'gate_c1.py'), os.path.join(APP, 'core/fpga_bus.c')))
    for f in ('gate_c1.py', 'porte_run.py', 'porte_c1.c'):
        print('   %s  %s' % (sha(open(os.path.join(GATE, f), 'rb').read()), f))
    return gate_c1.main()


if __name__ == '__main__':
    sys.exit(main())
