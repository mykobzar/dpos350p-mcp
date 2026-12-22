"""Linking the FPGA design and the bench (F1-S): the scenarios of F1-B steps (2)–(5) — with the real code of the test app against the RTL of the
OSNOVA (base) FPGA design (F1-A), in the same way as the "signature against the loader code" test (`ldr_trace.py`).

How: the real files of the C1TEST app (`fpga_bus.c`, `fpga_cmds.c`, `c1_cmds.c`, `proto.c` from `tools/c1/app/core`) are built
for the PC with the C1-B bus model (`tools/c1/scen/model/c1model.c`, build family 0xF101 — like C1TEST with the OSNOVA string) and are run
by the F1-B scenarios (`tools/c1/scen/scenarios.py`) against the FPGA design model. The model writes the port E trace (C1_PIN_TRACE: "P", "R", "C",
"K" — format in c1model.c). The RTL bench (`tb_f1.v`, scenario ldr) applies this trace to the FPGA design pins, at each read moment
compares the byte on D with the model byte, on "C" changes the ADC clock, on "K" waits for a frame and writes its bytes. If all bytes match,
the app does the same against RTL as against the model (its decisions depend only on the bytes read), and the scenario results
on the model carry over to RTL; frames received on RTL are checked by `check_app.py` with the same rule as the scenario.

    python3 app_trace.py FOLDER [--step 2|3|4|5 …]   → FOLDER/app<step>.txt (trace) and app<step>.json (scenario results on the model)

Steps (F1-B F1_STEPS; changes are named):
  2 — ident, caps, after_load, clock (TB_SET 850, 950, 1000);
  3 — regs_f1 (0x0020…0x0026 slow and fast at 850, 950, 1000);
  4 — TB_SET 950, PCLK position in steps via port 0x0104 (8 forward, 8 back, read 0x0120), counter (capture of the 8-line counter),
      header (two frames with a header), lanes (0x0108…, 0x0041, signature). The full window sweep (window_all, ≈ 100 captures per
      frequency) is not run: in simulation the receiver has no analog delays — the RTL window has no boundaries, the sweep checks nothing
      beyond the 0x0104/0x0120 mechanics (that is checked here);
  5 — gen (0x0900 = 1/0), power_f1: "0x01 test" (tap → c1_power_probe01) and "Power off" (tap → fpga_bus_power_off) —
      at the end of the trace "X": hold per the model (0 after 0xA5).
Choices that S1 does not define (lane order, output clock position after load, button arming) are taken by the model in trace mode
as in RTL (`rtl_identity`, No. 189); pauses longer than 0.5 ms are compressed by the model (C1_TRACE_GAP_MAX). Clock lock in the model — 200 us (C1_CLK_LOCK_NS; RTL starts the clocks within a few us after PLL lock), reads during this time are not
compared (R = −1), after that they are compared."""
from __future__ import annotations

import argparse
import json
import re
import os
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
sys.path.insert(0, ROOT)
sys.path.insert(0, HERE)
from mcpscope.tools.c1.scen import model as M  # noqa: E402
from mcpscope.tools.c1.scen import scenarios as S  # noqa: E402
import gen_f1 as G  # noqa: E402

LOCK_NS = 200_000
CTL_TRACE_HOLD = 15


FPGA = os.path.join(ROOT, 'mcpscope', 'fpga')


def lane_order(pat, oddr, oddr_a, duty=2, rot=0):
    """Order of lanes 0x0108…0x010F from the clock patterns — the same rule as `mcb_word.v` (K1-G): an OSER8 lane — slot (b − r) mod 8,
    b — the bit of the pattern rising edge (p[b] = 1, p[b−1] = 0), r = 0x0102; the duty cycle 0x0101 (duty) does not move the rise (P-6 Z2: mcb_rx
    changes the fall; before 0xF2FA it was d = +1 at 0x0101 = 2, −1 at 1 — the build patterns are shifted by a slot, the order at 3/5 is the same); an ODDR lane —
    slot ODDR_A (+4 if p[0] = 1); places in ascending slot order, ODDR earlier on a tie, then by lane number.
    pat — 8 bytes of the patterns of lanes 0…7, oddr — the CLK_ODDR mask."""
    d = 0                                          # P-6 Z2: does not depend on duty (the argument is kept for the callers)
    key = []
    for g in range(8):
        p = pat[g]
        if oddr >> g & 1:
            key.append((2 * ((oddr_a + (4 if p & 1 else 0)) % 8), g))
        else:
            b = [i for i in range(8) if p >> i & 1 and not p >> ((i + 7) % 8) & 1]
            assert len(b) == 1, 'lane %d pattern 0x%02X: %d rising edges' % (g, p, len(b))
            key.append((2 * ((b[0] + d - rot) % 8) + 1, g))
    return [g for _, g in sorted(key)]


def osnova_clocks():
    """CLK_PAT, CLK_ODDR, ODDR_A of the `osnova.v` top (lane 0 — the low byte)."""
    t = open(os.path.join(FPGA, 'osnova.v'), encoding='utf-8').read()
    m = re.search(r"\.CLK_PAT\(\{([^}]*)\}\)", t)
    pat = [int(x.split("'h")[1], 16) for x in m.group(1).split(',')][::-1]   # high byte first → lane 7 … 0
    oddr = int(re.search(r"\.CLK_ODDR\(8'h([0-9A-Fa-f]+)\)", t).group(1), 16)
    oa = int(re.search(r"\.ODDR_A\((\d+)\)", t).group(1))
    return pat, oddr, oa


def rtl_identity():
    """Choices that S1 does not define — as in the OSNOVA RTL (found by this link, No. 189): the build lane order (`mcb_word.v`: from the clock
    patterns of `osnova.v`, K1-G; at 0x0101 = 2, 0x0102 = 0 — after load), the output clock position after load (`mcb_out.v`
    PCK_DLY), button arming 2^19 OSC cycles after load (Pwr-3; 62.5 MHz; the trace starts 50 us after load —
    `tb_f1.v` T0). The order is derived here anew, not read from RTL: a rule mismatch is visible in the S1 test (reading 0x0108… of the model and RTL)."""
    lanes = lane_order(*osnova_clocks())
    o = open(os.path.join(FPGA, 'mcb_out.v'), encoding='utf-8').read()
    pck = int(re.search(r"PCK_DLY = 7'd(\d+)", o).group(1))
    arm = int(2 ** 19 * 16.0) - 50_000
    return lanes, pck, arm


def rtl_lane_reset():
    """No. 317: position of the lane data delay lines after load (0x0110+L) — as in the OSNOVA RTL: `mcb_rx.v` DAT_DLY (one value for
    all 8 lanes; `osnova.v`/`mcb_base.v` do not override it). The C1 model has 64 by default (`c1model.c`, assumption of F1.3-A), OSNOVA has 0
    (No. 274): after F1.4-O the app reads 0x0110…0x0117 when the tolerance check runs, and without this the trace diverged from RTL."""
    rx = open(os.path.join(FPGA, 'mcb_rx.v'), encoding='utf-8').read()
    v = int(re.search(r"parameter \[55:0\] DAT_DLY = \{8\{7'd(\d+)\}\}", rx).group(1))
    for f in ('osnova.v', 'mcb_base.v'):
        if 'DAT_DLY' in open(os.path.join(FPGA, f), encoding='utf-8').read():
            raise SystemExit('%s overrides DAT_DLY: rtl_lane_reset() does not parse it' % f)
    return v


class TraceLink(M.ModelLink):
    def __init__(self, trace, lock_ns=LOCK_NS):
        self.exe = M.build(family_build=G.BUILD)
        lanes, self.pclk0, arm = rtl_identity()
        env = dict(os.environ, C1_PIN_TRACE=trace, C1_CLK_LOCK_NS=str(lock_ns), C1_LANES=','.join(map(str, lanes)),
                   C1_BTN_ARM_NS=str(arm), C1_TRACE_GAP_MAX=str(GAP_MAX))
        self.p = subprocess.Popen([self.exe], stdin=subprocess.PIPE, stdout=subprocess.PIPE, env=env)
        self.seq = 0
        self.kind = 'model'
        self.set_design(M.D_FAMILY, G.BUILD, 0x10, G.caps()[:15])     # the trace starts with the app start (P-E5)
        for ln in range(8):                                             # No. 317: lane lines after load — as in RTL
            self.ctl(20, ln, rtl_lane_reset())


def s_pclk(link, ctx):
    r = S.Result('PCLK position via port 0x0104')
    if not S.need_family(r, ctx):
        return r
    p0 = S.pclk_pos(link)
    S.pclk_steps(link, 8)
    p1 = S.pclk_pos(link)
    S.pclk_steps(link, 8, later=False)
    p2 = S.pclk_pos(link)
    r.step('0x0120: %d → 8 steps later → %d → 8 earlier → %d' % (p0, p1, p2), p1 == p0 + 8 and p2 == p0)
    return r.finish()


def s_tb950(link, ctx):
    r = S.Result('clock 950')
    S.tb_try(link, r, 950000)
    return r.finish()


STEPS = {2: ('ident', 'caps', 'after_load', 'clock'), 3: ('ident', 'regs_f1'), 4: ('ident', 'tb950', 'pclk', 'counter', 'header', 'lanes'),
         5: ('ident', 'gen', 'power_f1')}
EXTRA = dict(pclk=s_pclk, tb950=s_tb950)


GAP_MAX = 500_000


def squeeze(lines):
    """(Not used by the trace build: the compression is done by the model, C1_TRACE_GAP_MAX, so that button arming follows the RTL time.) Trace pauses longer than GAP_MAX (app waits of 0.3 s in "0x01 test" and "Power off", polling) are compressed to GAP_MAX: the pins
    do not change during the pause, there is no exchange, the FPGA design is idle; in RTL only the button counters depend on the pause length (the button in the bench is not
    pressed). → (lines, [(t, was ns, became ns)])."""
    out, cut, prev, shift = [], [], None, 0
    for ln in lines:
        if not ln or ln[0] not in 'PRCKH':
            out.append(ln)
            continue
        f = ln.split()
        t = int(f[1])
        if prev is not None and t - prev > GAP_MAX:
            cut.append((prev, t - prev, GAP_MAX))
            shift += t - prev - GAP_MAX
        prev = t
        f[1] = str(t - shift)
        out.append(' '.join(f))
    return out, cut


def run_step(step, out):
    path = os.path.join(out, 'app%d.txt' % step)
    link = TraceLink(path)
    # model PCLK window — all positions (in RTL simulation there is no window: no analog delays); position after load — as in RTL
    link.set_window(0, 127, link.pclk0)
    ctx = S.Ctx(writes=True, build=G.BUILD, log=lambda s: None, sleep=lambda s: None)
    res = []
    try:
        for n in STEPS[step]:
            fn = EXTRA.get(n) or S.ALL[n]
            if n == 'power_f1':
                real = link.tap_probe01

                def tap():                  # after "0x01 test" — check of the hold on RTL ("H": model — 1, the device is not powered off)
                    v = real()
                    link.ctl(CTL_TRACE_HOLD)
                    return v
                link.tap_probe01 = tap
            r = fn(link, ctx)
            res.append(dict(name=r.name, ok=r.ok, steps=r.steps))
        cnt = link.counters()
    finally:
        link.close()
    lines = open(path).read().split('\n')
    squeezed = [tuple(int(x) for x in ln.split()[2:4]) for ln in open(path + '.adr') if ln.startswith('# squeezed')]
    last_t = max(int(ln.split()[1]) for ln in lines if ln and ln[0] in 'PRCKH')
    hold = 0 if cnt['power_off'] else 1
    with open(path, 'w') as f:
        f.write('\n'.join(ln for ln in lines if ln) + '\n')
        f.write('X %d %d\n' % (last_t + 20_000, hold))
    kinds = {k: sum(1 for ln in lines if ln.startswith(k + ' ')) for k in 'PRCKH'}
    rcmp = sum(1 for ln in lines if ln.startswith('R ') and int(ln.split()[2]) >= 0)
    info = dict(step=step, scenarios=res, counters=cnt, lines=kinds, reads_compared=rcmp, t_end_ns=last_t, hold_end=hold,
                squeezed=squeezed,
                model_ok=all(r['ok'] is not False for r in res))
    json.dump(info, open(os.path.join(out, 'app%d.json' % step), 'w'), ensure_ascii=False, indent=1)
    return info


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('out')
    ap.add_argument('--step', type=int, action='append', choices=sorted(STEPS))
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    ok = True
    for st in a.step or sorted(STEPS):
        i = run_step(st, a.out)
        bad = [(r['name'], [t for o, t in r['steps'] if not o]) for r in i['scenarios'] if r['ok'] is False]
        print('step %d: model %s; P/R/C/K lines %s; reads to compare %d; %.2f ms; hold at the end %d%s' % (
            st, 'passed' if i['model_ok'] else 'FAILED', i['lines'], i['reads_compared'], i['t_end_ns'] / 1e6, i['hold_end'],
            ('; ' + str(bad)) if bad else ''))
        ok &= i['model_ok']
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
