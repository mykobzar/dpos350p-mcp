"""Rice decoder for host/dpos2: C (_rice_dec.so from build_rice.sh, ctypes) or, if it is missing, the Python reference
fpga/scope9/rice_ref.decode_bytes. Both give the same values (tests/test_rice_c.py)."""
import ctypes
import os

import numpy as np

from .stream import RR

_SO = os.path.join(os.path.dirname(os.path.abspath(__file__)), '_rice_dec.so')
_lib = None
if os.path.exists(_SO):
    try:
        _lib = ctypes.CDLL(_SO)
        _lib.rice_decode.restype = ctypes.c_long
        _lib.rice_decode.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_int, ctypes.c_void_p, ctypes.c_size_t]
        if hasattr(_lib, 'rk_decode_upto'):           # FPGA Rice v1 + v2 (patch/fpga/scope9/blk/rk_dec.c, build_rice.sh)
            _lib.rk_decode_upto.restype = ctypes.c_long
            _lib.rk_decode_upto.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_int, ctypes.c_void_p,
                                            ctypes.c_size_t, ctypes.POINTER(ctypes.c_long)]
    except OSError:
        _lib = None

ERRORS = {-1: 'bad packet header', -2: 'bad block mode', -3: 'more samples than expected', -4: 'truncated'}


def available():
    return _lib is not None


def decode(data, mid=128, n=None):
    """Whole Rice packets (bytes) → np.uint8 of q = (v + quant(mid)) mod 2^B (mid=None: v). n: expected samples (cap).
    ValueError on a broken stream."""
    data = bytes(data)
    if _lib is not None:
        cap = n
        if n is None:
            cap = len(data) * 128 + 1024                    # zero blocks: 64 samples in 4 bits
        out = np.empty(cap, np.uint8)
        k = _lib.rice_decode(data, len(data), -1 if mid is None else int(mid), out.ctypes.data, cap)
        if k < 0:
            raise ValueError('rice: ' + ERRORS.get(k, str(k)))
        return out[:k]
    vals = [v for p in RR.decode_bytes(data, mid=mid) for v in p[4]]
    return np.asarray(vals, np.uint8)


def decode_fpga(data, mid=128, n=None):
    """FPGA Rice v1 (0xA5) or v2 (0xA6, B 4..16), whole packets → np.uint16 q = (v + m) mod 2^B (mid=None: v).
    C (rk_dec.c) if built; otherwise the Python references rk_ref / rice_ref. ValueError on a corrupted stream."""
    data = bytes(data)
    if _lib is not None and hasattr(_lib, 'rk_decode_upto'):
        cap = n if n is not None else len(data) * 80 + 4096        # ≤ 1024 samples per packet of ≥ 13 B
        out = np.empty(cap, np.uint16)
        err = ctypes.c_long()
        k = _lib.rk_decode_upto(data, len(data), -1 if mid is None else int(mid), out.ctypes.data, cap, ctypes.byref(err))
        if err.value:
            raise ValueError('rice: ' + ERRORS.get(err.value, str(err.value)))
        return out[:k]
    import sys
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'patch', 'fpga', 'scope9', 'blk'))
    import rk_ref as R2
    words = [int.from_bytes(data[i:i + 4], 'big') for i in range(0, len(data) & ~3, 4)]
    if words and words[0] >> 24 == 0xA5:
        return np.asarray(decode(data, mid), np.uint16)
    vals = []
    for b in R2.decode(words):
        msk = (1 << b['B']) - 1
        add = 0 if mid is None else R2.quant(mid, b['B'], b['B'] > 8)
        vals += [(v + add) & msk for v in b['v']]
    return np.asarray(vals, np.uint16)
