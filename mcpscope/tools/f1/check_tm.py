"""F1.2-B: analysis of run_tm.sh runs (S1 test simulation with timings) and comparison with the device log of step (4) of F1.1.

  check_tm.py OUT --device step8a_f1step4.log [--expect f11|fixed] run…     → exit 0 — all expectations are met

Run table (tm_table.txt, written by tb_f1.v): "kind frequency k r errors violations short long", kind — SW (sweep with step 4),
IN (inside the window one by one), CN (s_counter, 8 lines), U1/D/U2 ("up-down-up"). k — position of 0x0120 (the FPGA design counter),
r — the real delay of the PE0 line in the IODELAY model.

Expectations --expect f11 (FPGA design as in main, F1.1):
  win_f11     windows 850/950/1000 and the plateau = the device log (window 24…124, 5 396 ± 1 at 24…82, 0 / non-0 at each position
              24…124 as on the device; 950 — 124…124; 1000 — none; s_counter — non-0), Ts-18 failed;
  win_f11_x0  first pass at 850 — 0 errors at all 32 positions, at 950 and 1000 — a clean window ≥ 80 positions;
              Ts-18 failed (only because of the sign: errors inside the window);
  win_fix_x0  Ts-18 passed; win_fix_x — Ts-18 failed;
  udu*        (F1.1 FPGA design) the down pass ≠ the up pass at least at one position (kind 0 / P / G), the second up pass = down;
  udu*_fix    all three passes are the same (kind 0 / P / G), r = k.
Coarse mode (F1.3-B; run_tm.sh --coarse): --coarse N --msps F — the sweep and position step N (4…8), one frequency F; comparison at
the positions present in the table; windows are compared with a tolerance of N + 4 positions; checks that need all frequencies or
all positions (950/1000 windows against the device, plateau, "clean pass" of 128 positions) are not performed and are marked in the output
"not checked (coarse)". The result is "COARSE mode" and does not replace a full run.
--expect fixed (F1.2-A FPGA design): win_f11 — Ts-18 passed; udu* — three passes are the same.
"""
import argparse
import ast
import os
import re
import sys

PLATEAU = 5396


def load_table(path):
    rows = []
    if not os.path.exists(path):
        return rows
    for ln in open(path):
        p = ln.split()
        if len(p) >= 8:
            rows.append(dict(kind=p[0], f=int(p[1]), k=int(p[2]), r=int(p[3]), e=int(p[4]), viol=int(p[5]),
                             short=int(p[6]), long=int(p[7])))
    return rows


def load_log(path):
    out = dict(win={}, c18=None, itog=None)
    if not os.path.exists(path):
        return out
    for ln in open(path, encoding='utf-8', errors='replace'):
        m = re.match(r'WINDOW (\d+): (\d+)…(\d+)', ln)
        if m:
            out['win'][int(m.group(1))] = (int(m.group(2)), int(m.group(3)))
        m = re.match(r'WINDOW (\d+): NONE', ln)
        if m:
            out['win'][int(m.group(1))] = None
        if ln.startswith('Ts-18:'):
            out['c18'] = 'PASS' in ln and 'FAIL' not in ln
        # the bench verdict line of tb_f1.v (radio/common/fpga/sim/top/run_top.sh also parses it)
        if ln.startswith('RESULT:'):
            out['itog'] = ln.strip()
    return out


def load_device(path):
    """Device log of step (4): windows per frequency, errors inside the 850 window (only non-zero ones in the log), s_counter failures."""
    dev = dict(win={}, inside={}, counter=None)
    txt = open(path, encoding='utf-8').read()
    # the patterns match the device log written by the C1 scenarios (mcpscope/tools/c1/scen/scenarios.py, s_window_all / s_counter)
    for m in re.finditer(r'(\d+): window (?:(\d+)…(\d+)|NONE)', txt):
        f = int(m.group(1)) // 1000
        dev['win'][f] = (int(m.group(2)), int(m.group(3))) if m.group(2) else None
    m = re.search(r'(\d+): inside the window \d+ positions, all with 0 errors: NO (\{[^}]*\})', txt)
    if m:
        f = int(m.group(1)) // 1000
        nz = ast.literal_eval(m.group(2))
        lo, hi = dev['win'][f]
        dev['inside'][f] = {k: nz.get(k, 0) for k in range(lo, hi + 1)}
    m = re.search(r'counter capture: (\d+) lines, \d+ bytes, err \d+, glitches (\d+)', txt)
    if m:
        dev['counter'] = int(m.group(2))
    return dev


COARSE = None   # None — full mode; otherwise dict(step=N, msps=F) (set in main)


def freqs():
    return (COARSE['msps'],) if COARSE else (850, 950, 1000)


def swstep():
    return COARSE['step'] if COARSE else 4


def c18_from_table(rows):
    """The s_window_all rule (scenarios.py:627-650): at each frequency the best sweep window at least 2 steps wide and 0 errors at
    each position of the window (one step at a time)."""
    ok = True
    for f in freqs():
        sw = sorted((r['k'], r['e']) for r in rows if r['kind'] == 'SW' and r['f'] == f)
        best, cur = None, None
        for k, e in sw:
            if e == 0:
                cur = (cur[0], k) if cur else (k, k)
                if not best or cur[1] - cur[0] > best[1] - best[0]:
                    best = cur
            else:
                cur = None
        if not sw or not best or best[1] - best[0] < 2 * swstep():
            ok = False
            continue
        ins = {r['k']: r['e'] for r in rows if r['kind'] == 'IN' and r['f'] == f}
        # coarse: inside the window positions were taken every N and the last one (tb_f1.v, +DSTEP)
        ks = list(range(best[0], best[1] + 1, swstep())) + [best[1]] if COARSE else range(best[0], best[1] + 1)
        if any(ins.get(k, 1) for k in ks):
            ok = False
    return ok


def cat(e):
    return '0' if e == 0 else 'T' if e >= 10 ** 6 else 'P' if abs(e - PLATEAU) <= 1 else 'G'


class Chk:
    def __init__(self):
        self.bad = 0

    def __call__(self, ok, text):
        print('  %s %s' % ('+' if ok else '!', text))
        if not ok:
            self.bad += 1
        return ok


def show_rows(rows, kind, f):
    sel = [r for r in rows if r['kind'] == kind and r['f'] == f]
    if not sel:
        return
    print('    %s %d: k:r:errors — %s' % (kind, f, ' '.join('%d:%d:%d' % (r['k'], r['r'], r['e']) for r in sel)))


def check_win(name, rows, log, dev, expect, c):
    print('== %s' % name)
    for f in freqs():
        for kind in ('SW', 'IN'):
            show_rows(rows, kind, f)
    cn = [r for r in rows if r['kind'] == 'CN']
    if cn:
        print('    CN (s_counter, 8 lines) %d: k %d r %d errors %d' % (cn[0]['f'], cn[0]['k'], cn[0]['r'], cn[0]['e']))
    c(log['c18'] is not None and len(log['win']) == len(freqs()), '%s: the run reached the end (windows of %d frequencies, Ts-18 result): %s' %
      (name, len(freqs()), log['itog']))
    own = c18_from_table(rows)
    c(own == log['c18'], '%s: Ts-18 from the table (own calculation by the s_window_all rule) %s = bench result %s' % (name, own, log['c18']))
    if expect == 'fixed' or name.startswith('win_fix_x0'):
        c(log['c18'] is True, '%s: Ts-18 passed (windows %s)' % (name, log['win']))
        return
    c(log['c18'] is False, '%s: Ts-18 failed (windows %s)' % (name, log['win']))
    if name == 'win_f11':
        for f in freqs():
            m, d = log['win'].get(f, 'none'), dev['win'].get(f)
            if f not in log['win']:
                c(False, '%s: window %d is not in the bench log (the run did not reach this frequency or the log is empty)' % (name, f))
                continue
            if COARSE:
                if f == 850 and m and d:
                    tol = COARSE['step'] + 4
                    c(abs(m[0] - d[0]) <= tol and abs(m[1] - d[1]) <= tol, '%s: window %d — model %s, device %s (coarse, tolerance %d)' %
                      (name, f, m, d, tol))
                else:
                    print('  ? %s: window %d — model %s, device %s: not checked (coarse: step %d does not resolve a window of 1 position)' %
                          (name, f, m, d, COARSE['step']))
                continue
            c(m == d, '%s: window %d — model %s, device %s' % (name, f, m, d))
        ins = {r['k']: r for r in rows if r['kind'] == 'IN' and r['f'] == 850}
        dv = dev['inside'].get(850, {})
        if COARSE and 850 not in freqs():
            print('  ? %s: 850 one step at a time, plateau, r — not checked (coarse: frequency %d)' % (name, COARSE['msps']))
            return
        # coarse: comparison only at the positions where the model measured (a subset of the device positions)
        diff = [k for k in dv if (k in ins or not COARSE) and (k not in ins or (dv[k] == 0) != (ins[k]['e'] == 0))]
        c(not diff, '%s: 850 one step at a time %d…%d — 0 / non-0 as on the device at %d of %d positions%s' %
          (name, min(dv), max(dv), len([k for k in dv if k in ins]), len(dv), '' if not diff else ' — differ %s' % diff))
        pl = [k for k in dv if dv[k] == PLATEAU and (k in ins or not COARSE)]
        bad = [(k, ins[k]['e']) for k in pl if k not in ins or abs(ins[k]['e'] - PLATEAU) > 1]
        c(pl and not bad, '%s: 850 device plateau %d…%d (%d positions at 5 396) — in the model %s' %
          (name, min(pl), max(pl), len(pl), 'everywhere 5 396 ± 1 (%s)' % sorted(set(ins[k]['e'] for k in pl)) if not bad else bad))
        rr = [(k, ins[k]['r']) for k in ins if ins[k]['r'] != max(0, min(127, 124 - k))]
        c(not rr, '%s: real delay inside the 850 window r = 124 − k (analysis hypothesis H1)%s' % (name, '' if not rr else ' — no: %s' % rr))
        if cn and dev['counter'] is not None:
            c((cn[0]['e'] == 0) == (dev['counter'] == 0), '%s: s_counter 8 lines at %d — model %d, device %d (comparison 0 / non-0)' %
              (name, cn[0]['f'], cn[0]['e'], dev['counter']))
    if name == 'win_f11_x0':
        # 850 — the first frequency, line from load (r = 40 − k): the whole sweep is clean; at 950 and 1000 the sweep starts with r = 124
        # (the sign legacy after 850), the line edge r > ≈ 90 gives errors — we expect a wide window (≥ 80 positions), not the whole sweep
        sw = [r for r in rows if r['kind'] == 'SW' and r['f'] == 850]
        if COARSE and 850 not in freqs():
            print('  ? %s: 850 — not checked (coarse: frequency %d)' % (name, COARSE['msps']))
            return
        nsw = 127 // swstep() + 1
        c(len(sw) == nsw and all(r['e'] == 0 for r in sw), '%s: first pass 850 — 0 errors at %d of %d positions 0…124' %
          (name, sum(1 for r in sw if r['e'] == 0), len(sw)))
        for f in (950, 1000):
            if f not in freqs():
                continue
            w = log['win'].get(f)
            c(w is not None and w[1] - w[0] >= 80, '%s: first pass %d — clean window %s (≥ 80 positions)' % (name, f, w))


def check_udu(name, rows, expect, c):
    print('== %s' % name)
    by = {}
    for r in rows:
        by.setdefault(r['kind'], {})[r['k']] = r
    f = rows[0]['f'] if rows else 0
    N = COARSE['step'] if COARSE else 1
    pos = [k for k in range(128) if k % N == 0]
    for kind in ('U1', 'D', 'U2'):
        d = by.get(kind, {})
        print('    %s %d: %s' % (kind, f, ''.join(cat(d[k]['e']) if k in d else '.' for k in range(128))))
    for kind in ('U1', 'D', 'U2'):
        d = by.get(kind, {})
        print('    %s r: %s' % (kind, ' '.join('%d:%d' % (k, d[k]['r']) for k in range(0, 128, 8) if k in d)))
    ok = all(len(by.get(k, {})) == len(pos) for k in ('U1', 'D', 'U2'))
    c(ok, '%s: three passes of %d positions%s' % (name, len(pos), ' (coarse, step %d)' % N if COARSE else ''))
    if not ok:
        return
    # comparison by kind: 0 — clean, P — plateau 5 396 ± 1 (byte of the next cycle), G — other (timing violation), T — timeout
    z = {kind: {k: cat(by[kind][k]['e']) for k in pos} for kind in ('U1', 'D', 'U2')}
    nd = [k for k in pos if z['U1'][k] != z['D'][k]]
    n2 = [k for k in pos if z['U2'][k] != z['D'][k]]
    if expect == 'fixed' or name.endswith('_fix'):
        c(not nd and not n2, '%s: passes up, down, up are the same (0 / P / G)%s' % (name, '' if not nd and not n2 else ' — no: %s %s' % (nd, n2)))
        if name.endswith('_fix'):
            rr = [(kind, k) for kind in by for k in by[kind] if by[kind][k]['r'] != k]
            c(not rr, '%s: r = k in all passes%s' % (name, '' if not rr else ' — no: %s' % rr[:8]))
    else:
        c(bool(nd), '%s: the down pass ≠ the up pass at %d positions (k %s)' % (name, len(nd), rng(nd)))
        c(not n2, '%s: the second up pass = the down pass (0 / P / G)%s' % (name, '' if not n2 else ' — no: %s' % n2))
    for kind in ('U1', 'D', 'U2'):
        zs = [k for k in pos if z[kind][k] == '0']
        print('    %s: 0 errors at k %s; r there %s' % (kind, rng(zs), rng(sorted(set(by[kind][k]['r'] for k in zs)))))


def rng(ks):
    if not ks:
        return 'nowhere'
    out, a, b = [], ks[0], ks[0]
    for k in ks[1:]:
        if k == b + 1:
            b = k
        else:
            out.append((a, b))
            a = b = k
    out.append((a, b))
    return ', '.join('%d…%d' % x if x[0] != x[1] else '%d' % x[0] for x in out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('out')
    ap.add_argument('runs', nargs='+')
    ap.add_argument('--device', required=True)
    ap.add_argument('--expect', default='f11', choices=('f11', 'fixed'))
    ap.add_argument('--coarse', type=int, default=0, help='coarse mode: sweep step 4…8')
    ap.add_argument('--msps', type=int, default=850, help='coarse mode: frequency')
    a = ap.parse_args()
    global COARSE
    if a.coarse:
        if not 4 <= a.coarse <= 8 or a.msps not in (850, 950, 1000):
            ap.error('coarse mode: step 4…8, frequency 850 / 950 / 1000')
        COARSE = dict(step=a.coarse, msps=a.msps)
        print('MODE: COARSE (step %d, frequency %d) — screening, does not replace a full run' % (a.coarse, a.msps))
    dev = load_device(a.device)
    print('device (%s): windows %s; inside 850: %d positions; s_counter %s' % (os.path.basename(a.device), dev['win'],
          len(dev['inside'].get(850, {})), dev['counter']))
    c = Chk()
    for n in a.runs:
        rows = load_table(os.path.join(a.out, '%s_table.txt' % n))
        log = load_log(os.path.join(a.out, 'sim_%s.log' % n))
        if n.startswith('win'):
            check_win(n, rows, log, dev, a.expect, c)
        elif n.startswith('udu'):
            check_udu(n, rows, a.expect, c)
        if log['itog'] and 'PASS' not in log['itog']:
            c(False, '%s: bench — %s' % (n, log['itog']))
    print('RESULT check_tm%s: %s' % (' (COARSE mode, not full)' if COARSE else '', 'all expectations met' if not c.bad else 'not met %d' % c.bad))
    return 1 if c.bad else 0


if __name__ == '__main__':
    sys.exit(main())
