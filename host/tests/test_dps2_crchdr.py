"""The "header-only CRC" mode (STREAM_OPEN arg3 bit 12) without the device: an EP1 stream of
DPS2 blocks (each padded to 512) → parsing in C (OfflineParser = the USB receive code) → .dps2 → .npy. Data blocks with a header CRC
are accepted only in this mode; a corrupted header is dropped; service blocks (kind 1/2) always carry the full CRC."""
import json
import os
import struct
import sys
import zlib

import numpy as np
import pytest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
from dpos2 import usbnative as U  # noqa: E402


def blk(kind, seq, first, payload, hdr_only=False):
    h = struct.pack('<4sBBBBIQII', b'DPS2', 1, kind, 0, 8, seq, first, len(payload) if kind == 0 else 0, len(payload))
    crc = zlib.crc32(h) if hdr_only else zlib.crc32(payload, zlib.crc32(h))
    b = h + struct.pack('<I', crc) + payload
    return b + bytes(-len(b) % 512)


def stream(hdr_only, corrupt_seq=None):
    """desc, 4 data blocks of 3000 bytes (counter), end. corrupt_seq: the header of this block is corrupted (first_sample)."""
    out = [blk(1, 0, 0, json.dumps(dict(v=1, codec='raw', bits=8, data_crc='header' if hdr_only else 'full')).encode())]
    for k in range(4):
        pay = (np.arange(k * 3000, (k + 1) * 3000) & 255).astype(np.uint8).tobytes()
        b = bytearray(blk(0, 1 + k, k * 3000, pay, hdr_only))
        if corrupt_seq == 1 + k:
            b[12] ^= 0x40                       # first_sample corrupted, the header CRC does not match
        out.append(bytes(b))
    out.append(blk(2, 5, 0, b'{"v":1,"end":true}'))
    return b''.join(out)


def parse(tmp_path, data, hdr_only):
    p = str(tmp_path / 'r.dps2')
    try:
        op = U.OfflineParser(p, crc_hdr_only=hdr_only)
    except OSError:
        pytest.skip('no _dps2usb.so (dpos2/build_dps2usb.sh)')
    for i in range(0, len(data), 7000):        # in pieces, like URBs: blocks are cut at the boundaries
        op.feed(data[i:i + 7000])
    st = op.stats()
    op.close()
    return p, st


def to_npy(tmp_path, p):
    import ctypes
    lib = U._lib()
    info = ctypes.create_string_buffer(512)
    n = lib.d2u_to_npy(p.encode(), str(tmp_path / 'r.npy').encode(), 0, 8, 128, info, len(info))
    return n, np.load(tmp_path / 'r.npy')


def test_header_crc_mode_accepts_and_converts(tmp_path):
    p, st = parse(tmp_path, stream(True), True)
    assert st['blocks'] == 6 and st['bad_crc'] == 0 and st['end_seen'] == 1
    n, a = to_npy(tmp_path, p)
    assert n == 12000 and np.array_equal(a, (np.arange(12000) & 255).astype(np.uint8))


def test_header_crc_blocks_rejected_in_full_mode(tmp_path):
    p, st = parse(tmp_path, stream(True), False)
    assert st['bad_crc'] == 4 and st['blocks'] == 2           # only the description and the end (full CRC)


def test_mode_must_match_device_full_crc_data_rejected_in_header_mode(tmp_path):
    _, st = parse(tmp_path, stream(False), True)
    assert st['bad_crc'] == 4 and st['blocks'] == 2           # data with the full CRC in header mode — do not match


def test_corrupt_header_dropped(tmp_path):
    p, st = parse(tmp_path, stream(True, corrupt_seq=3), True)
    assert st['bad_crc'] == 1 and st['blocks'] == 5 and st['seq_gaps'] == 1
    n, a = to_npy(tmp_path, p)
    ref = (np.arange(12000) & 255).astype(np.uint8)
    assert n == 12000 and not a[6000:9000].any() and np.array_equal(a[:6000], ref[:6000])
    assert np.array_equal(a[9000:], ref[9000:])
