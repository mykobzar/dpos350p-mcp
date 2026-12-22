"""Learning remote (24 item 6): button library on the PC and "raw" — burst durations from a scope recording.

A button is either a decoded frame (protocol, address, command, carrier; sent by the device encoder IR_SEND), or
"raw" (carrier, on / off durations, µs; sent by GEN_KEY). Files: ~/dpos-data/dpos350p/data/ir/<remote>.json.
Nothing is written to the device disk."""
import json
import os
import re

import numpy as np

KEY_MAX = 512                       # GEN_KEY: at most 512 durations
DUR_MAX = 65535                     # and each ≤ 65535 µs


def envelope(levels, fs, carrier_gap_us=100.0, short_us=60.0):
    """Digital line (bool per sample) → (durations in µs: on, off, …, carrier kHz or 0).

    With a carrier (more than half the intervals shorter than short_us): edges closer than carrier_gap_us form one burst, its end is half a period
    after the last edge (like ir_demod in decode.c). Without a carrier (TSOP output): "on" is the level opposite to idle
    (idle is the level at the start of the recording). Leading idle is dropped, trailing idle is not included."""
    x = np.asarray(levels, dtype=bool)
    edges = np.flatnonzero(x[1:] != x[:-1]) + 1
    if len(edges) < 2:
        return [], 0
    iv = np.diff(edges) / fs * 1e6
    if len(edges) >= 20 and np.count_nonzero(iv < short_us) * 2 >= len(iv):
        gap = carrier_gap_us * 1e-6 * fs
        marks, start = [], 0
        for j in range(1, len(edges) + 1):
            if j < len(edges) and edges[j] - edges[j - 1] < gap:
                continue
            if j - 1 > start:
                half = (edges[j - 1] - edges[start]) / (j - 1 - start)
                marks.append((edges[start], edges[j - 1] + half, j - 1 - start))
            start = j
        if not marks:
            return [], 0
        span = sum(b - a - (b - a) / (n + 1) for a, b, n in marks)      # from the first to the last edge
        halves = sum(n for _, _, n in marks)
        khz = int(round(fs / (2 * span / halves) / 1000)) if span > 0 else 0
    else:
        idle = x[0]
        bounds = list(edges)
        if x[edges[0]] == idle:                    # the first change is already a return to idle (recording started inside a mark)
            bounds = bounds[1:]
        marks = [(bounds[k], bounds[k + 1], 0) for k in range(0, len(bounds) - 1, 2)]
        khz = 0
    out = []
    for k, (a, b, _) in enumerate(marks):
        if k:
            out.append((a - marks[k - 1][1]) / fs * 1e6)
        out.append((b - a) / fs * 1e6)
    return [int(round(v)) for v in out], khz


def split_long(durations):
    """Durations > 65535 µs (pauses between repeats) are split into "off, 0 on, off": the output stays off."""
    out = []
    for i, d in enumerate(durations):
        while d > DUR_MAX:
            if i % 2 == 0:                          # a long "on" only happens with garbage; truncate
                d = DUR_MAX
                break
            out += [DUR_MAX, 0]
            d -= DUR_MAX
        out.append(d)
    return out


def lib_dir():
    from . import analysis
    return os.path.join(analysis.DATA_DIR, 'ir')


def _path(remote):
    if not re.fullmatch(r'[\w.-]{1,64}', remote or ''):
        raise ValueError('remote name: letters, digits, "_", "-", "." (up to 64)')
    return os.path.join(lib_dir(), remote + '.json')


def load(remote):
    p = _path(remote)
    if not os.path.exists(p):
        return dict(remote=remote, buttons={})
    with open(p) as f:
        return json.load(f)


def save(lib):
    p = _path(lib['remote'])
    os.makedirs(os.path.dirname(p), exist_ok=True)
    tmp = p + '.new'
    with open(tmp, 'w') as f:
        json.dump(lib, f, ensure_ascii=False, indent=1)
    os.replace(tmp, p)
    return p


def remotes():
    d = lib_dir()
    if not os.path.isdir(d):
        return []
    return sorted(f[:-5] for f in os.listdir(d) if f.endswith('.json'))
