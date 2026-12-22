#!/usr/bin/env python3
"""F1.2-A: position of the processor's byte receive window (CSI, on the PE0 falling edge) on the PE0 delay line (0x0120, 0…127) from the delays
of a Gowin build (SDF: build_f1.sh, set_option -gen_sdf 1) — the "window" build gate (task F1.2-A, items 2–3; F1.1 analysis, problem 2).

  window_f12.py <s.sdf[.gz]> --pck-built N [--old] [--pck N] [--cal <s.sdf of F1.1> --cal-pck 20] [--json OUTPUT] [--paths]

Paths — from the SDF (cell and routing delays, three corners min:typ:max = Fast 1.26V 0C / nominal / Slow 1.14V 85C) from the output of the DCS of the clock
m3s (u/dcs/CLKOUT) to the pin: of data and flags (pe_d_*, pe2, pe3 — a register in the pin on the m3s rising edge, in F1.2-A also IODELAY) and
of the PE0 clock:
  * F1.2-A design (default): PE0 falls on the m3s RISING edge — the path from register "a" (u/out/ff/pa*) → ck → IODELAY → pin;
  * --old (F1.1 design): PE0 falls on the m3s FALLING edge — the path of the clock itself through the gate `rclk & en` (u/out/ff/ck_Z*: input I0 from DCS).
SDF of Gowin V1.9.12.04 (GW1N-9C) computes IODELAY with the fixed delay of the build: DI → DO = 0.456/0.570/0.684 + n × 0.024/0.030/
0.036 ns (n = C_STATIC_DLY; verified: n = 0, 20, 64 — builds F1.1 b1 and F1.2-A). Therefore n × s of the corner is subtracted from Δ per SDF
(--pck-built — PCK_DLY of the build), and the line position r is added anew.

Model (F1.1 analysis, problem 2): the processor takes a byte X after this byte changes on the pins:
    X(r) = phase·T + Δ0 + ε + r·s,   Δ0 = t(PE0 falling edge) − t(data) at r = 0,  phase = 0 (F1.2-A) or 0.5 (F1.1);
the byte is taken correctly if u ≤ X ≤ T − u. Numbers from the device (F1.1 device run log, analysis): the error zone at the byte
change at 850 — r = 17…41 with the middle r ≈ 29 (12 steps each way; device step 23…31 ps) → u = 0.37 ns.
ε — what is not in the SDF (board, CSI input of the processor): from the F1.1 build (--cal): ε = (T850/2 − 29·s_dev) − Δ0_F1.1(nominal),
s_dev ∈ {23, 30, 31} ps. The window is computed for each corner (with its own step s), each data pin and ε ∈ {0, ε_cal}; the valid
window of a corner is the intersection. The gate is by the nominal and the fast corner (the device at room temperature); the slow corner (85 °C)
is printed for reference and is not part of the gate.

Frequencies: 850, 950, 1000 MS/s (Ts-18) and 1050 (+5 % margin over the 100 MHz ADC clock: 105 MHz). T = 6 000 / MS/s ns (m3s = FCLK/3 =
5·f_ref/3, f_ref = MS/s / 10).
Gate (code 0): at 850/950/1000 the window is wider than 32 steps and its middle is in 30…100; PCK_DLY (--pck) is inside the window with a margin ≥ 16
steps from the window edge (line edges 0 and 127 do not count as margin) at 850/950/1000 and inside the window at 1050.
Prints the middle of the common 850…1000 window over the gate corners (the suggested PCK_DLY)."""
import argparse
import gzip
import json
import math
import re
import sys

FREQS = (850, 950, 1000, 1050)
MAIN = (850, 950, 1000)
CORNERS = ('min', 'typ', 'max')
GATE = ('min', 'typ')
S_SDF = {'min': 0.024, 'typ': 0.030, 'max': 0.036}
INTR = {'min': 0.456, 'typ': 0.570, 'max': 0.684}
S_DEV = (0.023, 0.030, 0.031)
U_NS = 0.37
R_T_F11 = 29
SRC = 'u/dcs/CLKOUT'
TRIP = r'\((-?[\d.]+):(-?[\d.]+):(-?[\d.]+)\)'


def load_sdf(path):
    op = gzip.open if path.endswith('.gz') else open
    txt = op(path, 'rt', encoding='utf-8', errors='replace').read().replace('\\/', '/').replace('\\[', '[').replace('\\]', ']')
    txt = txt.replace('\\.', '.')
    preds, cells = {}, {}

    def trip(s):
        t = [tuple(float(x) for x in m) for m in re.findall(TRIP, s)]
        return (min(x[0] for x in t), max(x[1] for x in t), max(x[2] for x in t))
    for m in re.finditer(r'\(CELL\s*\(CELLTYPE "(\w+)"\)\s*\(INSTANCE ([^)]+)\)(.*?)\n  \)', txt, re.S):
        inst = m.group(2).strip(); cells[inst] = m.group(1)
        for io in re.finditer(r'\(IOPATH \(?(?:posedge |negedge )?(\w+)\)? (\w+) ((?:\([-\d.:]+\)\s*)+)\)', m.group(3)):
            preds.setdefault(f'{inst}/{io.group(2)}', []).append((f'{inst}/{io.group(1)}', trip(io.group(3))))
    for m in re.finditer(r'\(INTERCONNECT (\S+) (\S+) ((?:\([-\d.:]+\)\s*)+)\)', txt):
        preds.setdefault(m.group(2), []).append((m.group(1), trip(m.group(3))))
    return preds, cells


def paths_to(preds, end, depth=14):
    """All paths from u/dcs/CLKOUT to pin end through buffer input I: [(nodes, (min, typ, max))]."""
    out = []

    def go(node, chain, d):
        if node == SRC:
            out.append((list(reversed(chain)), d)); return
        if len(chain) > depth:
            return
        for p, t in preds.get(node, []):
            # only the output path of the pin: through buffer input I (not OEN) and not through the input of another pin (IO → O)
            if p in chain or p.endswith('/OEN') or p.endswith('_iobuf/IO') or (node == end and not p.endswith('_iobuf/I')):
                continue
            go(p, chain + [p], tuple(a + b for a, b in zip(d, t)))
    go(end, [end], (0.0, 0.0, 0.0))
    return out


def measure(sdf, old, pck_built):
    pr, cells = load_sdf(sdf)
    data, dpath = {}, None
    for k in [f'pe_d_{i}' for i in range(8)] + ['pe2', 'pe3']:
        ps = paths_to(pr, f'{k}_iobuf/IO')
        if not ps:
            raise SystemExit(f'no path m3s → {k} in {sdf}')
        data[k] = tuple(f(p[1][i] for p in ps) for i, f in enumerate((min, max, max)))
        dpath = dpath or ' → '.join(ps[0][0])
    pe = paths_to(pr, 'pe0_iobuf/IO')
    key = '/ck_Z' if old else '/pa'
    sel = [p for p in pe if len(p[0]) > 1 and key in p[0][1]]
    if not sel:
        raise SystemExit(f'no PE0 path through {key} in {sdf}: ' + '; '.join(' → '.join(p[0][:3]) for p in pe))
    tp = tuple(f(p[1][i] for p in sel) for i, f in enumerate((min, max, max)))
    # check of the PE0 IODELAY step per SDF: DI → DO = INTR + pck_built × S
    dly = [t for p, t in pr.get('u/out/pe0_dly/DO', []) if p == 'u/out/pe0_dly/DI']
    chk = {}
    if dly:
        for i, c in enumerate(CORNERS):
            exp = INTR[c] + pck_built * S_SDF[c]
            chk[c] = (dly[0][i], exp)
            if abs(dly[0][i] - exp) > 0.002:
                raise SystemExit(f'IODELAY PE0 per SDF {c} = {dly[0][i]:.3f} ns, expected {exp:.3f} at PCK {pck_built} — wrong step')
    d0 = {}
    for i, c in enumerate(CORNERS):
        ts = [v[i] for v in data.values()]
        d0[c] = (tp[i] - max(ts) - pck_built * S_SDF[c], tp[i] - min(ts) - pck_built * S_SDF[c], min(ts), max(ts))
    return dict(tp=tp, d0=d0, pe_path=' → '.join(sel[0][0]), data_path=dpath, all_pe=[(' → '.join(p[0]), p[1]) for p in pe],
                iodelay=chk)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('sdf'); ap.add_argument('--pck-built', type=int, required=True); ap.add_argument('--old', action='store_true')
    ap.add_argument('--pck', type=int); ap.add_argument('--cal'); ap.add_argument('--cal-pck', type=int, default=20)
    ap.add_argument('--json'); ap.add_argument('--paths', action='store_true')
    a = ap.parse_args()
    phase = 0.5 if a.old else 0.0
    m = measure(a.sdf, a.old, a.pck_built)
    rep = dict(sdf=a.sdf, phase=phase, pck_built=a.pck_built, pe0=dict(zip(CORNERS, m['tp'])), pe0_path=m['pe_path'],
               data_path=m['data_path'], delta0={}, eps={}, freqs={})
    print(f'PE0 falling edge ({"falling edge" if a.old else "rising edge"} of m3s), build PCK {a.pck_built}: '
          + ' / '.join(f'{c} {t:.3f}' for c, t in zip(CORNERS, m['tp'])) + ' ns')
    print(f'  PE0 path:    {m["pe_path"]}')
    print(f'  data path:   {m["data_path"]}')
    if m['iodelay']:
        print('  IODELAY PE0 per SDF = 0.456/0.570/0.684 + PCK × 0.024/0.030/0.036: ' +
              ', '.join(f'{c} {v[0]:.3f} = {v[1]:.3f}' for c, v in m['iodelay'].items()))
    if a.paths:
        for p, t in m['all_pe']:
            print(f'  all PE0 paths: {p}  ({t[0]:.3f}:{t[1]:.3f}:{t[2]:.3f})')
    for c in CORNERS:
        lo, hi, tdn, tdx = m['d0'][c]
        rep['delta0'][c] = dict(lo=lo, hi=hi, t_data_min=tdn, t_data_max=tdx)
        print(f'  corner {c}: data/flags {tdn:.3f}…{tdx:.3f} ns → Δ0 (r = 0) = {lo:+.3f}…{hi:+.3f} ns')
    eps = [0.0]
    if a.cal:
        cm = measure(a.cal, True, a.cal_pck)
        c0 = (cm['d0']['typ'][0] + cm['d0']['typ'][1]) / 2
        rep['cal'] = dict(sdf=a.cal, pck=a.cal_pck, delta0_typ=c0, delta_sdf_typ=c0 + a.cal_pck * S_SDF['typ'])
        print(f'calibration from F1.1 ({a.cal}, PCK {a.cal_pck}): Δ per SDF (nominal, with {a.cal_pck} steps) '
              f'{c0 + a.cal_pck * S_SDF["typ"]:.3f} ns, Δ0 (r = 0) {c0:.3f} ns')
        for s in S_DEV:
            dev = 6000.0 / 850 / 2 - R_T_F11 * s
            eps.append(dev - c0)
            rep['eps'][str(s)] = dict(delta0_device=dev, eps=dev - c0)
            print(f'  device step {s*1000:.0f} ps: device Δ0 (850, middle of the error zone r ≈ {R_T_F11}) {dev:.3f} ns → ε = {dev - c0:+.3f} ns')
    ok = True
    common = [0, 127]
    for f in FREQS:
        T = 6000.0 / f
        st = dict(T=T)
        line = [f'{f:5} MS/s (T = {T:.3f} ns):']
        for c in CORNERS:
            s = S_SDF[c]
            lo_all = max((U_NS - phase * T - d - e) / s for d in m['d0'][c][:2] for e in eps)
            hi_all = min((T - U_NS - phase * T - d - e) / s for d in m['d0'][c][:2] for e in eps)
            wl, wh = max(0, math.ceil(lo_all)), min(127, math.floor(hi_all))
            mid = (wl + wh) / 2 if wh >= wl else None
            st[c] = dict(lo_raw=lo_all, hi_raw=hi_all, lo=wl, hi=wh, mid=mid)
            txt = f'{c} {wl}…{wh} ({lo_all:.0f}…{hi_all:.0f})' if mid is not None else f'{c} none ({lo_all:.0f}…{hi_all:.0f})'
            if c in GATE and f in MAIN:
                good = mid is not None and wh - wl >= 32 and 30 <= mid <= 100
                if mid is not None:
                    common = [max(common[0], wl), min(common[1], wh)]
                else:
                    common = [1, 0]
                if not good:
                    txt += ' ← FAIL'
                ok &= good
            if a.pck is not None and c in GATE:
                if mid is None:
                    txt += f' PCK {a.pck}: no window ← FAIL'; ok = False
                else:
                    m_lo = a.pck - wl if wl > 0 else 999
                    m_hi = wh - a.pck if wh < 127 else 999
                    need = 16 if f in MAIN else 0
                    pg = wl <= a.pck <= wh and min(m_lo, m_hi) >= need
                    st[c]['pck_margin'] = min(m_lo, m_hi)
                    txt += f' [PCK {a.pck}: margin ' + (f'{min(m_lo, m_hi)}' if min(m_lo, m_hi) < 999 else 'to the edges') + ']'
                    if not pg:
                        txt += ' ← FAIL'
                    ok &= pg
            if c not in GATE:
                txt += ' (for reference)'
            line.append(txt)
        rep['freqs'][str(f)] = st
        print('  '.join(line))
    sug = (common[0] + common[1]) // 2 if common[1] >= common[0] else None
    rep['common'] = common; rep['suggest_pck'] = sug
    print(f'common window 850…1000 (nominal and fast corner): r = {common[0]}…{common[1]}; middle (suggested PCK_DLY) = {sug}')
    rep['ok'] = bool(ok)
    print('WINDOW RESULT:', 'PASS' if ok else 'FAIL')
    if a.json:
        json.dump(rep, open(a.json, 'w'), ensure_ascii=False, indent=1)
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
