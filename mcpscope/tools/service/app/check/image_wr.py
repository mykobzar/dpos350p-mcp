"""Runs the flash writing functions of the finished image (APP.BIN without its header) in Unicorn over a model of SPI0 and the flash.
The gate uses it as step 8i: what counts here is the machine code that goes to the device, not the source.

check(image, syms, load, sectors) -> (lines of text, refusals).  Nothing is sent to a device."""
import struct

from unicorn import UC_ARCH_ARM, UC_HOOK_CODE, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE, UC_MODE_ARM, Uc
from unicorn.arm_const import (UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_SP)

XCH, RET = 1 << 31, 0x1000
RAM_N, STACK, DATA = 0x400000, 0x100000, 0x200000
MB2 = 0x200000
# outside the calibration: boot code, updater, firmware, the sectors next to the calibration, settings, beyond the chip, not aligned
OUTSIDE = [0, 0x1000, 0x8000, 0x51000, 0x100000, 0x1EA000, 0x1F3000, 0x1F4000, 0x1F5000, 0x1FA000, MB2, 0x1000000, 0x11EB000, 0xFFFFF000]
CROSSING = [0x1EAF80, 0x1F2F80, 0x1FAF80, 0x1FFF80]       # one page from here leaves an allowed range or starts before it

COUNTERS = {0x01C68030, 0x01C68034, 0x01C68038}           # lengths of a transfer: every user sets them before its own (nor.c, spi_esp.c)


class Flash:
    def __init__(self, jedec=b'\xef\x40\x15', silent=False, busy=False, refuse=False, slow=3, hang=0):
        self.mem = bytearray(b'\x5a' * MB2)
        self.jedec, self.silent, self.busy, self.refuse, self.slow, self.hang = jedec, silent, busy, refuse, slow, hang
        self.left, self.early = 0, 0                      # status reads until the chip is idle; commands sent before that
        self.wel, self.cmd, self.log = False, b'', []

    def byte(self, v):
        i, self.cmd = len(self.cmd), self.cmd + bytes([v])
        if self.silent or not i:
            return 0xFF
        op = self.cmd[0]
        if op == 0x05:
            return int(self.busy or self.left > 0) | self.wel << 1
        return self.jedec[i - 1] if op == 0x9F and i <= 3 else 0xFF

    def deselect(self):
        c, self.cmd = self.cmd, b''
        if not c:
            return
        self.log.append(c)
        if self.left:
            self.early += c[0] != 0x05
            self.left -= c[0] == 0x05
            return
        if c[0] == 0x06 and len(c) == 1:
            self.wel = not self.refuse and not self.silent
        elif c[0] in (0x20, 0x02) and self.wel:
            a = int.from_bytes(c[1:4], 'big') % MB2
            if c[0] == 0x20 and len(c) == 4:
                a &= ~0xFFF
                self.mem[a:a + 4096] = b'\xff' * 4096
            for k, b in enumerate(c[4:] if c[0] == 0x02 else b''):
                self.mem[a & ~0xFF | (a + k) & 0xFF] &= b
            self.wel, self.left = False, self.slow


class Device:
    def __init__(self, image, syms, load, flash):
        self.syms, self.flash, self.errors, self.now = syms, flash, [], 0
        self.reg = {0x01C20060: 1 << 20, 0x01C202C0: 1 << 20, 0x01C200A0: 0x81000002, 0x01C20848: 0x33333333, 0x01C68004: 0x83,
                    0x01C68008: 0xC4, 0x01C68010: 0, 0x01C68014: 0, 0x01C68018: 0x00400001, 0x01C68024: 0x1003, 0x01C68030: 0,
                    0x01C68034: 0, 0x01C68038: 0}
        self.before = dict(self.reg)
        self.tx, self.rx = b'', bytearray()
        self.uc = uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        self.load = load
        uc.mem_map(0, 0x10000)
        uc.mem_map(load, RAM_N)
        uc.mem_map(load + 0x1000000, RAM_N)               # stack and data of the caller
        uc.mem_map(0x01C00000, 0x100000)
        uc.mem_write(load, image)
        uc.hook_add(UC_HOOK_MEM_READ, self._rd, begin=0x01C00000, end=0x01CFFFFF)
        uc.hook_add(UC_HOOK_MEM_WRITE, self._wr, begin=0x01C00000, end=0x01CFFFFF)
        for name, us in (('time_us', 0), ('time_ms', 0), ('delay_us', None)):
            uc.hook_add(UC_HOOK_CODE, self._time, name, begin=syms[name], end=syms[name])

    def _time(self, uc, _a, _n, name):
        self.now += 1 if name != 'delay_us' else uc.reg_read(UC_ARM_REG_R0)
        if name != 'delay_us':
            uc.reg_write(UC_ARM_REG_R0, self.now // (1000 if name == 'time_ms' else 1) & 0xFFFFFFFF)
        uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))

    def _rd(self, uc, _k, a, size, _v, _):
        if a == 0x01C6801C:
            v = len(self.rx)
        elif a == 0x01C68300 and len(self.rx) >= size:
            v = int.from_bytes(self.rx[:size], 'little')
            del self.rx[:size]
        elif a in self.reg:
            v = self.reg[a]
            if a == 0x01C68004:
                self.reg[a] &= ~XCH
        else:
            self.errors.append('read of %#x' % a)
            v = 0
        uc.mem_write(a, v.to_bytes(4, 'little')[:size])

    def _wr(self, _uc, _k, a, size, v, _):
        v &= (1 << 8 * size) - 1
        r = self.reg
        if a == 0x01C68200:
            self.tx += v.to_bytes(size, 'little')
            return
        if a not in r or 0x01C20800 <= a < 0x01C20C00 or a in (0x01C20060, 0x01C202C0):
            self.errors.append('write to %#x' % a)
            return
        if a == 0x01C68018 and v & 0x80008000:
            self.tx, self.rx = b'', bytearray()
            v &= ~0x80008000
        if a == 0x01C68014:                              # interrupt flags: a one clears
            v = r[a] & ~v
        old, r[a] = r[a], v
        if a != 0x01C68008:
            return
        low = v & 0xC0 == 0x40
        if old & 0xC0 == 0x40 and not low:
            self.flash.deselect()
        if v >> 31:
            self.flash.hang -= 1
            if not self.flash.hang:
                return                                   # this transfer never ends
            n, m = r[0x01C68030], r[0x01C68034]
            if not low or m != len(self.tx) or n > 64 or r[0x01C68038] != m:
                self.errors.append('transfer in a wrong state')
            self.rx = bytearray(self.flash.byte(self.tx[i] if i < m else 0) for i in range(n))
            self.tx = b''
            r[a] &= ~XCH

    def table(self, value):
        """Overwrites entry 0 of the sector table: is the second check really there?"""
        self.uc.mem_write(self.syms['sector_at'], struct.pack('<I', value))

    def call(self, name, r0=0, r1=0, data=b''):
        uc, base = self.uc, self.load + 0x1000000
        if data:
            uc.mem_write(base + DATA, data)
        for reg, v in ((UC_ARM_REG_R0, r0), (UC_ARM_REG_R1, r1), (UC_ARM_REG_R2, base + DATA), (UC_ARM_REG_SP, base + STACK),
                       (UC_ARM_REG_LR, RET)):
            uc.reg_write(reg, v)
        uc.emu_start(self.syms[name], RET, count=5_000_000)
        if uc.reg_read(UC_ARM_REG_PC) != RET:
            self.errors.append('%s() did not return' % name)
        r = uc.reg_read(UC_ARM_REG_R0)
        return r - (1 << 32) if r >> 31 else r


def check(image, syms, load, sectors):
    text, bad = [], []

    def dev(**kw):
        return Device(image, syms, load, Flash(**kw))

    def expect(d, what, ok):
        if d.errors or not ok or d.flash.early:
            bad.append('image, %s: %s' % (what, '; '.join(sorted(set(d.errors))[:3]) or 'wrong result'))
        moved = [a for a in d.reg if d.reg[a] != d.before[a] and a not in COUNTERS]
        if moved:
            bad.append('image, %s: not put back: %s' % (what, ' '.join('%#x' % a for a in moved)))

    data = bytes((7 * i + 3) & 0xFF for i in range(256))
    blank = bytes(b'\x5a' * MB2)
    for k, a in enumerate(sectors):
        d = dev()
        r = d.call('nor_wr_erase', k)
        want = blank[:a] + b'\xff' * 4096 + blank[a + 4096:]
        ops = [c[0] for c in d.flash.log]
        expect(d, 'erase of sector %d' % k, r == 0 and d.flash.mem == want and ops.count(0x20) == 1 and set(ops) == {5, 0x9F, 6, 0x20})
        early = d.call('nor_wr_page', k, 0, data), d.call('nor_wr_erase', k)          # the chip still erases: both refuse
        r = [d.call('nor_wr_busy') for _ in range(3)]
        expect(d, 'waiting for the erase of sector %d' % k, max(early) < 0 and r[-1] == 0 and set(r) <= {0, 1} and d.flash.mem == want)
        for p in range(16):
            r = d.call('nor_wr_page', k, p, data)
            expect(d, 'end of page %d of sector %d' % (p, k), not d.flash.left)
        want = blank[:a] + data * 16 + blank[a + 4096:]
        ops = [c[0] for c in d.flash.log]
        expect(d, 'pages of sector %d' % k, r == 0 and d.flash.mem == want and ops.count(2) == 16 and set(ops) == {5, 0x9F, 6, 0x20, 2})
    text.append('erase and 16 pages of each of the %d sectors: only this sector changes, commands 02 05 06 20 9F' % len(sectors))

    n = 0
    for k in list(range(len(sectors), 64)) + [0x3FFFFFFF, 0x40000000, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF]:
        d = dev()
        r = d.call('nor_wr_erase', k), d.call('nor_wr_page', k, 0, data)
        expect(d, 'sector number %#x' % k, min(r) < 0 and max(r) < 0 and not d.flash.log)
        n += 1
    for p in (16, 17, 256, 0x1000000, 0x80000000, 0xFFFFFFFF):
        d = dev()
        expect(d, 'page number %#x' % p, d.call('nor_wr_page', 0, p, data) < 0 and not d.flash.log)
        n += 1
    text.append('%d wrong sector and page numbers: refused, nothing sent' % n)

    for a in OUTSIDE:
        d = dev()
        d.table(a)
        r = d.call('nor_wr_erase', 0), d.call('nor_wr_page', 0, 0, data)
        expect(d, 'table entry changed to %#x' % a, max(r) < 0 and not d.flash.log)
    for a in CROSSING:
        d = dev()
        d.table(a)
        r = d.call('nor_wr_erase', 0), d.call('nor_wr_page', 0, 0, data)
        expect(d, 'table entry changed to %#x' % a, max(r) < 0 and not d.flash.log)
    text.append('sector table changed on purpose to %d addresses outside the calibration: the second check refuses, nothing sent' %
                (len(OUTSIDE) + len(CROSSING)))

    for what, kw in (('another chip', dict(jedec=b'\x5e\x40\x15')), ('a larger chip', dict(jedec=b'\xef\x40\x18')), ('another type', dict(jedec=b'\xef\x70\x15')),
                     ('no answer', dict(silent=True)), ('a busy chip', dict(busy=True)), ('write enable not accepted', dict(refuse=True))):
        d = dev(**kw)
        r = d.call('nor_wr_erase', 0), d.call('nor_wr_page', 0, 0, data)
        expect(d, what, max(r) < 0 and d.flash.mem == blank and not {c[0] for c in d.flash.log} & {0x20, 0x02})
    d = dev(busy=True)
    expect(d, 'nor_wr_busy, busy chip', d.call('nor_wr_busy') == 1)
    d = dev(silent=True)
    expect(d, 'nor_wr_busy, no answer', d.call('nor_wr_busy') < 0)
    d = dev(slow=1 << 30)
    r = d.call('nor_wr_page', 0, 0, data)
    expect(d, 'a page that never ends', r < 0 and 5000 < d.now < 50000)
    for name, first, last in (('nor_wr_erase', 1, 6), ('nor_wr_page', 1, 13), ('nor_wr_busy', 1, 1)):
        for k in range(first, last + 1):                  # the k-th transfer never ends
            d = dev(hang=k)
            r = d.call(name, 0, 0, data)
            sent = sum(c[0] in (0x20, 0x02) for c in d.flash.log)
            expect(d, '%s, transfer %d hangs' % (name, k), (r < 0) == (d.flash.hang <= 0) and sent <= 1)
    text.append('waiting for the end of an erase and of a page; a page that never ends; every transfer that hangs: reported, bus put back')
    text.append('another chip or type, a larger chip, no answer, busy, write enable refused: no erase and no page command sent')
    return text, bad
