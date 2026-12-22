#!/usr/bin/env python3
"""On-device compression on real ADC data: a slice of a recording → BUF_WRITE (0x0F57) into the capture buffer → v2 stream source=buffer
raw / Rice B8 / Rice B6 → the decoded data is compared with the uploaded data (B < 8 — with rounding, as in the core).

  cd host && ../.venv/bin/python dpos2/real_cli.py --port wifi --npz ../dpos350p/ref/probe/scope8_scale_20261107.npz \
        --size 8M -o ~/dpos-data/rec/dpos2_rec/real_scale
  --npz with arrays (N, 8 lanes, 8500) — snapshots: lanes are joined in time order (950 MSa/s, usable part of the ring 60..6080);
  --npz with 1-D arrays (l0..l7) — single-lane streams (118.75 MSa/s), joined back to back.
  --runs raw,rice8o1,rice6o2   which streams (riceBoO: B 4..8, order 0..2); --mid 128.
Device: the bare app with BUF_WRITE (fw/core/fpga_cmds.c, fpga_csi.md). Nothing but the capture buffer is written.
At the end — one JSON line per stream (speed, compression, match).
"""
import argparse
import json
import os
import struct
import sys
import time
import zlib

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
from dposlib.client import Dpos                      # noqa: E402
from dpos2 import proto2 as P2                       # noqa: E402
from dpos2.stream import RR                          # noqa: E402
from dpos2.stream_cli import ESP_HOST, parse_size, record   # noqa: E402

BUF_WRITE = 0x0F57
CAP_BUF_LO, CAP_BUF_HI = 0x40100000, 0x41F00000      # fw/core/hw.h MEM_POOL0 (capture buffer)
ORDER = [1, 4, 0, 7, 3, 6, 2, 5]                     # host/dposlib/scope8.py: time order of the lanes
V0, V1 = 60, 6080
CHUNK = 1016                                         # MAX_REQ 1024 − 4 offset bytes, multiple of 8


def build_slice(npz, size, key=None):
    z = np.load(npz)
    keys = [key] if key else sorted(z.files)
    parts, n = [], 0
    for k in keys:
        a = z[k]
        if a.ndim == 3 and a.shape[1] == 8:          # snapshots (N, 8, 8500)
            for snap in a:
                v = snap[:, V0:V1]
                parts.append(np.stack([v[l] for l in ORDER], 1).reshape(-1))
                n += parts[-1].size
                if n >= size:
                    break
        elif a.ndim == 1:
            parts.append(a)
            n += a.size
        if n >= size:
            break
    x = np.concatenate(parts).astype(np.uint8)[:size]
    return x


def upload(dev, x, off=0, batch=64, quiet=False):
    t0 = time.monotonic()
    data = x.tobytes()
    items = [(BUF_WRITE, struct.pack('<I', off + i) + data[i:i + CHUNK]) for i in range(0, len(data), CHUNK)]
    for i in range(0, len(items), batch):
        dev.request_many(items[i:i + batch], timeout=5.0)
        if not quiet and i % (batch * 64) == 0:
            print('upload %.1f / %.1f MB' % (i * CHUNK / 1e6, len(data) / 1e6), file=sys.stderr)
    dt = time.monotonic() - t0
    # spot check by reading back (MEM_READ): 8 chunks of 4 KB + the end
    rng = np.random.default_rng(1)
    spots = sorted(set([int(v) // 4096 * 4096 for v in rng.integers(0, max(1, len(data) - 4096), 8)] +
                       [max(0, len(data) - 4096)]))
    bad = 0
    for s in spots:
        n = min(4096, len(data) - s)
        if dev.mem_read(CAP_BUF_LO + off + s, n) != data[s:s + n]:
            bad += 1
    return dict(bytes=len(data), seconds=round(dt, 2), MBps=round(len(data) / dt / 1e6, 3), crc32=zlib.crc32(data),
                verify_spots=len(spots), verify_bad=bad)


def quant(x, B):
    if B == 8:
        return x
    sh = 8 - B
    return np.minimum((x.astype(np.int32) + (1 << (sh - 1))) >> sh, (1 << B) - 1).astype(np.uint8)


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument('--port', default='wifi')
    a.add_argument('--esp', default=None)
    a.add_argument('--udp-port', type=int, default=5003)
    a.add_argument('--pc-ip', default=None)
    a.add_argument('--npz', required=True)
    a.add_argument('--key', default=None, help='a single array from the npz')
    a.add_argument('--size', type=parse_size, default=8 << 20)
    a.add_argument('--offset', type=lambda s: int(s, 0), default=0, help='offset in the capture buffer')
    a.add_argument('--runs', default='raw,rice8o1,rice6o2')
    a.add_argument('--mid', type=int, default=128)
    a.add_argument('--no-upload', action='store_true', help='data already in the buffer (the same slice)')
    a.add_argument('-o', '--out', required=True, help='directory')
    a = a.parse_args()
    out = os.path.expanduser(a.out)
    os.makedirs(out, exist_ok=True)
    x = build_slice(a.npz, a.size, a.key)
    if a.offset + x.size > CAP_BUF_HI - CAP_BUF_LO:
        sys.exit('the slice does not fit in the capture buffer')
    np.save(os.path.join(out, 'data.npy'), x)
    host = a.port[5:] if a.port.startswith('wifi:') else ESP_HOST
    esp = None if a.esp == 'none' else (a.esp or host)
    res = []
    with Dpos(a.port, timeout=2.0) as dev:
        up = None if a.no_upload else upload(dev, x, a.offset)
        print(json.dumps(dict(tool='dpos2.real', upload=up, npz=os.path.basename(a.npz), samples=int(x.size)),
                         ensure_ascii=False), flush=True)
        if up and up['verify_bad']:
            sys.exit('read-back check did not match')
        for run in a.runs.split(','):
            kw = {}
            B = 8
            if run.startswith('rice'):
                B, order = int(run[4]), int(run[6]) if len(run) > 6 else 1
                kw = dict(codec=P2.CODEC_RICE, rice_bits=B, order=order, mid=a.mid)
            r = record(dev, esp, os.path.join(out, run), source=P2.SRC_BUFFER,
                       buffer=(CAP_BUF_LO + a.offset, int(x.size)), udp_port=a.udp_port, get_cal=False, quiet=True,
                       pc_ip=a.pc_ip, **kw)
            got = np.load(os.path.join(out, run + '.npy'))
            r['match'] = bool(len(got) == x.size and np.array_equal(got, quant(x, B)))
            r['run'] = run
            meta = json.load(open(os.path.join(out, run + '.json')))
            r['device_encode_us'] = (meta.get('end') or {}).get('encode_us')
            res.append(r)
            print(json.dumps(r, ensure_ascii=False), flush=True)
    return 0 if all(r['match'] and r['status'] == 'ok' for r in res) else 3


if __name__ == '__main__':
    sys.exit(main())
