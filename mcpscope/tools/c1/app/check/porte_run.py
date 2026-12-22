#!/usr/bin/env python3
"""Test of the port E rules P-E1…P-E5 for the bus of the C1 test app (pin safety rules) using the L1-B tool without modifying it.

    python3 porte_run.py [--extra FILE.c] [--json] [--strict] [--target main|power|fast]

The tool is mcpscope/loader/check/porte/pemodel.c (model of the port E registers and of the FPGA design, all pin-rule
scenarios); its run_targets.py only knows the targets ref|fw_core|r7j|l1a, and the l1a target has no output mode
(L1A_HAS_STREAM 0), so here there is an own target porte_c1.c (output mode enabled) and the same gcc build command as in
run_targets.run. The bus files are copied into a temporary folder together with the tool's hw.h (app/core holds the hw.h for
ARM). --extra — another bus file instead of app/core/fpga_bus.c (to check the test itself on deliberately wrong code).
--target power — the porte_c1_pwr.c target: the power-off path fpga_bus_power_off (review remark C1-B M-1; only ADDR2
violations at address 0x0003 are expected there — the stock power-off form, analysed by power_ok()).
Exit: 0 — no violations, 1 — there are some, 2 — did not build."""
import argparse, collections, hashlib, json, os, re, shutil, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
APP = os.path.dirname(HERE)
REPO = os.path.abspath(os.path.join(APP, '../../../..'))
PORTE = os.path.join(REPO, 'mcpscope/loader/check/porte')


def sha(p):
    return hashlib.sha256(open(p, 'rb').read()).hexdigest()


TARGETS = {'main': 'porte_c1.c', 'power': 'porte_c1_pwr.c', 'fast': 'porte_c1_fast.c'}


def run(bus_c=None, strict=False, target='main'):
    tgt = os.path.join(HERE, TARGETS[target])
    bus_c = bus_c or os.path.join(APP, 'core/fpga_bus.c')
    bus_h = os.path.join(APP, 'core/fpga_bus.h')
    tmp = tempfile.mkdtemp(prefix='porte_c1_')
    try:
        src = os.path.join(tmp, 'src')
        os.mkdir(src)
        shutil.copy(bus_c, os.path.join(src, 'fpga_bus.c'))
        shutil.copy(bus_h, os.path.join(src, 'fpga_bus.h'))
        shutil.copy(os.path.join(PORTE, 'hw.h'), os.path.join(src, 'hw.h'))
        used = [(os.path.relpath(p, REPO), sha(p)) for p in (bus_c, bus_h, tgt,
                                                             os.path.join(PORTE, 'pemodel.c'), os.path.join(PORTE, 'hw.h'),
                                                             os.path.join(PORTE, 'target.h'))]
        exe = os.path.join(tmp, 't')
        cmd = ['gcc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Wno-unused-function', '-Wno-unused-parameter',
               '-Wno-sign-compare', '-I' + src, '-I' + PORTE, os.path.join(PORTE, 'pemodel.c'), tgt,
               '-o', exe]
        b = subprocess.run(cmd, capture_output=True, text=True)
        if b.returncode:
            return {'build_error': b.stderr, 'rc': 2, 'used': used}
        env = dict(os.environ, CHK_STRICT='1' if strict else '0')
        r = subprocess.run([exe], capture_output=True, text=True, env=env, timeout=300)
        lines = r.stdout.splitlines()
        tags = collections.Counter()
        for ln in lines:
            m = re.match(r'^(VIOL|WARN) (\S+) ', ln)
            if m:
                tags['%s %s' % m.groups()] += 1
        return {'rc': r.returncode, 'out': lines, 'used': used, 'tags': dict(sorted(tags.items()))}
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def power_ok(res):
    """Verdict of the power target: (valid, reason). Valid if it built, and all violations are ADDR2 at address 0x0003 (the
    stock power-off form with one address byte), and there are no other violations. Warnings — only FALSEWR_PE1FALL (as for main)."""
    if 'build_error' in res:
        return False, 'did not build'
    viol = [l for l in res['out'] if l.startswith('VIOL')]
    other = [l for l in viol if not re.match(r'^VIOL ADDR2 .* 0x0003$', l)]
    if other:
        return False, 'violations other than the stock power-off form: %s' % other[:5]
    warn = set(k for k in res['tags'] if k.startswith('WARN')) - {'WARN FALSEWR_PE1FALL'}
    if warn:
        return False, 'warnings: %s' % sorted(warn)
    if not viol:
        return False, 'not a single stock power-off form — the target did not go through the power-off path'
    return True, 'ADDR2 at 0x0003: %d (stock power-off form), other violations 0' % len(viol)


def fast_ok(res):
    """Verdict of the fast target (F1-B): valid if it built, the violations are only of kind STROBE (short strobe of the fast
    write — allowed with the ADC clock) and there are some (the target went through the fast write), warnings — only
    FALSEWR_PE1FALL (as for main)."""
    if 'build_error' in res:
        return False, 'did not build'
    viol = [l for l in res['out'] if l.startswith('VIOL')]
    other = [l for l in viol if not l.startswith('VIOL STROBE ')]
    if other:
        return False, 'violations other than STROBE: %s' % other[:5]
    warn = set(k for k in res['tags'] if k.startswith('WARN')) - {'WARN FALSEWR_PE1FALL'}
    if warn:
        return False, 'warnings: %s' % sorted(warn)
    if not viol:
        return False, 'not a single short strobe — the target did not go through the fast write'
    return True, 'STROBE: %d (fast write, with the ADC clock), other violations 0' % len(viol)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--extra')
    ap.add_argument('--json', action='store_true')
    ap.add_argument('--strict', action='store_true')
    ap.add_argument('--target', choices=sorted(TARGETS), default='main')
    a = ap.parse_args()
    res = run(a.extra, a.strict, a.target)
    if a.json:
        print(json.dumps(res, ensure_ascii=False, indent=1))
        return res['rc']
    for f, h in res['used']:
        print('  source:', f, h)
    if 'build_error' in res:
        print(res['build_error'])
        return 2
    for k, v in res['tags'].items():
        print('  %s: %d' % (k, v))
    for ln in [l for l in res['out'] if l.startswith('VIOL')][:40]:
        print('   ', ln)
    print(res['out'][-1] if res['out'] else 'no output')
    if a.target == 'power':
        ok, why = power_ok(res)
        print('power-off path: %s — %s' % ('valid' if ok else 'NOT VALID', why))
        return 0 if ok else 1
    if a.target == 'fast':
        ok, why = fast_ok(res)
        print('fast write: %s — %s' % ('valid' if ok else 'NOT VALID', why))
        return 0 if ok else 1
    return res['rc']


if __name__ == '__main__':
    sys.exit(main())
