#!/usr/bin/env python3
"""Verify FNIRSI V3s update containers (.iso): 9-word bit-index checksum footer.

Algorithm per github.com/mkubi/FNIRSI-DPOS350P-Hack docs/checksum.md
(same family as pecostm32's FNIRSI-1013D-1014D-Hack).
"""
import struct
import sys


def compute(data, start=0x1000):
    payload = data[start:len(data) - 36]
    cd = [0] * 9
    cd[0] = sum(payload)
    for i, b in enumerate(payload):
        if b:
            for bit in range(8):
                if b & (0x80 >> bit):
                    cd[bit + 1] += i
    return [v & 0xFFFFFFFF for v in cd]


def stored(data):
    return list(struct.unpack(">9I", data[-36:]))


if __name__ == "__main__":
    for path in sys.argv[1:]:
        d = open(path, "rb").read()
        ok = compute(d) == stored(d)
        print(f"{'OK  ' if ok else 'FAIL'} {path} model={d[:16].rstrip(bytes(1)).decode(errors='replace')} size={len(d):#x}")
