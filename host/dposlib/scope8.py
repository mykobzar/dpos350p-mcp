"""Recording from our own scope8 FPGA design → one 950 MS/s row: ADC correction table, lane offset and gain, sample order (`36` §33).
The calibration lives on the PC: ~/dpos-data/dpos350p/scope_cal/USERCODE.json depends on the design (tools/scope_cal.py), adc_lut.npy is one per device (tools/scope_lut.py)."""
import json
import os

import numpy as np

ORDER = [1, 4, 0, 7, 3, 6, 2, 5]
BASE = os.path.join(os.path.expanduser(os.environ.get('DPOS_DATA', '~/dpos-data')), 'dpos350p/scope_cal')


def load(user):
    """(calibration, table or None) for USERCODE; no calibration — (None, None)."""
    p = os.path.join(BASE, user + '.json')
    if not os.path.exists(p):
        return None, None
    lut = os.path.join(BASE, 'adc_lut.npy')    # a property of the chips: one per device, persists across power-off and across builds (`36` §34)
    return json.load(open(p)), np.load(lut) if os.path.exists(lut) else None


def correct(raw, lut):
    """Correction by code, lane and sample parity; the result is fractional."""
    y = raw.astype(float)
    for l in range(8):
        for p in (0, 1):
            y[:, l, p::2] += lut[l, p][raw[:, l, p::2].astype(int)]
    return y


def merge(raw, cal, lut=None):
    """Records (N, 8, n) → (N, 8·L) in codes, zero at the mid-scale 128."""
    y = correct(raw, lut) if lut is not None else raw.astype(float)
    q = cal['quality']
    k, mid, amp = q['cycles'], np.array(q['mid']), np.array(q['amps'])
    L = 6100 - 40 - 24
    out = np.zeros((y.shape[0], L * 8))
    for i, l in enumerate(ORDER):
        out[:, i::8] = (y[:, l, 52 - k[l]:52 - k[l] + L] - mid[l]) * amp.mean() / amp[l]
    return out
