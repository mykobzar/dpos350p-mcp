#!/usr/bin/env python3
"""Bit-exact reference of rk_enc.v — block Rice, stream format v2 (docs/63 §3), and its decoder.

Differences from v1 (fpga/scope9/rice_ref.py, magic 0xA5):
  * B = 4..16 (header field 4 bits); input 8-bit ADC codes (quantized to B <= 8 as in v1) or B-bit values (iw16: already
    reduced by block G, taken as x mod 2^B);
  * Rice parameter k = KB + mode, KB = max(0, B - 8), mode 0..7 (k = 0..7 for B <= 8 as in v1);
  * a packet has at most PKT_BLOCKS = 16 blocks and ends without END after the 16th block (zeros to the word boundary);
    END (0xF) only closes a shorter packet (flush, or a gap: blocks dropped). So a full-rate stream has no cycles of
    overhead per packet in the encoder (v1 lost 2 per packet).
  stream  = packet*
  packet  = HDR(32, word aligned) block{1..16} [END(4) if < 16 blocks] zeros to the next 32-bit boundary
  HDR     = 0xA6[31:24] | (B-1)[23:20] | order[19:18] | gap[17] | 0[16] | seq[15:0]
  block   = [0xE(4) n(6)] mode(4) payload      (0xE prefix only for a short last block, n = 1..63)
  mode    = 0..7 Rice k = KB + mode | 8 raw (B bits of u) | 9 zero block (no payload)
  Rice    : q = u >> k; q < 8: q zeros, '1', k low bits of u;  q >= 8: 8 zeros, B bits of u
Bits MSB first; 32-bit words, byte 0 on the wire = word[31:24]. Sample path as v1: v = (q - m) mod 2^B, predictor
order 0/1/2 mod 2^B with history 0 at each packet start, u = zigzag(e).
"""
QMAX = 8
NBLK = 64
PKT_BLOCKS = 16
MAGIC = 0xA6


def kb_of(B):
    return max(0, B - 8)


def quant(x, B, iw16=False):
    if iw16:
        return x & ((1 << B) - 1)
    sh = 8 - B
    y = x + ((1 << (sh - 1)) if sh else 0)
    return (1 << B) - 1 if y >= 256 else y >> sh


def zig(e, B):
    m = (1 << B) - 1
    e &= m
    s = (e >> (B - 1)) & 1
    return ((e << 1) ^ (m if s else 0)) & m


def code_len(u, k, B):
    q = u >> k
    return q + 1 + k if q < QMAX else QMAX + B


def choose_mode(us, B):
    if all(u == 0 for u in us):
        return 9
    kb = kb_of(B)
    costs = [sum(code_len(u, kb + j, B) for u in us) for j in range(8)]
    best = min(range(8), key=lambda j: (costs[j], j))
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
    """Mirror of rk_enc.v when nothing is dropped. Blocks are cut every 64 samples and at flush."""

    def __init__(self, B=8, order=1, iw16=False):
        self.B, self.order, self.iw16 = B, order, iw16
        self.w = BitW()
        self.seq = 0
        self.bip = 0                # blocks in the open packet
        self.force_new = True
        self.pkt_open = False
        self.blk = []
        self.h1 = self.h2 = 0
        self.start_pkt = False

    def _sample(self, x, mid):
        B = self.B
        if not self.blk:
            self.start_pkt = self.force_new or self.bip == PKT_BLOCKS
            self.force_new = False
            self.blk_seq = self.seq
            if self.start_pkt:
                self.h1 = self.h2 = 0
        v = (quant(x, B, self.iw16) - quant(mid, B, self.iw16)) & ((1 << B) - 1)
        e = v if self.order == 0 else v - self.h1 if self.order == 1 else v - 2 * self.h1 + self.h2
        self.h2, self.h1 = self.h1, v
        self.blk.append(zig(e, B))
        if len(self.blk) == NBLK:
            self._emit_block()

    def _emit_block(self):
        B, w = self.B, self.w
        us = self.blk
        if self.start_pkt:
            if self.pkt_open:                          # shorter packet: END
                w.put(0xF, 4)
                w.pad()
            w.put((MAGIC << 24) | ((B - 1) << 20) | (self.order << 18) | (self.blk_seq & 0xFFFF), 32)
            self.pkt_open = True
            self.bip = 0
        if len(us) < NBLK:
            w.put(0xE, 4)
            w.put(len(us), 6)
        mode = choose_mode(us, B)
        w.put(mode, 4)
        k = kb_of(B) + mode
        for u in us:
            if mode == 9:
                break
            if mode == 8:
                w.put(u, B)
                continue
            q = u >> k
            if q < QMAX:
                w.put((1 << k) | (u & ((1 << k) - 1)), q + 1 + k)
            else:
                w.put(u, QMAX + B)
        self.bip += 1
        if self.bip == PKT_BLOCKS:                     # implicit end
            w.pad()
            self.pkt_open = False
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


def encode(xs, mids, B=8, order=1, iw16=False):
    e = Encoder(B, order, iw16)
    e.feed(xs, mids)
    return e.flush()


def decode(words):
    """-> list of blocks dict(seq, gap, B, order, v=[...]) (v = mid-subtracted B-bit values)."""
    bits = ''.join('{:032b}'.format(w) for w in words)
    pos, out = 0, []
    nb = len(bits)

    def get(n):
        nonlocal pos
        v = int(bits[pos:pos + n], 2) if n else 0
        pos += n
        return v
    while pos + 32 <= nb:
        hdr = get(32)
        if hdr >> 24 != MAGIC:
            raise ValueError('bad header %08x at word %d' % (hdr, pos // 32 - 1))
        B = ((hdr >> 20) & 15) + 1
        order = (hdr >> 18) & 3
        gap = (hdr >> 17) & 1
        seq = hdr & 0xFFFF
        kb = kb_of(B)
        msk = (1 << B) - 1
        h1 = h2 = 0
        cnt = 0
        while True:
            m = get(4)
            n = NBLK
            if m == 0xF:
                break
            if m == 0xE:
                n = get(6)
                m = get(4)
            us = []
            for _ in range(n):
                if m == 9:
                    u = 0
                elif m == 8:
                    u = get(B)
                elif m < 8:
                    k = kb + m
                    j = bits.find('1', pos, pos + QMAX)
                    if j < 0:
                        pos += QMAX
                        u = get(B)
                    else:
                        q = j - pos
                        pos = j + 1
                        u = (q << k) | get(k)
                else:
                    raise ValueError('bad mode %d at bit %d' % (m, pos))
                us.append(u)
            vs = []
            for u in us:
                e = (u >> 1) ^ -(u & 1)
                v = (e + (0 if order == 0 else h1 if order == 1 else 2 * h1 - h2)) & msk
                h2, h1 = h1, v
                vs.append(v)
            out.append(dict(seq=seq, gap=gap if cnt == 0 else 0, B=B, order=order, v=vs))
            seq = (seq + 1) & 0xFFFF
            cnt += 1
            if cnt == PKT_BLOCKS:
                break
        pos = (pos + 31) // 32 * 32
    return out


def expected_v(xs, mids, B, iw16=False):
    return [(quant(int(x), B, iw16) - quant(int(m), B, iw16)) & ((1 << B) - 1) for x, m in zip(xs, mids)]


if __name__ == '__main__':
    import math
    import random
    random.seed(1)
    for B in range(4, 17):
        iw = B > 8
        top = (1 << B) if iw else 256
        for order in range(3):
            for n in (0, 1, 63, 64, 65, 1023, 1024, 1025, 3000):
                mids = [random.choice((top // 2, top // 2 - 7, top // 2 + 9)) for _ in range(n)]
                for xs in ([random.randrange(top) for _ in range(n)],
                           [top // 2 + int(top / 6 * math.sin(i / 9)) for i in range(n)], [0] * n):
                    w = encode(xs, mids, B, order, iw)
                    got = [v for b in decode(w) for v in b['v']]
                    assert got == expected_v(xs, mids, B, iw), (B, order, n)
    # bits per sample on noise (raw blocks) and the 16-block packets without END
    w = encode([random.randrange(256) for _ in range(64 * 16 * 10)], [128] * 10240, 8, 1)
    print('noise B=8: %.4f bit/sample' % (len(w) * 32 / 10240))
    print('rk_ref self-test OK')
