"""Synthetic inputs for the stock-patch tests: an ".iso pair" of pseudo-random bytes with the layout the loader and the
generator read (program header, program at the same offset), differing in the places where the loader base differs from the
factory image, and the stock-patch folder that turns the one into the other. No byte of any firmware is used."""
import os
import random
import struct

import apply as P

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..'))
ICON = os.path.join(ROOT, 'mcpscope', 'ref', 'l41b', 'standard.565')
NAME, TEXT, VERSION = 'Factory 2025619', 'Clean factory firmware from RAM. Power off to return.', '2025619'
# (address, length, bytes that differ) - the same row places as the real folder
ROWS = ((0x4003477C, 4, range(4)), (0x4008C7A9, 10, (0, 9)), (0x4008C7D5, 1, (0,)), (0x40093F00, 484, range(484)),
        (0x40095418, 1, (0,)))


def iso_pair():
    """-> (base, stock): base is the program "in NOR", stock is the target of the variant."""
    n = P.ISO_EXE + P.EXE_LEN + 36
    base = bytearray(random.Random(1).randbytes(n))
    base[P.ISO_EXE_HDR + 4:P.ISO_EXE_HDR + 12] = b'eGON.EXE'
    struct.pack_into('<I', base, P.ISO_EXE_HDR + 16, P.EXE_LEN + 0x20)
    stock = bytearray(base)
    for addr, _, changed in ROWS:
        for i in changed:
            stock[P.ISO_EXE + addr - P.EXE_LOAD + i] ^= 0x5A
    return bytes(base), bytes(stock)


def folder(base, stock, extra=None):
    """-> dict name -> bytes of the folder (APP.INF, PATCH.DAT, ICON.565); extra: plain data files."""
    be, te = P.iso_exe(base), P.iso_exe(stock)
    rows = [(a, be[a - P.EXE_LOAD:a - P.EXE_LOAD + n], te[a - P.EXE_LOAD:a - P.EXE_LOAD + n], False) for a, n, _ in ROWS]
    files = {'PATCH.DAT': P.pack_patch(rows, P.crc32(be), P.crc32(te), 0), 'ICON.565': open(ICON, 'rb').read()}
    files.update(extra or {})
    files['APP.INF'] = P.make_inf(NAME, TEXT, VERSION, len(be), P.crc32(be), files, 'ICON.565', (),
                                  sorted(extra or {})).encode()
    return files
