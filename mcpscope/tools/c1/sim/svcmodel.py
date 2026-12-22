"""Model of the FPGA design's service part per S1 with the CPU port E pins — for PC tests (C1-A, item 3).

What is modelled (only from the S1 and port E rules; where they are silent, it is stated):
  * CPU R11 port E: PE_CFG0, PE_CFG1, PE_DAT, PE_PUL0 (4-bit fields: 0 input, 1 output, 2 CSI, 7 disabled;
    pulls 2 bits each: 01 up, 10 down; for an input PE_DAT reads the pin level, for an output — what was written) — as in
    the port E model of L1-B (`mcpscope/loader/check/porte/pemodel.c:1-20`, from `r11_ds.txt`);
  * who drives the lines: the FPGA drives PE0, PE2, PE3 while PE1 = 1; D — while PE1 = 1 and while PE1 = PE2 = PE3 = 0;
  * line levels 0 / 1 / X. A released line without a CPU pull: the FPGA pin pull-up (port E rules, row
    "PE1 falling": pe0…pe3 have no PULL_MODE; PE1 reads as 1 🟡) — reaches 1 after PULL_NS, until then keeps
    the previous level; CPU pull-down against the FPGA pull-up — X ("not proven ❓");
  * bus: strobe — PE0 rising edge 0 → 1 while PE1 = 0; address byte (PE3 = PE2 = 1), write (PE2 = 1), read
    (PE2 = PE3 = 0); PE3 = 1, PE2 = 0 — forbidden, counted as a read without data output; the last two
    address bytes; auto-increment; ports and resetting their count by an address byte; after PE1 falls — BLANK clocks without reception and the address forgotten;
  * timings: strobe ≥ 2 SCLK cycles (ADC clock present) or ≥ 1 us (absent); hold of D, PE2, PE3 after
    the rising edge — the same; read byte on D — after 5 SCLK cycles (without the clock — after 1 us: S1 gives no number, the
    CPU obligation "read no earlier than 1 us" is used); a strobe shorter than the limit is passed by the design (worst case);
  * registers (0x0000, 0x0001, 0x0002, 0x0010/11, 0x0018…1B, 0x0020…26, 0x0030…3F, 0x0040/41, 0x006C) and power/button registers
    (0x0003, 0x006C, 0x0B00…0x0B03), others — read 0, a write does nothing;
  * (F2-O) ADC bus clocks: 0x0101 (duty, after load 2 = 3/5), 0x0102 (pattern shift, 0), port 0x0104 with bit 3 = 0
    (bus clock line step bits 2:0, bit 7 — later; at the edges 0/127 there is no step), read 0x0118+n; after load — the CLK_DLY
    of the build ("delay line positions come from the build": parameter clk_dly). The model has no PCLK windows (0x0104 bit 3, 0x0120);
  * without the ADC clock: only 0x0001, 0x006C, 0x0002, 0x0030, 0x0040 (read) and 0x006C, 0x0003 (write) respond,
    the rest reads 0 (worst allowed case); the reply to 0x0001 — no later than ID_READY after load;
  * power and button Pwr-1…Pwr-7 (scope9/scope8 logic per S1: armed after release, press — power off,
    the lock resets arming).
Violations are written to Bench.events: (time ns, label, text). Labels:
  CONTENTION_D, CONTENTION_CTL — a line is driven by both the CPU and the FPGA; FALSE_WRITE — write strobe while the CPU does not drive D;
  X_STROBE — strobe with an unknown level of PE1/PE2/PE3; STROBE_SHORT, HOLD — timings; BLANK_DROP — strobe in
  the blank after PE1 falls; ADDR1 — exchange with a single address byte; FORBIDDEN_A1 — PE3 = 1 with PE2 = 0 at the strobe;
  NOT_READY — strobe before ready; POWER_OFF — power off (0xA5 write or button).
"""
from __future__ import annotations

import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'ref'))
import s1ref as S  # noqa: E402

PIO = 0x01C20800
PE_CFG0, PE_CFG1, PE_CFG2, PE_CFG3 = PIO + 0x90, PIO + 0x94, PIO + 0x98, PIO + 0x9C
PE_DAT, PE_DRV0, PE_DRV1, PE_PUL0, PE_PUL1 = PIO + 0xA0, PIO + 0xA4, PIO + 0xA8, PIO + 0xAC, PIO + 0xB0
PE_REGS = (PE_CFG0, PE_CFG1, PE_CFG2, PE_CFG3, PE_DAT, PE_DRV0, PE_DRV1, PE_PUL0, PE_PUL1)
X = None                       # unknown level
PULL_NS = 5000                 # port E rule P-E5 (c): a weak pull-up needs up to 5 us


class Svc:
    """S1 FPGA design service part (registers, power and button) — without pins."""

    def __init__(self, build=0xC301, map_ver=S.MAP_VERSION, caps: bytes | None = None, date=0x20261128,
                 msps=950, t_ready_ns=0, charge=False, pins_in=0, noclock_press_ms=75.0, noclock_up_ms=10.0,
                 noclock_caps_all=False, clk_dly=(0,) * 8):
        self.duty, self.rot, self.cdly = 2, 0, list(clk_dly)    # F2-O: 0x0101, 0x0102, 0x0118+n after load
        self.build, self.map_ver, self.date = build, map_ver, date
        self.caps = caps if caps is not None else S.Caps(kind=S.KIND_BASE, common={'counter'}).to_bytes()
        self.msps = msps                       # None — no ADC clock
        self.t_ready_ns = t_ready_ns           # from load to the reply to 0x0001 (≤ 100 ms)
        self.charge = charge
        self.pins_in = pins_in                 # {171, 170, 42} — bits 3…1 of 0x0B03 (Pwr-7)
        self.noclock_press_ms, self.noclock_up_ms = noclock_press_ms, noclock_up_ms
        self.noclock_caps_all = noclock_caps_all   # "0x0030 (capabilities)" without the ADC clock: only 0x0030 or the whole table
        self.scr = [0, 0, 0, 0]
        self.tport, self.tcnt, self.tcnt_hi = 0, 0, 0
        self.lock = False
        self.off = False
        self.off_cause = None
        self.lost = False
        self.starts = 1 if msps else 0
        self.writes = []                       # (t, address, byte) — everything accepted as a write
        self.reads = []
        # button: Pwr-1…Pwr-4
        self.pressed = False
        self.armed = False
        self.up_since = 0.0                    # released continuously since this time (ns); None — pressed
        self.cnt_since = None                  # the press count runs since this time
        self.arm_not_before = 0.0
        self.t = 0.0

    # ---- timings
    def T(self):
        return S.sclk_ns(self.msps) if self.msps else None

    def press_ns(self):
        return S.PIT2_TACTS * self.T() if self.msps else self.noclock_press_ms * 1e6

    def up_ns(self):
        return S.PIT3_TACTS * self.T() if self.msps else self.noclock_up_ms * 1e6

    def advance(self, t):
        while True:
            cand = []
            if not self.pressed and not self.armed and not self.lock and self.up_since is not None:
                cand.append((max(self.up_since + self.up_ns(), self.arm_not_before), 'arm'))
            if self.pressed and self.armed and not self.lock and self.cnt_since is not None and not self.off:
                cand.append((self.cnt_since + self.press_ns(), 'off'))
            cand = [c for c in cand if c[0] <= t]
            if not cand:
                break
            tc, what = min(cand)
            self.t = tc
            if what == 'arm':
                self.armed = True
            else:
                self.off, self.off_cause = True, 'button'
        self.t = t

    def set_button(self, t, pressed):
        self.advance(t)
        if pressed == self.pressed:
            return
        self.pressed = pressed
        if pressed:
            self.up_since = None
            self.cnt_since = t if self.armed and not self.lock else None
        else:
            self.up_since = t
            self.cnt_since = None

    def set_lock(self, t, v):
        self.advance(t)
        v = bool(v)
        if v and not self.lock:
            self.armed = False
            self.cnt_since = None
        if not v and self.lock:
            self.arm_not_before = t            # Pwr-4: "lock removed, the design again waits for release per Pwr-3"
        self.lock = v

    def st(self):
        return S.st_byte(self.pressed, self.armed, self.lock, self.off, self.charge)

    def ready(self, t):
        return t >= self.t_ready_ns

    def _minimal(self):
        return self.msps is None

    # ---- registers
    def read(self, t, addr, port_n):
        self.advance(t)
        a = addr
        if self._minimal() and a not in (0x0001, 0x006C, 0x0002, 0x0040) and not (
                a == 0x0030 or self.noclock_caps_all and 0x0030 <= a <= 0x003F):
            v = 0
        elif a == 0x0000:
            v = self.map_ver
        elif a == 0x0001:
            v = S.ID_CYCLE[port_n % 4]
        elif a == 0x0002:
            v = int(self.charge)
        elif a in (0x0010, 0x0011):
            v = (self.build >> (8 * (a - 0x10))) & 0xFF
        elif 0x0018 <= a <= 0x001B:
            v = (self.date >> (8 * (a - 0x18))) & 0xFF
        elif 0x0020 <= a <= 0x0023:
            v = self.scr[a - 0x20]
        elif a == 0x0024:
            v = self.tport
        elif a == 0x0025:
            v = self.tcnt & 0xFF
            self.tcnt_hi = self.tcnt >> 8       # reading the low byte latches the high byte
        elif a == 0x0026:
            v = self.tcnt_hi
        elif 0x0030 <= a <= 0x003F:
            v = self.caps[a - 0x30]
        elif a == 0x0040:
            b = S.state_bytes(self.msps is not None, self.msps is not None, 0, self.pressed, self.armed, self.lock,
                              self.charge, self.lost, self.starts)
            v = b[0]
            self.lost = False                   # bit 7 "since the last read"
        elif a == 0x0041:
            v = self.starts & 0x0F
        elif a == 0x006C:
            k = port_n % 8
            sig = S.signature(self.build, self.st(), self.map_ver)
            v = sig[k] if k < 7 else S.xor(sig[:6]) ^ self.st()     # byte 7 — from the button at the moment of the read
        elif a == 0x0101:
            v = self.duty
        elif a == 0x0102:
            v = self.rot
        elif 0x0118 <= a <= 0x011F:
            v = self.cdly[a - 0x0118]
        elif a == 0x0B00:
            v = int(self.lock)
        elif a == 0x0B01:
            v = self.st()
        elif a == 0x0B03:
            v = (self.pins_in & 0x0E) | int(self.charge)
        else:
            v = 0
        self.reads.append((t, a, v))
        return v

    def write(self, t, addr, v):
        self.advance(t)
        self.writes.append((t, addr, v))
        a = addr
        if self._minimal() and a not in (0x006C, 0x0003):
            return
        if a in (0x0003, 0x0B02):
            if v == 0xA5:                       # Pwr-5: only 0xA5, always, including while locked
                if not self.off:
                    self.off, self.off_cause = True, f'0x{a:04X}=0xA5'
        elif a in (0x006C, 0x0B00):
            self.set_lock(t, v & 1)             # Pwr-4
        elif 0x0020 <= a <= 0x0023:
            self.scr[a - 0x20] = v
        elif a == 0x0024:
            self.tport = v
            self.tcnt = (self.tcnt + 1) & 0xFFFF
        elif a == 0x0025:
            self.tcnt = 0
        elif a == 0x0101:
            self.duty = v
        elif a == 0x0102:
            self.rot = v
        elif a == 0x0104 and not v & 0x08:      # bus clock step v & 7; bit 7 — later (+1), otherwise earlier (−1); at the edge — no step
            ln = v & 7
            self.cdly[ln] = min(127, self.cdly[ln] + 1) if v & 0x80 else max(0, self.cdly[ln] - 1)

    def hold(self):
        return not self.off                     # Pwr-1: pin 6 = 1 after load, without a command


class Bench:
    """CPU port E + lines + S1 design bus + service part (Svc). Time — ns, only via advance()."""

    def __init__(self, svc: Svc | None = None, blank_tacts=S.BLANK_TACTS, blank_ns_noclock=None, reset_cpu=True,
                 cfg0=0x77777777, cfg1=0x77777777, dat=0, pul0=0):
        self.svc = svc or Svc()
        self.t = 0.0
        self.regs = {r: 0 for r in PE_REGS}
        if reset_cpu:
            # after CPU reset: all fields 0x7 (disabled), no pulls (pemodel.c:9-11)
            self.regs.update({PE_CFG0: cfg0, PE_CFG1: cfg1, PE_CFG2: 0x77777777, PE_CFG3: 0x77777777,
                              PE_DAT: dat, PE_PUL0: pul0})
        self.events = []
        self.blank_tacts = blank_tacts
        # no blank is specified without the ADC clock; 119 clocks at the lowest frequency (800) are taken — the longest in the table
        self.blank_ns_noclock = blank_ns_noclock if blank_ns_noclock is not None else S.tacts_ns(S.BLANK_TACTS, 800)
        # bus
        self.cont_d, self.cont_d_since = [], None
        self.bus = S.BusState()
        self.lvl = {0: 1, 1: 1, 2: 1, 3: 1}     # released with the FPGA pull-up: 1
        self.free_since = {p: -1e18 for p in range(4)}
        self.free_prev = {p: 1 for p in range(4)}
        self.blank_until = -1e18
        self.t_fall = None
        self.t_rise = -1e18
        self.pending = None                     # (t_rise, kind, d, pe2, pe3) — hold check
        self.rd = 0xFF
        self.rd_next = None                     # (t_valid, byte)
        self.last_op = None                     # for ADDR1
        self.addr_run = 0
        self.dvals = 0
        self.prev_pe1 = 1
        self.ops = []                           # (t, kind, address, byte)
        self.schedule = []                      # (t, function) — external events (button) at a given moment
        self.addr_last_only = False             # True — stock design model: the address is the last byte (🟡)
        self.cont_d, self.cont_d_since = [], None   # output-contention intervals on D (ns)
        self._resolve()

    # ---- service
    def ev(self, tag, msg):
        self.events.append((self.t, tag, msg))

    def tags(self):
        return [e[1] for e in self.events]

    def _cfg(self, p):
        if p < 8:
            return (self.regs[PE_CFG0] >> (4 * p)) & 0xF
        if p < 16:
            return (self.regs[PE_CFG1] >> (4 * (p - 8))) & 0xF
        return 7

    def _pul(self, p):
        return (self.regs[PE_PUL0] >> (2 * p)) & 3

    def cpu_drives(self, p):
        return self._cfg(p) == 1

    def cpu_d_out(self):
        fields = [self._cfg(8 + i) for i in range(8)]
        return any(f == 1 for f in fields), all(f == 1 for f in fields)

    def fpga_drives_ctl(self):
        return self.lvl[1]                       # 1 / 0 / X

    def fpga_drives_d(self):
        p1, p2, p3 = self.lvl[1], self.lvl[2], self.lvl[3]
        if p1 == 1:
            return 1
        if p1 == 0 and p2 == 0 and p3 == 0:
            return 1
        if p1 == 0 and (p2 == 1 or p3 == 1):
            return 0
        return X

    def _free_level(self, p, fpga_drive):
        """Level of a line not driven by the CPU."""
        if fpga_drive == 1 and p in (0, 2, 3):
            return X                             # the FPGA drives it (stream) — the stream data level is not modelled here
        pul = self._pul(p)
        if pul == 1:
            return 1                             # CPU pull-up and FPGA pull-up
        if pul == 2:
            return X if p in (1, 2, 3) else 0    # pull-down against the FPGA pull-up — not proven (❓)
        # without a CPU pull: the FPGA pull-up brings it to 1 within PULL_NS
        if self.t - self.free_since[p] >= PULL_NS:
            return 1
        return self.free_prev[p]

    def _resolve(self):
        """Recompute the levels of PE0…PE3 (PE1 first) and check output contention."""
        old = dict(self.lvl)
        for p in (1, 0, 2, 3):
            if self.cpu_drives(p):
                self.lvl[p] = (self.regs[PE_DAT] >> p) & 1
                self.free_since[p] = None
            else:
                fd = self.fpga_drives_ctl() if p != 1 else 0
                if fd == 1:
                    self.free_since[p] = None        # the line is driven by the FPGA (streaming): level unknown
                    self.lvl[p] = X
                    continue
                if self.free_since.get(p) is None:
                    self.free_since[p] = self.t
                    self.free_prev[p] = old[p]
                self.lvl[p] = self._free_level(p, fd)
        any_out, _ = self.cpu_d_out()
        fd = self.fpga_drives_d()
        if any_out and fd in (1, X):
            if self.cont_d_since is None:
                self.cont_d_since = self.t
                self.ev('CONTENTION_D', f'D: CPU and FPGA outputs{"" if fd == 1 else " (possibly: PE1…PE3 levels unknown)"}'
                                        f' (PE1={self.lvl[1]} PE2={self.lvl[2]} PE3={self.lvl[3]})')
        elif self.cont_d_since is not None:
            self.cont_d.append((self.cont_d_since, self.t))
            self.cont_d_since = None
        fc = self.fpga_drives_ctl()
        for p in (0, 2, 3):
            if self.cpu_drives(p) and fc in (1, X):
                self.ev('CONTENTION_CTL', f'PE{p}: CPU output while PE1={fc}')
        return old

    def _pins_changed(self, old):
        # PE1 falling: forget the address, blank
        if old[1] == 1 and self.lvl[1] == 0:
            self.bus.step(S.PE1FALL)
            T = self.svc.T()
            self.blank_until = self.t + (self.blank_tacts * T if T else self.blank_ns_noclock)
            self.t_fall = None
        # hold after the rising edge
        if self.pending:
            tr, kind, d, p2, p3 = self.pending
            hold = self._min_ns()
            if self.t < tr + hold:
                if self.lvl[2] != p2 or self.lvl[3] != p3 or (kind == 'W' or kind == 'A') and self._dval() != d:
                    self.ev('HOLD', f'hold of D/PE2/PE3 after the rising edge {self.t - tr:.0f} ns < {hold:.0f} ns')
            else:
                self.pending = None
        if self.lvl[1] is X and old[0] in (0, X) and self.lvl[0] == 1:
            self.ev('X_STROBE', 'PE0 rising edge with an unknown PE1 level')
        if self.lvl[1] != 0:
            return
        if old[0] == 1 and self.lvl[0] == 0:
            self.t_fall = self.t
            if self.t - self.t_rise < self._min_ns():
                self.ev('STROBE_SHORT', f'strobe high level {self.t - self.t_rise:.0f} ns < {self._min_ns():.0f}')
        if old[0] in (0, X) and self.lvl[0] == 1:
            self._strobe(old[0])

    def _min_ns(self):
        T = self.svc.T()
        return S.STROBE_MIN_TACTS * T if T else S.SLOW_STROBE_NS

    def _dval(self):
        return (self.regs[PE_DAT] >> 8) & 0xFF

    def _strobe(self, prev0):
        t = self.t
        self.t_rise = t
        if prev0 is X:
            self.ev('X_STROBE', 'PE0 rising edge from an unknown level')
        low = None if self.t_fall is None else t - self.t_fall
        self.t_fall = None
        p2, p3 = self.lvl[2], self.lvl[3]
        if p2 is X or p3 is X:
            self.ev('X_STROBE', f'strobe with PE2={p2} PE3={p3}: exchange kind unknown; not executed')
            return
        if t < self.blank_until:
            self.ev('BLANK_DROP', f'strobe {self.blank_until - t:.0f} ns before the end of the blank after PE1 fell — not accepted')
            return
        if not self.svc.ready(t):
            self.ev('NOT_READY', 'strobe before the FPGA design is ready (≤ 100 ms)')
            return
        if low is not None and low < self._min_ns():
            self.ev('STROBE_SHORT', f'strobe low level {low:.0f} ns < {self._min_ns():.0f}; byte not accepted')
            return
        any_out, all_out = self.cpu_d_out()
        if p2 == 1 and p3 == 1:
            kind = 'A'
        elif p2 == 1:
            kind = 'W'
        else:
            kind = 'R'
            if p3 == 1:
                self.ev('FORBIDDEN_A1', 'strobe with PE3 = 1, PE2 = 0: counted as a read')
        d = self._dval()
        if kind in ('A', 'W') and not all_out:
            self.ev('FALSE_WRITE', f'{"address" if kind == "A" else "write"} strobe while the CPU does not drive D')
            self.pending = (t, kind, d, p2, p3)
            return
        self.pending = (t, kind, d, p2, p3)
        # address with two bytes
        if kind == 'A':
            self.addr_run = self.addr_run + 1 if self.last_op == 'A' else 1
        else:
            if self.last_op == 'A' and self.addr_run == 1:
                self.ev('ADDR1', f'exchange with a single address byte (0x{self.bus.addr:02X})')
            self.addr_run = 0
        self.last_op = kind
        op = {'A': S.A, 'W': S.W, 'R': S.R}[kind]
        if self.addr_last_only and kind == 'A':
            self.bus.last_addr_byte = False     # stock design: the address is the last byte (not S1)
        k, a, n = self.bus.step(op, d if kind != 'R' else None)
        if self.addr_last_only and kind != 'A':
            self.bus.addr = a                   # and without auto-increment (its 0x01 is read as four bytes in a row)
        if kind == 'A':
            self.ops.append((t, 'A', a, d))
        elif kind == 'W':
            self.svc.write(t, a, d)
            self.ops.append((t, 'W', a, d))
            if self.svc.off and self.svc.off_cause and self.svc.off_cause.startswith('0x'):
                self.ev('POWER_OFF', f'power off by write {self.svc.off_cause}')
        else:
            v = self.svc.read(t, a, n or 0)
            self.ops.append((t, 'R', a, v))
            T = self.svc.T()
            self.rd_next = (t + (S.READ_READY_TACTS * T if T else S.READ_AFTER_STROBE_NS), v)

    # ---- time and registers
    def advance(self, ns):
        t1 = self.t + ns
        while True:
            due = sorted((e for e in self.schedule if e[0] <= t1), key=lambda e: e[0])
            if not due:
                break
            te, fn = due[0]
            self.schedule.remove(due[0])
            self._advance_to(max(te, self.t))
            fn()
        self._advance_to(t1)

    def at(self, t, fn):
        self.schedule.append((t, fn))

    def _advance_to(self, t1):
        # read byte readiness and pull settling — events inside the interval
        steps = []
        if self.rd_next and self.rd_next[0] <= t1:
            steps.append(self.rd_next[0])
        for p in range(4):
            fs = self.free_since.get(p)
            if fs is not None and self.t < fs + PULL_NS <= t1:
                steps.append(fs + PULL_NS)
        for ts in sorted(steps):
            self.t = ts
            if self.rd_next and self.rd_next[0] <= ts:
                self.rd = self.rd_next[1]
                self.rd_next = None
            old = self._resolve()
            self._pins_changed(old)
        self.t = t1
        old = self._resolve()
        self._pins_changed(old)
        self.svc.advance(self.t)

    def write(self, reg, val):
        val &= 0xFFFFFFFF
        if reg not in self.regs:
            self.ev('OTHER_REG', f'write 0x{reg:08X}')
            return
        self.regs[reg] = val
        old = self._resolve()
        self._pins_changed(old)

    def read(self, reg):
        if reg != PE_DAT:
            return self.regs.get(reg, 0)
        v = self.regs[PE_DAT] & ~0xFF0F
        for p in range(4):
            v |= ((self.regs[PE_DAT] >> p) & 1 if self.cpu_drives(p) else (self.lvl[p] or 0)) << p
        fd = self.fpga_drives_d() == 1 and self.svc.ready(self.t)
        for i in range(8):
            p = 8 + i
            if self.cpu_drives(p):
                b = (self.regs[PE_DAT] >> p) & 1
            elif fd:
                b = (self.rd >> i) & 1
            else:
                b = 1                            # released: FPGA pin pull-up (port E rules, row 1)
            v |= b << p
        return v

    # ---- button and the rest
    def button(self, pressed):
        self.svc.set_button(self.t, pressed)

    def hold(self):
        self.svc.advance(self.t)
        return self.svc.hold()


class StockSvc(Svc):
    """Not S1: the stock design reply as the loader expects it (A5 A5 5A 5A 5A 5A 5A 5A — fpga_id.c:44);
    reg. 0x02 bit 0 — charge flag. For the test "the loader does not touch 0x6C of the stock design"."""

    def read(self, t, addr, port_n):
        self.advance(t)
        if addr == 0x0001:
            v = 0xA5 if port_n < 2 else 0x5A
        elif addr == 0x0002:
            v = int(self.charge)
        else:
            v = 0
        self.reads.append((t, addr, v))
        return v

    def write(self, t, addr, v):
        self.advance(t)
        self.writes.append((t, addr, v))
        if addr == 0x0003 and v & 1:            # the stock design powers off on 0x01 in 0x03
            self.off, self.off_cause = True, 'stock 0x03'


class OddSvc(Svc):
    """S1, but corrupted on request: letters — signature letters; bad_sum — byte 7 always wrong; id_bytes — own 0x0001 reply."""

    def __init__(self, letters=b'S9', bad_sum=False, id_bytes=None, **kw):
        super().__init__(**kw)
        self.letters, self.bad_sum, self.id_bytes = letters, bad_sum, id_bytes

    def read(self, t, addr, port_n):
        if addr == 0x0001 and self.id_bytes is not None:
            return self.id_bytes[port_n % len(self.id_bytes)]
        if addr == 0x006C:
            self.advance(t)
            sig = bytearray(S.signature(self.build, self.st(), self.map_ver))
            sig[0:2] = self.letters
            k = port_n % 8
            v = sig[k] if k < 7 else S.xor(sig[:7]) ^ (0x40 if self.bad_sum else 0)
            self.reads.append((t, addr, v))
            return v
        return super().read(t, addr, port_n)


def stock_bench(**kw):
    """Stock design model on the bus: the address is the last byte, no auto-increment."""
    b = Bench(StockSvc(**kw))
    b.addr_last_only = True
    return b


def cpu_after_stock(b: Bench, state='idle'):
    """Port E as the stock firmware leaves it (fpga_bus_init_gpio): PE0…PE3 outputs,
    PE0 = 1, PE1 = 0, D inputs; 'write' — after its write (D outputs, PE2 = 1, PE3 = 0, byte on D); 'read' — after a read
    (D inputs, PE2 = PE3 = 0). Foreign nibbles PE4…PE7 — 7."""
    b.write(PE_PUL0, 0)
    b.write(PE_DAT, 0x00004205 if state == 'write' else 0x00000001)
    b.write(PE_CFG0, 0x77771111)
    b.write(PE_CFG1, 0x11111111 if state == 'write' else 0)
    b.advance(10_000)
    b.events.clear()
    return b
