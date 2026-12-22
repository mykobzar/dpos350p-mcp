"""Cross-check of the C1 models (C1-S integration; C1-B finding No. 144): the C1-B scenarios on the C1-A model of the service part.

C1 plan criterion "the scenarios pass on the FPGA design model". C1-B has its own FPGA design model (`model/c1model.c`),
C1-A has its own (`sim/svcmodel.py` `Svc` + `ref/s1ref.py` `BusState`, i.e. the S1 reference). Here they are brought together without changing
the specifications and without changing the app code:

  * `SvcLink` — the same link as `model.ModelLink` (the real `fpga_bus.c`, `fpga_cmds.c`, `c1_cmds.c`, `proto.c`
    of the app on the PC), but `c1model.c` is started with the `C1_EXT_SVC` variable: every strobe of the family FPGA design (address byte,
    data byte, read) and every PE1 fall come here, where the C1-A model executes them (`BusState.step` → `Svc.read/write`), and the read
    byte the app sees on D is the answer of the C1-A model. The own C1-B model computes the same in parallel, and every
    read-byte mismatch is logged (`mismatches()`).
  * The blank after a PE1 fall — as in C1-A (`svcmodel.Bench._pins_changed`: 119 SCLK clocks at 950 MS/s); a strobe in the blank
    is not executed and is written to `events` (`BLANK_DROP`).
  * A strobe with PE3 = 1, PE2 = 0 (the forbidden combination A1.1): in C1-A it "counts as a read", in C1-B it is not executed; here —
    as in C1-A, with the `FORBIDDEN_A1` event (the app does not do this — the port E test catches it).

Lane clocks (0x0101, 0x0102, 0x0104 without bit 3, 0x0118+n; F2-O) are known to both models; the values after loading are CLK_DLY from
the source of the FPGA design of the same kind (`mcpscope/fpga/osnova.v` or `fpga/fast/fast.v`), the same for both (`clk_dly_of`).

What the C1-A model lacks: the output blocks (A6 PCLK window 0x0104 bit 3/0x0120, A8.3 0x0A00…0x0A33, capture). The "window", "counter",
"frame" scenarios are therefore not cross-checked on it — the C1-A model reads the registers of these blocks as 0 (A2.4 "no register"), and this is recorded as
a limit of the cross-check, not as a disagreement of the choice.
"""
import os
import struct
import subprocess
import sys
import threading

from mcpscope.tools.c1.scen import model as M
from mcpscope.tools.l1 import link as L

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'sim'))
sys.path.insert(0, os.path.join(HERE, '..', 'ref'))
import s1ref as S  # noqa: E402
import svcmodel as SM  # noqa: E402

CTL_EXT_LOG = 10
CTL_CLK_DLY = 46                       # c1model.c: CLK_DLY of the FPGA design (values of 0x0118+n after loading)
FPGA = os.path.abspath(os.path.join(HERE, '..', '..', '..', 'fpga'))


def clk_dly_of(caps15):
    """CLK_DLY of the FPGA design of the kind given in the capability table (0x0031: 1 BASE, 2 FAST) — from its source, lanes 0…7."""
    import re
    src = {1: 'osnova.v', 2: 'fast/fast.v'}[caps15[1]]
    m = re.search(r"\.CLK_DLY\(\{([^}]*)\}\)", open(os.path.join(FPGA, src), encoding='utf-8').read())
    v = [int(x.split("'d")[1]) for x in m.group(1).split(',')]
    return tuple(reversed(v))          # {lane 7, …, lane 0}


def caps16(caps15=M.CAPS_BASE):
    b = bytes(caps15[:15])
    return b + bytes([S.xor(b)])


class SvcLink(M.ModelLink):
    """Link: the C1 app (the real files) + the family FPGA design by the C1-A model. FPGA design — family only."""

    def __init__(self, build_no=M.MODEL_BUILD, mapv=0x10, caps=M.CAPS_BASE, msps=950, exe=None, **svc_kw):
        self.exe = exe or M.build()
        self.msps, self.svc_kw = msps, svc_kw
        self.events = []
        self.ops = []
        self._new_svc(build_no, mapv, caps)
        c2p_r, c2p_w = os.pipe()            # C → Python: strobes
        p2c_r, p2c_w = os.pipe()            # Python → C: answer byte
        env = dict(os.environ, C1_EXT_SVC='%d,%d' % (c2p_w, p2c_r))
        self.p = subprocess.Popen([self.exe], stdin=subprocess.PIPE, stdout=subprocess.PIPE, env=env,
                                  pass_fds=(c2p_w, p2c_r))
        os.close(c2p_w)
        os.close(p2c_r)
        self._rx, self._tx = c2p_r, p2c_w
        self._th = threading.Thread(target=self._serve, daemon=True)
        self._th.start()
        self.seq = 0
        self.kind = 'model-a'
        self.set_design(M.D_FAMILY, build_no, mapv, caps)

    # ---- C1-A model
    def _new_svc(self, build_no, mapv, caps):
        self.svc = SM.Svc(build=build_no, map_ver=mapv, caps=caps16(caps), msps=self.msps, clk_dly=clk_dly_of(caps), **self.svc_kw)
        self.bus = S.BusState()
        self.blank_until = -1e18

    def _rd(self, n):
        b = b''
        while len(b) < n:
            k = os.read(self._rx, n - len(b))
            if not k:
                return None
            b += k
        return b

    def _serve(self):
        while True:
            m = self._rd(10)
            if m is None:
                return
            op, d = chr(m[0]), m[1]
            t = float(struct.unpack_from('<Q', m, 2)[0])
            os.write(self._tx, bytes([self._step(op, d, t)]))

    def _step(self, op, d, t):
        if op == 'F':
            self.bus.step(S.PE1FALL)
            self.blank_until = t + S.BLANK_TACTS * self.svc.T()
            return 0
        if t < self.blank_until:
            self.events.append((t, 'BLANK_DROP', op, d))
            return 0xFF
        if op == 'X':
            self.events.append((t, 'FORBIDDEN_A1', op, d))
            op = 'R'
        if op == 'A':
            _, a, _ = self.bus.step(S.A, d)
            self.ops.append(('A', a, d))
            return 0
        if op == 'W':
            _, a, _ = self.bus.step(S.W, d)
            self.svc.write(t, a, d)
            self.ops.append(('W', a, d))
            return 0
        _, a, n = self.bus.step(S.R)
        v = self.svc.read(t, a, n or 0)
        self.ops.append(('R', a, v))
        return v

    # ---- control (like ModelLink, plus the C1-A model)
    def set_design(self, design, build_no=M.MODEL_BUILD, mapv=0x10, caps=M.CAPS_BASE, bad_caps_sum=False):
        if design != M.D_FAMILY or bad_caps_sum:
            raise ValueError('SvcLink: only a family FPGA design with a valid table (the C1-A model knows no other)')
        # F2-O: first the C1-B model control — its answer comes when the model is idle (app_start at process start and
        # the previous exchange are finished; no strobes in flight), and only then the C1-A model is replaced. Before, the replacement went at once and under
        # load hit the app_start strobes — the cross-check lost the address byte (0x0001 mismatches, 2 of 15 runs on ROG).
        self.ctl(CTL_CLK_DLY, *clk_dly_of(caps))   # the C1-B model gets the same CLK_DLY (from this load)
        self._new_svc(build_no, mapv, caps)
        super().set_design(design, build_no, mapv, caps, bad_caps_sum)
        for ln in range(8):     # No. 317: lane lines 0x0110+L after loading are 0, as in the C1-A model and in BASE (DAT_DLY 0, No. 274);
            self.ctl(20, ln, 0)  # the C1-B model defaults to 64 — since F1.4-O the app reads them at admission

    def set_charge(self, v):
        self.svc.charge = bool(v)
        super().set_charge(v)

    def hang_address_byte(self, b):
        self.bus.addr, self.bus.last_addr_byte = b, True
        super().hang_address_byte(b)

    def mismatches(self):
        """→ (strobes sent to the C1-A model; [(address, C1-B model byte, C1-A model byte)])."""
        b = self.ctl(CTL_EXT_LOG)
        n, k = struct.unpack_from('<II', b)
        out = [(b[8 + 4 * i] | b[9 + 4 * i] << 8, b[10 + 4 * i], b[11 + 4 * i]) for i in range(min(k, (len(b) - 8) // 4))]
        return n, out

    def close(self):
        super().close()
        for fd in (self._rx, self._tx):
            try:
                os.close(fd)
            except OSError:
                pass


__all__ = ['SvcLink', 'L']
