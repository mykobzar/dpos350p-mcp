#!/usr/bin/env python3
"""fnirsi-fm R3-v: bit-exact reference of the rad_aud audio path (common/fpga/rad/rad_audio.v) and testbench checks.

Definition — per the RADIO FPGA spec §5.3 with the refinements from the rad_audio.v header (revision 2: pipeline — target t, source switch
(hold cycle), queue flags empty_r/ge_r/alive_r are registers; glide g − (g >>> k) − (g > 0); watchdog —
in 16-cycle segments; polyphase form of the CIC N = 3 response; free-running phase).
The reference computes the clk_dac domain cycle by cycle. Its inputs on each cycle are what the DAC domain received across the clock crossings
(bit 0 of 0x0900 after the synchronizer, the "clear" command, the RESUME copy res_d — checked to change only in OFF, the write pointer as the DAC sees it); everything else —
state, phase, queue (samples are taken from the testbench list of accepted samples, the ±L limit is applied here), interpolator,
glide, window, watchdog, DAC code — the reference computes itself and compares with the DUT on every cycle (DAC code, state, rptr).
The clock crossings themselves are checked separately by the testbench (tb_aud.v: pointers are monotonic, do not overtake, no overwrite of unread data).

    aud_model.py gen <dir>                 — sample streams for the testbench (sine.hex, win.hex, rnd.hex)
    aud_model.py check <log dir> [--need-vclamp]  — compares dac.log / acc.log, result line "model: correct" (exit 0)
"""
import math
import os
import random
import sys

L = 3000
WD_T = 1200                       # watchdog: number of 16-cycle clk_dac segments
MID = 8192
OFF, PLAY, UNDER, OFFING = 0, 1, 2, 3
STEP_OFF = 23                     # §5.3: largest code step outside PLAY (6000 >> 8)
STEP_PLAY = ((2 * L) >> 8) + 1    # 24: glide step at |g| ≤ 6000, k = 8 (on top of the signal step in PLAY)
T_UNDER = 960                     # ramp-down on underrun ≤ 5 ms (192 kHz)
T_OFFING = 3840                   # switch-off ≤ 20 ms
H = [1, 3, 6, 10, 12, 12, 10, 6, 3, 1]   # CIC N = 3, R = 4 response (convolution of three length-4 windows)
# coefficients (a, b, c) for s0, s1, s2 by phase ph (before the edge)
COEF = {1: (1, 12, 3), 2: (3, 12, 1), 3: (6, 10, 0), 0: (10, 6, 0)}


def clampL(a):
    return L if a > L else (-L if a < -L else a)


def s16(v):
    v &= 0xFFFF
    return v - 0x10000 if v & 0x8000 else v


def asr4(a):
    return a >> 4                 # Python >> is an arithmetic shift (floor)


class Model:
    """clk_dac domain of rad_aud, revision 2 (pipeline): all registers update at once from the values before the edge."""

    def __init__(self):
        self.st = OFF; self.c16 = 0; self.wd_blk = 0; self.wdc = 0
        self.s0 = self.s1 = self.s2 = 0
        self.t = 0; self.tsel = 0; self.hold = 0; self.g = 0; self.w = 0
        self.empty_r = 1; self.ge_r = 0; self.alive_r = 0; self.clrd = 0
        self.rptr_un = 0          # index into the list of accepted samples (rptr = rptr_un mod 4096)

    @property
    def dac(self):
        return MID + self.w

    def step(self, en_s, clrx, resume, wb, wb_next, smp):
        """One clk_dac edge. wb — write pointer (12 bit) before the edge, wb_next — after it (for the "alive" flag)."""
        st = self.st
        ph = self.c16 & 3
        play = st == PLAY
        stb = ph == 0
        active = st in (PLAY, UNDER)
        tick = self.c16 == 15
        alive = self.alive_r
        fire = active and not alive and tick and self.wdc == WD_T - 1
        take = stb and play and not self.empty_r
        st_n = st
        und_ev = False
        if st == OFF:
            if en_s and not self.wd_blk and self.ge_r and not clrx and not self.clrd:
                st_n = PLAY
        elif st == PLAY:
            if (not en_s) or fire:
                st_n = OFFING
            elif stb and self.empty_r:
                st_n = UNDER; und_ev = True
        elif st == UNDER:
            if (not en_s) or fire:
                st_n = OFFING
            elif self.ge_r:
                st_n = PLAY
        else:
            if self.g == 0 and not self.tsel and not self.hold:
                st_n = OFF
        # interpolator (values before the edge)
        a, b, c = COEF[ph]
        fsum = a * self.s0 + b * self.s1 + c * self.s2
        assert abs(fsum) < (1 << 16), fsum
        y = asr4(fsum)
        tv = self.t - self.g
        vclamp = (tv > L or tv < -L) and st != OFF and not self.hold
        v = clampL(tv)
        k = 11 if st == OFFING else 8
        g_gl = self.g - (self.g >> k) - (1 if self.g > 0 else 0)     # >> in Python is arithmetic (floor)
        g_sw = self.t - self.w
        # queue flags
        rbin = self.rptr_un & 0xFFF
        dfill = (wb - rbin) & 0xFFF
        # register update
        newx = None
        if clrx and st == OFF:
            self.rptr_un += dfill
        elif take:
            newx = clampL(s16(smp(self.rptr_un)))
            self.rptr_un += 1
        if stb:
            self.s2, self.s1 = self.s1, self.s0
            if newx is not None:
                self.s0 = newx
        self.empty_r = 1 if dfill == 0 else 0
        self.ge_r = 1 if dfill >= resume else 0
        self.alive_r = 1 if wb_next != wb else 0
        self.clrd = clrx
        self.wd_blk = 1 if fire else (0 if not en_s else self.wd_blk)
        if alive or not active or fire:
            self.wdc = 0
        elif tick:
            self.wdc += 1
        self.c16 = (self.c16 + 1) & 15
        w_n = 0 if st == OFF else (self.w if self.hold else v)
        g_n = g_sw if self.hold else g_gl
        assert -8192 <= g_n < 8192, g_n
        hold_n = 1 if play != bool(self.tsel) else 0
        self.t = y if play else 0
        self.tsel = 1 if play else 0
        self.hold = hold_n
        self.w = w_n
        self.g = g_n
        self.st = st_n
        return dict(v=v, vclamp=vclamp, fire=fire, und=und_ev, take=take, stb=stb, y=y)


def gen(d):
    os.makedirs(d, exist_ok=True)
    n = 65536
    # 1 kHz sine at 48 kS/s, 2 500 codes, 50 ms ramp-up (raised cosine) — as the CPU does (§5.7)
    sine = []
    for i in range(n):
        env = 0.5 - 0.5 * math.cos(math.pi * min(i, 2400) / 2400)
        sine.append(int(round(2500 * env * math.sin(2 * math.pi * 1000 * i / 48000))))
    # window: extreme values, random int16, ±3000 jumps, sine above the window
    rnd = random.Random(20261218)
    win = []
    while len(win) < n:
        kind = rnd.randrange(6)
        m = rnd.randrange(8, 200)
        for j in range(m):
            if kind == 0:
                win.append(32767 if j & 1 else -32768)
            elif kind == 1:
                win.append(rnd.randrange(-32768, 32768))
            elif kind == 2:
                win.append(3000 if (j // 4) & 1 else -3000)
            elif kind == 3:
                win.append(int(round(5000 * math.sin(2 * math.pi * j / 37))))
            elif kind == 4:
                win.append(rnd.choice([3000, 3001, -3000, -3001, 2999, -2999, 0x7FFF, -0x8000]))
            else:
                win.append(rnd.randrange(-3500, 3501))
    win = win[:n]
    # stress: sines of various frequency and amplitude, noise, steps
    srnd = []
    rnd = random.Random(7)
    while len(srnd) < n:
        m = rnd.randrange(50, 1500)
        kind = rnd.randrange(4)
        f = rnd.uniform(100, 20000)
        A = rnd.uniform(0, 3300)
        for j in range(m):
            if kind == 0:
                srnd.append(int(A * math.sin(2 * math.pi * f * j / 48000)))
            elif kind == 1:
                srnd.append(rnd.randrange(-int(A) - 1, int(A) + 1))
            elif kind == 2:
                srnd.append(int(A) if (j // 24) & 1 else -int(A))
            else:
                srnd.append(rnd.randrange(-32768, 32768))
    srnd = srnd[:n]
    for name, arr in (("sine", sine), ("win", win), ("rnd", srnd)):
        with open(os.path.join(d, name + ".hex"), "w") as f:
            for v in arr:
                f.write("%04x\n" % (v & 0xFFFF))


def check(d, need_vclamp=False):
    acc = []
    with open(os.path.join(d, "acc.log")) as f:
        for ln in f:
            p = ln.split()
            if len(p) >= 2 and p[1] == "1":
                acc.append(int(p[0], 16))
    rows = []
    with open(os.path.join(d, "dac.log")) as f:
        for ln in f:
            p = ln.split()
            if len(p) == 7:
                rows.append(tuple(int(x) for x in p))
    m = Model()

    def smp(i):
        if i >= len(acc):
            raise IndexError("taking sample %d, only %d accepted" % (i, len(acc)))
        return acc[i]

    errs = 0
    first = []
    outs, refs, tsl, hlds, sts, gs, vcl = [], [], [], [], [], [], []
    xz, ys = [], []
    nvclamp = 0
    nfire = nund = ntake = 0
    win_bad = 0
    res_bad = 0; prev_res = None; prev_st = OFF
    for n in range(len(rows) - 1):
        en_s, clrx, resume, wb, dac, st, rptr = rows[n]
        if prev_res is not None and resume != prev_res and prev_st != OFF:
            res_bad += 1          # the RESUME copy in the DAC domain changed outside OFF
            if len(first) < 5:
                first.append("clock %d: RESUME %d → %d in state %d (not OFF)" % (n, prev_res, resume, prev_st))
        prev_res = resume; prev_st = m.st
        wb_next = rows[n + 1][3]
        if not (MID - L <= dac <= MID + L):
            win_bad += 1
        if (dac, st, rptr) != (m.dac, m.st, m.rptr_un & 0xFFF):
            errs += 1
            if len(first) < 5:
                first.append("clock %d: DUT code %d state %d rptr %d; reference %d %d %d" %
                             (n, dac, st, rptr, m.dac, m.st, m.rptr_un & 0xFFF))
        sts.append(m.st); gs.append(m.g); outs.append(dac - MID)
        refs.append(m.t if m.tsel else 0); tsl.append(m.tsel); hlds.append(m.hold)
        ph_before = m.c16 & 3
        r = m.step(en_s, clrx, resume, wb, wb_next, smp)
        vcl.append(r["vclamp"])
        nvclamp += r["vclamp"]; nfire += r["fire"]; nund += r["und"]; ntake += r["take"]
        # for the independent interpolator check: the sample that entered on the strobe (new s0), otherwise 0
        xz.append(m.s0 if ph_before == 0 else None)
        ys.append(r["y"])
    N = len(rows) - 1
    # --- 1. independent response check: y = floor(Σ H[k]·xu[n−D−k] / 16), xu — samples on strobes, otherwise 0
    xu = [0 if x is None else x for x in xz]
    cic_ok = None
    for D in range(0, 8):
        ok = True
        for n in range(20, N):
            acc_ = 0
            for k in range(10):
                j = n - D - k
                if j >= 0:
                    acc_ += H[k] * xu[j]
            if (acc_ >> 4) != ys[n]:
                ok = False
                break
        if ok:
            cic_ok = D
            break
    # --- 2. clicks in the DUT code: output o[n] = code − 8192 follows the target r[n−1] (t is a register, w = clamp(t − g) on the next
    # edge). Target 0 (outside PLAY): output step ≤ 23. Target is the signal: output step beyond the target step ≤ 24 (except cycles where the output
    # window is active). Source switch and hold cycle: output step ≤ 23 + the largest nearby target step (entering PLAY — with the signal step).
    max_extra = 0; max_off_step = 0; max_sw = 0; sw_bad = 0; where = -1
    for n in range(1, N - 1):
        do = outs[n + 1] - outs[n]
        i = n - 1                                  # target from which the output o[n + 1] is computed
        if sts[i] == OFF and sts[n] == OFF:
            continue
        sw = tsl[i] != tsl[n] or hlds[i] or hlds[n] or (i > 0 and (hlds[i - 1] or tsl[i - 1] != tsl[i]))
        if sw:
            near = max(abs(refs[j + 1] - refs[j]) for j in range(max(0, i - 3), min(N - 1, n + 3)) if tsl[j] and tsl[j + 1]) \
                if any(tsl[j] and tsl[j + 1] for j in range(max(0, i - 3), min(N - 1, n + 3))) else 0
            max_sw = max(max_sw, abs(do))
            if abs(do) > STEP_OFF + near:
                sw_bad += 1
        elif tsl[i] and tsl[n]:
            if vcl[i] or vcl[n] or (i > 0 and vcl[i - 1]):
                continue
            e = abs(do - (refs[n] - refs[i]))
            if e > max_extra:
                max_extra = e; where = n
        else:
            max_off_step = max(max_off_step, abs(do))
    # --- 3. ramp-down durations
    t_under = 0; t_off = 0
    n = 0
    while n < N:
        if sts[n] == UNDER and (n == 0 or sts[n - 1] == PLAY):
            j = n
            while j < N and sts[j] == UNDER and (j < n + 3 or gs[j] != 0):   # the first cycles are the source switch
                j += 1
            t_under = max(t_under, j - n)
        if sts[n] == OFFING and (n == 0 or sts[n - 1] != OFFING):
            j = n
            while j < N and sts[j] == OFFING:
                j += 1
            t_off = max(t_off, j - n)
        n += 1
    ok = errs == 0 and res_bad == 0 and win_bad == 0 and cic_ok is not None and max_extra <= STEP_PLAY and max_off_step <= STEP_OFF and sw_bad == 0 \
        and t_under <= T_UNDER \
        and t_off <= T_OFFING and (nvclamp > 0 or not need_vclamp)
    print("clk_dac clocks %d, samples taken %d (accepted %d), underruns %d, watchdog %d" % (N, ntake, len(acc), nund, nfire))
    print("check against the reference (DAC code, state, rptr): mismatches %d; RESUME changed outside OFF: %d" % (errs, res_bad))
    for s in first:
        print("  MISMATCH " + s)
    print("window 0x2000 ± %d: outside the window %d clocks; output window active %d clocks%s" %
          (L, win_bad, nvclamp, " (must be > 0)" if need_vclamp else ""))
    print("interpolator = convolution with the CIC N=3 R=4 response: %s" % ("yes, delay %d" % cic_ok if cic_ok is not None else "NO"))
    print("clicks: step outside PLAY (target 0) %d (limit %d); in PLAY beyond the target step %d (limit %d, clock %d); "
          "on a source change %d (over the limit %d times)" % (max_off_step, STEP_OFF, max_extra, STEP_PLAY, where, max_sw, sw_bad))
    print("ramp-down on underrun %d clocks (≤ %d), switch-off %d clocks (≤ %d)" % (t_under, T_UNDER, t_off, T_OFFING))
    print("MODEL: %s" % ("PASS" if ok else "ERRORS"))
    return ok


if __name__ == "__main__":
    if len(sys.argv) >= 3 and sys.argv[1] == "gen":
        gen(sys.argv[2])
    elif len(sys.argv) >= 3 and sys.argv[1] == "check":
        sys.exit(0 if check(sys.argv[2], "--need-vclamp" in sys.argv) else 1)
    else:
        print(__doc__); sys.exit(2)
