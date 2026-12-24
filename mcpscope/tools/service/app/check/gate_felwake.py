#!/usr/bin/env python3
"""Pin check of the wake program fel/felwake.bin, which runs in the CPU's SRAM in recovery mode.

    PYTHONPATH=~/opt/mcpscope-libs python3 gate_felwake.py [--out FOLDER] [--record FOLDER]

  1. build from the source (fel/build_fel.py); the file must be the same byte for byte, and the listing must contain every word of it;
  2. pincheck (mcpscope/loader/check) over the whole listing: everything reached, nothing unresolved, no call to the outside;
  3. every store to a peripheral register: only the registers of REGS and only with the values given there; "one bit added" and the pin
     register are accepted only as load, change, store of the same register without a jump in between.  Pins: PC0...PC3 = function 3, no other;
  4. every other store: the stack, the request block at 0x9000, or a place of RAM_STORES that was read by hand;
  5. every call of cmd() has a constant opcode out of OPS, and this opcode is the first byte sent.

Everything not recognised is a refusal.  Nothing is sent to a device."""
import argparse
import contextlib
import hashlib
import json
import os
import struct
import sys
import tempfile

import capstone

HERE = os.path.dirname(os.path.abspath(__file__))
APP = os.path.dirname(HERE)
sys.path[:0] = [HERE, APP, os.path.join(APP, 'fel')]
import gate_service as G  # noqa: E402
import build_fel  # noqa: E402

P, S0 = G.P, G.S0
LOAD = 0x8000
CS = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_ARM)
CS.detail = True
NAMES = [CS.reg_name(r) for r in [getattr(P.A, 'ARM_REG_R%d' % k) for k in range(13)] + [P.A.ARM_REG_SP, P.A.ARM_REG_LR, P.A.ARM_REG_PC]]
OPS = {0xAB, 0x9F, 0x03}                                 # wake, read the code, read
PINS = 'pins'
ANY = 'number'                                           # a byte count
# register -> allowed values: a number, ('or', bits) = read, bits added, written back, ANY, PINS
REGS = {
    0x01C20060: {('or', 1 << 20)}, 0x01C202C0: {('or', 1 << 20)},             # bus gate and reset: SPI0
    0x01C200A0: {1 << 31},                                                  # SPI0 clock: 24 MHz crystal
    0x01C20848: {PINS},                                                     # PC_CFG0
    0x01C68004: {0x80000083}, 0x01C68008: {0xC4, 0x44, 0x80000044}, 0x01C68010: {0}, 0x01C68014: {0xFFFFFFFF},
    0x01C68018: {('or', 0x80008000)}, 0x01C68024: {0x1001}, 0x01C68030: {ANY}, 0x01C68034: {ANY}, 0x01C68038: {ANY}, 0x01C68200: {ANY},
    0x01C20CA0: {0}, 0x01C20CB0: {0xA57 << 1 | 1}, 0x01C20CB4: {1}, 0x01C20CB8: {0, 1},                                # watchdog
}
# address, word: read by hand in the listing
RAM_STORES = {0x81A8: (0xE4C32001, 'cmd(): "strb r2, [r3], #1", r3 = argument d. Four calls of cmd: d = 0 with n = 0 (no byte is stored), '
                                   'sp + 8 and sp + 12 with n = 3 (id, id2 on the stack), 0xA000 with n <= 0x4000 (checked in run(): 0x8238). '
                                   'The loop stores n bytes at most: r4 counts the bytes still to come')}


def back(words, a):
    """The straight-line instructions before the store at a that touch its registers, up to and with the load of the same register:
    [words that change the value], or None.  A jump into or out of this piece, or a change of the base register, gives None."""
    w, chain = words[a], []
    rx, rb = w >> 12 & 15, w >> 16 & 15
    targets = {ia + 8 + ((x & 0xFFFFFF ^ 0x800000) - 0x800000) * 4 for ia, x in words.items() if x >> 25 & 7 == 5}
    for k in range(1, 10):
        p, here = words.get(a - 4 * k), a - 4 * k
        if p is None or here + 4 in targets:
            return None
        if p == w | 1 << 20:                             # the load of the same register
            return chain[::-1]
        i = next(CS.disasm(struct.pack('<I', p), here), None)
        if i is None or p >> 25 & 7 == 5:
            return None
        written = {i.reg_name(r) for r in i.regs_access()[1]}
        if NAMES[rb] in written:
            return None
        if NAMES[rx] in written:
            chain.append(p)
    return None


def rmw(words, a, bits):
    """load, "orr rX, rX, #..." once or twice, store: exactly these bits are added"""
    rx, got, chain = words[a] >> 12 & 15, 0, back(words, a)
    for p in chain or ():
        if p & 0xFFFFF000 != 0xE3800000 | rx << 16 | rx << 12:
            return False
        r, b = (p >> 8 & 15) * 2, p & 0xFF
        got |= (b >> r | b << (32 - r)) & 0xFFFFFFFF
    return got == bits


def pins(words, a):
    """load of PC_CFG0; bfc rX, #0, #16; orr rX, #0x3300; orr rX, #0x33; store: PC0...PC3 = 3, bits 16...31 as read"""
    rx = words[a] >> 12 & 15
    orr = 0xE3800000 | rx << 16 | rx << 12
    return back(words, a) == [0xE7CF001F | rx << 12, orr | 0xC33, orr | 0x33]


def check(bin_path, out):
    """-> list of refusals; prints the record"""
    bad = []
    data = open(bin_path, 'rb').read()
    build_fel.build(out, ('felwake.bin', 'felwake.lst'))
    same = data == open(os.path.join(out, 'felwake.bin'), 'rb').read()
    print('1. %s  felwake.bin, %d bytes; rebuilt from the source: %s' % (hashlib.sha256(data).hexdigest(), len(data), 'match' if same else 'NO MATCH'))
    if not same:
        bad.append('felwake.bin is not the build of its source')
    funcs, words, unparsed, _extra = P.parse_listing(os.path.join(out, 'felwake.lst'))
    if len(data) % 4 or words != {LOAD + 4 * k: w for k, (w,) in enumerate(struct.iter_unpack('<I', data[:len(data) & ~3]))}:
        bad.append('the listing is not exactly the words of felwake.bin')
    stores, calls, txd, ctx = {}, {}, [], []
    old = P.store_one, P.call_effect, P.analyze_fn

    def store_one(c, fn, i, addr, per, width, v, label=''):
        stores.setdefault(i.address, []).append((addr, bool(per), v, i.op_str))
        if addr == G.SPI_TXD:
            txd.append(v)
        return old[0](c, fn, i, addr, per, width, v, label)

    def call_effect(c, fn, i, st, tgt, tail=False):
        calls.setdefault(tgt, {}).setdefault(i.address, set()).add(P.val(st, P.A.ARM_REG_R0))
        return old[1](c, fn, i, st, tgt, tail)

    def analyze_fn(c, fn, entry):
        ctx[:] = [c]
        return old[2](c, fn, entry)

    P.store_one, P.call_effect, P.analyze_fn = store_one, call_effect, analyze_fn
    try:
        r = P.analyze(funcs, words, P.load_notes(None, '', words, unparsed), unparsed, None, ('.text',))
        print('2. pincheck: reached %d of %d instructions, unresolved %d, calls to the outside %d, port registers written %d' % (
            *r['coverage'], len(r['unresolved']) + len(unparsed), len(r['ext_calls']), len(r['stores'])))
        bad += ['not resolved: %s' % u for u in r['unresolved'] + unparsed] + ['call to the outside: %s' % c for c in r['ext_calls']]
        if r['coverage'][0] != r['coverage'][1]:
            bad.append('not every instruction was reached')
        print('3. stores to peripheral registers; 4. others:')
        used = set()
        for ia, sts in sorted(stores.items()):
            for addr, per, v, ops in sorted(set(sts), key=str):
                val = v[2] if P.is_const(v) else None
                if addr is None and not per:
                    if 'sp' in ops or words[ia] >> 16 == 0xE92D:                     # str rX, [sp...], push
                        continue
                    if RAM_STORES.get(ia, (None,))[0] == words[ia]:
                        used.add(ia)
                        print('   %04x RAM  [%s]' % (ia, RAM_STORES[ia][1]))
                    else:
                        bad.append('%04x: store to an address not known' % ia)
                elif addr is None:
                    bad.append('%04x: store to a peripheral address not known' % ia)
                elif not per:
                    if not 0x9000 <= addr < 0x9020:
                        bad.append('%04x: store to 0x%x, outside the request block' % (ia, addr))
                else:
                    ok = [x for x in REGS.get(addr, ()) if x == ANY or (x == PINS and pins(words, ia)) or
                          (type(x) is tuple and rmw(words, ia, x[1])) or (val is not None and type(x) is int and x == val)]
                    print('   %04x 0x%08x = %s' % (ia, addr, 'PC0...PC3 function 3, the rest as read' if ok == [PINS] else
                                                  'bits 0x%x added' % ok[0][1] if ok and type(ok[0]) is tuple else
                                                  '0x%x' % val if val is not None else 'count or data byte' if ok else 'not known'))
                    if not ok:
                        bad.append('%04x: store to 0x%08x (value %s) is not allowed' % (ia, addr, 'not known' if val is None else hex(val)))
        for ia in set(RAM_STORES) - used:
            bad.append('%04x: this place of RAM_STORES was not found' % ia)
        # S0 has the final word on the pins: function 3 must be allowed for PC0...PC3
        bad += ['S0: %s' % m for m in (P.judge('C', 'CFG', n, 3) for n in range(4)) if m]
        at = [f['addr'] for f in funcs if f['name'] == 'cmd']
        ops = {}
        for ia, vals in sorted(calls.get(at[0], {}).items() if len(at) == 1 else ()):
            for v in vals:
                ops[ia] = v[2] if P.is_const(v) else None
                if ops[ia] not in OPS:
                    bad.append('%04x: flash opcode %s is not allowed' % (ia, 'not known' if ops[ia] is None else '0x%02X' % ops[ia]))
        print('5. calls of cmd(): %s' % ', '.join('%04x %s' % (a, '?' if v is None else '0x%02X' % v) for a, v in ops.items()))
        if not ops or ctx[0].by_addr[at[0]] is None or at[0] in ctx[0].taken | ctx[0].new_taken:
            bad.append('the callers of cmd() are not known')
        for op in sorted(OPS) if ops else ():
            txd.clear()
            P.analyze_fn(ctx[0], ctx[0].by_addr[at[0]], {P.A.ARM_REG_R0: P.const(op)})
            if not txd or txd[0] != P.const(op):
                bad.append('cmd(): the first byte sent is not its opcode 0x%02X' % op)
    finally:
        P.store_one, P.call_effect, P.analyze_fn = old
    print('refusals: %d' % len(bad))
    for b in bad:
        print('   -', b)
    print('not checked here: that the chip select is high between commands and what the boot ROM leaves in the other registers '
          '(tests/test_felwake.py runs the program on a model)')
    print('GATE VERDICT, felwake.bin:', 'NOT passed' if bad else 'passed')
    return bad


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--bin', default=os.path.join(APP, 'fel/felwake.bin'))
    ap.add_argument('--out', help='folder for the rebuild (default: a temporary one)')
    ap.add_argument('--record', help='write gate_felwake.txt and gate_felwake.json there')
    a = ap.parse_args()
    text = G.Tee()
    with tempfile.TemporaryDirectory() as d, contextlib.redirect_stdout(text):
        bad = check(a.bin, os.path.abspath(a.out or d))
    if a.record:
        os.makedirs(a.record, exist_ok=True)
        open(os.path.join(a.record, 'gate_felwake.txt'), 'w', encoding='utf-8').write(text.getvalue())
        with open(os.path.join(a.record, 'gate_felwake.json'), 'w', encoding='utf-8') as f:
            json.dump(dict(ok=not bad, sha256=hashlib.sha256(open(a.bin, 'rb').read()).hexdigest(), refusals=bad), f, indent=1)
            f.write('\n')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
