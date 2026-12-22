"""Test "signature against the loader code" (per the S1 spec) for the OSNOVA (base) FPGA design at the RTL level (F1-A).

How: the real identification, button-lock, charge-flag and power-off functions of the new loader (`mcpscope/loader/src/
fpga_id.c`, bus `pe_bus.c`; built for the PC by the C1 tool `tools/c1/sim/ldrharness.py`, the loader files are not changed)
are executed against the model of the S1 service part (`tools/c1/sim/svcmodel.py`) with the OSNOVA build identity. Every change
of the processor port E pins (direction, level, pull) and every read of the port data register is recorded with a time —
this is the loader trace. The RTL bench (`tb_f1.v`, scenario ldr) applies the same trace to the FPGA design pins and at each read moment
compares the byte on D with the model byte. If all bytes match, the loader behaves against RTL the same as against the model
(its decisions depend only on the bytes read), and the model is the S1 reference (C1-A).

Trace line format: "P t pe_out pe_lvl pull0 pull2 pull3 D_out D_lvl" (t — ns; masks: PE0…PE3 and D0…D7; pull 0 none,
1 up, 2 down) and "R t expected" (expected = −1 — the FPGA does not drive D, do not compare); at the end "X t hold" — the state of pin 6 per
the model. Exit 0 — the trace is written; the identification result is printed."""
from __future__ import annotations

import argparse
import json
import os
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
C1 = os.path.abspath(os.path.join(HERE, '..', 'c1'))
sys.path.insert(0, os.path.join(C1, 'ref'))
sys.path.insert(0, os.path.join(C1, 'sim'))
sys.path.insert(0, HERE)
import s1ref as S  # noqa: E402
import svcmodel as M  # noqa: E402
import ldrharness as H  # noqa: E402
import gen_f1 as G  # noqa: E402


class TraceBench(M.Bench):
    def __init__(self, *a, **kw):
        self.trace = []
        self._last = None
        super().__init__(*a, **kw)

    def _pins(self):
        drv = val = 0
        for p in range(4):
            if self.cpu_drives(p):
                drv |= 1 << p
            val |= ((self.regs[M.PE_DAT] >> p) & 1) << p
        pull = [self._pul(p) for p in (0, 2, 3)]
        dd = dv = 0
        for i in range(8):
            if self.cpu_drives(8 + i):
                dd |= 1 << i
            dv |= ((self.regs[M.PE_DAT] >> (8 + i)) & 1) << i
        return (drv, val & drv, pull[0], pull[1], pull[2], dd, dv & dd)

    def _log(self):
        st = self._pins()
        if st != self._last:
            self._last = st
            self.trace.append(('P', self.t) + st)

    def write(self, reg, val):
        super().write(reg, val)
        self._log()

    def read(self, reg):
        v = super().read(reg)
        if reg == M.PE_DAT:
            # only the byte set up by the register read strobe and already ready per the model is compared (before the first read the byte on D
            # is not defined by S1; between the strobe edge and the byte being ready — neither)
            seen = any(o[1] == 'R' for o in self.ops)
            fd = seen and self.rd_next is None and self.fpga_drives_d() == 1 and self.svc.ready(self.t) and not self.cpu_d_out()[0]
            self.trace.append(('R', self.t, self.rd if fd else -1))
        return v


def make(msps, out, so=None):
    svc = G.svc(msps, noclock_caps_all=True)
    b = TraceBench(svc)
    M.cpu_after_stock(b, 'idle')
    b.trace = [t for t in b.trace if t[0] == 'P'][-1:]          # initial port state after the stock firmware
    b.trace = [('P', 0.0) + t[2:] for t in b.trace]
    if so is None:
        so = H.build(tempfile.mkdtemp(prefix='f1ldr'))
    L = H.Loader(so, b)
    res = {}
    res['identify'] = L.identify()
    res['check_design'] = L.check_design(G.BUILD)[0]
    res['lock_set'] = L.lock_set(G.BUILD)
    res['identify_locked'] = L.identify()
    res['lock_clear'] = L.lock_clear()
    res['charge'] = L.charge()
    rc, caps = L.regr(0x0030, 16)
    res['regr_caps'] = (rc, caps.hex())
    t_before_off = b.t
    res['power_off'] = L.power_off()
    b.advance(20_000)
    bad = [e for e in b.events if e[1] not in ('POWER_OFF',)]
    with open(out, 'w') as f:
        for t in b.trace:
            if t[0] == 'P':
                f.write('P %d %d %d %d %d %d %d %d\n' % ((int(round(t[1])),) + t[2:]))
            else:
                f.write('R %d %d\n' % (int(round(t[1])), t[2]))
        f.write('X %d %d\n' % (int(round(b.t)), int(b.hold())))
    res['t_power_off_ns'] = t_before_off
    res['reads'] = sum(1 for t in b.trace if t[0] == 'R' and t[2] >= 0)
    res['events'] = bad
    res['caps_model'] = G.caps().hex()
    return res


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('out')
    ap.add_argument('--msps', type=int, default=0, help='0 — no ADC clock')
    a = ap.parse_args()
    r = make(a.msps or None, a.out)
    def conv(x):
        if isinstance(x, (bytes, bytearray)):
            return x.hex()
        if isinstance(x, dict):
            return {k: conv(v) for k, v in x.items()}
        if isinstance(x, (list, tuple)):
            return [conv(v) for v in x]
        return x
    print(json.dumps(conv(r), ensure_ascii=False))
    ok = (r['identify']['kind'] == H.FID_S9 and r['identify']['build'] == G.BUILD and r['identify']['why'] == 0
          and r['regr_caps'][1] == G.caps().hex() and not r['events'])
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
