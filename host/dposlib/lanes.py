"""Raw ADC lanes → volts on the PC: the same as lanes_merge_8 + lane_convert in the stock firmware (dpos350p/docs/12 §5.1–5.2).

An 8-lane mode capture is 8 u8 arrays; sample k of lane perm[slot] goes to position 8·k + (7 − slot) in the resulting array.
y = (g·b + lane_off − g·MID) >> SHIFT, g = gain_vdiv·lane_gain/1000; V = (y/64 − pos_px)/63 × Vdiv × probe.
This is only merging and conversion: the firmware filters and smoothing (12 §10) are not repeated here.
"""
import struct
from dataclasses import dataclass

import numpy as np

A_PERM, A_SLOT_OFF, A_PAD = 0x40545544, 0x4054553c, 0x4054555a
A_LANE_GAIN, A_LANE_OFF = 0x42e53a1c, 0x42e53a3c
A_GAIN_CH1, A_GAIN_CH2 = 0x4054502c, 0x4054507c
A_MID, A_SHIFT, A_WIDTH = 0x40545020, 0x405450cc, 0x405454a8
PX_PER_DIV = 63


@dataclass
class LaneTables:
    perm: list
    slot_off: list
    pad: int
    lane_gain: list
    lane_off: list
    gain: list
    mid: int
    shift: int
    width: int


def read_tables(d, ch=0):
    """Tables from the device: their values depend on the device and the sample rate, so read them before each batch."""
    def u(a, f, n=1):
        return list(struct.unpack('<%d%s' % (n, f), d.mem_read(a, struct.calcsize('<%d%s' % (n, f)))))
    return LaneTables(perm=u(A_PERM, 'B', 8), slot_off=u(A_SLOT_OFF, 'B', 8), pad=u(A_PAD, 'H')[0],
                      lane_gain=u(A_LANE_GAIN, 'i', 8), lane_off=u(A_LANE_OFF, 'i', 8),
                      gain=u(A_GAIN_CH2 if ch else A_GAIN_CH1, 'i', 13), mid=u(A_MID, 'B')[0],
                      shift=u(A_SHIFT, 'I')[0], width=u(A_WIDTH, 'H')[0])


def merge8(shot, t, vdiv_idx, n=None):
    """shot: u8[8][L] → y (screen units × 64, as in the firmware), length n or 8·(width − pad − offset)."""
    width = (n // 8) if n else t.width - t.pad - max(t.slot_off)
    y = np.zeros(width * 8, np.float64)
    for slot in range(8):
        lane = t.perm[slot]
        b = shot[lane][t.slot_off[slot] + t.pad:t.slot_off[slot] + t.pad + width].astype(np.int64)
        g = (t.gain[vdiv_idx] * t.lane_gain[lane]) // 1000
        y[7 - slot::8] = (g * b + t.lane_off[lane] - g * t.mid) >> t.shift
    return y


def merge4(shot, t, ch, vdiv_idx, n=None):
    """Two channels: CH1 — slots 0..3 of the lane table, CH2 — 4..7; like lanes_merge_ch1 / lanes_merge_ch2."""
    slots = range(4, 8) if ch else range(0, 4)
    width = (n // 4) if n else t.width - t.pad - max(t.slot_off)
    y = np.zeros(width * 4, np.float64)
    for i, slot in enumerate(slots):
        lane = t.perm[slot]
        b = shot[lane][t.slot_off[slot] + t.pad:t.slot_off[slot] + t.pad + width].astype(np.int64)
        g = (t.gain[vdiv_idx] * t.lane_gain[lane]) // 1000
        y[3 - i::4] = (g * b + t.lane_off[lane] - g * t.mid) >> t.shift
    return y


def align_to_trigger(traces, level_v, rising=True, span=None):
    """Shift the records so that the level crossing closest to the middle lands on the same point. Captures are aligned only to
    the lane (8 samples), so without alignment averaging smears the signal. No crossing — the record is not shifted.
    → (aligned array, shifts; records are trimmed by the largest shift)."""
    a = np.asarray(traces, np.float64)
    n = a.shape[1]
    mid, span = n // 2, span or n // 4
    shifts = []
    for v in a:
        w = v[mid - span:mid + span]
        hit = np.where((w[:-1] < level_v) & (w[1:] >= level_v) if rising else (w[:-1] > level_v) & (w[1:] <= level_v))[0]
        shifts.append(int(hit[np.argmin(np.abs(hit - span))] - span) if len(hit) else 0)
    m = max(abs(x) for x in shifts) if shifts else 0
    out = np.array([v[m + d:n - m + d] for v, d in zip(a, shifts)])
    return out, shifts


def lane_fit(v, fr):
    """Sine recording with relative frequency fr (cycles per sample) → offset and amplitude of each of the 8 slots."""
    off, amp = [], []
    for s in range(8):
        n = np.arange(s, len(v), 8)
        a = np.c_[np.cos(2 * np.pi * fr * n), np.sin(2 * np.pi * fr * n), np.ones(len(n))]
        q = np.linalg.lstsq(a, v[s::8], rcond=None)[0]
        off.append(q[2])
        amp.append(np.hypot(q[0], q[1]))
    return np.array(off), np.array(amp)


def sine_freq(v):
    """Relative frequency of the strongest sine: FFT, then a fit."""
    w = np.hanning(len(v))
    k = int(np.argmax(np.abs(np.fft.rfft((v - v.mean()) * w))[8:])) + 8
    n, best = np.arange(len(v)), None
    for fr in (k + np.linspace(-1.5, 1.5, 61)) / len(v):
        a = np.c_[np.cos(2 * np.pi * fr * n), np.sin(2 * np.pi * fr * n), np.ones(len(n))]
        e = np.std(v - a @ np.linalg.lstsq(a, v, rcond=None)[0])
        if best is None or e < best[0]:
            best = (e, fr)
    return best[1]


def fit_cal(traces):
    """Sine recordings (volts, 8 lanes) → correction: offset of each slot in divisions and its gain relative to the mean."""
    o, g = [], []
    for v in traces:
        off, amp = lane_fit(v, sine_freq(v))
        o.append(off)
        g.append(amp / amp.mean())
    return np.mean(o, axis=0), np.mean(g, axis=0)


def apply_cal(v, off_v, gain):
    """Correction of a recording in volts: 8 consecutive slots, as in merge8. Removes the spurs at multiples of fs/8."""
    y = np.array(v, np.float64)
    for s in range(8):
        y[s::8] = (y[s::8] - off_v[s]) / gain[s]
    return y


def to_volts(y, pos_px, vdiv_v):
    return (y / 64.0 - pos_px) / PX_PER_DIV * vdiv_v


def boxcar(v, n):
    """Mean over n neighbouring samples with decimation by n (last axis): a multiple of the lane count, to suppress the lane pattern."""
    v = np.asarray(v, float)
    m = v.shape[-1] // n
    return v[..., :m * n].reshape(*v.shape[:-1], m, n).mean(axis=-1)
