#!/usr/bin/env python3
"""Bit-exact reference of rice_enc.v (block Rice for the DPOS350P output stream) + decoder.

Format (see rice_enc.md):
  stream  = packet*
  packet  = HDR(32) block+ END
  HDR     = 0xA5[31:24] | (B-1)[23:21] | order[20:19] | gap[18] | 0[17:16] | seq[15:0]
            seq = sequence number (mod 2^16) of the packet's first block (counts dropped blocks too)
  block   = [0xE(4) n(6)] mode(4) payload      (0xE prefix only for a short last block, n = 1..63)
  mode    = 0..7 Rice k | 8 raw (B bits of u) | 9 zero block (no payload)
  END     = 0xF(4), then zero bits up to the next 32-bit boundary
  Rice    : q = u >> k; q < QMAX: q zeros, '1', k low bits of u;  q >= QMAX: QMAX zeros, B bits of u
  bits are MSB first; 32-bit words, byte 0 on the wire = word[31:24].
Sample path: q = quant(x), m = quant(mid); v = (q - m) mod 2^B; e = predictor residual mod 2^B
(history = 0 at each packet start); u = zigzag(e as signed B-bit).
"""
import sys

QMAX = 8
NBLK = 64
PKT_BLOCKS = 16
MAGIC = 0xA5


def quant(x, B):
    sh = 8 - B
    y = x + ((1 << (sh - 1)) if sh else 0)
    return (1 << B) - 1 if y >= 256 else y >> sh


def zig(e, B):
    m = (1 << B) - 1
    e &= m
    s = (e >> (B - 1)) & 1
    return ((e << 1) ^ (m if s else 0)) & m


def unzig(u, B):
    return (u >> 1) ^ (-(u & 1))          # signed residual


def code_len(u, k, B, qmax=QMAX):
    q = u >> k
    return q + 1 + k if q < qmax else qmax + B


def choose_mode(us, B, qmax=QMAX):
    if all(u == 0 for u in us):
        return 9
    costs = [sum(code_len(u, k, B, qmax) for u in us) for k in range(8)]
    best = min(range(8), key=lambda k: (costs[k], k))
    return 8 if len(us) * B < costs[best] else best


class BitW:
    def __init__(self):
        self.acc = 0
        self.n = 0
        self.words = []

    def put(self, v, n):
        assert 0 <= v < (1 << n) or n == 0
        self.acc = (self.acc << n) | v
        self.n += n
        while self.n >= 32:
            self.n -= 32
            self.words.append((self.acc >> self.n) & 0xFFFFFFFF)
            self.acc &= (1 << self.n) - 1

    def pad(self):
        if self.n:
            self.put(0, 32 - self.n)


class Encoder:
    """Mirror of rice_enc.v without drops (output never stalls long enough to drop)."""

    def __init__(self, B=8, order=1, qmax=QMAX, pkt_blocks=PKT_BLOCKS):
        self.B, self.order, self.qmax, self.pkt_blocks = B, order, qmax, pkt_blocks
        self.w = BitW()
        self.seq = 0
        self.bip = 0
        self.force_new = True
        self.pkt_open = False
        self.blk = []          # residuals u of the block being filled
        self.h1 = self.h2 = 0
        self.start_pkt = None  # of the block being filled

    def _sample(self, x, mid):
        B = self.B
        msk = (1 << B) - 1
        if not self.blk:                                    # block start
            self.start_pkt = self.force_new or self.bip == 0
            self.bip = 1 if self.start_pkt else (self.bip + 1) % self.pkt_blocks
            self.force_new = False
            self.blk_seq = self.seq
            if self.start_pkt:
                self.h1 = self.h2 = 0
        v = (quant(x, B) - quant(mid, B)) & msk
        if self.order == 0:
            e = v
        elif self.order == 1:
            e = v - self.h1
        else:
            e = v - 2 * self.h1 + self.h2
        self.h2, self.h1 = self.h1, v
        self.blk.append(zig(e, B))
        if len(self.blk) == NBLK:
            self._emit_block()

    def _emit_block(self):
        B, w = self.B, self.w
        us = self.blk
        if self.start_pkt:
            if self.pkt_open:
                w.put(0xF, 4)
                w.pad()
            w.put((MAGIC << 24) | ((B - 1) << 21) | (self.order << 19) | (self.blk_seq & 0xFFFF), 32)
            self.pkt_open = True
        if len(us) < NBLK:
            w.put(0xE, 4)
            w.put(len(us), 6)
        mode = choose_mode(us, B, self.qmax)
        w.put(mode, 4)
        for u in us:
            if mode == 9:
                break
            if mode == 8:
                w.put(u, B)
                continue
            q = u >> mode
            if q < self.qmax:
                w.put((1 << mode) | (u & ((1 << mode) - 1)), q + 1 + mode)
            else:
                w.put(u, self.qmax + B)
        self.blk = []
        self.seq += 1

    def feed(self, xs, mids):
        for x, m in zip(xs, mids):
            self._sample(int(x), int(m))

    def flush(self):
        if self.blk:
            self._emit_block()
        if self.pkt_open:
            self.w.put(0xF, 4)
            self.w.pad()
            self.pkt_open = False
        self.force_new = True
        return self.w.words


def encode(xs, mids, B=8, order=1, qmax=QMAX):
    e = Encoder(B, order, qmax)
    e.feed(xs, mids)
    return e.flush()


class BitR:
    def __init__(self, words):
        self.words = words
        self.pos = 0           # bit position

    def get(self, n):
        v = 0
        for _ in range(n):
            wi, bi = divmod(self.pos, 32)
            v = (v << 1) | ((self.words[wi] >> (31 - bi)) & 1)
            self.pos += 1
        return v

    def align(self):
        self.pos = (self.pos + 31) // 32 * 32

    def left(self):
        return len(self.words) * 32 - self.pos


def decode(words, qmax=QMAX):
    """Returns list of blocks: dict(seq, gap, B, order, v=[...]) (v = mid-subtracted B-bit values)."""
    r = BitR(words)
    out = []
    while r.left() >= 32:
        hdr = r.get(32)
        if hdr >> 24 != MAGIC:
            raise ValueError('bad header %08x at word %d' % (hdr, r.pos // 32 - 1))
        B = ((hdr >> 21) & 7) + 1
        order = (hdr >> 19) & 3
        gap = (hdr >> 18) & 1
        seq = hdr & 0xFFFF
        h1 = h2 = 0
        msk = (1 << B) - 1
        first = True
        while True:
            m = r.get(4)
            n = NBLK
            if m == 0xF:
                r.align()
                break
            if m == 0xE:
                n = r.get(6)
                m = r.get(4)
            us = []
            for _ in range(n):
                if m == 9:
                    u = 0
                elif m == 8:
                    u = r.get(B)
                elif m < 8:
                    q = 0
                    while q < qmax and r.get(1) == 0:
                        q += 1
                    u = r.get(B) if q == qmax else (q << m) | r.get(m)
                else:
                    raise ValueError('bad mode %d' % m)
                us.append(u)
            vs = []
            for u in us:
                e = unzig(u, B)
                v = (e + (0 if order == 0 else h1 if order == 1 else 2 * h1 - h2)) & msk
                h2, h1 = h1, v
                vs.append(v)
            out.append(dict(seq=seq, gap=gap if first else 0, B=B, order=order, v=vs))
            seq = (seq + 1) & 0xFFFF
            first = False
    return out


def decode_bytes(data, qmax=QMAX, mid=None):
    """Same as decode() on a byte string (bytes 0..3 = word 0, big-endian), ~20x faster (bit string + str.find).
    Returns list of (seq, gap, B, order, values); values are v, or q = (v + quant(mid)) mod 2^B if mid is given."""
    bits = bin(int.from_bytes(b'\x01' + bytes(data), 'big'))[3:]
    nb = len(bits) - len(bits) % 32
    pos = 0
    out = []
    while pos + 32 <= nb:
        hdr = int(bits[pos:pos + 32], 2)
        pos += 32
        if hdr >> 24 != MAGIC:
            raise ValueError('bad header %08x at bit %d' % (hdr, pos - 32))
        B = ((hdr >> 21) & 7) + 1
        order = (hdr >> 19) & 3
        msk = (1 << B) - 1
        h1 = h2 = 0
        vals = []
        add = 0 if mid is None else quant(mid, B)
        while True:
            m = int(bits[pos:pos + 4], 2)
            pos += 4
            n = NBLK
            if m == 0xF:
                pos = (pos + 31) // 32 * 32
                break
            if m == 0xE:
                n = int(bits[pos:pos + 6], 2)
                m = int(bits[pos + 6:pos + 10], 2)
                pos += 10
            if m == 9:
                us = [0] * n
            elif m == 8:
                us = [int(bits[pos + B * i:pos + B * i + B], 2) for i in range(n)]
                pos += B * n
            elif m < 8:
                us = []
                for _ in range(n):
                    j = bits.find('1', pos, pos + qmax)
                    if j < 0:
                        us.append(int(bits[pos + qmax:pos + qmax + B], 2))
                        pos += qmax + B
                    else:
                        q = j - pos
                        us.append((q << m) | (int(bits[j + 1:j + 1 + m], 2) if m else 0))
                        pos = j + 1 + m
            else:
                raise ValueError('bad mode %d' % m)
            for u in us:
                v = ((u >> 1) ^ -(u & 1)) + (0 if order == 0 else h1 if order == 1 else 2 * h1 - h2)
                v &= msk
                h2, h1 = h1, v
                vals.append((v + add) & msk)
        out.append((hdr & 0xFFFF, (hdr >> 18) & 1, B, order, vals))
    return out


def expected_v(xs, mids, B):
    return [(quant(int(x), B) - quant(int(m), B)) & ((1 << B) - 1) for x, m in zip(xs, mids)]


def check_roundtrip(xs, mids, B, order, words=None):
    words = encode(xs, mids, B, order) if words is None else words
    blocks = decode(words)
    got = [v for b in blocks for v in b['v']]
    exp = expected_v(xs, mids, B)
    assert got == exp, 'round-trip mismatch'
    return words


if __name__ == '__main__':
    import random
    random.seed(1)
    for B in range(4, 9):
        for order in range(3):
            for n in (0, 1, 63, 64, 65, 1023, 1024, 1025, 3000):
                xs = [random.randrange(256) for _ in range(n)]
                mids = [random.choice((128, 120, 135)) for _ in range(n)]
                check_roundtrip(xs, mids, B, order)
                xs = [128 + int(40 * __import__('math').sin(i / 9)) for i in range(n)]
                check_roundtrip(xs, mids, B, order)
                check_roundtrip([0] * n, [128] * n, B, order)
        w = encode(xs, mids, B, order)
    bb = b''.join(x.to_bytes(4, 'big') for x in w)
    assert [v for p in decode_bytes(bb) for v in p[4]] == [v for b in decode(w) for v in b['v']]
    print('self-test OK')
