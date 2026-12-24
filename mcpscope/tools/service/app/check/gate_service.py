#!/usr/bin/env python3
"""Pin gate of the app "Service": a thin wrapper over the gate of the C1 app (mcpscope/tools/c1/app/check/gate_c1.py).

    PYTHONPATH=~/opt/mcpscope-libs python3 gate_service.py [--level 2|3|4] [--folder SERVICE_FOLDER] --out FOLDER [--manual FILE] [--record]

Every level has its own manual file manual_l<level>.txt and its own record in record/L<level>/.

gate_c1.main() does its steps 0-5 unchanged on this app: pin table S0 with PF0...PF5 = function 2 and pull-up only, rebuild from
scratch and comparison byte for byte, port E rules P-E1...P-E5 on the fpga_bus.c of this build, pincheck on the listing, every
store to a port register against S0.  This file gives it the build of this app instead of its own, and adds:

  2p. port E rules on the power-off path of the same fpga_bus.c (target "power" of porte_run.py);
  5s. stricter kinds in step 5 (classify): what gate_c1 only counts must have a "site" line in the manual file here (a peripheral
      address written to RAM, an indirect call, the end of a function that does not return); a call into the stock firmware,
      an unbounded jump table, a call outside the listing that is not libgcc are refused; a data word that looks like a
      peripheral address must lie in .rodata/.data of the link map and must not be an address of PIO or SPI0;
  6.  peripheral blocks: which object file stores to which block, against BLOCKS and CCU_REGS (nobody else, nothing else);
      an immediate that becomes a peripheral address only after a shift (pincheck does not tag it) needs a "site" line;
  7.  SPI0 and the flash: the transmit register 0x01C68200 is used only by the functions of SENDERS and spi_esp_xfer(), no other
      object touches SPI0; every call of a sender has a constant opcode, allowed for the calling function (SENDERS); the first byte sent
      is this opcode (where it goes through memory: a "site" line at the store); no other function with a name of a flash write;
  8.  Restore and Recovery (levels 3 and 4): the table of the 13 sectors in the image equals tests/wrlib.py; the functions of CALLERS are
      called only from the files named there and their addresses are not taken; no function of sv_cmd.c (USB commands) reaches one of
      them; the build declares what its level does with the flash (build.marks);
  8i. the writing functions of the image run on a model of the flash (image_wr.py): only the 13 sectors change, wrong numbers, a changed
      table and another chip are refused;
  9. below level 3 no writing of the flash, below level 4 no Recovery: no symbol and no function of the listing with a name of ABSENT, no
      code or data of these source files in the link map and in the list of sources, none of their opcodes sent.

Manual file: lines of gate_c1.py (pio, piox, nonpio, unvisited, listing-sha256) and "site ADDRESS WORD reason" of this file.  It is
bound to the listing; a line without its place is a refusal.  Everything not recognised is a refusal.  Nothing is sent to a device."""
import argparse
import bisect
import collections
import contextlib
import io
import json
import os
import re
import struct
import sys
import types

HERE = os.path.dirname(os.path.abspath(__file__))
APP = os.path.dirname(HERE)
REPO = os.path.abspath(os.path.join(APP, '../../../..'))
sys.path.insert(0, APP)
import build as svc  # noqa: E402  (build.py of this app; must be imported before gate_c1 puts its own folder first)
sys.path.insert(0, os.path.join(REPO, 'mcpscope/tools/c1/app/check'))
import gate_c1 as G  # noqa: E402
sys.path.insert(0, os.path.join(APP, 'tests'))
sys.path.insert(0, HERE)
import image_wr  # noqa: E402
import wrlib  # noqa: E402  (its table of the calibration sectors, written apart from nor_wr.c)

P, S0, PR = G.pincheck, G.pins_s0, G.porte_run
NOR, ESP, WR, REC, CMD = 'src/nor.c', 'core/spi_esp.c', 'src/nor_wr.c', 'src/recovery.c', 'src/sv_cmd.c'
# level: {(file, function that sends): {opcode: functions that may ask for it, None = any of the file}}
SENDERS = {1: {(NOR, 'cmd'): {0x03: None, 0x05: None, 0x5A: None, 0x9F: None}},
           3: {(WR, 'wr_cmd'): {0x05: None, 0x9F: {'prepare'}, 0x06: {'prepare'}, 0x20: {'nor_wr_erase'}, 0x02: {'nor_wr_page'}}},
           4: {(REC, 'one_byte'): {0xB9: {'rec_enter'}, 0xAB: {'rec_enter'}}}}
FIFO = {(WR, 'wr_cmd'): 'burst'}                         # the function that stores the bytes, if it is not the sender itself
# level: {function: files that may call it}
CALLERS = {3: {'nor_wr_erase': {'src/calrestore.c'}, 'nor_wr_page': {'src/calrestore.c'}, 'nor_wr_busy': {'src/calrestore.c'},
               'cr_start': {'src/sv_app.c'}, 'cr_step': {'src/sv_app.c'}},
           4: {'rec_enter': {'src/main.c'}}}
# level that adds it: (names, source files, flash opcodes); a lower level must have none of it
ABSENT = {3: (re.compile(r'(nor_wr|cr)_'), {WR, 'src/calrestore.c'}, {0x02, 0x06, 0x20}), 4: (re.compile(r'rec_'), {REC}, {0xB9, 0xAB})}
WRITERS = {3: {'nor_wr_addr', 'nor_wr_chip', 'nor_wr_erase', 'nor_wr_busy', 'nor_wr_page', 'nor_wr_permit'}}
SPI_LO, SPI_HI, SPI_TXD = 0x01C68000, 0x01C69000, 0x01C68200
USB = 'core/usb_musb.c'
# (first, after last, name, source files that may store there); V3s datasheet, memory map
BLOCKS = [
    (0x01C00000, 0x01C00100, 'system control (USB FIFO memory)', {USB}),
    (0x01C02000, 0x01C03000, 'DMA', {USB}),
    (0x01C0F000, 0x01C10000, 'SDC0', {'src/sv_sd.c'}),
    (0x01C19000, 0x01C1B000, 'USB', {USB, 'core/power.c'}),
    (0x01C20000, 0x01C20800, 'CCU', {USB, 'core/power.c', NOR, ESP, 'src/sv_sd.c'}),
    (0x01C20800, 0x01C20C00, 'PIO', {'core/touch.c', 'core/fpga_bus.c', ESP, 'src/sv_sd.c'}),
    (0x01C20C00, 0x01C21000, 'timers, watchdog', {'core/timer.c', 'core/wdog.c', 'core/idle.c', 'core/core.c'}),
    (SPI_LO, SPI_HI, 'SPI0', {NOR, ESP, WR, REC}),
    (0x01C81000, 0x01C83000, 'GIC', {'core/irq.c'}),
]
# CCU: PLL_PERIPH1, bus gate 0, SDMMC0, SPI0, USB PHY, bus reset 0.  No PLL of the CPU or DRAM, no MIPI, no audio (S0, section 2).
CCU_REGS = {0x044: {ESP}, 0x060: {USB, 'core/power.c', ESP, 'src/sv_sd.c'}, 0x088: {'src/sv_sd.c'}, 0x0A0: {NOR, ESP},
            0x0CC: {USB, 'core/power.c'}, 0x2C0: {USB, 'core/power.c', ESP, 'src/sv_sd.c'}}
WHERE = re.compile(r'\(([0-9a-f]{8}): ')
FLASH_WRITER = re.compile(r'(nor|flash|sfc|spi).*(write|_wr|prog|erase|unlock)|(write|wr_|prog|erase|unlock).*(nor|flash|sfc)', re.I)


class Seen:
    """What the hooks collect while pincheck runs, and the facts of the build that classify() needs."""

    def __init__(self):
        self.stores = collections.defaultdict(set)       # peripheral address -> {(instruction, function)}
        self.spi = collections.defaultdict(set)          # SPI0 address -> {(instruction, function)}, loads too
        self.txd = []                                    # (instruction, value) of stores to the transmit register, in order
        self.calls = collections.defaultdict(lambda: collections.defaultdict(set))    # target -> instruction -> {r0}
        self.ctx = None
        self.sites, self.used, self.words, self.funcs, self.map, self.syms = {}, set(), {}, [], [], {}
        self.sources = []                                # lines of SOURCES.sha256

    def section(self, a):
        """-> (section, source file) of the link map for an address"""
        k = bisect.bisect_right(self.map, (a, 1 << 40)) - 1
        if k >= 0 and self.map[k][0] <= a < self.map[k][0] + self.map[k][1]:
            return self.map[k][2:]
        return ('?', '?')

    def site(self, a, kind):
        if a not in self.sites:
            return None
        self.used.add(a)
        return kind + ', analysed at the site'


@contextlib.contextmanager
def hooks(seen, bus_dir, map_path):
    """gate_c1 and pincheck with the build of this app and the collectors of Seen; everything is put back after the run."""
    old = (P.store_one, P.transfer, P.call_effect, P.analyze_fn, P.check_listing, G.classify, PR.APP, svc.script,
           sys.modules.get('build'), dict(S0.ALLOWED), sys.argv)

    def store_one(ctx, fn, i, addr, per, width, v, label=''):
        if addr is not None and P.per_c(addr):
            seen.stores[addr].add((i.address, fn.name))
            if addr & ~3 == SPI_TXD:
                seen.txd.append((i.address, v))
        return old[0](ctx, fn, i, addr, per, width, v, label)

    def transfer(ctx, fn, i, st):
        for op in i.operands:
            if op.type == P.A.ARM_OP_MEM:
                b = P.val(st, op.mem.base, i)
                a = (b[2] if P.is_const(b) else None) if getattr(i, 'post_index', False) else P.mem_addr(op, st, i)[0]
                if a is not None and SPI_LO <= a < SPI_HI:
                    seen.spi[a & ~3].add((i.address, fn.name))
        return old[1](ctx, fn, i, st)

    def call_effect(ctx, fn, i, st, tgt, tail=False):
        seen.calls[tgt][i.address].add(P.val(st, P.A.ARM_REG_R0))
        return old[2](ctx, fn, i, st, tgt, tail)

    def analyze_fn(ctx, fn, entry):
        seen.ctx = ctx
        return old[3](ctx, fn, entry)

    def check_listing(lst, binpath, notes=None, sections=None):
        seen.funcs, seen.words, _b, _e = P.parse_listing(lst)
        seen.map = link_map(map_path)
        seen.syms = {f[2]: int(f[0], 16) for f in map(str.split, open(os.path.join(os.path.dirname(lst), 'app.syms'))) if len(f) == 3}
        return old[4](lst, binpath, notes, sections)

    def script(level):                                   # the same build, the linker also writes its map (app.elf does not change)
        s = old[7](level)
        if s.count(' -o app.elf ') != 1:
            raise SystemExit('the link line of build.py was not found')
        return s.replace(' -o app.elf ', ' -Map=%s -o app.elf ' % map_path)

    P.store_one, P.transfer, P.call_effect, P.analyze_fn, P.check_listing = store_one, transfer, call_effect, analyze_fn, check_listing
    G.classify = lambda u, syms: classify(u, syms, seen, old[5])
    PR.APP = bus_dir
    svc.script = script
    G.NONPIO.clear(), G.NONPIO_USED.clear(), G.PIOX.clear()
    try:
        yield
    finally:
        (P.store_one, P.transfer, P.call_effect, P.analyze_fn, P.check_listing, G.classify, PR.APP, svc.script) = old[:8]
        sys.modules['build'] = old[8]
        S0.ALLOWED.clear()
        S0.ALLOWED.update(old[9])
        sys.argv = old[10]


def link_map(path):
    """[(address, size, input section, source file)] of the loaded sections, sorted"""
    out = []
    for m in re.finditer(r'^ (\.\S+)\s+0x([0-9a-f]+)\s+0x([0-9a-f]+) (\S+)$', open(path).read(), re.M):
        a, n, o = int(m.group(2), 16), int(m.group(3), 16), m.group(4)
        if a >= svc.LOAD and n:
            k = re.match(r'obj/(core|ff|src|fnui)_(.+)\.o$', o)
            out.append((a, n, m.group(1), '%s/%s' % k.groups() if k else os.path.basename(o)))
    return sorted(out)


def is_data(seen, a):
    return seen.section(a)[0].startswith(('.rodata', '.data'))


def same_registers(seen, a):
    """pop/ldm at a restores exactly the registers of the push at the start of its function, pc in place of lr"""
    for f in seen.funcs:
        if f['ins'] and f['ins'][0][0] <= a <= f['ins'][-1][0]:
            push = [w & 0xFFFF for _a, w, d in f['ins'][:16] if not d and w >> 16 == 0xE92D]
            w = seen.words[a]
            return bool(push) and (w >> 16) & 0xFFF == 0x8BD and w & 0xFFFF == push[0] ^ 0xC000 and bool(push[0] & 0x4000)
    return False


def classify(u, syms, seen, base):
    """gate_c1.classify, stricter: -> kind of an item pincheck did not analyse, None = refusal."""
    m = WHERE.search(u)
    a = int(m.group(1), 16) if m else None
    if 'tagged value is written to memory' in u:
        return seen.site(a, 'a peripheral address (or a value joined with one) is written to RAM')
    if u.startswith('code falls through'):
        return seen.site(int(re.search(r' after ([0-9a-f]{8}) ', u).group(1), 16), 'end of a function that does not return')
    if 'return via pop' in u or 'goes into an "indirect" call' in u or u.startswith('call "indirect"'):
        if same_registers(seen, a):
            return 'return by pop {..., pc} of the registers pushed at the start of the function'
        return seen.site(a, 'indirect call or exception return')
    if u.startswith('call "outside the listing"'):
        t = int(re.search(r' 0x([0-9a-f]{8}) ', u).group(1), 16)
        return 'call of libgcc (Thumb, 64-bit division)' if t in {syms[s] for s in G.LIBGCC if s in syms} else None
    if u.startswith(('call ', 'jump table')):
        return None
    m = re.match(r'word 0x([0-9a-f]{8}) \(peripheral region\) .*\(address ([0-9a-f]{8})\) not taken', u)
    if m:
        w, a = (int(x, 16) for x in m.groups())
        ok = is_data(seen, a) and not (P.PIO_LO <= w < P.PIO_HI or SPI_LO <= w < SPI_HI)
        return 'bytes of .rodata/.data that look like a peripheral address (none of PIO or SPI0)' if ok else None
    m = re.match(r'line \d+: not parsed: ([0-9a-f]{8}):\s+\.+$', u) or re.match(r'image bytes 0x([0-9a-f]{8})', u)
    if m and is_data(seen, int(m.group(1), 16)):
        return 'odd bytes of .rodata/.data that the listing shows only as text (data, compared through the rebuild)'
    return base(u, syms)


def shifted_bases(funcs):
    """Instructions whose immediate gives a peripheral address only after a shift by 1...4 bits: pincheck does not tag them."""
    out = []
    for f in funcs:
        for a, w, data in f['ins']:
            v = None
            if data or w >> 28 == 15:
                continue
            if (w >> 20) & 0xFF == 0x34:                                         # movt
                v = ((w >> 4 & 0xF000) | (w & 0xFFF)) << 16
            elif (w >> 25) & 7 == 1 and (w >> 21) & 15 in (1, 2, 3, 4, 12, 13):   # eor sub rsb add orr mov, rotated immediate
                r, b = (w >> 8 & 15) * 2, w & 0xFF
                v = (b >> r | b << (32 - r)) & 0xFFFFFFFF
            if v and any(P.per_c(v << n) and v << n <= 0xFFFFFFFF for n in range(1, 5)):
                out.append((a, w, f['name']))
    return out


def upto(level, table):
    """What the levels up to this one add"""
    out = {}
    for k in sorted(table):
        if k <= level:
            out.update(table[k] if isinstance(table[k], dict) else dict.fromkeys(table[k]))
    return out


def own_steps(seen, bad, image, level):
    """Steps 6, 7 and 8; prints them, appends refusals to bad, returns the facts for the record."""
    def src(ia):
        return seen.section(ia)[1]

    print('6. stores to peripheral blocks, exact addresses (address: files):')
    regs = collections.defaultdict(set)
    for addr, where in seen.stores.items():
        regs[addr & ~3] |= {src(ia) for ia, _f in where}
    for addr in sorted(regs):
        blk = [b for b in BLOCKS if b[0] <= addr < b[1]]
        allowed = blk[0][3] if blk else set()
        if blk and blk[0][2] == 'CCU':
            allowed = CCU_REGS.get(addr & 0x7FF, set())
        print('   0x%08x %s: %s' % (addr, blk[0][2] if blk else '?', ', '.join(sorted(regs[addr]))))
        for f in sorted(regs[addr] - allowed):
            bad.append('0x%08x (%s): store from %s is not allowed' % (addr, blk[0][2] if blk else 'unknown block', f))
    shifted = shifted_bases(seen.funcs)
    for a, w, name in shifted:
        if not seen.site(a, ''):
            bad.append('%s (%08x: word %08x): an immediate that becomes a peripheral address after a shift, no "site" line' % (name, a, w))
    print('   immediates that become a peripheral address after a shift: %d' % len(shifted))

    print('7. SPI0 and the flash:')
    senders = upto(level, SENDERS)
    users = {(src(ia), fn) for ins in seen.spi.values() for ia, fn in ins}
    txd = {(src(ia), fn) for ia, fn in seen.spi.get(SPI_TXD, ())}
    print('   SPI0 registers are used by: %s' % ', '.join('%s %s' % x for x in sorted(users)))
    print('   transmit register 0x%08x: %s' % (SPI_TXD, ', '.join('%s %s' % x for x in sorted(txd)) or 'nobody'))
    bad += ['SPI0 is used by %s of %s' % (fn, f) for f, fn in sorted(users) if f not in {ESP} | {s[0] for s in senders}]
    if txd != {(ESP, 'spi_esp_xfer')} | {(f, FIFO.get((f, n), n)) for f, n in senders}:
        bad.append('the transmit register of SPI0 is not used by exactly spi_esp_xfer() and the functions of SENDERS')
    ops = {}

    def func(ia):
        f = [f for f in seen.funcs if f['ins'] and f['ins'][0][0] <= ia <= f['ins'][-1][0]]
        return f[0]['name'] if f else '?'

    def taken(a, what):
        if a in seen.ctx.taken | seen.ctx.new_taken or struct.pack('<I', a) in image:
            bad.append('the address of %s is taken: its callers are not known' % what)

    for (file, name), allowed in senders.items():
        at = [f['addr'] for f in seen.funcs if f['name'] == name and src(f['addr']) == file]
        if len(at) != 1 or seen.ctx is None:
            bad.append('%s() of %s was not found in the listing' % (name, file))
            continue
        taken(at[0], '%s() of %s' % (name, file))
        found = set()
        for ia, vals in sorted(seen.calls[at[0]].items()):
            for v in vals:
                op, by = v[2] if P.is_const(v) else None, func(ia)
                text = 'not known' if op is None else '0x%02X' % op
                ops['%08x' % ia] = op
                found.add(op)
                print('   %s() of %s called at %08x (%s): opcode %s' % (name, file, ia, by, text))
                if src(ia) != file or op not in allowed or (allowed[op] is not None and by not in allowed[op]):
                    bad.append('%s %08x: flash opcode %s is not allowed in %s()' % (src(ia), ia, text, by))
        if not found:
            bad.append('no call of %s() of %s was found' % (name, file))
        if (file, name) in FIFO:                         # the opcode goes through memory
            fifo = FIFO[(file, name)]
            stores = [ia for ia, fn in seen.spi.get(SPI_TXD, ()) if (src(ia), fn) == (file, fifo)]
            for ia in stores:
                if not seen.site(ia, ''):
                    bad.append('%s() of %s (%08x): bytes from memory go to the flash, no "site" line' % (fifo, file, ia))
            at2 = [f['addr'] for f in seen.funcs if f['name'] == fifo and src(f['addr']) == file]
            if len(at2) != 1:
                bad.append('%s() of %s was not found in the listing' % (fifo, file))
            for a in at2:
                taken(a, '%s() of %s' % (fifo, file))
                bad += ['%s %08x: %s() is called by %s()' % (src(ia), ia, fifo, func(ia)) for ia in sorted(seen.calls[a])
                        if (src(ia), func(ia)) != (file, name)]
            continue
        fn = seen.ctx.by_addr[at[0]]
        for op in sorted(allowed):                       # the sender alone with a known opcode: what goes out first
            seen.txd.clear()
            P.analyze_fn(seen.ctx, fn, {P.A.ARM_REG_R0: P.const(op)})
            if not seen.txd or seen.txd[0][1] != P.const(op):
                bad.append('%s() of %s: the first byte sent is not its opcode 0x%02X' % (name, file, op))
    names = sorted(s for s in seen.syms if FLASH_WRITER.search(s))
    print('   functions with a name of a flash write or erase: %s' % (', '.join(names) or 'none'))
    bad += ['function %s: a flash write or erase' % s for s in names if s not in upto(level, WRITERS)]
    if level >= 3:
        restore_recovery(seen, bad, image, level, src, func, taken)
    if level < max(ABSENT):
        absent(seen, bad, ops, level)
    return dict(flash_opcodes=ops, spi0_transmit=sorted('%s %s' % x for x in txd),
                registers={'0x%08x' % a: sorted(f) for a, f in sorted(regs.items())})


def absent(seen, bad, ops, level):
    """Step 9."""
    print('9. what level %d must not have:' % level)
    names = set(seen.syms) | {f['name'] for f in seen.funcs}
    linked = {m[3] for m in seen.map}
    listed = {ln.split()[1] for ln in seen.sources if not ln.startswith('#')}
    for k in sorted(ABSENT):
        if k <= level:
            continue
        pat, files, codes = ABSENT[k]
        found = (['symbol ' + s for s in sorted(names) if pat.match(s)] + ['linked file ' + f for f in sorted(files & linked)] +
                 ['source ' + f for f in sorted(x for x in listed if x in files or x in {g[:-1] + 'h' for g in files})] +
                 ['flash opcode 0x%02X' % c for c in sorted(codes & {v for v in ops.values() if v is not None})])
        print('   of level %d (%s; %s; opcodes %s): %s' % (k, pat.pattern, ', '.join(sorted(files)), ' '.join('%02X' % c for c in sorted(codes)),
                                                         'none in %d symbols, %d linked files, %d sources, %d calls that send an opcode' %
                                                         (len(names), len(linked), len(listed), len(ops)) if not found else ', '.join(found)))
        bad += ['level %d: %s must not be in this build' % (level, x) for x in found]
    if not (names and linked and listed and ops):
        bad.append('nothing to look for what must be absent in')


def restore_recovery(seen, bad, image, level, src, func, taken):
    """Step 8."""
    print('8. Restore and Recovery:')
    want = struct.pack('<%dI' % len(wrlib.SECTORS), *wrlib.SECTORS)
    at = seen.syms.get('sector_at')
    ok = len(wrlib.SECTORS) == 13 and at is not None and seen.section(at)[1] == WR and image[at - svc.LOAD:][:len(want)] == want
    print('   table of the 13 calibration sectors in the image: %s' % ('as in tests/wrlib.py' if ok else 'WRONG'))
    if not ok:
        bad.append('the table sector_at of nor_wr.c in the image is not the 13 calibration sectors')
    need = {'sector_at', 'nor_wr_erase', 'nor_wr_page', 'time_us', 'time_ms', 'delay_us'} - set(seen.syms)
    ran, wrong = ([], ['image: not found: ' + ', '.join(sorted(need))]) if need else image_wr.check(image, seen.syms, svc.LOAD, wrlib.SECTORS)
    print('   the image on a model of the flash, refusals %d:' % len(wrong))
    for t in ran:
        print('     ', t)
    bad += wrong
    targets = {}
    for name, files in upto(level, CALLERS).items():
        a = seen.syms.get(name)
        if a is None:
            bad.append('%s() was not found' % name)
            continue
        targets[a] = name
        taken(a, name + '()')
        by = sorted({(src(ia), func(ia)) for ia in seen.calls[a]})
        print('   %s() is called by: %s' % (name, ', '.join('%s %s' % x for x in by) or 'nobody'))
        bad += ['%s() is called from %s %s()' % (name, f, fn) for f, fn in by if f not in files]
        if not by:
            bad.append('no call of %s() was found' % name)
    entry = {f['ins'][0][0] for f in seen.funcs if f['ins']}
    out = collections.defaultdict(set)                   # function -> functions it calls or jumps to
    for t, where in seen.calls.items():
        for ia in where:
            out[func(ia)].add(t)
    names = {f['ins'][0][0]: f['name'] for f in seen.funcs if f['ins']}
    todo = [a for a in entry if src(a) == CMD]
    if 'proto_cmd' not in {names[a] for a in todo}:
        bad.append('proto_cmd() of sv_cmd.c was not found')
    done = set()
    while todo:
        a = todo.pop()
        if a in done:
            continue
        done.add(a)
        if a in targets:
            bad.append('%s() can be reached from a USB command (sv_cmd.c)' % targets[a])
        todo += [t for t in out[names.get(a, '?')] if t in entry]
    print('   functions that the USB commands (sv_cmd.c) reach: %s' % ', '.join(sorted(names[a] for a in done)))


def power_path():
    """Step 2p."""
    r = PR.run(target='power')
    ok, why = PR.power_ok(r)
    print('2p. port E rules, power-off path: %s - %s' % ('valid' if ok else 'NOT VALID', why))
    return ok


def split_manual(path, out, seen):
    """The lines of gate_c1.py go to a file for it; "site" lines to seen.sites.  -> path for gate_c1 or None"""
    if not path:
        return None
    rest = []
    for n, ln in enumerate(open(path, encoding='utf-8'), 1):
        f = ln.split(None, 3)
        if f and f[0] == 'site':
            if len(f) < 4 or int(f[1], 16) in seen.sites:
                raise SystemExit('%s:%d: site needs ADDRESS WORD reason, once per address' % (path, n))
            seen.sites[int(f[1], 16)] = (int(f[2], 16), f[3].strip())
        else:
            rest.append(ln)
    if not any(ln.startswith('listing-sha256 ') for ln in rest):
        raise SystemExit('%s: no listing-sha256 line' % path)
    p = os.path.join(out, 'manual_c1.txt')
    open(p, 'w', encoding='utf-8').writelines(rest)
    return p


def run(folder, out, manual=None, level=4):
    """The whole gate; -> (verdict, dictionary of the record).  Prints the text of the record."""
    folder, out = os.path.abspath(folder), os.path.abspath(out)
    os.makedirs(out, exist_ok=True)
    seen, bad = Seen(), []
    bus_dir = os.path.join(out, 'bus')                    # fpga_bus.c/.h of this build for the port E test
    os.makedirs(os.path.join(bus_dir, 'core'), exist_ok=True)
    src = svc.sources(level)
    for f in ('fpga_bus.c', 'fpga_bus.h'):
        open(os.path.join(bus_dir, 'core', f), 'wb').write(src['core/' + f])
    adapter = types.SimpleNamespace(
        armtc=svc.armtc, APP_DIR=svc.APP_DIR, ICON_NAME='ICON.565', ICON_FILE=None, CAL_WRITE_MARK=svc.MARKS[0],
        build=lambda o, **_kw: svc.build(o, level))
    c1_manual = split_manual(manual, out, seen)
    js = os.path.join(out, 'gate_c1.json')
    with hooks(seen, bus_dir, os.path.join(out, 'app.map')):
        sys.modules['build'] = adapter
        sys.argv = ['gate_c1.py', '--folder', folder, '--out', out, '--cal-write', '--json', js] + (
            ['--manual', c1_manual] if c1_manual else [])
        ok = G.main() == 0
        print('---- steps of gate_service.py ----')
        ok &= power_path()
        built = seen.sources = open(os.path.join(out, 'SOURCES.sha256')).read().splitlines()
        rec = own_steps(seen, bad, open(os.path.join(out, 'app.bin'), 'rb').read(), level)
    if [ln for ln in built if re.match('# (disk|flash) ', ln)] != svc.marks(level):
        bad.append('the build does not declare what level %d does with the disk and the flash' % level)
    for f in ('fpga_bus.c', 'fpga_bus.h'):
        if '%s  core/%s' % (svc.sha(src['core/' + f]), f) not in built:
            bad.append('core/%s of the port E test is not the one of the build' % f)
    for a, (w, why) in sorted(seen.sites.items()):
        if a not in seen.used:
            bad.append('manual line site %08x belongs to no place' % a)
        elif seen.words.get(a) != w:
            bad.append('manual line site %08x: word %08x, the listing has %s' % (a, w, seen.words.get(a)))
        print('   site %08x %s: %s' % (a, seen.section(a)[1], why))
    print('refusals of steps 5s, 6, 7, 8: %d' % len(bad))
    for b in bad:
        print('   -', b)
    print('not checked by this gate, besides the list above:')
    for s in NOT_CHECKED:
        print('   -', s)
    ok = ok and not bad
    print('GATE VERDICT, app "Service" (all steps):', 'passed' if ok else 'NOT passed')
    c1 = json.load(open(js))
    return ok, dict(ok=ok, proto_minor=svc.CORE_PROTO_MINOR, level=level, refusals=bad, sites=len(seen.sites), gate_c1=c1, **rec)


NOT_CHECKED = [
    'power_off() of core/power.c as a whole: the model runs its bus parts (idle, identification by reading, fpga_bus_power_off)',
    'the levels and clocks inside a register: which bits of SPI0, SDC0, USB and CCU registers are written',
    'what travels over SPI0 to the Wi-Fi module, and that the chip select is high then (guard_ok() in spi_esp.c; tests/test_nor.py)',
    'what is written to the disk (tests/test_bkdisk.py)',
    'a peripheral address computed in another way than from a constant of its region or a shift by 1...4 bits',
    'the Thumb code of libgcc (64-bit division): not disassembled, identified by name and by the rebuild',
]


def manual_of(level):
    return os.path.join(HERE, 'manual_l%d.txt' % level)


class Tee(io.StringIO):
    def write(self, s):
        sys.__stdout__.write(s)
        return super().write(s)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--folder', help='SERVICE/ that is to go to the device; default: the output of build.py for this level')
    ap.add_argument('--out', required=True, help='folder for the rebuild')
    ap.add_argument('--manual', help='default: manual_l<level>.txt here')
    ap.add_argument('--level', type=int, default=4, choices=svc.LEVELS)
    ap.add_argument('--record', action='store_true', help='write record/L<level>/gate_check.txt and .json here')
    a = ap.parse_args()
    folder = a.folder or os.path.join(svc.OUT, 'L%d' % a.level, svc.APP_DIR)
    record = os.path.join(HERE, 'record', 'L%d' % a.level)
    text = Tee()
    with contextlib.redirect_stdout(text):
        ok, rec = run(folder, a.out, a.manual or manual_of(a.level), a.level)
    if a.record:
        os.makedirs(record, exist_ok=True)
        open(os.path.join(record, 'gate_check.txt'), 'w', encoding='utf-8').write(text.getvalue())
        with open(os.path.join(record, 'gate_check.json'), 'w', encoding='utf-8') as f:
            json.dump(rec, f, ensure_ascii=False, indent=1)
            f.write('\n')
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
