"""The CPU in recovery mode on the PC: runs the real felwake.bin in Unicorn over a model of SPI0 with a sleeping flash chip, and
answers the FEL protocol, so that pc/service_recovery.py can be tested against it.  Used by test_felwake.py and pc/tests."""
import struct

from unicorn import UC_ARCH_ARM, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE, UC_MODE_ARM, Uc
from unicorn.arm_const import (UC_ARM_REG_CPSR, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R6,
                               UC_ARM_REG_R7, UC_ARM_REG_R8, UC_ARM_REG_R9, UC_ARM_REG_R10, UC_ARM_REG_R11, UC_ARM_REG_SP)

KEPT = [UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7, UC_ARM_REG_R8, UC_ARM_REG_R9, UC_ARM_REG_R10, UC_ARM_REG_R11]
ROM_RET, SP = 0x7000, 0x6F00                     # a place of the boot ROM to return to; its stack
XCH = 1 << 31


class Flash:
    def __init__(self, data, jedec=b'\xef\x40\x15', asleep=True, silent=False, wakes_after=1, miso=0xFF):
        self.data, self.jedec, self.asleep, self.silent, self.left, self.miso = data, jedec, asleep, silent, wakes_after, miso
        self.ops, self.cmd, self.flip = [], b'', None

    def byte(self, v):
        self.cmd += bytes([v])
        i = len(self.cmd) - 1
        op = self.cmd[0]
        if i == 0:
            self.ops.append(op)
        if self.asleep or self.silent:
            return self.miso
        if op == 0x9F and 1 <= i <= 3:
            return self.jedec[i - 1]
        if op == 0x03 and i >= 4:
            a = (int.from_bytes(self.cmd[1:4], 'big') + i - 4) % len(self.data)
            return self.data[a] ^ (self.flip(a) if self.flip else 0)
        return self.miso

    def deselect(self):
        if self.cmd[:1] == b'\xab':
            self.left -= 1
            if self.left <= 0:
                self.asleep = False
        self.cmd = b''


class Cpu:
    """SRAM, SPI0, the clock and pin registers the program uses, the watchdog.  Anything else is an error."""

    def __init__(self, flash):
        self.flash, self.errors, self.stuck = flash, [], False
        self.reg = {0x01C20060: 0, 0x01C200A0: 0, 0x01C202C0: 0, 0x01C20848: 0x77777777, 0x01C68004: 0x80, 0x01C68008: 0x2087,
                    0x01C68010: 0, 0x01C68014: 0, 0x01C68018: 0x00400001, 0x01C68024: 2, 0x01C68030: 0, 0x01C68034: 0, 0x01C68038: 0}
        self.tx, self.rx, self.wdog = b'', bytearray(), {}
        self.uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        self.uc.mem_map(0x0000, 0x10000)
        self.uc.mem_map(0x01C00000, 0x100000)
        self.uc.hook_add(UC_HOOK_MEM_READ, self._rd, begin=0x01C00000, end=0x01CFFFFF)
        self.uc.hook_add(UC_HOOK_MEM_WRITE, self._wr, begin=0x01C00000, end=0x01CFFFFF)
        self.uc.hook_add(UC_HOOK_MEM_WRITE, self._ram, begin=0x0000, end=0xFFFF)
        self.uc.mem_write(0x0000, b'\xA5' * 0x8000)
        self.running = False

    # -- memory of the program: request block, data buffer, the free part of the caller's stack
    def _ram(self, uc, access, a, size, v, _):
        if not (0x9000 <= a < 0x9020 or 0xA000 <= a < 0xE000 or SP - 0x100 <= a < SP):
            self.errors.append('write to RAM %#x' % a)

    def _rd(self, uc, access, a, size, _v, _):
        if a == 0x01C6801C:
            v = min(len(self.rx), 64)
        elif a == 0x01C68300:
            if len(self.rx) < size:
                self.errors.append('empty RX FIFO')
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

    def _low(self, v):
        return bool(v & 0x40) and not v & 0x80

    def _wr(self, uc, access, a, size, v, _):
        v &= (1 << 8 * size) - 1
        if 0x01C20CA0 <= a <= 0x01C20CB8:
            self.wdog[a & 0xFF] = v
        elif a == 0x01C68200:
            self.tx += v.to_bytes(size, 'little')
            if len(self.tx) > 64:
                self.errors.append('TX FIFO overflow')
        elif a == 0x01C68008:
            self._tcr(v)
        elif a in self.reg:
            old = self.reg[a]
            if a == 0x01C20848 and (old ^ v) & ~0xFFFF:
                self.errors.append('pins other than PC0...PC3')
            if a == 0x01C20848 and (v & 0xFFFF != 0x3333 or self._low(self.reg[0x01C68008]) or not self.reg[0x01C68008] & 0x40):
                self.errors.append('pins given to SPI0 with the chip select not high')
            if a in (0x01C20060, 0x01C202C0) and (old ^ v) & ~(1 << 20):
                self.errors.append('clock gate or reset of another block')
            if a == 0x01C68018:
                self.tx, self.rx = (b'' if v >> 31 else self.tx), (bytearray() if v & 0x8000 else self.rx)
                v &= ~0x80008000
            if a == 0x01C68004 and v >> 31:
                self.tx, self.rx = b'', bytearray()
                self.reg[0x01C68008] &= ~XCH
            self.reg[a] = v
        else:
            self.errors.append('write to %#x' % a)

    def _tcr(self, v):
        old, self.reg[0x01C68008] = self.reg[0x01C68008], v
        if self._low(old) and not self._low(v):
            self.flash.deselect()
        if not v >> 31 or self.stuck:
            return
        r = self.reg
        n, m = r[0x01C68030], r[0x01C68034]
        ready = r[0x01C200A0] >> 31 and r[0x01C68004] & 3 == 3 and r[0x01C20060] & r[0x01C202C0] & 1 << 20
        if not self._low(v) or v & 0x3037 != 4 or m != len(self.tx) or r[0x01C68038] != m or not ready or r[0x01C20848] & 0xFFFF != 0x3333:
            self.errors.append('transfer in a wrong state: TCR %#x' % v)
        if n > 64 and not r[0x01C68004] & 0x80:
            self.errors.append('RX FIFO overflow')
        self.rx = bytearray(self.flash.byte(self.tx[i] if i < m else 0) for i in range(n))
        self.tx = b''
        r[0x01C68008] &= ~XCH

    def write(self, a, data):
        self.uc.mem_write(a, bytes(data))

    def read(self, a, n):
        return bytes(self.uc.mem_read(a, n))

    def execute(self, a):
        for k, r in enumerate(KEPT):
            self.uc.reg_write(r, 0x1111 * (k + 1))
        self.uc.reg_write(UC_ARM_REG_SP, SP)
        self.uc.reg_write(UC_ARM_REG_LR, ROM_RET)
        cpsr = self.uc.reg_read(UC_ARM_REG_CPSR)
        self.uc.emu_start(a, ROM_RET, count=60_000_000)
        assert self.uc.reg_read(UC_ARM_REG_PC) == ROM_RET, 'the program did not return'
        assert self.uc.reg_read(UC_ARM_REG_SP) == SP and self.uc.reg_read(UC_ARM_REG_CPSR) & 0xFF == cpsr & 0xFF
        assert [self.uc.reg_read(r) for r in KEPT] == [0x1111 * (k + 1) for k in range(len(KEPT))]
        assert self.read(0, 0x6E00) == b'\xA5' * 0x6E00 and self.read(0x7000, 0x1000) == b'\xA5' * 0x1000

    def reset_armed(self):
        return self.wdog.get(0xB8) == 1 and self.wdog.get(0xB4) == 1 and self.wdog.get(0xB0) == 0xA57 << 1 | 1


class FelPipe:
    """The FEL protocol of the boot ROM over a Cpu: what send() and recv() of PyUsb do on the wire."""

    def __init__(self, cpu, soc=0x00168100, fast=None):
        self.cpu, self.soc, self.out, self.state, self.fast = cpu, soc, bytearray(), 'usb', fast
        self.want, self.target, self.log, self.closed, self.fail_after = 0, None, [], False, None

    def close(self):
        self.closed = True

    def send(self, data):
        from service_recovery import UsbError
        if self.fail_after is not None:
            self.fail_after -= 1
            if self.fail_after < 0:
                raise UsbError('cable')
        if self.state == 'data':
            assert len(data) == self.want
            self.state = 'usb'
            self.out += b'AWUS' + bytes(9)
            if self.target is not None:
                self.cpu.write(self.target, data)
                self.target = None
                self.reply = bytes(8)
                return
            self._fel(*struct.unpack('<IIII', data)[:3])
            return
        magic, n, u, kind, n2 = struct.unpack('<8sIIHI10x', data)
        assert (magic, u, n2) == (b'AWUC\0\0\0\0', 0x0C000000, n)
        if kind == 0x12:
            self.state, self.want = 'data', n
        else:
            assert kind == 0x11 and len(self.reply) == n
            self.out += self.reply + b'AWUS' + bytes(9)
            self.reply = bytes(8)

    def _fel(self, code, addr, n):
        self.log.append(code)
        if code == 0x001:
            self.reply = struct.pack('<8sIIHBBIII', b'AWUSBFEX', self.soc, 1, 1, 0x44, 8, 0x7E00, 0, 0)
        elif code == 0x101:
            assert 0x8000 <= addr and addr + n <= 0xE000
            self.target = addr
        elif code == 0x103:
            self.reply = self.cpu.read(addr, n)
        else:
            assert code == 0x102
            self.reply = bytes(8)
            if self.fast is None or not self.fast(self.cpu):
                self.cpu.execute(addr)

    def recv(self, n):
        data = bytes(self.out[:n])
        assert len(data) == n
        del self.out[:n]
        return data
