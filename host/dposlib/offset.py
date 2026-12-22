"""Offset PWM computation for our own FPGA design (`36` §15, §17). The stock design computes them itself and via the protection chip; ours has to compute them here.

Tables from SAMPLE snapshots are too coarse (±0.02 duty = tens of pixels), so zero is found from the ADC itself: set the duty,
read the mean code, step towards the target. The code(duty) line is specific to each (channel, V/div) pair: the calibration is kept on the PC, it is not written to the device disk.
While our own design is not on the device, `autozero` has been checked only on the model."""
import json
import os

DUTY_MAX = 4095          # registers 0x71..0x74, 12 bits, `scope8`
MID_CODE = 128.0         # ADC code mid-scale
PX_PER_CODE = 1.0        # 🟡 to check on our own design: 63 codes and 63 pixels per division
CAL_PATH = os.path.join(os.path.expanduser(os.environ.get('DPOS_DATA', '~/dpos-data')), 'dpos350p/offset_cal.json')

# Initial values from snapshots on the stock design (`36` §15, §17)
START_DUTY = {2: 0.399, 5: 0.352, 6: 0.330, 9: 0.459, 11: 0.304}
GEN_OFF_PER_V = 0.100    # pin 27: 0.641 at 0 V, ±1 V give ±0.1
GEN_OFF_ZERO = 0.641
GEN_AMP_PER_V = -0.09    # pin 32: 0.97 at 0 V, 0.88 at 1 V; only two points 🟡
GEN_AMP_ZERO = 0.97


def to_reg(duty):
    return max(0, min(DUTY_MAX, int(round(duty * (DUTY_MAX + 1)))))


def start_duty(vdiv_idx):
    """Nearest point from the snapshots: only an initial approximation."""
    k = min(START_DUTY, key=lambda i: abs(i - vdiv_idx))
    return START_DUTY[k]


def autozero(set_duty, read_code, vdiv_idx, target=MID_CODE, tol=0.25, steps=8):
    """Finds the duty at which the mean code equals target. set_duty(register), read_code() → mean code.
    Returns (register, slope in codes per register unit, code)."""
    a = to_reg(start_duty(vdiv_idx))
    set_duty(a)
    ca = read_code()
    b = min(DUTY_MAX, a + 64) if ca > target else max(0, a - 64)
    if ca > 200 or ca < 56:
        b = a + (-256 if ca > 200 else 256)
    for _ in range(steps):
        b = max(0, min(DUTY_MAX, b))
        set_duty(b)
        cb = read_code()
        if abs(cb - target) <= tol:
            slope = (cb - ca) / (b - a) if b != a else 0.0
            return b, slope, cb
        if b == a or cb == ca:
            raise RuntimeError('code does not respond to duty: %r %r' % (ca, cb))
        slope = (cb - ca) / (b - a)
        a, ca, b = b, cb, int(round(b + (target - cb) / slope))
    raise RuntimeError('autozero did not converge: code %.2f' % cb)


def position_reg(cal, ch, vdiv_idx, pos_px, center_px=250):
    """PWM register for the trace position from the calibration {(ch, vdiv): (zero register, slope)}."""
    reg0, slope = cal['%d:%d' % (ch, vdiv_idx)]
    return to_reg((reg0 + (pos_px - center_px) / PX_PER_CODE / slope) / (DUTY_MAX + 1))


def gen_offset_reg(volts):
    return to_reg(GEN_OFF_ZERO + GEN_OFF_PER_V * volts)


def gen_amp_reg(volts):
    return to_reg(GEN_AMP_ZERO + GEN_AMP_PER_V * volts)


def load_cal(path=CAL_PATH):
    try:
        with open(path, encoding='utf8') as f:
            return json.load(f)
    except OSError:
        return {}


def save_cal(cal, path=CAL_PATH):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w', encoding='utf8') as f:
        json.dump(cal, f, indent=0, sort_keys=True)
