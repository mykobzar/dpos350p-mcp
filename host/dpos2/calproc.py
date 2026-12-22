"""Calibration procedures of queue 1 (stage 1.4, file format S3 — `docs/05-scope/calibration.md`). Python only controls and computes.

Three layers:
  1. Computations (pure functions): PCLK window, data transition bands and latches, clock
     shift, lane correction, scale, nonlinearity table, ENOB/SFDR, parsing of core answers.
  2. `Bare` — commands of the bare core (`fw/core`: FPGA_ARM/REGW/REGR/CAPTURE 0x0F50…, CH_SET/AUTOZERO/ZERO_GET 0x0100…,
     TB_SET 0x0110, GET_STATUS) and `Runner` — steps with a plan (--dry-run), battery before and during (stop at ≤ 2/10),
     relays no more often than 5/s (200 ms gate on the PC; the core keeps its own).
  3. Procedures → calibration file section dicts → `calfile.CalFile` (`build_calfile`); installing into /cal — only via
     the existing PC install path (launcher: FILE_WRITE into ".new", CRC check, replace; S7), with confirmation.

Where the algorithms come from (ported, not new):
  - data delays and latches — `tools/scope_tune2.py` + `tools/scope_apply.py` (data transition band, latch opposite it);
  - clock shift — `tools/scope_clocks.py` (SLOTS template, 29 ps step, reg. 0x79/0x7C);
  - PCLK window — `tools/fpga_csi_test.py` (counter 0x83, PCLK delay reg. 0x79 index 8);
  - autozero — core command AUTOZERO 0x0102 (port of `host/dposlib/offset.py`);
  - lane correction — `host/dposlib/lanes.py fit_cal` / `tools/scope_check.py evaluate` (lane offset and amplitude from a sine);
  - scale — `tools/scope_dc.py` (D.1: DPS-150, zero at code 64, POINTS, straight line);
  - nonlinearity table — `tools/scope_lut.py` (lane × parity × code, trained on sines).

Limitations of the current core (honestly, 🟡/❓):
  - bare core capture — one lane at a time (CAPTURE 0x80 | lane << 4, FIFO). Simultaneous recording of 8 lanes (R1 ring) does
    not exist yet (stage 1.5): so lane-to-lane phases and ENOB of the merged 950 MS/s series are not computed here; ENOB/SFDR —
    per lane (118.75 MS/s) ✅ good enough to accept corrections, merged — after 1.5 ❓;
  - sample parity in the nonlinearity table is counted from the start of the lane capture; whether it matches the ring
    parity is ❓, the flip field in the lut section is left 0 and checked on the device;
  - the bare core has no generator yet (queue 2) — procedures with a sine use an external generator (a person sets frequency
    and amplitude) or the device generator (without a token), and only once the core announces it in GET_CAPS;
  - the core does not return the SID yet (the launcher reads it, `bootinfo_abi.h`) — `--sid` is set by a person or taken from
    GET_CAPS once the `sid` field appears there ❓;
  - registers: two maps — `Map8` (scope8 0xC2D6…0xC2DA, 8-bit registers via FPGA_REGW/REGR) and `Map9` (scope9 0xC300,
    bus v1 with a 16-bit address via FPGA_REGW16/REGR16 0x0F59/0x0F5A, `fw/core/fpga_map.c`); chosen by the FPGA design
    signature in GET_CAPS (`fpga.sig` = 5339 → scope9) or `--design`. scope9: delays — ports 0x0103/0x0104 (byte = step),
    the position is readable (0x0110+n, 0x0118+n, 0x0120) — "to zero" and placement are exact, not 127 steps back; lane
    correction is in the FPGA itself (s9_corr, 0x0200+4n, enable 0x0220): after computation it is written and verified by reading back.
"""
import json
import os
import struct
import time
import zlib

import numpy as np

from . import lanephase as LP

# ---------- scope8 FPGA design constants (tools/scope_*.py) ----------
REGS = dict(data_dly=0x77, edge=0x78, clk_dly=0x79, rot=0x7C, stream=0x7E, pwm_ch1=0x71, pwm_ch2=0x72)
PCLK_IDX = 8                    # reg. 0x79, index 8 — PCLK delay (bit 3), 0x80 — step forward
STEP_PS = 29.0                  # delay line step
SLOTS = [0, 2, 4, 6, 1, 3, 5, 7]  # lane positions within a clock (scope_apply.SLOTS)
ORDER = [1, 4, 0, 7, 3, 6, 2, 5]  # lane order in the 950 MS/s series (scope8.ORDER)
ODDR_LANE = 6                   # lane 6 goes through ODDR: slot shift does not move it (scope_clocks)
LINE = 6144                     # bytes per CSI line
DLY_MAX = 127

# ---------- scope9 FPGA design (fw/core/fpga_map.c, patch/fpga/scope9/s9_rx.v, s9_corr.v) ----------
REGS9 = dict(edge=0x0100, duty=0x0101, rot=0x0102, data_port=0x0103, clk_port=0x0104, queue=0x0106, data_pos=0x0110,
             clk_pos=0x0118, pclk_pos=0x0120, corr=0x0200, corr_en=0x0220, usercode=0x0010, design_caps=0x0012,
             date=0x0018)
S9_QUEUE = 16                   # depth of the delay step queue in the FPGA (poll 0x0106 between batches)
S9_OFF_MIN, S9_OFF_MAX = -512, 511      # correction offset: 10 bits, 1/4 code
S9_GAIN_MAX = 4095              # gain: 12 bits, 1024 = 1.0
DLY_DATA, DLY_CLK, DLY_PCLK = 0, 1, 2   # which delay line (as FM_DLY_* in fpga_map.h)

# core commands
FPGA_ARM, FPGA_REGW, FPGA_REGR, CAPTURE = 0x0F50, 0x0F51, 0x0F52, 0x0F53
FPGA_REGW16, FPGA_REGR16 = 0x0F59, 0x0F5A     # scope9: u16 address LE + data / u16 address, u8 n
GET_STATUS = 0x0003
GET_CAPS = 0x0010
CH_SET, CH_GET, AUTOZERO, AUTOZERO_STAT, ZERO_GET, SETTINGS_GET = 0x0100, 0x0101, 0x0102, 0x0103, 0x0104, 0x0105
TB_SET, TB_GET = 0x0110, 0x0111
GEN_OFF, GEN_CLK1 = 0x0F5B, 0x0F5C            # scope8 generator in Bare (T-044, T-045; tools/gen_bench.py)

BATTERY_STOP = 2                # ≤ 2/10 — stop (task 1.4: "stop at ≤ 2/10")
RELAY_GAP_S = 0.2               # relays ≤ 5/s (S7)
RELAY_SETTLE_S = 0.06           # settle time after switching

# Scale points, volts at the BNC INPUT (D.1, tools/scope_dc.py POINTS): the supply gives positive volts → zero at the bottom of the scale (code 64)
SCALE_POINTS = {3: (0.0, 1.25, 2.5, 3.75, 5.0), 4: (0.0, 1.0, 2.0, 3.0, 4.0, 5.0), 5: (0.0, 0.5, 1.0, 1.5, 2.0, 2.5),
                6: (0.0, 0.25, 0.4, 0.55, 0.7, 0.85, 1.0), 7: (0.0, 0.1, 0.2, 0.3, 0.4, 0.5),
                8: (0.0, 0.05, 0.1, 0.15, 0.2, 0.25)}
DPS_V_LIMIT = 12.0              # tools/dps150.py V_LIMIT


def dly_steps(regw, reg, idx, n):
    """n scope8 delay steps (0x77 data / 0x79 clocks, idx 8 = PCLK): n > 0 — more (bit 0x80), < 0 — less.
    **One step per request** `regw(reg, [head, 1])`: FPGA_REGW is a fast core write (~100 ns per byte), while the FPGA design holds the
    step pulse for 7 SCLK cycles (112…140 ns at 1000…800 MS/s) — several bytes in one request merge into one step, and the position
    depends on the rate (ESK-3 G1, T-038). The only way to set a delay from the PC; never write raw `[0x79, 0x88] + [1]*N`.
    regw(reg, data) — any register write function (Bare.regw or `regw_of(dev)`)."""
    head = (0x80 if n > 0 else 0) | idx
    for _ in range(abs(n)):
        regw(reg, [head, 1])


def dly_place(regw, reg, idx, pos):
    """Put delay idx at position pos (0..127) from a known point: first to zero (127 steps back — the line end stop), then pos forward.
    scope8 cannot read the position, so "add to the current one" is wrong: after admission, TB_SET and calibration it is unknown."""
    if not 0 <= pos <= DLY_MAX:
        raise CalProcError('delay position %r outside 0…%d' % (pos, DLY_MAX))
    try:
        dly_steps(regw, reg, idx, -DLY_MAX)
        dly_steps(regw, reg, idx, pos)
    except BaseException as e:                        # disconnect/Ctrl-C in the middle of a step series: the line position is unknown
        import sys
        print('WARNING: delay step series (reg. %#x, index %d) interrupted (%s): position unknown; '
              'it will be set again (from zero) on the next run' % (reg, idx, type(e).__name__), file=sys.stderr, flush=True)
        raise
    return pos


def pclk_place(regw, pos):
    """PCLK (reg. 0x79 index 8) → pos from zero: dly_place."""
    return dly_place(regw, REGS['clk_dly'], PCLK_IDX, pos)


def regw_of(dev):
    """regw(reg, data) on top of `dev.request` (FPGA_REGW 0x0F51) — for tools without Bare."""
    return lambda reg, data: dev.request(FPGA_REGW, bytes([reg]) + bytes(data))


class CalProcError(RuntimeError):
    pass


class BatteryLow(CalProcError):
    pass


# =====================================================================================================================
# 1. Computations
# =====================================================================================================================

def clock_period_ns(clk0_hz=95e6):
    """Lane clock period (8 lanes at CLK0·10/8): 950 MS/s → 8.42 ns (scope_apply.T = 800 / REF)."""
    return 800.0 / (clk0_hz / 1e6)


def glitch_fraction(v, thr=5):
    """Fraction of samples differing from the median of 9 neighbours by more than thr codes (scope_tune2): smooth signal → latch error.
    v — (records, n) or (n,) codes of one lane."""
    v = np.atleast_2d(np.asarray(v, dtype=np.int32))
    w = np.lib.stride_tricks.sliding_window_view(v, 9, axis=-1)
    m = np.median(w, axis=-1).astype(np.int32)
    return float((np.abs(v[:, 4:-4] - m) > thr).mean())


def band_center(bad, step, T, slot_ns=STEP_PS / 1000):
    """Center of the data transition band of one lane from a delay sweep (scope_apply.bands for one lane).
    bad — (2, n): error fraction per edge (0 — rising, 1 — falling: shift T/2) and delay step (step steps of 29 ps each).
    → ns in [0, T) or None (no band). Circular mean: the band may lie on the period boundary."""
    b = np.asarray(bad, float) * 100
    n = b.shape[1]
    dly = slot_ns * step
    fl = np.median(b)
    t = np.concatenate([np.arange(n) * dly, np.arange(n) * dly + T / 2])
    v = np.concatenate([b[0], b[1]])
    o = np.argsort(t)
    t, v = t[o], v[o]
    w = np.convolve(v > fl + max(1.0, 0.4 * (v.max() - fl)), np.ones(3), 'same') >= 2
    if not w.any():
        return None
    return float(np.angle(np.exp(2j * np.pi * t[w] / T).mean()) / (2 * np.pi) * T % T)


def latch_plan(centers, T, slot_ns=STEP_PS / 1000):
    """Latch opposite the band (scope_apply.main): → (edge mask for reg. 0x78, [data delay steps per lane]).
    A lane without a band — from the median of the others, shifted by its position within the clock."""
    slot8 = T / 8
    known = [x - SLOTS[l] * slot8 for l, x in enumerate(centers) if x is not None]
    if not known:
        raise CalProcError('no data transition band on any lane: the signal is not smooth or there is no signal')
    base = float(np.median(known))
    mask, steps = 0, []
    for l in range(8):
        x = centers[l] if centers[l] is not None else (base + SLOTS[l] * slot8) % T
        s = (x + T / 2) % T
        e = 1 if s >= T / 2 else 0
        mask |= e << l
        steps.append(int(max(0, min(DLY_MAX, round((s - e * T / 2) / slot_ns)))))
    return mask, steps


def clock_plan(centers, cur_dly, rot0, T, slot_ns=STEP_PS / 1000):
    """Shift of lane clocks to the template (scope_clocks): → dict(dly=[8], rot, margin, err_ns=[8]). margin < 0 — out of range."""
    if any(c is None for c in centers):
        raise CalProcError('band not found on lanes %s' % [i for i, c in enumerate(centers) if c is None])
    slot8 = T / 8
    tpl = np.array([s * slot8 for s in SLOTS])
    c = np.array(centers, float)
    e = (c - tpl + T / 2) % T - T / 2

    def plan(r):
        add = np.array([0.0 if i == ODDR_LANE else (r - rot0) * slot8 for i in range(8)])
        ee = (e + add + T / 2) % T - T / 2
        base = float(np.median(ee))
        err = (ee - base + T / 2) % T - T / 2
        new = np.array([cur_dly[i] - err[i] / slot_ns for i in range(8)])
        new += DLY_MAX / 2 - (new.max() + new.min()) / 2
        return min(new.min(), DLY_MAX - new.max()), new, err
    best = max(range(8), key=lambda r: plan(r)[0])
    margin, new, err = plan(best)
    return dict(dly=[int(round(x)) for x in new], rot=best, margin=float(margin), err_ns=[float(x) for x in err])


def pclk_window(errors_by_delay):
    """{PCLK delay: counter error count} → (lo, hi, center) of the longest error-free stretch; None — no such stretch.
    The stretch edges are checked error-free points (the sweep step gives an edge uncertainty of ± step)."""
    ks = sorted(errors_by_delay)
    best, cur = None, None
    for k in ks:
        if errors_by_delay[k] == 0:
            cur = (cur[0], k) if cur else (k, k)
            if best is None or cur[1] - cur[0] > best[1] - best[0]:
                best = cur
        else:
            cur = None
    if best is None:
        return None
    return best[0], best[1], (best[0] + best[1]) // 2


def sine_fit(v, harmonics=1, f=None):
    """Sine fit (with harmonics up to `harmonics`) to the records of one lane: → (frequency in samples⁻¹, fit of the same shape,
    offset, 1st harmonic amplitude). v — (records, n). The frequency is shared (scope_lut.sine_fit, for one lane)."""
    x = np.atleast_2d(np.asarray(v, float))
    n = x.shape[1]
    t = np.arange(n)
    if f is None:
        y = x[0] - x[0].mean()
        i = int(np.abs(np.fft.rfft(y * np.hanning(n)))[3:].argmax()) + 3
        fs = np.linspace((i - 1) / n, (i + 1) / n, 161)
        f = float(fs[np.argmax([abs((y * np.exp(-2j * np.pi * g * t)).sum()) for g in fs])])
    cols = [g(2 * np.pi * h * f * t) for h in range(1, harmonics + 1) for g in (np.cos, np.sin)] + [np.ones(n)]
    A = np.stack(cols, axis=1)
    coef = np.linalg.lstsq(A, x.T, rcond=None)[0]          # (k, records)
    fit = (A @ coef).T
    amp = float(np.mean(np.hypot(coef[0], coef[1])))
    off = float(np.mean(coef[-1]))
    return f, fit, off, amp


def sine_metrics(v):
    """SINAD, ENOB, SFDR (dB) of one sine record (lane_cal.metrics, Blackman window): → dict."""
    v = np.asarray(v, float)
    n = len(v)
    S = np.abs(np.fft.rfft((v - v.mean()) * np.blackman(n))) ** 2
    k = int(np.argmax(S[8:])) + 8
    b = np.ones(len(S), bool)
    b[:6] = False
    for h in range(1, 8):
        x = k * h % n
        x = min(x, n - x)
        if x < len(b):
            b[max(x - 6, 0):x + 7] = False
    sig = S[max(k - 6, 0):k + 7].sum()
    sinad = 10 * np.log10(sig / S[b].sum())
    nb = S.copy()
    nb[:6] = 0
    nb[max(k - 6, 0):k + 7] = 0
    return dict(sinad=float(sinad), enob=float((sinad - 1.76) / 6.02), sfdr=float(10 * np.log10(S[k] / nb.max())),
                bin=k, n=n)


def buscorr_from_fits(mids, amps, rate_hz=0):
    """Offset and amplitude of each lane (codes) → buscorr section (type 2): y = 128 + (x − 128)·gain + offset brings
    lane l to the common midpoint m̄ and common amplitude Ā: y = m̄ + (x − mid_l)·Ā/A_l. amps=None — offsets only (gain 1)."""
    mids = np.asarray(mids, float)
    if len(mids) != 8:
        raise CalProcError('lane correction needs 8 lanes')
    m = mids.mean()
    g = np.ones(8) if amps is None else np.asarray(amps, float).mean() / np.asarray(amps, float)
    off = (128 - mids) * g + (m - 128)
    return dict(rate_hz=int(rate_hz), offset=[float(x) for x in off], gain=[float(x) for x in g])


def apply_buscorr(x, bc, lane):
    return 128 + (np.asarray(x, float) - 128) * bc['gain'][lane] + bc['offset'][lane]


def buscorr_to_s9(bc):
    """buscorr section (y = 128 + (x − 128)·G + O) → s9_corr registers (y = 128 + round((4(x − 128) + off)·gain / 4096),
    off in 1/4 code, gain 1024 = 1.0): gain = round(1024·G), off = round(4·O/G). → dict(off=[8], gain=[8], effective=bc
    after rounding, clipped=[lanes where the value hit the limit])."""
    offs, gains, eff_o, eff_g, clipped = [], [], [], [], []
    for l in range(8):
        G, O = float(bc['gain'][l]), float(bc['offset'][l])
        g = int(np.floor(1024 * G + 0.5))                 # rounding as in the core (cal_apply.c corr_regs): half rounds up
        x = 4 * O / G if G else 0.0
        o = int(np.sign(x) * np.floor(abs(x) + 0.5))      # offset: half rounds away from zero
        if not 1 <= g <= S9_GAIN_MAX or not S9_OFF_MIN <= o <= S9_OFF_MAX:
            clipped.append(l)
        g = min(max(g, 1), S9_GAIN_MAX)
        o = min(max(o, S9_OFF_MIN), S9_OFF_MAX)
        offs.append(o)
        gains.append(g)
        eff_g.append(g / 1024)
        eff_o.append(o / 4 * g / 1024)
    return dict(off=offs, gain=gains, effective=dict(rate_hz=bc.get('rate_hz', 0), offset=eff_o, gain=eff_g),
                clipped=clipped)


def s9_corr_bytes(off, gain):
    """32 bytes to write from 0x0200 in one request (auto-increment): per lane off LE (10 bits), gain LE (12 bits)."""
    b = bytearray()
    for l in range(8):
        o = off[l] & 0x3FF
        b += bytes([o & 0xFF, o >> 8, gain[l] & 0xFF, (gain[l] >> 8) & 0x0F])
    return bytes(b)


def s9_corr_model(x, off, gain):
    """Integer model of s9_corr.v for one lane (check on the PC and in tests): x — codes 0..255."""
    x = np.asarray(x, np.int64)
    d = 4 * (x - 128) + int(off)
    q = (d * int(gain) + 2048) >> 12
    return np.clip(q, -128, 127) + 128


def dly9_byte(kind, lane, forward):
    """scope9 delay step byte: bit 7 = 1 — later (+1), 0 — earlier; PCLK — bit 3 (port 0x0104), otherwise the lane number."""
    return (0x80 if forward else 0) | (0x08 if kind == DLY_PCLK else lane & 7)


def dly9_chunks(kind, lane, n):
    """n steps (n > 0 later, < 0 earlier) → [(port, bytes)] in batches of the FPGA queue depth."""
    port = REGS9['data_port'] if kind == DLY_DATA else REGS9['clk_port']
    c = dly9_byte(kind, lane, n > 0)
    out, left = [], abs(int(n))
    while left:
        k = min(left, S9_QUEUE)
        out.append((port, bytes([c] * k)))
        left -= k
    return out


def bcd(v):
    return int('%x' % v) if v else 0


def scale_fit(volts_bnc, codes):
    """Scale of one V/div: volts at the BNC input and mean codes → dict(codes_per_volt, zero, max_dev, points)."""
    x = np.asarray(volts_bnc, float)
    y = np.asarray(codes, float)
    if len(x) < 3:
        raise CalProcError('scale: too few points (%d < 3)' % len(x))
    k, z = np.polyfit(x, y, 1)
    dev = float(np.abs(y - (k * x + z)).max())
    return dict(codes_per_volt=float(k), zero=float(z), max_dev=dev, points=int(len(x)))


def scale_points(vdiv_idx, probe, v_limit=DPS_V_LIMIT):
    """Supply setpoints for a V/div: BNC volts × probe switch position (set by a person) within the supply limit. → [(setpoint, BNC)]."""
    if probe not in (1, 10, 100):
        raise CalProcError('probe 1/10/100 — set by a person')
    pts = SCALE_POINTS.get(vdiv_idx, ())
    if not pts:
        return []
    top = min(max(pts), v_limit / probe)
    if top < max(pts):                                     # the supply cannot reach it: 5 points up to its limit (finer scale)
        pts = [round(top * i / 4, 3) for i in range(5)]
    return [(round(v * probe, 3), v) for v in pts]


def lut_train(records, a0=0, min_count=20):
    """Nonlinearity table of one lane (tools/scope_lut.train): records — list of arrays (records, n) of codes of
    sines of different frequencies. → (2, 256) corrections (fit − code) per sample parity and code; too little data — 0."""
    s = np.zeros((2, 256))
    n = np.zeros((2, 256))
    for raw in records:
        raw = np.atleast_2d(np.asarray(raw))
        _, fit, _, _ = sine_fit(raw, harmonics=3)
        par = (np.arange(raw.shape[1]) + a0) % 2
        err = fit - raw
        for p in (0, 1):
            c = raw[:, par == p].astype(int).ravel()
            s[p] += np.bincount(c, err[:, par == p].ravel(), 256)
            n[p] += np.bincount(c, minlength=256)
    return np.where(n > min_count, s / np.maximum(n, 1), 0.0)


def lut_apply(raw, lut2, a0=0):
    raw = np.atleast_2d(np.asarray(raw))
    y = raw.astype(float)
    par = (np.arange(raw.shape[1]) + a0) % 2
    for p in (0, 1):
        y[:, par == p] += lut2[p][raw[:, par == p].astype(int)]
    return y


# ---------- parsing of core answers ----------

def parse_status(p):
    p = bytes(p)
    if len(p) < 18:
        raise CalProcError('GET_STATUS: %d B' % len(p))
    return dict(battery_level=p[16], battery_guard=p[17])


def parse_autozero_stat(p):
    st, ch, vd, it, duty, slope, code = struct.unpack_from('<BBBBIiI', p)
    why = bytes(p[16:]).split(b'\0')[0].decode('utf-8', 'replace')
    return dict(state=st, ch=ch, vdiv_idx=vd, steps=it, duty=duty, slope=slope / 65536, code=code / 256, why=why)


def parse_zero_get(p):
    """ZERO_GET → autozero section rows (type 3) for the V/div values that have a zero."""
    rows = []
    for i in range(len(p) // 16):
        ok, vd, _, duty, slope, code = struct.unpack_from('<BBHIiI', p, 16 * i)
        if ok:
            rows.append(dict(vdiv_idx=vd, pwm=duty, code=code / 256, slope=slope / 65536))
    return rows


def pack_ch_set(ch, mask, on=1, vdiv=0, probe=1, ac=0, bw=0, offset_codes=0, duty=0, offset_uv=0):
    """CH_SET: the core (fw/core/cmds_v2.c C_CH_SET) expects 20 or 24 bytes: 8 bytes of fields, s32 offset_codes, u32 duty, s32 offset_uv
    [, u32 settings_seq]. Here 20; offset_uv is applied only with bit 128 in the mask."""
    return struct.pack('<BBBBBBBBiIi', ch, mask, on, vdiv, probe, ac, bw, 0, offset_codes, duty, offset_uv)


def usercode_from_status(status, caps=None):
    """FPGA design USERCODE from the core, without ESP/JTAG: GET_CAPS fpga.running (T-064: signature read by the core now, design from the table
    of known ones), fpga.usercode (if admission is already granted) or the loader string in GET_STATUS from byte 60 ("boot: …, fpga C2DA
    loaded sig, cal yes", fw/core/bootinfo.c) → int or None."""
    import re
    from . import fpga_designs as FD
    run = FD.running(caps)
    if run and run.get('state') == 'known' and run.get('usercode'):
        return run['usercode']
    if run and run.get('state') in ('unknown', 'bad_signature_version', 'no_id', 'stock'):
        return None                     # the core read the signature: the design is not in the table (or not ours) — do not ask for admission
    f = (caps or {}).get('fpga') or {}
    if f.get('armed') and f.get('usercode'):
        try:
            v = int(str(f['usercode']), 16)
            if v:
                return v
        except ValueError:
            pass
    txt = bytes(status[60:]).decode('ascii', 'replace') if status is not None and len(status) > 60 else ''
    m = re.search(r'fpga ([0-9A-Fa-f]{4})\b', txt)
    v = int(m.group(1), 16) if m else 0
    return v or None


def core_usercode(dev):
    """FPGA design USERCODE from the core via ordinary commands (GET_CAPS, GET_STATUS); None — the core did not say (then JTAG via ESP)."""
    caps = None
    try:
        caps = json.loads(bytes(dev.request(GET_CAPS, timeout=2.0)).decode('utf-8'))
    except Exception:  # noqa: BLE001
        pass
    try:
        st = dev.request(GET_STATUS)
    except Exception:  # noqa: BLE001
        st = None
    return usercode_from_status(st, caps)


def parse_ch(p):
    ch, on, vd, pr, ac, bw, bwe, fl, duty, off, seq, ready = struct.unpack_from('<8BIiII', p)
    return dict(ch=ch, on=on, vdiv_idx=vd, probe=pr, ac=ac, bw=bw, flags=fl, duty=duty, offset_codes=off, seq=seq,
                ready_in_ms=ready)


# =====================================================================================================================
# 2. Device and steps
# =====================================================================================================================

class Bare:
    """Bare core commands on top of dposlib.client.Dpos (usb2 / wifi)."""

    def __init__(self, dev):
        self.d = dev

    def req(self, cmd, payload=b'', timeout=None):
        return self.d.request(cmd, payload, timeout=timeout)

    def status(self):
        return parse_status(self.req(GET_STATUS))

    def caps(self):
        try:
            return json.loads(bytes(self.req(GET_CAPS, timeout=2.0)).decode('utf-8'))
        except Exception as e:
            return {'error': str(e)}

    def arm(self, usercode):
        r = self.req(FPGA_ARM, struct.pack('<I', usercode))
        armed, idr = struct.unpack_from('<II', r)
        if not armed:
            raise CalProcError('FPGA: admission not granted (USERCODE %08X, id %d)' % (usercode, idr))
        return armed

    def regw(self, reg, data):
        self.req(FPGA_REGW, bytes([reg]) + bytes(data))

    def regr(self, reg, n=1):
        return bytes(self.req(FPGA_REGR, bytes([reg, n])))

    def regw16(self, addr, data):
        self.req(FPGA_REGW16, struct.pack('<H', addr) + bytes(data))

    def regr16(self, addr, n=1):
        return bytes(self.req(FPGA_REGR16, struct.pack('<HB', addr, n)))

    def design(self, caps=None):
        """scope8 / scope9 by the FPGA design signature in GET_CAPS (`fpga.sig`: 5339 = 'S9') or by USERCODE 0xC3xx."""
        f = ((caps if caps is not None else self.caps()) or {}).get('fpga') or {}
        sig = str(f.get('sig') or '').upper()
        rsig = str((f.get('running') or {}).get('signature') or '').upper()     # T-064: signature 0x6C, read now
        if rsig.startswith('5339') or rsig.startswith('5338'):
            return 'scope9' if rsig.startswith('5339') else 'scope8'
        uc = str(f.get('usercode') or '0')
        try:
            ucv = int(uc, 16)
        except ValueError:
            ucv = 0
        hi = ucv >> 16                                      # JTAG form "00c30000" — bytes LE: 0xC300
        sw = (hi & 0xFF) << 8 | hi >> 8
        return 'scope9' if sig.startswith('5339') or (ucv & 0xFF00) == 0xC300 or (sw & 0xFF00) == 0xC300 else 'scope8'

    def dly_reset(self, idx):
        """Delay line idx (0..7 lane clocks, 8 PCLK) reg. 0x79 — to zero (127 steps back, one step per request — dly_step)."""
        self.dly_step(REGS['clk_dly'], idx, -DLY_MAX)

    def dly_step(self, reg, idx, n):
        """n scope8 delay steps (0x77/0x79); n > 0 — more (bit 0x80), < 0 — less.
        **One step per FPGA_REGW request** (head byte + one step byte): FPGA_REGW is a fast core write
        (~100 ns per byte, `fpga_bus.c` fpga_regw), while scope8 holds the step pulse for 7 SCLK cycles (`scope8.v` 0x79: dl_clr 7,
        SCLK = 5/8 of the ADC clock: 118 ns at 950, 112 ns at 1000) — the bytes of one request would merge into one step, and the position
        would depend on the sample rate (T-038). Between requests there is the PC exchange time (≥ hundreds of µs), steps do not merge.
        The core itself sets delays with a slow write (`fpga_map.c` fm_delay_step → fpga_regw_slow, ~1 µs per strobe)."""
        dly_steps(self.regw, reg, idx, n)

    def capture(self, mode, lines=4, timeout_ms=0):
        """CAPTURE (reg. 0x7E = mode, bit 0 is set by the core) → (bytes, answer)."""
        r = self.req(CAPTURE, struct.pack('<BxxxIII', mode, lines, timeout_ms, 0), timeout=30.0)
        addr, n, nl, ticks, err, sta, bsta, md = struct.unpack_from('<8I', r)
        if err:
            raise CalProcError('CAPTURE: error %d (int_sta %#x)' % (err, sta))
        return bytes(self.d.mem_read(addr, n)), dict(addr=addr, len=n, lines=nl, us=ticks / 24.0)

    def capture_lane(self, lane, lines=4, records=1):
        """Codes of one lane (FIFO, continuous stream): → (records, lines·6144)."""
        out = []
        for _ in range(records):
            b, _ = self.capture(0x80 | lane << 4, lines)
            out.append(np.frombuffer(b, np.uint8))
        return np.stack(out)

    def counter_errors(self, lines=16):
        """FPGA counter (0x83): number of "next ≠ previous + 1" errors."""
        b, _ = self.capture(0x83, lines)
        x = np.frombuffer(b, np.uint8).astype(np.int32)
        return int(((np.diff(x)[8:] & 255) != 1).sum())

    def ch_set(self, ch, **kw):
        mask = 0
        for bit, k in ((1, 'on'), (2, 'vdiv'), (4, 'probe'), (8, 'ac'), (16, 'bw'), (32, 'offset_codes'), (64, 'duty')):
            if k in kw:
                mask |= bit
        return parse_ch(self.req(CH_SET, pack_ch_set(ch, mask, **kw)))

    def tb_set(self, rate_ksps=0, chmode=0xFF):
        """TB_SET: rate 800 000…1 000 000 kS/s (fw/core/analog_rate.h); byte 7 = 0 (the above_1g flag is gone since 2026-11-20)."""
        return self.req(TB_SET, struct.pack('<IBBBBI', rate_ksps, chmode, 0, 0, 0, 0))

    def autozero(self, ch, lane_mask=0, steps=0, tol_q8=0, settle_ms=0, timeout_s=20.0):
        self.req(AUTOZERO, struct.pack('<BBBBHH', ch, lane_mask, steps, 0, tol_q8, settle_ms))
        t0 = time.monotonic()
        while time.monotonic() - t0 < timeout_s:
            time.sleep(0.2)
            st = parse_autozero_stat(self.req(AUTOZERO_STAT))
            if st['state'] in (2, 3):
                return st
        raise CalProcError('autozero: no result within %.0f s' % timeout_s)

    def zero_get(self, ch):
        return parse_zero_get(self.req(ZERO_GET, bytes([ch])))

    def settings(self):
        try:
            return json.loads(bytes(self.req(SETTINGS_GET)).decode('utf-8'))
        except Exception as e:
            return {'error': str(e)}


class Map8:
    """scope8 registers: delays — 0x77 data / 0x79 clocks (index 8 = PCLK) "head byte + one byte per
    step", the position is not readable (to zero — 127 steps back); edge 0x78; template shift 0x7C; no lane correction in the FPGA."""
    kind = 'scope8'

    def __init__(self, b):
        self.b = b

    @staticmethod
    def name(kind, lane=0):
        return {DLY_DATA: 'reg. 0x77 lane %d' % lane, DLY_CLK: 'reg. 0x79 clock %d' % lane, DLY_PCLK: 'reg. 0x79 index 8 (PCLK)'}[kind]

    def _reg_idx(self, kind, lane):
        return (REGS['data_dly'] if kind == DLY_DATA else REGS['clk_dly']), (PCLK_IDX if kind == DLY_PCLK else lane)

    def delay_step(self, kind, lane, n):
        reg, idx = self._reg_idx(kind, lane)
        self.b.dly_step(reg, idx, n)

    def delay_zero(self, kind, lane=0):
        reg, idx = self._reg_idx(kind, lane)
        self.b.dly_step(reg, idx, -DLY_MAX)               # one step per request (Bare.dly_step): they do not merge at any rate

    def delay_pos(self, kind, lane=0):
        return None

    def delay_set(self, kind, lane, v):
        self.delay_zero(kind, lane)
        self.delay_step(kind, lane, v)
        return v

    def edge(self, mask):
        self.b.regw(REGS['edge'], [mask])

    def rot(self, slots):
        self.b.regw(REGS['rot'], [1 | (slots & 7) << 4])      # bit 0 read_old = 1

    def clk_positions(self):
        return None

    def buscorr_load(self, bc):
        return None                                           # lane correction — on the CPU/PC from the file

    def buscorr_off(self):
        return None

    def build_id(self):
        return None


class Map9(Map8):
    """scope9 registers: bus v1, 16-bit address (FPGA_REGW16/REGR16). Delays — ports 0x0103 (lane data) /
    0x0104 (lane clock or PCLK bit 3), byte = step, a 16-step queue in the FPGA (0x0106 bit 0 — not empty); positions are readable."""
    kind = 'scope9'

    @staticmethod
    def name(kind, lane=0):
        return {DLY_DATA: 'port 0x0103 lane %d' % lane, DLY_CLK: 'port 0x0104 clock %d' % lane, DLY_PCLK: 'port 0x0104 PCLK'}[kind]

    def _wait_queue(self):
        for _ in range(50):
            if not self.b.regr16(REGS9['queue'], 1)[0] & 1:
                return
        raise CalProcError('scope9: the delay step queue did not empty (0x0106)')

    def delay_step(self, kind, lane, n):
        for port, data in dly9_chunks(kind, lane, n):
            self.b.regw16(port, data)
            self._wait_queue()

    def delay_pos(self, kind, lane=0):
        a = {DLY_DATA: REGS9['data_pos'] + (lane & 7), DLY_CLK: REGS9['clk_pos'] + (lane & 7), DLY_PCLK: REGS9['pclk_pos']}[kind]
        return self.b.regr16(a, 1)[0] & 0x7F

    def delay_set(self, kind, lane, v):
        v = min(max(int(v), 0), DLY_MAX)
        self.delay_step(kind, lane, v - self.delay_pos(kind, lane))
        got = self.delay_pos(kind, lane)
        if got != v:
            raise CalProcError('scope9: %s — position %d, expected %d' % (self.name(kind, lane), got, v))
        return got

    def delay_zero(self, kind, lane=0):
        return self.delay_set(kind, lane, 0)

    def edge(self, mask):
        self.b.regw16(REGS9['edge'], [mask])

    def rot(self, slots):
        self.b.regw16(REGS9['rot'], [slots & 7])

    def clk_positions(self):
        return [self.delay_pos(DLY_CLK, l) for l in range(8)]

    def buscorr_load(self, bc):
        """Write the lane correction into the FPGA (s9_corr) and enable it; verify by reading back. → dict(off, gain, effective, clipped)."""
        r = buscorr_to_s9(bc)
        data = s9_corr_bytes(r['off'], r['gain'])
        self.b.regw16(REGS9['corr'], data)
        back = self.b.regr16(REGS9['corr'], len(data))
        if back != data:
            raise CalProcError('scope9: lane correction read-back mismatch (0x0200…0x021F)')
        self.b.regw16(REGS9['corr_en'], [1])
        if not self.b.regr16(REGS9['corr_en'], 1)[0] & 1:
            raise CalProcError('scope9: lane correction did not enable (0x0220)')
        return dict(r, in_fpga=True)

    def buscorr_off(self):
        """Disable the correction in the FPGA (to measure "raw" lanes): 0x0220 = 0, verified."""
        self.b.regw16(REGS9['corr_en'], [0])
        if self.b.regr16(REGS9['corr_en'], 1)[0] & 1:
            raise CalProcError('scope9: lane correction did not disable (0x0220)')

    def build_id(self):
        uc = struct.unpack('<H', self.b.regr16(REGS9['usercode'], 2))[0]
        cp = struct.unpack('<H', self.b.regr16(REGS9['design_caps'], 2))[0]
        d = self.b.regr16(REGS9['date'], 4)
        return dict(usercode='%04X' % uc, design_caps='0x%04X' % cp, date='%02d%02d-%02d-%02d' % tuple(bcd(x) for x in d[::-1]))


def fpga_map(bare, design=None):
    """Register map by FPGA design: design 'scope8'/'scope9' or from GET_CAPS."""
    d = design or (bare.design() if bare is not None else 'scope8')
    return (Map9 if d == 'scope9' else Map8)(bare)


class Runner:
    """Procedure steps. dry_run — plan only (list of steps with descriptions), the device is not touched.
    Battery — before each step and in tick() inside long loops (at most once per 5 s): ≤ BATTERY_STOP → BatteryLow.
    relay() — 200 ms gate on relay switching (V/div, coupling, bandwidth, channel mode)."""

    def __init__(self, bare=None, dry_run=True, log=print, battery_stop=BATTERY_STOP, clock=time.monotonic,
                 sleep=time.sleep):
        self.b, self.dry, self.log = bare, dry_run, log
        self.map = None                                       # Map8 / Map9: set by the caller (cal_q1 from GET_CAPS)
        self.battery_stop = battery_stop
        self.clock, self.sleep = clock, sleep
        self.plan = []
        self.last_frames = None                               # raw frames of the last R1 series (proc_lanes)
        self.battery = []
        self._t_relay = -1e9
        self._t_batt = -1e9

    @property
    def m(self):
        if self.map is None:
            self.map = fpga_map(self.b) if (self.b is not None and not self.dry) else Map8(self.b)
        return self.map

    def step(self, name, text, fn=None, *a, **kw):
        self.plan.append(dict(step=name, text=text))
        if self.dry:
            self.log('  [plan] %-22s %s' % (name, text))
            return None
        self.check_battery(force=True)
        self.log('  [step] %-22s %s' % (name, text))
        return fn(*a, **kw) if fn else None

    def check_battery(self, force=False):
        if self.dry or self.b is None:
            return None
        t = self.clock()
        if not force and t - self._t_batt < 5.0:
            return None
        self._t_batt = t
        st = self.b.status()
        self.battery.append(dict(t=round(t, 1), level=st['battery_level'], guard=st['battery_guard']))
        if st['battery_level'] <= self.battery_stop or st['battery_guard'] == 2:
            raise BatteryLow('battery %d/10 (guard %d): procedure stopped, put the device on charge'
                             % (st['battery_level'], st['battery_guard']))
        return st

    tick = check_battery

    def relay(self, fn, *a, **kw):
        """Relay switching: at most 5/s, then a 60 ms settle (and ready_in_ms from the core answer)."""
        if self.dry:
            return None
        gap = self.clock() - self._t_relay
        if gap < RELAY_GAP_S:
            self.sleep(RELAY_GAP_S - gap)
        r = fn(*a, **kw)
        self._t_relay = self.clock()
        wait = RELAY_SETTLE_S
        if isinstance(r, dict) and r.get('ready_in_ms'):
            wait = max(wait, r['ready_in_ms'] / 1000)
        self.sleep(wait)
        return r


# =====================================================================================================================
# 3. Procedures. Each: run(Runner, ...) → result dict (file sections and summary). In plan mode — None.
# =====================================================================================================================

def confirm(text, yes=False, ask=input):
    if yes:
        return True
    return ask('%s [yes/no]: ' % text).strip().lower() in ('yes', 'y')


# ---------- A. Automatic, no reference ----------

def single_channel(run, ch):
    """Single-channel mode (all 8 lanes on channel ch, TB_SET mode 1 + ch): per-lane calibration runs only in it."""
    run.step('mode', 'single-channel mode CH%d (all 8 lanes; relays ≤ 5/s)' % (ch + 1),
             run.relay if not run.dry else None, run.b and run.b.tb_set, 0, 1 + ch)


PCLK_MIN_STEPS = 2              # a PCLK window narrower than 2 sweep steps is not accepted (SEC-T-038 item 6)


def proc_pclk(run, step=4, lines=16):
    """PCLK delay window (CSI output into FIFO): sweep 0…127 with step `step`, FPGA counter errors → window, the center is set."""
    b, m = run.b, run.m
    bid = None if run.dry else m.build_id()
    run.step('pclk.reset', 'PCLK delay (%s, design %s) → 0' % (m.name(DLY_PCLK), m.kind), None if run.dry else m.delay_zero,
             DLY_PCLK)
    errs = {}
    run.step('pclk.sweep', 'sweep 0…%d with step %d: capture counter 0x83, %d lines each, errors' % (DLY_MAX, step, lines))
    if run.dry:
        run.step('pclk.set', 'PCLK delay → center of the longest error-free stretch')
        return None
    k = 0
    while k <= DLY_MAX:
        run.tick()
        try:
            errs[k] = b.counter_errors(lines)
        except CalProcError:
            errs[k] = -1                                   # capture timeout = outside the window
        errs[k] = errs[k] if errs[k] >= 0 else 10 ** 6
        if k + step > DLY_MAX:
            break
        m.delay_step(DLY_PCLK, 0, step)
        k += step
        p = m.delay_pos(DLY_PCLK)
        if p is not None and p != k:                       # scope9: the position is readable — line end or a missed step
            raise CalProcError('PCLK: position %d, expected %d' % (p, k))
    w = pclk_window(errs)
    if w is None:
        raise CalProcError('PCLK window not found: errors at all delays %s' % errs)
    lo, hi, c = w
    if hi - lo < PCLK_MIN_STEPS * step:                    # one or two error-free points are not a window (SEC-T-038 item 6)
        raise CalProcError('PCLK window %d…%d is narrower than %d sweep steps (%d): not accepted' % (lo, hi, PCLK_MIN_STEPS, step))
    run.step('pclk.set', 'PCLK delay → %d (window %d…%d)' % (c, lo, hi))
    m.delay_set(DLY_PCLK, 0, c)
    left = b.counter_errors(lines)
    if left:
        raise CalProcError('PCLK %d: %d errors after setting' % (c, left))
    return dict(timing_part=dict(pclk_fifo=c, pclk_win_lo=lo, pclk_win_hi=hi), sweep={str(k): v for k, v in errs.items()},
                design=m.kind, build=bid, step=step)


# PCLK window per sample rate (T-038): ADC clock 80…100 MHz (safety rules item 10, `analog_rate.h`; top 1 000 000 kS/s),
# the CPU clock is not touched.
RATE_MIN_KSPS, RATE_MAX_KSPS, RATE_HOME_KSPS = 800_000, 1_000_000, 950_000
PCLK_RATES_KSPS = (950_000, 800_000, 850_000, 900_000, 1_000_000)
RATE_SETTLE_S = 0.5             # after TB_SET: the core itself applies /cal for the new rate (cal_apply_poll) — let it finish


def check_rates(rates_ksps):
    """Rates for the sweep: 800 000…1 000 000 kS/s, no duplicates → list; otherwise CalProcError (the device is not touched)."""
    out = []
    for k in rates_ksps:
        k = int(k)
        if not RATE_MIN_KSPS <= k <= RATE_MAX_KSPS:
            raise CalProcError('rate %d kS/s outside 800 000…1 000 000 (ADC clock 80…100 MHz; above 1 000 000 is not supported)' % k)
        if k not in out:
            out.append(k)
    if not out:
        raise CalProcError('no rates')
    return out


def proc_pclk_rates(run, rates_ksps=PCLK_RATES_KSPS, step=4, lines=16, home_ksps=RATE_HOME_KSPS, settle_s=RATE_SETTLE_S,
                    home_hint=None):
    """PCLK window at several sample rates: for each — TB_SET, settle, proc_pclk.
    Rates in ascending order from the first: if TB_SET fails (the FPGA did not answer after the clock change, the core rolled back),
    rates above the failed one are skipped. No window (errors at all delays) — recorded, there will be no section for this rate (the core
    takes the nearest). At the end (and on a battery stop) — return to home_ksps; home_ksps = 0 — stay at the last rate
    with the center of its window (stream check, `usb_rec_test.py csi … -`, the bench does not touch PCLK); if the last rate has no window (or the sweep was cut) —
    a warning in the result: PCLK stayed at the sweep end point.
    home_hint — (pclk, source) of the home rate window from outside the run (/cal via `CalFile.pclk_for` or a previous pclk_rates.json):
    needed when the swept home rate itself was interrupted (no window from the run, scope8 cannot read the position).
    → dict(rates=[{rate_ksps, rate_hz, clk0_hz, timing_part, sweep, step, error}], home_ksps, design, build)."""
    rates = check_rates(rates_ksps)
    b = run.b
    for k in rates:
        run.step('pclk_rates.%d' % k, 'TB_SET %d kS/s → settle %.1f s → PCLK window (sweep 0…%d with step %d)'
                 % (k, settle_s, DLY_MAX, step))
    if home_ksps:
        check_rates([home_ksps])
        run.step('pclk_rates.home', 'TB_SET %d kS/s (return)' % home_ksps)
    else:
        run.step('pclk_rates.stay', 'no return: the rate and PCLK of the last point stay (stream check)')
    if run.dry:
        return None
    out, failed_at, bid, stopped = [], None, None, None
    m = run.m
    pos0 = m.delay_pos(DLY_PCLK)                         # scope9 reads it; scope8 — None (the position is not readable)
    home = None
    home_info = dict(pclk=None, errors=None, warning=None, stage=None, hint=home_hint)
    done = False
    try:
        for k in rates:
            if stopped:
                out.append(dict(rate_ksps=k, rate_hz=k * 1000, error='skipped: procedure stopped (%s)' % stopped))
                continue
            if failed_at is not None and k > failed_at:
                out.append(dict(rate_ksps=k, rate_hz=k * 1000, error='skipped: above rate %d where the FPGA did not answer' % failed_at))
                continue
            run.check_battery(force=True)
            row = dict(rate_ksps=k, rate_hz=k * 1000)
            try:
                r = b.tb_set(k)
                got, clk = struct.unpack_from('<II', r)
                row.update(clk0_hz=clk, rate_set=got)
                if got != k:
                    raise CalProcError('TB_SET: the core set %d, not %d' % (got, k))
            except BatteryLow:
                raise
            except Exception as e:                       # E_STATE/E_INTERNAL (clock rollback), E_RANGE, link
                row['error'] = 'TB_SET: %s' % e
                failed_at = k if failed_at is None else min(failed_at, k)
                out.append(row)
                if k == home_ksps or k == RATE_HOME_KSPS:  # the standard rate failed — FPGA/clock not OK: stop
                    stopped = 'TB_SET %d failed' % k
                continue
            run.sleep(settle_s)
            try:
                res = proc_pclk(run, step=step, lines=lines)
                row.update(timing_part=res['timing_part'], sweep=res['sweep'], step=step, design=res['design'])
                bid = bid or res.get('build')
            except BatteryLow:
                raise
            except CalProcError as e:
                row['error'] = str(e)
            out.append(row)
        done = True
    finally:
        if home_ksps:
            try:
                home = pclk_go_home(run, home_ksps, out, pos0, lines, home_info)
            except BaseException as e:                   # a second Ctrl-C (or a failure) during the return: state unknown
                w = ('return to %d interrupted (%s) at step "%s": device rate and PCLK unknown — restore manually '
                     '(TB_SET %d, then the PCLK window from the calibration)' % (home_ksps, type(e).__name__, home_info['stage'], home_ksps))
                home_info['warning'] = '; '.join(x for x in (home_info['warning'], w) if x)
                run.log('  WARNING: ' + w)
                raise
        else:
            _warn_stay(run, out, home_info, done)
    return dict(rates=out, home_ksps=home, home_pclk=home_info['pclk'], home_errors=home_info['errors'],
                warning=home_info['warning'], stopped=stopped, design=run.m.kind, build=bid, step=step, lines=lines)


def _warn_stay(run, rows, info, done):
    """--home 0: the device stays at the last rate. If it has no window (or the sweep was cut) — PCLK is at the sweep end point:
    a stream with it will have errors at CRC 0 (SEC-T-038, item 3)."""
    last = next((x for x in reversed(rows) if x.get('clk0_hz')), None)          # the last rate TB_SET answered for
    w = None
    if last is None:
        w = 'no return: TB_SET failed at every rate, the device rate is unchanged; PCLK may have stayed at the cut point'
    elif not last.get('timing_part'):
        w = 'no return: the last rate %d has no window (%s) — PCLK stayed at the sweep end point, do not check the stream with it' \
            % (last['rate_ksps'], last.get('error') or 'sweep cut')
    elif not done:
        w = 'no return: procedure cut — PCLK is not necessarily at the center of the %d window' % last['rate_ksps']
    if w:
        info['warning'] = w
        run.log('  WARNING: ' + w)


def pclk_go_home(run, home_ksps, rows, pos0, lines, info):
    """Return after the sweep: TB_SET home_ksps, then PCLK — to the center of this rate's window from the run, otherwise to the position
    before the start (scope9; scope8 cannot read it). Without /cal the core does not set PCLK itself: otherwise the center of the last
    rate's window would stay and data would come with errors at CRC 0 (SEC-T-038 item 1). On failure — info['warning'] (and to the log).
    → home_ksps or the error text."""
    b, m = run.b, run.m
    warn = []
    info['stage'] = 'TB_SET'
    try:
        b.tb_set(home_ksps)
        home = home_ksps
    except Exception as e:                               # the device is on its previous rate or 950 (core rollback)
        home = 'failed: %s' % e
        warn.append('rate %d did not take (%s): device rate and PCLK unknown' % (home_ksps, e))
    run.log('  sample rate → %s' % home)
    if home == home_ksps:
        row = next((x for x in rows if x['rate_ksps'] == home_ksps and x.get('timing_part')), None)
        hint = info.get('hint')
        target, why = (row['timing_part']['pclk_fifo'], 'center of the %d window from the run' % home_ksps) if row else \
                      (pos0, 'position before the start') if pos0 is not None else \
                      (hint[0], 'window %d: %s' % (home_ksps, hint[1])) if hint and hint[0] is not None else (None, None)
        if target is None:
            warn.append('no %d window in the run, the PCLK position before the start is not readable (scope8), no window from /cal or a previous '
                        'pclk_rates.json was given: PCLK stayed from the last rate — install a calibration (/cal) or measure the %d window'
                        % (home_ksps, home_ksps))
        else:
            try:
                info['stage'] = 'PCLK'
                run.sleep(RATE_SETTLE_S)                 # let the core apply /cal for home (if any) — then ours
                m.delay_set(DLY_PCLK, 0, int(target))
                info['pclk'] = int(target)
                info['stage'] = 'counter check'
                info['errors'] = b.counter_errors(lines)
                run.log('  PCLK → %d (%s), counter 0x83 errors: %d' % (target, why, info['errors']))
                if info['errors']:
                    warn.append('after return PCLK %d (%s): counter 0x83 errors %d' % (target, why, info['errors']))
            except Exception as e:
                warn.append('PCLK not returned to %s (%s): %s' % (target, why, e))
    info['stage'] = 'done'
    if warn:
        info['warning'] = '; '.join(warn)
        run.log('  WARNING: ' + info['warning'])
    return home


def pclk_rates_table(res):
    """Summary of proc_pclk_rates: rows (kS/s, window lo…hi, width, center, error)."""
    rows = []
    for r in (res or {}).get('rates', []):
        t = r.get('timing_part') or {}
        lo, hi = t.get('pclk_win_lo'), t.get('pclk_win_hi')
        rows.append(dict(rate_ksps=r['rate_ksps'], lo=lo, hi=hi, width=(hi - lo) if t else None, center=t.get('pclk_fifo'),
                         error=r.get('error')))
    return rows


def proc_autozero(run, ch=0, vdivs=range(0, 12), yes=False, ask=input):
    """Autozero at each V/div (core command AUTOZERO): input without signal (probe removed or grounded — confirmed by a person)."""
    b = run.b
    vdivs = list(vdivs)
    run.step('az.confirm', 'person: CH%d input without signal (probe removed or grounded), DC coupling' % (ch + 1))
    if not run.dry and not confirm('CH%d input without signal (probe removed or grounded)?' % (ch + 1), yes, ask):
        raise CalProcError('autozero: not confirmed that the input has no signal')
    single_channel(run, ch)
    res = []
    for vd in vdivs:
        run.step('az.v%d' % vd, 'V/div %d (relays ≤ 5/s) → AUTOZERO to code 128 ± 0.5' % vd)
        if run.dry:
            continue
        run.relay(b.ch_set, ch, vdiv=vd, ac=0)
        st = b.autozero(ch)
        res.append(st)
        if st['state'] != 2:
            run.log('    V/div %d: autozero did not converge: %s' % (vd, st['why']))
    if run.dry:
        return None
    rows = b.zero_get(ch)
    return dict(autozero=dict(channel=ch, coupling=0, rows=rows), runs=res)


def proc_bus_offsets(run, ch=0, vdiv=7, lines=4, records=4):
    """Lane offsets without signal (input at zero after autozero): mean code of each lane → buscorr with gain 1.
    Lane gains — from a sine (proc_sine), then the section is replaced."""
    b = run.b
    single_channel(run, ch)
    run.step('bo.vdiv', 'V/div %d, zero already found by autozero' % vdiv, run.relay if not run.dry else None,
             b and b.ch_set, ch, vdiv=vdiv)
    run.step('bo.capture', 'per lane 0…7: %d captures of %d lines, mean code' % (records, lines))
    if run.dry:
        return None
    run.m.buscorr_off()                                   # scope9: measure raw lanes
    mids = []
    for lane in range(8):
        run.tick()
        mids.append(float(b.capture_lane(lane, lines, records).mean()))
    bc = buscorr_from_fits(mids, None)
    out = dict(buscorr=bc, mids=mids)
    fpga = run.m.buscorr_load(bc)                         # scope9: into the FPGA (s9_corr), otherwise None
    if fpga:
        out['buscorr_fpga'] = fpga
        out['buscorr'] = fpga['effective']                # into the file — what is actually in the FPGA (after rounding)
        out['mids_after'] = [float(b.capture_lane(l, lines, 1).mean()) for l in range(8)]
    return out


def proc_auto(run, ch=0, vdivs=range(0, 12), yes=False, ask=input):
    """Everything automatic without a reference: PCLK window, autozero per V/div, lane offsets."""
    out = {}
    for name, fn, kw in (('pclk', proc_pclk, {}), ('autozero', proc_autozero, dict(ch=ch, vdivs=vdivs, yes=yes, ask=ask)),
                         ('bus_offsets', proc_bus_offsets, dict(ch=ch))):
        r = fn(run, **kw)
        if r is not None:
            out[name] = r
    return out or None


# ---------- B. With a signal: sine from an external generator or the device generator ----------

class SineSource:
    """Sine source. external — a person sets frequency/amplitude and confirms. device — the device generator in Bare (scope8,
    T-044/T-045): the core announces GEN_OFF and GEN_CLK1 in GET_CAPS; waveform and DAC clock — as `tools/gen_bench.py` (the same windows
    the core checks, safety rules item 23), the amplitude is not set: the largest allowed one (samples ±3000, amplitude PWM 3600 —
    0.28…0.48 Vpp at 1 MHz with a 1X probe, run r8 S5), so the procedure chooses the V/div. At the end (and on error) — `off()`:
    GEN_OFF (flat waveform, 0 V). The CH1 probe (1X) stays connected to the generator output all the time."""

    PROBE_NOTE = ('device generator: CH1 probe (1X) on the generator output (hook — center, ground — output ground); '
                  'stays connected all the time, at the end the output is switched off (GEN_OFF, 0 V)')

    def __init__(self, kind='external', caps=None, yes=False, ask=input, log=print, bare=None):
        if kind not in ('external', 'device'):
            raise CalProcError('sine source: external or device')
        if kind == 'device':
            cmds = (caps or {}).get('commands') or {}
            if not ('GEN_OFF' in cmds and 'GEN_CLK1' in cmds):
                raise CalProcError('the core did not announce a generator (GEN_OFF and GEN_CLK1 in GET_CAPS): Bare r8a or newer is needed '
                                   '(T-044, T-045) — or an external source (--source external)')
        self.kind, self.yes, self.ask, self.log = kind, yes, ask, log
        self.bare = bare
        self.on = False                                  # the generator may have been switched on by this procedure → off() at the end
        self.last = None                                 # dict: waveform frequency from the core CLK1, N, amplitude estimate

    def set(self, run, freq_hz, vpp_bnc):
        text = 'sine %.6g Hz, %.3g V peak-to-peak at the BNC input' % (freq_hz, vpp_bnc)
        if self.kind == 'device':
            text = 'sine %.6g Hz, largest allowed amplitude (≈ 0.3–0.5 Vpp at 1X; requested %.3g V)' % (freq_hz, vpp_bnc)
        run.step('src.set', '%s: %s' % (self.kind, text))
        if run.dry:
            if self.kind == 'device':
                run.step('src.gen', 'GEN_OFF, GEN_CLK1 (DAC clock = N·F), waveform 0x75/0x76, filter 0x6F = 0, PWM 0x73/0x74 — '
                                    'core windows (item 23); %s' % self.PROBE_NOTE)
            return None
        if self.kind == 'external':
            if not confirm('Apply %s to CH1 and confirm' % text, self.yes, self.ask):
                raise CalProcError('sine not confirmed')
            return None
        return self._gen(run, freq_hz)

    def _gen(self, run, freq_hz):
        G = gen_bench()
        b = self.bare or run.b
        p = G.plan_auto('sine', float(freq_hz), dev=G.DEV_MAX, amp=G.AMP_MIN, off=G.OFF_ZERO)
        run.check_battery(force=True)                    # ≤ 2/10 — stop before switching on (item 19; gen_bench: < 2 — refuse)
        self.on = True                                   # from here on the output may have changed: off() is mandatory
        b.req(GEN_OFF)                                   # known starting state
        c = G.clk1_reply(b.req(GEN_CLK1, struct.pack('<I', p['clk1_target'])))
        if c.get('clk1_failed') or c['clk1_mhz'] != p['clk1_plan']['actual_mhz']:
            raise CalProcError('GEN_CLK1: the core set %d mHz, expected %d%s' % (
                c['clk1_mhz'], p['clk1_plan']['actual_mhz'], ' (CLK1 write failed)' if c.get('clk1_failed') else ''))
        for reg, data in p['regw']:
            b.regw(reg, data)
        st, worst = G.amp_estimate(p['dev'], p['amp'])
        self.last = dict(freq_hz=c['clk1_mhz'] / 1000 / p['n'], n=p['n'], clk1_mhz=c['clk1_mhz'], vpp_stock=st,
                         vpp_worst=worst, fpga_bad_reads=c.get('fpga_bad_reads', 0))
        self.log('    generator: %.6g Hz (CLK1 %.6g Hz / N %d), ≈ %.2f Vpp (worst interpretation %.2f)'
                 % (self.last['freq_hz'], c['clk1_mhz'] / 1000, p['n'], st, worst))
        return self.last

    def off(self, run=None):
        """Generator output — off (GEN_OFF: flat waveform 0x2000, 0 V). Only if this procedure switched it on."""
        if self.kind != 'device' or not self.on or (run is not None and run.dry):
            return False
        b = self.bare or (run.b if run is not None else None)
        b.req(GEN_OFF)
        self.on = False
        self.log('    generator off (GEN_OFF)')
        return True


def gen_bench():
    """tools/gen_bench.py — shared computation of the bench waveform and DAC clock (windows = core fpga_map.h FM_GEN_*, test_gen_bare.py)."""
    import importlib
    import sys
    t = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'tools')
    if t not in sys.path:
        sys.path.insert(0, t)
    return importlib.import_module('gen_bench')


P4_LEN = 48_000                         # default R4 window, samples


def p4_whole(freq, rate=950_000_000, length=P4_LEN, kind='square'):
    """Waveform frequency with a whole number of periods in the R4 window (SEC-T-055 U2; the R4 noise measure — σ over the upper 3/4 of the
    spectrum without a window — sees a step between the window edges as signal above fs/8; with whole periods the window edges are at the
    same level). The measure and limits do not change — this is a choice of signal. The number of periods k nearest to freq; N and CLK1 —
    `gen_bench.plan_auto` (as `gen_bench.py square F` would set it, clock via core GEN_CLK1). → dict(k, f_want = k·rate/length, arg — F for
    gen_bench (string, 4 decimals), n, clk1 (Hz, actual synthesizer), f_real = CLK1/N, periods, phase_err_samples — period shortfall over
    the window, samples)."""
    G = gen_bench()
    k = max(1, int(round(freq * length / rate)))
    fw = k * rate / length
    arg = '%.4f' % fw
    p = G.plan_auto(kind, float(arg))
    clk1 = p['clk1_plan']['actual']
    fr = clk1 / p['n']
    per = fr * length / rate
    return dict(k=k, rate=rate, length=length, f_want=fw, arg=arg, n=p['n'], clk1=clk1, f_real=fr, periods=per,
                phase_err_samples=(per - k) * rate / fr)


CLK_START = 64                          # known lane clock position during the sweep (middle of the line: margin both ways)


def clocks_known(m, cur_dly=None, rot0=0):
    """Lane clocks and template shift — to a known position before the sweep; → positions the plan is built from.
    Data transition bands are measured at the clocks currently set, while the core (cal_apply.c) sets clocks absolutely ("to 0, then
    +dly"): the plan must be computed from the real positions. scope8 does not report them (after the design is loaded — the build's own
    CLK_DLY, not 64) → set each clock "to 0, then +64"; scope9 — read them; if cur_dly is given — set it."""
    if cur_dly is None:
        cur_dly = m.clk_positions()                       # scope9: positions read back; scope8: None
    if cur_dly is None:
        cur_dly = [CLK_START] * 8
        for l in range(8):
            m.delay_set(DLY_CLK, l, CLK_START)
    else:
        cur_dly = [int(v) for v in cur_dly]
        for l in range(8):
            got = m.delay_set(DLY_CLK, l, cur_dly[l])     # scope9 verifies by reading, scope8 — "to 0, then +v"
            cur_dly[l] = int(got) if got is not None else cur_dly[l]
    m.rot(rot0)                                           # the template shift is not readable on scope8 either: set rot0
    return cur_dly


def proc_delays(run, src, ch=0, vdiv=7, step=4, lines=2, clk0_hz=95e6, cur_dly=None, rot0=0):
    """Data delays and lane clocks (scope_tune2 + scope_apply + scope_clocks): a smooth ~20 kHz sine over 6 divisions,
    lane clocks to a known position (clocks_known), data delay sweep 0…127 on both edges for each lane,
    error fraction → band → latches and clock shift from that position."""
    b = run.b
    T = clock_period_ns(clk0_hz)
    single_channel(run, ch)
    src.set(run, 20e3, 0.6 * 6 * vdiv_volts(vdiv))
    run.step('dl.vdiv', 'V/div %d' % vdiv, run.relay if not run.dry else None, b and b.ch_set, ch, vdiv=vdiv)
    m = run.m
    pts = DLY_MAX // step
    run.step('dl.sweep', 'design %s: edge 0/1 × %d steps of %d × 8 lanes (%s…): capture %d lines, errors > 5 codes'
             % (m.kind, pts, step, m.name(DLY_DATA, 0), lines))
    if run.dry:
        run.step('dl.clk0', 'lane clocks to a known position (scope8: to 0, then +%d; scope9: read), template shift %d'
                 % (CLK_START, rot0))
        run.step('dl.latch', 'latches opposite the bands (data delays, receive edge)')
        run.step('dl.clocks', 'clock shift to the template (lane clock delays, template shift)')
        run.step('dl.check', 'errors after setting: fraction > 5 codes per lane')
        return None
    bad = np.zeros((8, 2, pts))
    cur_dly = clocks_known(m, cur_dly, rot0)
    run.step('dl.clk0', 'lane clocks before the sweep %s, template shift %d' % (cur_dly, rot0))
    for e in (0, 1):
        m.edge(0xFF if e else 0)
        for l in range(8):
            m.delay_zero(DLY_DATA, l)
        for k in range(pts):
            run.tick()
            for l in range(8):
                bad[l, e, k] = glitch_fraction(b.capture_lane(l, lines)[0])
                m.delay_step(DLY_DATA, l, step)
    centers = [band_center(bad[l], step, T) for l in range(8)]
    mask, steps = latch_plan(centers, T)
    run.step('dl.latch', 'edges %#04x, steps %s' % (mask, steps))
    for l in range(8):
        m.delay_set(DLY_DATA, l, steps[l])
    m.edge(mask)
    cp = clock_plan(centers, cur_dly, rot0, T)
    if cp['margin'] < 0:
        raise CalProcError('clock shift outside the delay line range: %s' % cp)
    run.step('dl.clocks', 'clocks %s, slots %d, margin %.1f steps' % (cp['dly'], cp['rot'], cp['margin']))
    m.rot(cp['rot'])
    for l in range(8):
        m.delay_set(DLY_CLK, l, cp['dly'][l])
    after = [glitch_fraction(b.capture_lane(l, lines)[0]) for l in range(8)]
    run.step('dl.check', 'errors after setting per lane, %%: %s' % [round(x * 100, 2) for x in after])
    return dict(timing_part=dict(dly=cp['dly'], rot=cp['rot']), latch=dict(mask=mask, steps=steps),
                centers_ns=centers, glitch_after=after, clock_plan=cp, design=m.kind)


def vdiv_volts(idx):
    """V/div by index with a 1X probe (0…11 = 20 V … 5 mV, 1-2-5 sequence)."""
    seq = [20, 10, 5, 2, 1, 0.5, 0.2, 0.1, 0.05, 0.02, 0.01, 0.005]
    return seq[idx]


def proc_sine(run, src, ch=0, vdiv=7, freqs=(1.1e6, 2.3e6, 4.7e6, 0.53e6), check_freq=3.1e6, lines=4, records=4,
              fs_lane=118.75e6):
    """Sines over 6 divisions: lane correction (offset + gain), nonlinearity table per lane and parity (trained on
    freqs, checked at check_freq), ENOB/SFDR per lane before and after."""
    b = run.b
    single_channel(run, ch)
    run.step('sn.vdiv', 'V/div %d' % vdiv, run.relay if not run.dry else None, b and b.ch_set, ch, vdiv=vdiv)
    vpp = 6 * vdiv_volts(vdiv)
    m = run.m
    data = {}
    fpga = None
    if not run.dry:
        m.buscorr_off()                                   # scope9: first frequency — raw lanes
    for f in list(freqs) + [check_freq]:
        src.set(run, f, vpp)
        run.step('sn.cap%.3g' % f, 'per lane 0…7: %d captures of %d lines' % (records, lines))
        if run.dry:
            continue
        data[f] = []
        for l in range(8):
            run.tick()
            data[f].append(b.capture_lane(l, lines, records))
        if f == freqs[0] and m.kind == 'scope9':
            # lane correction in the FPGA itself (s9_corr): from the raw first frequency → write it, measure the first frequency again —
            # the nonlinearity table is trained on corrected codes (this is how data arrive in operation)
            mids, amps = [], []
            for l in range(8):
                _, _, off, amp = sine_fit(data[f][l])
                mids.append(off)
                amps.append(amp)
            fpga = m.buscorr_load(buscorr_from_fits(mids, amps))
            run.step('sn.fpga', 'lane correction written to the FPGA (s9_corr, verified), clipped: %s; first frequency again'
                     % (fpga['clipped'] or 'none'))
            data[f] = [b.capture_lane(l, lines, records) for l in range(8)]
    run.step('sn.fit', 'lane correction from the first frequency, table from %d frequencies, check at %.3g Hz' % (len(freqs), check_freq))
    if run.dry:
        return None
    res = sine_results(data, list(freqs), check_freq, fs_lane)
    if fpga:
        res['residual_buscorr'] = res['buscorr']          # remainder after the FPGA (should be close to identity)
        res['buscorr'] = fpga['effective']                # into the file — what is in the FPGA (applied by it at start)
        res['buscorr_fpga'] = fpga
        res['note'] += '; scope9: lane correction in the FPGA, table from corrected codes'
    return res


def sine_results(data, freqs, check_freq, fs_lane):
    """proc_sine computation from records {frequency: [8 × (records, n)]} (separate — for tests and re-analysis)."""
    mids, amps = [], []
    for l in range(8):
        _, _, off, amp = sine_fit(data[freqs[0]][l])
        mids.append(off)
        amps.append(amp)
    bc = buscorr_from_fits(mids, amps)
    lut = np.zeros((8, 2, 256))
    for l in range(8):
        lut[l] = lut_train([data[f][l] for f in freqs])
    before, after = [], []
    for l in range(8):
        r = data[check_freq][l]
        before.append(sine_metrics(r[0]))
        after.append(sine_metrics(lut_apply(r, lut[l])[0]))
    med = lambda ms, k: float(np.median([m[k] for m in ms]))
    metrics = dict(test_freq_hz=check_freq, enob=med(after, 'enob'), sfdr=med(after, 'sfdr'), sinad=med(after, 'sinad'),
                   amp=float(np.mean(amps)), skew_ns=0.0, lut_applied=1)
    return dict(buscorr=bc, lut=lut, metrics=metrics,
                per_lane=dict(mid=mids, amp=amps, enob_before=[m['enob'] for m in before],
                              enob_after=[m['enob'] for m in after], sfdr_before=[m['sfdr'] for m in before],
                              sfdr_after=[m['sfdr'] for m in after]),
                note='ENOB/SFDR per lane (%.2f MS/s); merged series — after the R1 ring (stage 1.5)' % (fs_lane / 1e6))


# ---------- B3. scope8 lanes from R1 frames: zeros, gains, time positions (T-055) ----------

LANE_GLITCH = 24                # a code differing from the mean of its neighbours on the same lane by more than this is a glitch (255 on lanes 0/1/4)
LANE_SIG_MIN = 8.0              # lane signal σ (codes) at least this — otherwise gain is not measured (gain 1)
LANE_FUND_MIN = 8.0             # fundamental amplitude (codes) — otherwise lane positions are not measured


def lane_good(lanes):
    """"Not a glitch" mask: the lane code is within LANE_GLITCH of the mean of the two neighbouring samples of the same lane (ends are valid)."""
    x = lanes.astype(np.int16)
    m = np.ones(lanes.shape, bool)
    m[..., 1:-1] = np.abs(2 * x[..., 1:-1] - x[..., :-2] - x[..., 2:]) <= 2 * LANE_GLITCH
    return m


def lane_series(y, cyc=None):
    """(…, 8, n) lane values → (…, 8n) time series t = 8 i + slot (ORDER), lane l shifted by cyc[l] of its own samples
    (lane sample i sits at index i − cyc; edges the shift did not reach are filled with the edge value)."""
    y = np.asarray(y)
    n = y.shape[-1]
    out = np.zeros(y.shape[:-2] + (8 * n,), np.float64)
    for k, l in enumerate(ORDER):
        v = y[..., l, :].astype(np.float64)
        c = int(cyc[l]) if cyc is not None else 0
        if c > 0:                                      # position m ← sample m − c
            v = np.concatenate((np.repeat(v[..., :1], c, -1), v[..., :-c]), -1)
        elif c < 0:
            v = np.concatenate((v[..., -c:], np.repeat(v[..., -1:], -c, -1)), -1)
        out[..., k::8] = v
    return out


def _fund_freq(x):
    """Fundamental frequency of the series (samples⁻¹): FFT with ×4 zero padding, Hann, three-point parabola."""
    n = len(x)
    X = np.abs(np.fft.rfft((x - x.mean()) * np.hanning(n), 4 * n))
    k = int(np.argmax(X[8:])) + 8
    a, b_, c = X[k - 1], X[k], X[k + 1]
    d = 0.5 * (a - c) / (a - 2 * b_ + c) if (a - 2 * b_ + c) else 0.0
    return (k + d) / (4 * n)


def lanes_from_frames(lanes, rate_hz=0):
    """scope8 R1 frames (S, 8, 6140) raw codes → lane correction (T-055). The same code runs on the device (`proc_lanes`, generator
    sine) and on records (`cal_q1.py lanes --rec`).
      zeros and gains: mean and σ of lane codes over all frames without glitches (lane_good) → buscorr (`buscorr_from_fits`:
        lane l → common midpoint and common amplitude); works on a signal of any shape when there are many frames and the frame phase is random;
        signal σ < LANE_SIG_MIN — gain 1;
      time positions: in each frame — the fundamental frequency of the series, then its phase over the samples of each lane at their
        times t = 8 i + slot; lane δ = phase difference / ω relative to the lane median (lagging > 0), median over frames;
        cycles = round(δ / 8) (whole lane samples — the core applies this), skew = δ − 8 cycles (remainder — clock delays).
    → dict(buscorr, lanes (section 10) or None, stats)."""
    L = np.asarray(lanes)
    if L.ndim != 3 or L.shape[1] != 8:
        raise CalProcError('scope8 R1 frames: shape must be (frames, 8, samples)')
    S, _, n = L.shape
    good = lane_good(L)
    mu = np.array([L[:, l][good[:, l]].mean() for l in range(8)])
    sd = np.array([L[:, l][good[:, l]].std() for l in range(8)])
    gain_ok = bool(sd.min() >= LANE_SIG_MIN)
    bc = buscorr_from_fits(mu, sd if gain_ok else None, rate_hz)
    Y = L.astype(np.float64) - mu[None, :, None]
    t_l = [8 * np.arange(n) + ORDER.index(l) for l in range(8)]
    D, F, A = [], [], []
    for s in range(S):
        f = _fund_freq(lane_series(Y[s]))
        w = 2 * np.pi * f
        ph, amp = np.zeros(8), np.zeros(8)
        for l in range(8):
            g = good[s, l]
            c = (Y[s, l][g] * np.exp(-1j * w * t_l[l][g])).sum() * 2 / max(int(g.sum()), 1)
            ph[l], amp[l] = np.angle(c), abs(c)
        if amp.min() < LANE_FUND_MIN:
            continue
        ref = np.median(ph)
        d = np.angle(np.exp(1j * (ph - ref))) / w          # x ∝ cos(ω(t + δ)) → phase ωδ
        D.append(d - np.median(d))
        F.append(f)
        A.append(amp)
    stats = dict(frames=S, mid=[float(v) for v in mu], sigma=[float(v) for v in sd], gain_measured=gain_ok,
                 glitches=[int((~good[:, l]).sum()) for l in range(8)], frames_phase=len(D))
    if len(D) < max(3, S // 4):
        stats['why_no_lanes'] = ('lane positions not measured: fundamental weaker than %g codes in %d of %d frames (a signal '
                                 'spanning several divisions is needed)' % (LANE_FUND_MIN, S - len(D), S))
        stats['glitch_share'] = [float(v) for v in LP.glitch_share(L)]
        return dict(buscorr=bc, lanes=None, stats=stats, phase=LP.phase_from_stats(stats))
    D = np.array(D)
    delta = np.median(D, 0)
    order, cyc, skew = lane_places(delta)
    stats.update(freq_rel=float(np.median(F)), freq_hz=float(np.median(F)) * (rate_hz or 950e6),
                 fund_amp=[float(v) for v in np.median(A, 0)], delta=[float(v) for v in delta],
                 delta_sd=[float(v) for v in D.std(0)], skew_ptp=float(np.ptp(skew)),
                 skew_ptp_cycles_only=float(np.ptp(delta - 8 * np.round(delta / 8))))
    stats['glitch_share'] = [float(v) for v in LP.glitch_share(L)]
    ln = dict(rate_hz=int(rate_hz), cycles=cyc, order=order, skew=skew, flags=3, frames=len(D))
    return dict(buscorr=bc, lanes=ln, stats=stats, phase=LP.phase_from_stats(stats))


def lane_places(delta):
    """Lane time positions: lane l (default ORDER slot) lags by δ_l samples → its sample i is taken at 8 i + p_l,
    p_l = slot + δ_l. Lanes in ascending p take 8 adjacent integer positions a = base + rank (base — the integer nearest to
    the mean of p − rank: the common shift does not change); slot = a mod 8, cycles = a div 8, remainder skew = p − a.
    → (order[slot] = lane, cycles[8], skew[8]). Without a permutation (cycles only) — the same when positions are equal."""
    p = np.array([ORDER.index(l) for l in range(8)], float) + np.asarray(delta, float)
    rank = np.argsort(p, kind='stable')
    base = int(np.round(np.mean(p[rank] - np.arange(8))))
    a = np.zeros(8, int)
    a[rank] = base + np.arange(8)
    cyc = a // 8
    if np.abs(cyc).max() > 2:
        raise CalProcError('lane shift exceeds 2 of their samples (%s): not a lane position, check the signal' % cyc.tolist())
    order = [0] * 8
    for l in range(8):
        order[a[l] % 8] = l
    return order, [int(c) for c in cyc], [float(v) for v in p - a]


LANES_SAME_OFF = 0.5            # code: lane zeros of two measurements match
LANES_SAME_SKEW = 0.5           # sample: lane position remainder of two measurements matches


def lanes_same(a, b):
    """Whether the lane positions of two measurements match (T-055 session plan, U3: measurement after an FPGA design reload vs the applied one):
    order and cycles — exactly, position remainder (skew, relative to the common mean) — within LANES_SAME_SKEW, lane zeros
    (buscorr offset, relative to the common mean) — within LANES_SAME_OFF. a, b — lanes_from_frames results or file sections
    (dict(lanes=…, buscorr=…)). → dict(same, why[], d_skew, d_off)."""
    la, lb = a.get('lanes') or {}, b.get('lanes') or {}
    why = []
    pa, pb = LP.phase_of(a), LP.phase_of(b)
    if pa.get('ok') and pb.get('ok'):                       # T-060: by state k and lane δ, not by order
        v = LP.phases_same(pa, pb)
        d_off = None
        if a.get('buscorr') and b.get('buscorr'):
            do = np.asarray(a['buscorr']['offset'], float) - np.asarray(b['buscorr']['offset'], float)
            d_off = float(np.abs(do - do.mean()).max())
            if d_off > LANES_SAME_OFF:
                v['why'].append('lane zeros differ by %.2f codes' % d_off)
                v['same'] = False
        return dict(same=v['same'], why=v['why'], d_skew=v['d_max'], d_off=None if d_off is None else round(d_off, 3),
                    k=[pa['k'], pb['k']])
    if not la or not lb:
        return dict(same=False, why=['one of the measurements has no lane positions'], d_skew=None, d_off=None)
    if list(la.get('order', [])) != list(lb.get('order', [])):
        why.append('order %s vs %s' % (la.get('order'), lb.get('order')))
    if list(la['cycles']) != list(lb['cycles']):
        why.append('cycles %s vs %s' % (la['cycles'], lb['cycles']))
    ds = np.asarray(la.get('skew', [0] * 8), float) - np.asarray(lb.get('skew', [0] * 8), float)
    d_skew = float(np.abs(ds - ds.mean()).max())
    if d_skew > LANES_SAME_SKEW:
        why.append('position remainder differs by %.2f samples' % d_skew)
    d_off = None
    if a.get('buscorr') and b.get('buscorr'):
        do = np.asarray(a['buscorr']['offset'], float) - np.asarray(b['buscorr']['offset'], float)
        d_off = float(np.abs(do - do.mean()).max())
        if d_off > LANES_SAME_OFF:
            why.append('lane zeros differ by %.2f codes' % d_off)
    return dict(same=not why, why=why, d_skew=round(d_skew, 3), d_off=None if d_off is None else round(d_off, 3))


def p1_frames(dev, n=32, timeout_s=3.0):
    """R1 series of n frames (trigger mode — as currently set; auto — random phase) → raw lanes (n, 8, 6140) u8.
    Read via MEM_READ, then FRAME_STOP 1 (buffer free)."""
    from .mcp2 import p1 as P1
    a = P1.arm(dev, n, measure=False, timeout_ms=int(timeout_s * 1000))
    if a['backend'] != 'scope8':
        raise CalProcError('lane positions from R1 frames — scope8 only (design %s)' % a['backend'])
    st = P1.wait(dev, timeout_s + 1.0 + n * 0.01)
    try:
        if st['done'] < min(n, 8):
            raise CalProcError('R1: %d of %d frames ready (%s)' % (st['done'], n, st['state']))
        raw = P1.read_mem(dev, a['addr'], st['done'])
    finally:
        dev.request(P1.FRAME_STOP, b'\x01')
    return P1.lanes_from_bytes(raw, st['done'])


def proc_lanes(run, src, ch=0, vdiv=7, freq=1.1e6, frames=32, rate_hz=950_000_000):
    """Zeros, gains and positions of scope8 lanes from R1 frames on a sine (T-055): device generator (src device) or external,
    single-channel mode, V/div vdiv, an R1 series of `frames` frames, generator output — off right after the series (and on error).
    → lanes_from_frames + check: the same computation on the frames after correction (remaining lane pattern and positions)."""
    b = run.b
    single_channel(run, ch)
    run.step('ln.vdiv', 'V/div %d (probe 1X)' % vdiv, run.relay if not run.dry else None, b and b.ch_set, ch, vdiv=vdiv)
    try:
        src.set(run, freq, 6 * vdiv_volts(vdiv))
        run.step('ln.p1', 'R1: %d frames of 49 120 samples (raw lanes), MEM_READ, FRAME_STOP 1' % frames)
        if run.dry:
            run.step('ln.fit', 'lane zeros/gains (mean, σ without glitches) → buscorr; lane positions (fundamental phase) → '
                               'cycles (core) and skew (remainder, for clock delays) → lanes section')
            return None
        run.tick()
        L = p1_frames(b.d, frames)
        run.last_frames = L                            # T-060: raw frames for saving (cal_q1 lanes → npz)
    finally:
        src.off(run)
    res = lanes_from_frames(L, rate_hz)
    res['source'] = dict(kind=src.kind, gen=src.last, vdiv=vdiv, frames=int(L.shape[0]))
    res['check'] = lane_check(L, res)
    run.step('ln.fit', 'lanes: zeros %s, shift %s, position remainder %s samples; lane pattern %.2f → %.2f codes' % (
        [round(v - np.mean(res['stats']['mid']), 1) for v in res['stats']['mid']],
        (res['lanes'] or {}).get('cycles'), [round(v, 1) for v in (res['lanes'] or {}).get('skew', [])],
        res['check']['pattern_before'], res['check']['pattern_after']))
    return res


def lane_check(lanes, res, rate_hz=0):
    """Check of the correction on the same frames: lane pattern span (spread of the 8 lane means, codes) before and after the core table
    (`calfile.CalFile.lane_table` — bit for bit as the core) and lane positions after the cycles shift (δ − 8·cycles)."""
    from . import calfile as CF
    f = CF.CalFile('00' * 16, 0)
    f.add(CF.T_BUSCORR, dict(res['buscorr'], rate_hz=0))
    if res.get('lanes'):
        f.add(CF.T_LANES, dict(res['lanes'], rate_hz=0))
    f = CF.CalFile.from_bytes(f.to_bytes())                # as in the file: Q8/Q14
    lt = f.lane_table(rate_hz or 950_000_000)
    L = np.asarray(lanes)
    good = lane_good(L)
    idx = np.arange(L.shape[2]) & 1
    C = np.stack([lt['tab'][l][idx[None, :], L[:, l]] for l in range(8)], 1).astype(np.float64) / (1 << lt['q'])
    m0 = np.array([L[:, l][good[:, l]].mean() for l in range(8)])
    m1 = np.array([C[:, l][good[:, l]].mean() for l in range(8)])
    out = dict(pattern_before=float(np.ptp(m0)), pattern_after=float(np.ptp(m1)), table_bits=lt['used'])
    if res.get('lanes'):
        d = np.asarray(res['stats']['delta'])
        out.update(place_ptp_before=float(np.ptp(d)), place_ptp_after=float(np.ptp(res['lanes']['skew'])),
                   place_sd_before=float(np.std(d)), place_sd_after=float(np.std(res['lanes']['skew'])))
    return out


# ---------- C. Scale: DPS-150 + multimeter (manual entry) ----------

def place_zero(set_duty, read_code, target=64.0, coarse=range(0, 4096, 256), iters=3):
    """Offset PWM at which the mean code = target (tools/scope_dc.place_zero): a coarse pass and refinements along a line."""
    pts = []
    for v in coarse:
        set_duty(v)
        pts.append((v, read_code()))
    lin = [q for q in pts if 8 < q[1] < 247]
    if len(lin) < 2:
        raise CalProcError('offset does not bring the code into the scale: %r' % pts)
    k, c0 = np.polyfit([q[0] for q in lin], [q[1] for q in lin], 1)
    v, c = 0, None
    for _ in range(iters):
        v = int(min(4095, max(0, round((target - c0) / k))))
        set_duty(v)
        c = read_code()
        c0 = c - k * v
    return v, c


def proc_scale(run, dps, ch=0, vdivs=(3, 4, 5, 6, 7, 8), probe=None, dmm='manual', lines=2, ask=input, yes=False):
    """Scale per V/div (D.1): DPS-150 supply on the probe, zero at code 64, SCALE_POINTS (BNC volts × probe), mean code
    of the channel lanes; volts — from a multimeter (dmm='manual': a person enters the reading) or from the supply reading (dmm='none').
    The supply output — only starting from off, and it is switched off at the end whatever the outcome."""
    if probe not in (1, 10, 100):
        raise CalProcError('--probe: the probe switch position (1/10/100) is set by a person')
    b = run.b
    run.step('sc.check', 'DPS-150 supply: output off before the start (otherwise refuse); current 20 mA; probe %dX on the supply output' % probe)
    if not run.dry:
        if dps.is_on():
            raise CalProcError('supply output is on: the test starts only with it off')
        if not confirm('CH%d probe (%dX) on the DPS-150 output, ground to minus?' % (ch + 1, probe), yes, ask):
            raise CalProcError('scale: connection not confirmed')
    single_channel(run, ch)
    rows, raw = [], {}
    try:
        if not run.dry:
            dps.set_i(0.02)
            dps.set_v(0.0)
            dps.on(True)
            time.sleep(1.0)
        for vd in vdivs:
            pts = scale_points(vd, probe)
            run.step('sc.v%d' % vd, 'V/div %d: zero at code 64, supply points %s V' % (vd, [p[0] for p in pts]))
            if run.dry:
                continue
            run.relay(b.ch_set, ch, vdiv=vd, ac=0)
            dps.set_v(0.0)
            time.sleep(0.8)
            lanes = range(8)
            rd = lambda: float(np.mean([b.capture_lane(l, lines).mean() for l in lanes]))

            def setd(v):
                b.ch_set(ch, duty=v)
                time.sleep(0.15)
            pwm, c0 = place_zero(setd, rd, 64.0)
            vb, cs, dm = [], [], []
            for s, v_bnc in pts:
                run.tick()
                dps.set_v(s)
                time.sleep(1.2)
                v_out = dps.output()[0]
                if dmm == 'manual':
                    t = ask('    V/div %d, setpoint %.3f V: multimeter reading at the supply output, V (empty — use the supply value %.4f): '
                            % (vd, s, v_out)).strip().replace(',', '.')
                    v_meas = float(t) if t else v_out
                else:
                    v_meas = v_out
                c = rd()
                if not 15 < c < 240:
                    run.log('    V/div %d: off scale at %.3f V — range interrupted' % (vd, s))
                    break
                vb.append(v_meas / probe)
                cs.append(c)
                dm.append(dict(set=s, block=v_out, measured=v_meas, code=c))
            raw[vd] = dm
            if len(vb) < 3:
                run.log('    V/div %d: too few points' % vd)
                continue
            f = scale_fit(vb, cs)
            rows.append(dict(vdiv_idx=vd, pwm=pwm, probe_used=probe, **f))
    finally:
        if not run.dry:
            try:
                dps.set_v(0.0)
                time.sleep(0.3)
            finally:
                dps.on(False)
                run.log('    supply output off: %s' % (not dps.is_on()))
    if run.dry:
        return None
    return dict(scale=dict(channel=ch, rows=rows), points=raw, dmm=dmm)


# =====================================================================================================================
# 4. Calibration file and installation
# =====================================================================================================================

def build_calfile(sid, usercode, results, rate_hz=950_000_000, sources=None):
    """Procedure results {'auto': …, 'delays': …, 'sine': …, 'scale': …} (as tools/cal_q1.py saves them) → CalFile."""
    from . import calfile as CF
    f = CF.CalFile(sid, usercode)
    timing = dict(rate_hz=rate_hz, dly=[64] * 8, rot=0)
    have_timing = False
    for part in (results.get('delays'), (results.get('auto') or {}).get('pclk')):
        if part and part.get('timing_part'):
            timing.update(part['timing_part'])
            have_timing = True
    pr = {}                                                # PCLK windows per rate (T-038): rate_hz → pclk section
    for row in (results.get('pclk_rates') or {}).get('rates', []):
        sec = CF.pclk_from_proc(row, row['rate_hz'], row.get('step', 0)) if not row.get('error') else None
        if sec:
            pr[sec['rate_hz']] = sec
    if pr:
        base = pr.get(int(rate_hz))
        if base is None and (results.get('auto') or {}).get('pclk'):  # main rate window from auto if the sweep did not give it
            base = CF.pclk_from_proc(results['auto']['pclk'], rate_hz)
            if base:
                pr[base['rate_hz']] = base
        if base:                                           # an old core (before T-038) reads PCLK from timing: the same rate
            timing.update(pclk_fifo=base['pclk_fifo'], pclk_win_lo=base['win_lo'], pclk_win_hi=base['win_hi'])
            have_timing = True
    if have_timing:
        if not (results.get('delays') or {}).get('timing_part'):
            timing['dly_unknown'] = True                   # lane delays were not measured: PCLK only
        f.add(CF.T_TIMING, {k: v for k, v in timing.items() if k != 'dly_unknown'})
    for r in sorted(pr):
        f.add(CF.T_PCLK, pr[r])                            # core since T-038: PCLK only from these
    rx = CF.rxdelay_from_delays(results.get('delays'), rate_hz)
    if rx:
        f.add(CF.T_RXDELAY, rx)                            # lane data delays and receive edges (type 8)
    # lane correction: from R1 frames (all 8 lanes at once, T-055) — first; otherwise from a sine or offsets (per-lane capture)
    bc = ((results.get('lanes') or {}).get('buscorr') or (results.get('sine') or {}).get('buscorr') or
          ((results.get('auto') or {}).get('bus_offsets') or {}).get('buscorr'))
    if bc:
        f.add(CF.T_BUSCORR, dict(bc, rate_hz=rate_hz))
    ln = (results.get('lanes') or {}).get('lanes')
    if ln:
        f.add(CF.T_LANES, dict(ln, rate_hz=rate_hz))       # lane positions (T-055): cycles — core, skew — for reports
    az = (results.get('auto') or {}).get('autozero')
    if az and az['autozero']['rows']:
        f.add(CF.T_AUTOZERO, az['autozero'])
    sc = results.get('scale')
    if sc and sc['scale']['rows']:
        f.add(CF.T_SCALE, sc['scale'])
    sn = results.get('sine')
    if sn and sn.get('lut') is not None:
        f.add(CF.T_LUT, dict(rate_hz=rate_hz, corr=np.asarray(sn['lut']), flip=0))
    if sn and sn.get('metrics'):
        f.add(CF.T_METRICS, dict(sn['metrics'], rate_hz=rate_hz, date=f.created))
    f.add(CF.T_NOTE, dict(tool='calproc 1', sources=sources or {}, rate_hz=rate_hz,
                          timing_dly_measured=bool((results.get('delays') or {}).get('timing_part')),
                          pclk_rates={str(r['rate_ksps']): r.get('error') or 'ok'
                                      for r in (results.get('pclk_rates') or {}).get('rates', [])},
                          lanes=({k: (results['lanes'].get(k)) for k in ('source', 'check', 'rec')}
                                 if results.get('lanes') else None),
                          caveats=['ENOB/SFDR per lane, not the merged series (R1 ring — stage 1.5)',
                                   'lut.flip = 0: match of lane capture parity and ring parity not checked']))
    return f


def install(dev, cal_bytes, name, yes=False, ask=input, log=print, rollback_dir=None):
    """Install into /cal/NAME via the standard install path (launcher/plugin with files, CAP_DISK): a copy of the old one — on the PC
    (patch/build/rollback/), write to "NAME.new", replace, CRC check. Only with confirmation (S7)."""
    from dposlib import proto as P
    info = dev.get_info()
    if not (getattr(info, 'caps', 0) & P.CAP_DISK):
        raise CalProcError('the device has no disk files right now (bare app): install from the launcher (reboot into the menu)')
    remote = '/cal/' + name
    if not confirm('Install %d B into %s on the device disk?' % (len(cal_bytes), remote), yes, ask):
        raise CalProcError('installation cancelled')
    try:
        dev.mkdir('/cal')
    except Exception:
        pass                                               # already exists
    names = {e['name'].lower() for e in dev.file_list('/cal')}
    backup = None
    if name.lower() in names:
        old = dev.file_read(remote)
        rollback_dir = rollback_dir or os.path.join(os.path.dirname(__file__), '..', '..', 'patch', 'build', 'rollback')
        os.makedirs(rollback_dir, exist_ok=True)
        backup = os.path.join(rollback_dir, '%s-%s' % (time.strftime('%Y%m%d-%H%M%S'), name))
        open(backup, 'wb').write(old)
    dev.file_write(remote + '.new', cal_bytes)
    dev.file_rename(remote + '.new', remote)
    size, crc = dev.file_crc(remote)
    if size != len(cal_bytes) or crc != zlib.crc32(cal_bytes):
        raise CalProcError('check after write failed: %d B crc %08x' % (size, crc))
    log('installed %s (%d B, crc %08x), copy of the old one: %s' % (remote, size, crc, backup))
    return dict(remote=remote, size=size, crc32='%08x' % crc, rollback_copy=backup)


def to_jsonable(x):
    if isinstance(x, np.ndarray):
        return x.tolist()
    if isinstance(x, dict):
        return {str(k): to_jsonable(v) for k, v in x.items()}
    if isinstance(x, (list, tuple)):
        return [to_jsonable(v) for v in x]
    if isinstance(x, (np.floating, np.integer)):
        return x.item()
    return x
