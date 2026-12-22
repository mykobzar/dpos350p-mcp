#!/usr/bin/env python3
"""Parser for FNIRSI DPOS350P .wav files (state dump). Everything is big-endian. Format from FUN_40045714/FUN_400448b4."""
import struct, sys

# (RAM address, size) in FUN_400448b4 order. 'SEG' = loop over N segments, 'MEAS' = trailing u16 array.
FIELDS = """
40544e6c 2 40544e6e 2 40544e70 2 40544e72 2 40544e74 2 40544e74 2 40544e78 2 40544e7a 2 40544e7c 2
40544e7e 2 40544e80 2 40544e82 2 40544e84 2 40544e86 2 40544e88 2 40544e8a 2 40544e8c 2 40544e8e 2
40544e90 1 40544e92 1 40544e94 2 40544e98 8 40544ea1 1 40544ea4 1 40544ea5 1 40544ea6 1 40544ea7 1
40544ea8 1 40544ea9 1 40544eaa 1 40544eac 2 40544eae 1 40544eb8 8 40544ec0 8 40544ec8 4 40544ecc 4
40544f40 8 40544f48 4 40544f4c 4 40544f50 4 40544f54 2 40544f56 2 40544f58 2 40544f5a 2 40544f5c 2
40544f5e 2 40544f68 1 40544f6a 1 40544f6b 1 40544f6c 1 40544f6d 1 40544f6e 1 40544f70 2 40544f72 1
40544f78 8 40544f80 8 40544f88 4 40544f8c 4 40545000 8 40545008 4 4054500c 4 40545010 4 40545018 1
40545019 1 4054501a 1 40545020 1 40545021 1 40545022 1 40545024 4 40545028 4 405450cc 4 405450d0 4
405450d4 4 405450d8 4 405450dc 1 405450dd 1 405450de 2 405450e0 1 405450e1 1 405450e2 1 405450e3 1
405450e4 1 405450e6 2 405450e8 2 405450ea 2 405450f0 4 405450f4 4 405450f8 4 40545104 2 40545108 4
4054510c 1 4054510d 1 4054510e 1 40545111 1 40545112 1 40545114 2 40545118 4 4054511c 4 40545120 4
40545124 4 40545128 4 40545388 4 4054538c 4 40545398 8 405453a0 8 40545390 8 405453a8 4 405453ac 2
405453ae 2 405453b0 2 405453b2 2 405453b4 2 405453bc 4 405453c0 4 405453c4 4 405453c8 4 405453cc 4
405453d0 4 405453d4 4 405453d8 8 405453e0 8 405453e9 1 405453f0 1 405453f8 8 40545400 1 40545408 8
405453b8 2 405453b7 1 40545438 2 40545410 8 40545418 1 40545420 8 40545428 1 40545430 8 4054543c 4
40545440 4 40545448 8 40545450 4 40545454 4 4054545c 2 40545460 4 40545464 4 40545468 4 4054546c 4
40545470 4 40545474 4 40545478 4 4054547c 4 40545480 4 40545484 4 40545488 4 4054548c 4 40545490 1
4054549c 4 405454a4 4 405454a8 2 405454aa 2 405454ac 2 405454ba 1 405454bb 1 405454bc 1 405454bd 1
405454c8 1 405450ec 1 405454cc 1 405454ce 1 405454cf 1 405454d0 1 405454d1 1 405454d2 1 405454d9 1
405454da 1 405454db 1 40545578 4 4054557c 4 40545584 4 40545588 4 40545590 4 40545594 4 4054558c 4
40545598 4 405455a0 4 405455a4 4 405455a8 4 405455ac 4 405455b0 4 405455b4 4 405455b8 2 405455ba 2
405455bc 2 405455be 2 405455c0 2 SEG 0
40545668 1 40545669 1 4054566a 1 4054566b 1 4054566c 1 40545670 4 40545674 4 40545678 4 4054567c 4
""".split()
for i in range(24): FIELDS += ['%x' % (0x40545810 + 8 * i), '8']
FIELDS += ['MEAS', '0']
SIGNED8 = True  # 8-byte fields are int64 (BE: high word first)

def parse(d):
    hdr = struct.unpack_from('>7I', d, 0)
    s_off, s_len, r_off, r_len, w_off, w_len, total = hdr
    st, o, it = {}, s_off, iter(zip(FIELDS[::2], FIELDS[1::2]))
    for a, n in it:
        n = int(n)
        if a == 'SEG':
            N = st[0x40545438]
            seg = [struct.unpack_from('>3i', d, o + 12 * k) for k in range(N)]
            st['seg'] = seg; o += 12 * N; continue
        if a == 'MEAS':
            m = (s_off + s_len - o) // 2          # = *0x4054574c, usually 24
            st['meas_list'] = list(struct.unpack_from('>%dh' % m, d, o)); o += 2 * m; continue
        a = int(a, 16)
        fmt = {1: '>B', 2: '>H', 4: '>I', 8: '>q'}[n]
        st.setdefault(a, struct.unpack_from(fmt, d, o)[0]); o += n
    assert o == s_off + s_len, (hex(o), hex(s_off + s_len))
    w, h = struct.unpack_from('>HH', d, r_off)
    thumb = struct.unpack_from('>%dH' % (w * h), d, r_off + 4)   # RGB565, w×h
    N = st[0x40545118]
    o = w_off; ch = {}
    for name, en in (('CH1', 0x40544ea6), ('CH2', 0x40544f6a)):
        if st[en]:
            ch[name] = struct.unpack_from('>%dH' % N, d, o); o += 2 * N
    assert o == w_off + w_len == total == len(d)
    return hdr, st, (w, h, thumb), ch

VDIV_UV = [20000000, 10000000, 5000000, 2000000, 1000000, 500000, 200000, 100000, 50000, 20000, 10000, 5000, 2000]
def tb_ps(idx):  # table 0x40545a38 (u64, ps/div); valid for idx 12..42 (idx 11 in the firmware = 5000000 — a bug)
    j = idx - 12; return [5, 10, 20][j % 3] * 10 ** (j // 3) * 1000   # 12 = 5 ns … 42 = 50 s

if __name__ == '__main__':
    for f in sys.argv[1:]:
        d = open(f, 'rb').read(); hdr, st, (w, h, _), ch = parse(d)
        print(f, 'N=%d' % st[0x40545118], 'tb_idx=%d (%g s/div)' % (st[0x405453f0], tb_ps(st[0x405453f0]) * 1e-12),
              'CH1 %s %gV/div %s' % (bool(st[0x40544ea6]), st[0x40544eb8] / 1e6, ['DC', 'AC'][st[0x40544ea7]]),
              'CH2 %s %gV/div %s' % (bool(st[0x40544f6a]), st[0x40544f78] / 1e6, ['DC', 'AC'][st[0x40544f6b]]),
              'Fs=%g Sa/s' % (st[0x405453a0] / 1000), 'thumb %dx%d' % (w, h), 'meas', st['meas_list'][:8])
