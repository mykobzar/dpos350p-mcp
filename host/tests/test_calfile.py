"""Calibration format S3: build/parse on the PC and check with the same core code (fw/core/cal.c, built for x86)."""
import ctypes
import os
import struct
import subprocess
import sys
import tempfile

import numpy as np
import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'host'))
from dpos2 import calfile as CF  # noqa: E402

SID = (0x11223344, 0x55667788, 0x99AABBCC, 0xDDEEFF00)


def sample():
    rng = np.random.default_rng(1)
    f = CF.CalFile(SID, 'dac20000', created=1794163390)
    f.add(CF.T_TIMING, dict(rate_hz=950_000_000, dly=[58, 66, 70, 71, 65, 59, 56, 66], rot=4, pclk_ring=60, pclk_fifo=105,
                            pclk_win_lo=80, pclk_win_hi=127))
    f.add(CF.T_BUSCORR, dict(rate_hz=950_000_000, offset=[0.5, -1.25, 0, 3, -2, 0, 0.75, 0], gain=[1, 1.01, 0.99, 1, 1, 1, 1, 1.002]))
    f.add(CF.T_AUTOZERO, dict(channel=0, rows=[dict(vdiv_idx=7, pwm=1566, code=128.48, slope=-0.2207)]))
    f.add(CF.T_SCALE, dict(channel=0, rows=[dict(vdiv_idx=4, pwm=2260, codes_per_volt=27.46, zero=62.37, max_dev=0.8, points=6),
                                            dict(vdiv_idx=5, pwm=1656, codes_per_volt=55.71, zero=61.89, points=6)]))
    f.add(CF.T_LUT, dict(rate_hz=950_000_000, corr=rng.uniform(-7.5, 9.8, (8, 2, 256))))
    f.add(CF.T_METRICS, dict(rate_hz=950_000_000, test_freq_hz=7814649, enob=4.31, sfdr=37.19))
    f.add(CF.T_NOTE, dict(probe_used=1))
    return f


def test_roundtrip():
    f = sample()
    b = f.to_bytes()
    g = CF.CalFile.from_bytes(b)
    assert g.usercode == 0xC2DA and g.sid == SID and g.crc == f.crc
    assert g.name == '112233445566778899AABBCCDDEEFF00_0000C2DA.cal'
    assert g.find(CF.T_TIMING, 950_000_000)['dly'][3] == 71
    assert abs(g.find(CF.T_SCALE, channel=0)['rows'][0]['codes_per_volt'] - 27.46) < 1e-4
    assert np.abs(g.find(CF.T_LUT)['corr'] - f.find(CF.T_LUT)['corr']).max() <= 1 / 512
    assert g.to_bytes() == b                                   # rebuilding gives the same bytes
    bad = bytearray(b)
    bad[100] ^= 1
    with pytest.raises(CF.CalError):
        CF.CalFile.from_bytes(bytes(bad))


def test_volts():
    g = CF.CalFile.from_bytes(sample().to_bytes())
    v = CF.volts([62.37 + 27.46], g, channel=0, vdiv_idx=4)
    assert abs(v[0] - 1.0) < 1e-3
    assert abs(CF.volts([62.37 + 27.46], g, channel=0, vdiv_idx=4, probe=10)[0] - 10.0) < 1e-2


@pytest.fixture(scope='module')
def core():
    d = tempfile.mkdtemp()
    so = os.path.join(d, 'cal.so')
    r = subprocess.run(['gcc', '-O1', '-shared', '-fPIC', '-fno-builtin', '-Wno-int-to-pointer-cast', '-Wall', '-Wextra', '-Werror', '-I', os.path.join(ROOT, 'fw/core'),
                        os.path.join(ROOT, 'fw/core/cal.c'), '-o', so], capture_output=True, text=True)
    if r.returncode:
        pytest.skip('gcc: ' + r.stderr[-400:])
    lib = ctypes.CDLL(so)
    lib.cal_load.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_void_p, ctypes.c_uint32]
    lib.cal_section.restype = ctypes.c_void_p
    lib.cal_section.argtypes = [ctypes.c_uint16, ctypes.c_uint32, ctypes.c_uint32, ctypes.POINTER(ctypes.c_uint32)]
    lib.cal_scale.restype = ctypes.c_void_p
    lib.cal_lut.restype = ctypes.c_void_p
    lib.cal_lut.argtypes = [ctypes.c_uint32, ctypes.c_void_p]
    lib.cal_get.restype = ctypes.c_uint32
    lib.cal_get.argtypes = [ctypes.c_char_p, ctypes.c_uint32, ctypes.c_void_p, ctypes.c_uint32]
    return lib


def load(lib, b, sid=SID, uc=0xC2DA):
    buf = (ctypes.c_uint32 * ((len(b) + 3) // 4))()            # aligned to 4, as in the device RAM
    ctypes.memmove(buf, b, len(b))
    s = (ctypes.c_uint32 * 4)(*sid)
    return lib.cal_load(buf, len(b), s, uc), buf


def test_core_reads_pc_file(core):
    f = sample()
    b = f.to_bytes()
    st, buf = load(core, b)
    assert CF.STATES[st] == 'ok'
    n = ctypes.c_uint32()
    p = core.cal_section(CF.T_TIMING, 950_000_000, 0xFFFFFFFF, ctypes.byref(n))
    assert p and n.value == 32 and ctypes.string_at(p + 4, 8) == bytes([58, 66, 70, 71, 65, 59, 56, 66])
    assert core.cal_section(CF.T_TIMING, 1_000_000_000, 0xFFFFFFFF, None) == p    # no other one — the nearest (T-033)
    e = core.cal_scale(0, 5)
    vd, pts, pwm, k, z, md, pr = struct.unpack('<BBHiiHH', ctypes.string_at(e, 16))
    assert (vd, pwm, k) == (5, 1656, round(55.71 * 65536))
    flip = ctypes.c_uint32()
    lut = core.cal_lut(950_000_000, ctypes.byref(flip))
    t = np.frombuffer(ctypes.string_at(lut, 8192), '<i2').reshape(8, 2, 256)
    assert np.array_equal(t, np.round(f.find(CF.T_LUT)['corr'] * 256))
    out = ctypes.create_string_buffer(65536)
    k = core.cal_get(struct.pack('<II', 0, 100000), 8, out, 65536)
    st_, ver, hs, _, crc, total, off, nn = struct.unpack_from('<BBBBIIII', out.raw)
    assert (st_, crc, total, nn) == (1, f.crc, len(b), len(b)) and out.raw[20:20 + nn] == b and k == 20 + nn
    del buf


def test_core_rejects(core):
    b = sample().to_bytes()
    assert CF.STATES[load(core, b, sid=(1, 2, 3, 4))[0]] == 'sid_mismatch'
    assert CF.STATES[load(core, b, uc=0xC2D9)[0]] == 'usercode_mismatch'
    bad = bytearray(b)
    bad[200] ^= 0x40
    assert CF.STATES[load(core, bytes(bad))[0]] == 'bad_crc'
    assert CF.STATES[load(core, b'NOTACAL!' + bytes(56))[0]] == 'bad_format'
