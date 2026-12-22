#!/usr/bin/env python3
"""Port E test along the loader paths (L4.1): builds ldrpaths.c (model pemodel.c) with the loader code and runs it.

    python3 run_paths.py [--loader-dir DIR] [--old REVISION] [--json] [--full]

By default — the new code from DIR/src (pe_bus.c, fpga_id.c, ldr_fpga.c, ldr.h). --old REVISION — the 2.3.2 code from git at
that revision (pe_bus.c, pe_bus.h, fpga_id.c, ldr.h and cuts from loader.c: ldr_design_kind…ldr_charge_flag,
ldr_sleep_ms…ldr_power_off), with the stock firmware exchange functions rewritten in ldrpaths.c. Sources are not changed
(copies in a temporary folder).
Exit: 0 — no violations; 1 — there are some; 2 — build failed.
"""
import argparse, collections, hashlib, json, os, re, shutil, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
NEW_FILES = ('pe_bus.c', 'pe_bus.h', 'fpga_id.c', 'ldr_fpga.c', 'ldr.h')
OLD_FILES = ('pe_bus.c', 'pe_bus.h', 'fpga_id.c', 'ldr.h')
# The cut markers are searched in loader.c of the old revision (git show); only code lines are used as markers.
# (start, end, end included): the first cut ends with the last lines of ldr_charge_flag (included), the second stops before
# lb_off_fail_t (not included).
CUTS = (('static u32 kind_t, kind_valid;', '\treturn REG8(FW_CHARGE_FLAG) & 1;\n}\n', True),
        ('static void ldr_sleep_ms(u32 ms)', 'static u32 lb_off_fail_t', False))


def sha(b):
    return hashlib.sha256(b).hexdigest()


def prepare(src, loader_dir, old):
    used = []
    if old is None:
        for f in NEW_FILES:
            p = os.path.join(loader_dir, 'src', f)
            shutil.copy(p, src)
            used.append(('src/' + f, sha(open(p, 'rb').read())))
        return used
    top = subprocess.run(['git', '-C', loader_dir, 'rev-parse', '--show-toplevel'], capture_output=True, text=True,
                         check=True).stdout.strip()
    rel = os.path.relpath(os.path.join(loader_dir, 'src'), top)

    def show(f):
        return subprocess.run(['git', '-C', top, 'show', '%s:%s/%s' % (old, rel, f)], capture_output=True, check=True).stdout
    for f in OLD_FILES:
        b = show(f)
        open(os.path.join(src, f), 'wb').write(b)
        used.append(('%s:%s/%s' % (old, rel, f), sha(b)))
    text = show('loader.c').decode('utf-8')
    parts = []
    for a, z, incl in CUTS:
        i = text.index(a)
        j = text.index(z, i) + (len(z) if incl else 0)
        parts.append('/* cut from loader.c %s: lines %d–%d */\n' % (old, text[:i].count('\n') + 1, text[:j].count('\n')) + text[i:j])
    cut = '\n'.join(parts)
    open(os.path.join(src, 'old_cut.c'), 'w', encoding='utf-8').write(cut)
    used.append(('%s:%s/loader.c (cuts)' % (old, rel), sha(cut.encode())))
    return used


def run(loader_dir, old=None, strict=False, defs=()):
    tmp = tempfile.mkdtemp(prefix='ldrpaths_')
    try:
        src = os.path.join(tmp, 'src')
        os.mkdir(src)
        used = prepare(src, loader_dir, old)
        exe = os.path.join(tmp, 't')
        cmd = ['gcc', '-std=gnu11', '-O0', '-g', '-Wall', '-Wextra', '-Wno-unused-function', '-Wno-unused-parameter',
               '-Wno-sign-compare', '-Wno-unused-variable', '-I' + HERE, '-I' + src] + (['-DLP_OLD'] if old else []) + ['-D' + x for x in defs] + \
              [os.path.join(HERE, 'ldrpaths.c'), '-o', exe]
        b = subprocess.run(cmd, capture_output=True, text=True)
        if b.returncode:
            return {'rc': 2, 'build_error': b.stderr, 'used': used}
        env = dict(os.environ, CHK_STRICT='1' if strict else '0')
        r = subprocess.run([exe], capture_output=True, text=True, env=env, timeout=600)
        lines = r.stdout.splitlines()
        tags, scen = collections.Counter(), {}
        for ln in lines:
            m = re.match(r'^(VIOL|WARN) (\S+) \[(.*?)\]', ln)
            if m:
                tags['%s %s' % (m.group(1), m.group(2))] += 1
            m = re.match(r'^SCEN (.*) viol=(\d+) warn=(\d+)$', ln)
            if m:
                scen[m.group(1)] = (int(m.group(2)), int(m.group(3)))
        fw = [ln for ln in lines if ln.startswith('FACTORY_WRITES')]
        stock = re.search(r'stock firmware FPGA function calls: (\d+)', r.stdout)
        s9 = re.search(r'output contention on D \(writes\): (\d+); of them in charge flag calls with S9 in the FPGA: (\d+)', r.stdout)
        rc = r.returncode
        if rc == 0 and (fw or (s9 and int(s9.group(1)))):
            rc = 1                                  # L4.1 review M-2: port writes in factory mode and contention on D — a refusal here too
        offb = [ln for ln in lines if ln.startswith('OFFBYTES ')]
        return {'rc': rc, 'out': lines, 'offbytes': offb, 'used': used, 'tags': dict(sorted(tags.items())), 'scen': scen,
                'factory_writes': fw, 'stock_calls': int(stock.group(1)) if stock else None,
                'meet': int(s9.group(1)) if s9 else None, 'meet_s9_flag': int(s9.group(2)) if s9 else None}
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--loader-dir', default=os.path.abspath(os.path.join(HERE, '..', '..')))
    ap.add_argument('--old')
    ap.add_argument('--strict', action='store_true')
    ap.add_argument('-D', dest='defs', action='append', default=[], help='model control, e.g. -D LP_NO_HANDOVER')
    ap.add_argument('--json', action='store_true')
    ap.add_argument('--full', action='store_true')
    a = ap.parse_args()
    res = run(a.loader_dir, a.old, a.strict, a.defs)
    if a.json:
        print(json.dumps({k: v for k, v in res.items() if k != 'out'}, ensure_ascii=False, indent=1))
        return res['rc']
    for f, h in res['used']:
        print('  source:', f, h)
    if 'build_error' in res:
        print(res['build_error'])
        return 2
    bad = {k: v for k, v in res['scen'].items() if v[0]}
    print('scenarios: %d, with violations: %d' % (len(res['scen']), len(bad)))
    for k, v in res['tags'].items():
        print('  %s: %d' % (k, v))
    for ln in res['factory_writes']:
        print('  ' + ln)
    shown = res['out'] if a.full else [ln for ln in res['out'] if ln.startswith('VIOL')][:30]
    for ln in shown:
        print('   ', ln)
    print('stock firmware FPGA function calls:', res['stock_calls'])
    print('output contention on D (writes):', res['meet'], '; in flag calls with S9 in the FPGA:', res['meet_s9_flag'])
    for ln in sorted(set(re.sub(r' \[.*\]$', '', x) for x in res.get('offbytes', []))):
        print('  ' + ln)
    print(res['out'][-1])
    return res['rc']


if __name__ == '__main__':
    sys.exit(main())
