"""Recording raw IQ from PlutoSDR (receive only) — test vectors for the FM and DAB models on PC.

Recording conditions: Pluto, receive only, stock antenna, 7B and several FM stations, up to ~1 GB.
The Pluto transmitter is not touched (tx is not enabled).

Format: <name>.cs16 — int16 I, int16 Q interleaved (little-endian), full scale ±2048 (12-bit AD9363 ADC in the upper bits);
next to it <name>.json — frequency, fs, gain, time, LO offset.

Run: python3 -I pluto_rec.py <dir>
"""
import json
import sys
import time
from pathlib import Path

import numpy as np
import adi

OUT = Path(sys.argv[1])
OUT.mkdir(parents=True, exist_ok=True)

# name, station/block frequency (MHz), fs, LO offset (Hz), seconds
JOBS = [
    ("dab_7B_190640", 190.640, 2_048_000, 0, 20),         # DAB: block centre (the centre carrier is not used in DAB)
    ("fm_088200", 88.2, 1_000_000, -250_000, 15),          # DASDING, local, stereo (+40 dB pilot 5.12)
    ("fm_093100", 93.1, 1_000_000, -250_000, 15),          # Bayern 2 — medium signal
    ("fm_101300", 101.3, 1_000_000, -250_000, 15),         # Radio BOB!, local
]
GAINS = [20, 30, 40, 50, 60, 70]
BUF = 1 << 18

sdr = adi.ad9361(uri="ip:192.168.2.1")
sdr.rx_enabled_channels = [0]
sdr.gain_control_mode_chan0 = "manual"


def tune(fc, fs, gain):
    sdr.sample_rate = int(fs)
    sdr.rx_rf_bandwidth = int(min(fs, 2_000_000) if fs <= 2_048_000 else fs)
    sdr.rx_lo = int(fc)
    sdr.rx_hardwaregain_chan0 = gain
    # pitfall 2026-12-05: after retuning, old buffers remain in the libiio queue
    sdr.rx_destroy_buffer()
    sdr.rx_buffer_size = BUF
    time.sleep(0.05)
    sdr.rx()
    sdr.rx()


def pick_gain(fc, fs):
    """Highest gain at which the peak is < 50 % of the scale (margin for spikes)."""
    best = GAINS[0]
    for g in GAINS:
        tune(fc, fs, g)
        x = sdr.rx()
        peak = max(np.abs(x.real).max(), np.abs(x.imag).max()) / 2048
        print(f"    gain {g}: peak {peak:.2f} of scale")
        if peak < 0.5:
            best = g
        else:
            break
    return best


for name, f_mhz, fs, lo_off, secs in JOBS:
    fc = f_mhz * 1e6 + lo_off
    print(f"== {name}: {f_mhz} MHz, fs {fs}, LO {fc/1e6:.3f} MHz")
    g = pick_gain(fc, fs)
    tune(fc, fs, g)
    n = int(np.ceil(secs * fs / BUF))
    path = OUT / f"{name}.cs16"
    t0 = time.time()
    with open(path, "wb") as f:
        for _ in range(n):
            x = sdr.rx()
            iq = np.empty(2 * len(x), dtype="<i2")
            iq[0::2] = x.real
            iq[1::2] = x.imag
            f.write(iq.tobytes())
    dt = time.time() - t0
    meta = dict(name=name, f_signal_hz=f_mhz * 1e6, f_lo_hz=fc, lo_offset_hz=lo_off, fs=fs, gain_db=g,
                samples=n * BUF, seconds=n * BUF / fs, wall_seconds=round(dt, 2),
                realtime_ok=dt < 1.2 * n * BUF / fs, format="cs16 interleaved I,Q little-endian, full scale +-2048",
                time_utc=time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(t0)),
                device="PlutoSDR ip:192.168.2.1, antenna: stock whip 30 cm indoors (as 2026-12-05)")
    (OUT / f"{name}.json").write_text(json.dumps(meta, indent=1, ensure_ascii=False))
    print(f"   recorded {path.name}: {meta['seconds']:.1f} s, gain {g} dB, {dt:.1f} s per recording"
          f"{'' if meta['realtime_ok'] else '  WARNING: slower than real time — gaps possible'}")

sdr.rx_destroy_buffer()
del sdr
