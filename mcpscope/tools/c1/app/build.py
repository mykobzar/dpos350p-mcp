#!/usr/bin/env python3
"""Build of the C1 test app from scratch right here (toolchain 14.2.rel1 by absolute path, tools/armtc.py) and packaging.

    python3 build.py --out FOLDER [--design FPGA_DESIGN_FILE --design-gate GATE_RECORD.json] [--icon ICON_FILE]

Each run: a new temporary folder ~/dpos-data/scratch/build/c1-<time>-<pid>-…, into it — mk.sh, core/, ff/, apps/c1test/
(without the files listed in SKIP), build with mk.sh (flags of fw/mk.sh), listing for the gate as in loader/check/gate.py
(`objdump -d -j .text` + `objdump -D -j .data`), section table (`objdump -h`); the result goes to --out; the temporary folder
is ALWAYS removed (also on failure).
Then tools/mkplugin.py
app (header v2, flag 1 "preempts") → APP.BIN; APP.INF — mcpscope/tools/l3/appinf.build (no FPGA designs — start without
loading an FPGA design, per the loader spec); the C1TEST/ folder = install set for `tools/l3/installer.py install --name C1TEST --src`.
In --out: app.bin, app.syms, app.elf, listing.lst, sections.txt, SOURCES.sha256 (what was built), C1TEST/, SHA256SUMS.

F1 (task F1-B): --design and --design-gate — the BASE FPGA design (kind 1). The build number is taken from the "pins" gate
record of this FPGA design (mcpscope/tools/c1/firstload/gate.py: a record of kind "fpga" with the file sum, pass, 0 mismatches
for both the author check and the independent re-check, USERCODE) and goes into the build as the -DC1_BASE_BUILD flag (c1_family.h: family line);
the FPGA design file is put into the folder as FPGA/<USERCODE, 8 digits>.FPG (FPGA design file name), APP.INF gets
design.BASE and design_default=BASE (the loader loads it at start). Without a gate record with this sum — failure before
the build. Without --design — as in C1: the family list is empty, no FPGA designs in the folder.
--test-base-build 0xNNNN — only for the gate and review (code with a non-empty family list without an FPGA design file):
the family line is present, there are no FPGA designs in the folder; such a folder does not go to the device (APP.INF has
no FPGA design kind — and nothing to start it with).
--icon FILE — the menu icon (48 x 48 RGB565, low byte first, no header, 4608 bytes; tools/icons/mkicons.py c1test.565) goes into
the folder as ICON.565, APP.INF gets icon=ICON.565 and sum.ICON.565 (loader: ldr_apps.c ap_check_icon). It changes only the
folder, not APP.BIN."""
import argparse, hashlib, io, os, shutil, subprocess, sys, tarfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '../../../..'))
sys.path.insert(0, os.path.join(REPO, 'tools'))
sys.path.insert(0, REPO)
import armtc  # noqa: E402
import mkplugin  # noqa: E402
from mcpscope.tools.l3 import appinf  # noqa: E402

APP_DIR = 'C1TEST'
APP_NAME = 'mcpscope C1 test'            # name in the firmware header (up to 31 bytes)
INF = dict(name='mcpscope C1 test app', text='C1/F1 test: FPGA ID, regs, ADC clock, counter, USB, Wi-Fi',
           version='0.2.0', firmware='APP.BIN', cal='optional', tmp=0)
FF_FILES = ('ff.c', 'ff.h', 'diskio.h', 'ffunicode.c')   # FatFs R0.16 + the author's patches (ff/SOURCE.md; F1.4-Z)
CAL_WRITE_MARK = '# calibration write: yes (Ch-015, PF0…PF5 = SDC0)'   # SOURCES.sha256 line; gate_c1 --cal-write requires it
# The same line as written by builds made before the messages were translated (stored reference builds keep it; written
# as escapes so that the source stays English-only). gate_c1 accepts either form.
CAL_WRITE_MARK_OLD = '# \u0437\u0430\u043f\u0438\u0441\u044c \u043a\u0430\u043b\u0438\u0431\u0440\u043e\u0432\u043a\u0438: \u0434\u0430 (\u0427-015, PF0\u2026PF5 = SDC0)'
DESIGN_KIND = 'BASE'                     # register 0x0031 = 1 "BASE"; kind name in APP.INF (design.<KIND>)
ICON_NAME = 'ICON.565'                  # icon file name in the folder (as RADIO)
ICON_SIZE = 48 * 48 * 2                  # = APP_ICON_BYTES (mcpscope/loader/src/ldr_apps.h)
DESIGN_KINDS = ('BASE', 'FAST')         # F2-D: --design-kind FAST — the FAST FPGA design (0x0031 = 2) with the same family line (APP.INF design.FAST)


def design_from_gate(path, gate_path, stage='full'):
    """→ (FPGA design bytes, 16-bit build number, 32-bit USERCODE, file name in the folder) from the "pins" gate record.
    stage='author' (F1-S, --design-gate-author) — the FPGA design author's record before review ("pass-author"): the folder is
    the same (only USERCODE is taken from the record), but it goes to the device only after a "pass" record with review and a
    rebuild with it (the sum is the same)."""
    from mcpscope.tools.c1.firstload import gate as G
    data = open(path, 'rb').read()
    e = G.check(G.load(gate_path), sha(data), stage=stage)
    uc = int(e['usercode'], 16)
    b16 = uc & 0xFFFF if uc & 0xFFFF else ((uc >> 24) | ((uc >> 8) & 0xFF00))   # as uc16() in fpga_cmds.c
    if not b16:
        raise SystemExit('USERCODE %s: build number 0 is not allowed' % e['usercode'])
    return data, b16, uc, 'FPGA/%08X.FPG' % uc


def sha(b):
    return hashlib.sha256(b).hexdigest()


def skip_list():
    return [ln.strip() for ln in open(os.path.join(HERE, 'SKIP')) if ln.strip() and not ln.startswith('#')]


def source_tar():
    skip = set(skip_list())
    buf = io.BytesIO()
    sums = {}
    with tarfile.open(fileobj=buf, mode='w', format=tarfile.USTAR_FORMAT) as t:
        names = ['mk.sh'] + sorted('core/' + f for f in os.listdir(os.path.join(HERE, 'core'))) + \
            ['ff/' + f for f in FF_FILES] + \
            sorted('apps/c1test/' + f for f in os.listdir(os.path.join(HERE, 'apps/c1test')))
        for n in names:
            if n in skip or not os.path.isfile(os.path.join(HERE, n)):
                continue
            data = open(os.path.join(HERE, n), 'rb').read()
            sums[n] = sha(data)
            ti = tarfile.TarInfo(n)
            ti.size, ti.mtime, ti.mode, ti.uid, ti.gid, ti.uname, ti.gname = len(data), 0, 0o644, 0, 0, '', ''
            t.addfile(ti, io.BytesIO(data))
    return buf.getvalue(), sums


def build(out, design=None, design_gate=None, test_base=None, gate_stage='full', kind=DESIGN_KIND, icon=None):
    if kind not in DESIGN_KINDS:
        raise SystemExit('FPGA design kind %r: only %s' % (kind, ', '.join(DESIGN_KINDS)))
    icon_data = open(icon, 'rb').read() if icon else None
    if icon_data is not None and len(icon_data) != ICON_SIZE:
        raise SystemExit('icon %s: %d bytes, must be %d (48 x 48 RGB565)' % (icon, len(icon_data), ICON_SIZE))
    dsg = design_from_gate(design, design_gate, gate_stage) if design else None
    if dsg and test_base:
        raise SystemExit('--design and --test-base-build — not together')
    extra = '-DC1_BASE_BUILD=0x%04X' % (dsg[1] if dsg else test_base) if (dsg or test_base) else ''
    tar, sums = source_tar()
    sh = ('sh mk.sh c1test "{ex}" >build.log 2>&1 || {{ cat build.log >&2; exit 1; }}; cd build/c1test; '
          '({tc}objdump -d -j .text app.elf; {tc}objdump -D -j .data app.elf) > listing.lst; {tc}objdump -h app.elf > sections.txt'
          ).format(tc=armtc.TC, ex=extra)
    with armtc.build_dir('c1') as d:
        with tarfile.open(fileobj=io.BytesIO(tar)) as t:
            t.extractall(d, filter='data')
        r = subprocess.run(['sh', '-ec', sh], cwd=d, env=armtc.env(), capture_output=True, timeout=900)
        if r.returncode:
            raise SystemExit('build failed (code %d):\n%s' % (r.returncode, r.stderr.decode(errors='replace')[-3000:]))
        os.makedirs(out, exist_ok=True)
        for f in ('app.bin', 'app.syms', 'app.elf', 'listing.lst', 'sections.txt'):
            shutil.copyfile(os.path.join(d, 'build/c1test', f), os.path.join(out, f))
    with open(os.path.join(out, 'SOURCES.sha256'), 'w') as f:
        for n in sorted(sums):
            f.write('%s  %s\n' % (sums[n], n))
        f.write('# flags: %s\n' % (extra or '—'))
        if 'core/caldisk.c' in sums:                     # Ch-015: only a build with calibration write touches PF0…PF5 (gate_c1 --cal-write)
            f.write('%s\n' % CAL_WRITE_MARK)
    syms = mkplugin.read_syms(os.path.join(out, 'app.syms'))
    payload = open(os.path.join(out, 'app.bin'), 'rb').read()
    image = mkplugin.pack_app(payload, syms['plugin_init'] - 0x43800000, 0x43800000, APP_NAME, flags=1)
    errs = mkplugin.check(image)
    if errs:
        raise SystemExit('APP.BIN invalid: %s' % errs)
    folder = os.path.join(out, APP_DIR)
    os.makedirs(folder, exist_ok=True)
    files = {'APP.BIN': image}
    kw = dict(INF)
    rels = ['%s/APP.INF' % APP_DIR, '%s/APP.BIN' % APP_DIR]
    if icon_data is not None:
        files[ICON_NAME] = icon_data
        kw.update(icon=ICON_NAME)
        open(os.path.join(folder, ICON_NAME), 'wb').write(icon_data)
        rels.append('%s/%s' % (APP_DIR, ICON_NAME))
    if dsg:
        files[dsg[3]] = dsg[0]
        kw.update(designs={kind: dsg[3]}, default=kind)
        os.makedirs(os.path.join(folder, 'FPGA'), exist_ok=True)
        open(os.path.join(folder, dsg[3]), 'wb').write(dsg[0])
        rels.append('%s/%s' % (APP_DIR, dsg[3]))
    inf = appinf.build(files=files, **kw)
    open(os.path.join(folder, 'APP.BIN'), 'wb').write(image)
    open(os.path.join(folder, 'APP.INF'), 'wb').write(inf)
    lines = []
    for rel in rels + ['listing.lst', 'sections.txt', 'app.bin', 'app.syms']:
        lines.append('%s  %s' % (sha(open(os.path.join(out, rel), 'rb').read()), rel))
    open(os.path.join(out, 'SHA256SUMS'), 'w').write('\n'.join(lines) + '\n')
    return {rel: h for h, rel in (ln.split('  ') for ln in lines)}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--out', required=True)
    ap.add_argument('--design', help='F1: BASE FPGA design file (goes into the folder and APP.INF)')
    ap.add_argument('--design-gate', help='F1: "pins" gate record of the FPGA design (the build number comes from it)')
    ap.add_argument('--test-base-build', type=lambda v: int(v, 0), help='gate/review only: family line without an FPGA design')
    ap.add_argument('--design-gate-author', action='store_true',
                    help='F1-S: FPGA design gate record — the author\'s, before review ("pass-author"); to the device — only after a "pass" record')
    ap.add_argument('--design-kind', default=DESIGN_KIND, choices=DESIGN_KINDS, help='F2-D: FPGA design kind in APP.INF (design.<KIND>)')
    ap.add_argument('--icon', help='menu icon file (4608 bytes, RGB565) -> ICON.565 in the folder, icon= in APP.INF')
    a = ap.parse_args()
    if bool(a.design) != bool(a.design_gate):
        raise SystemExit('--design and --design-gate — only together')
    stage = 'author' if a.design_gate_author else 'full'
    s = build(os.path.abspath(a.out), a.design, a.design_gate, a.test_base_build, stage, a.design_kind, a.icon)
    if stage == 'author':
        print('WARNING: the FPGA design gate record is the author\'s (before review); the folder does not go to the device until there is a "pass" record with review')
    for rel, h in s.items():
        print(h, rel)
    return 0


if __name__ == '__main__':
    sys.exit(main())
