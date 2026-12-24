"""Builds nor_wr.c and calrestore.c with the modules of svlib.py against the models host/emu.c and host/emu_wr.c."""
import ctypes as C
import hashlib
import os
import struct
import subprocess
import zlib

import svlib as S

MB = 1 << 20
CAL, CAL_N, HDR = 0x1EB000, 0x15000, 512
SECTORS = [0x1EB000, 0x1EC000, 0x1ED000, 0x1EE000, 0x1EF000, 0x1F0000, 0x1F1000, 0x1F2000,
           0x1FB000, 0x1FC000, 0x1FD000, 0x1FE000, 0x1FF000]        # the table of the app plan, 2.6
SID = (0x34C00001, 0x12345678, 0x9ABCDEF0, 0x0BADF00D)
JEDEC = b'\xef\x40\x15'
FW = tuple(range(100, 109))
CRE = dict(OK=0, BUSY=-1, CHIP=-2, READ=-3, DISK=-4, FILE=-5, BATT=-6, SAVE=-7, WRITE=-8)
CRF = dict(OK=0, DAMAGED=1, OTHER_DEVICE=2, OTHER_CHIP=3, EMPTY=4)
FAULT = dict(ERASE_IGNORED=1, PAGE_BIT=2, HANG=3, NO_ENABLE=4)


class File(C.Structure):
    _fields_ = [('name', C.c_char * 13), ('state', C.c_uint8), ('same', C.c_uint8), ('other_fw', C.c_uint8), ('automatic', C.c_uint8)]


class Env(C.Structure):
    _fields_ = [('sid', C.POINTER(C.c_uint32)), ('nor', C.POINTER(S.NorInfo)), ('fw_sum', C.POINTER(C.c_uint32)),
                ('work', C.c_void_p), ('work_cap', C.c_uint32)]


def build(d, extra=(), so='wr.so'):
    """extra: more sources and compiler options (test_join.py)"""
    S.build(d)
    b = os.path.join(str(d), 'b')
    t = open(os.path.join(S.HERE, 'host', 'emu.c')).read()
    for old, new in (('in = flash_byte(out);', 'in = fw_byte(out);'),
                     ('\tpump();\n\tif (running && a !=', '\tpump();\n\tfw_wr(a, v, size, who);\n\tif (running && a !=')):
        assert t.count(old) == 1, old
        t = t.replace(old, new)
    open(os.path.join(b, 'emu_split.c'), 'w').write(t)
    so = os.path.join(str(d), so)
    own = [os.path.join(S.SRC, f) for f in ('nor.c', 'calfile.c', 'sv_sd.c', 'bkdisk.c', 'checks.c', 'nor_wr.c', 'calrestore.c')]
    subprocess.run(['gcc', '-std=gnu11', '-O2', '-g', '-fPIC', '-shared', '-DSDMMC_HOST', '-DNOR_HOST', '-Wall', '-Wextra',
                    '-Werror', '-Wno-pointer-to-int-cast', '-Wno-int-to-pointer-cast', '-Wno-format-truncation',
                    '-I' + b, '-I' + os.path.join(S.HERE, 'host'), '-I' + S.SRC] + own + list(extra) +
                   [os.path.join(b, f) for f in ('spi_esp.c', 'memmap.c', 'mem.c', 'ff.c', 'ffunicode.c')] +
                   [os.path.join(S.HERE, 'host', 'emu_wr.c'), '-Wl,-Bsymbolic', '-o', so], check=True)
    return so


def cal_file(area, sid=SID, jedec=JEDEC, fw=FW, auto=0):
    """The format of calfile.h, written down a second time."""
    h = struct.pack('<8sII4I3sxII9I32s', b'DPOSCAL1', 1, HDR, *sid, jedec, CAL, CAL_N, *fw, hashlib.sha256(area).digest())
    h = (h + struct.pack('<I', auto)).ljust(508, b'\0')
    return h + struct.pack('<I', zlib.crc32(h)) + area


def merged(flash, area):
    """The flash as it must be after a restore."""
    f = bytearray(flash)
    for a in SECTORS:
        f[a:a + 4096] = area[a - CAL:a - CAL + 4096]
    return bytes(f)


class Rig:
    """The device after switching on: fresh program data, the flash and the disk as they were left."""
    n = 0

    def __init__(self, so, tmp, card, flash, disk=(), er=45000, pg=700, jedec=JEDEC, nor=None, sid=SID, fw=FW):
        Rig.n += 1                               # a new name: the loader knows libraries by their path
        self.L = L = S.start(so, tmp / ('wr_run%d.so' % Rig.n))
        L.cr_why.restype = L.cr_copy_name.restype = C.c_char_p
        for f in ('nor_wr_addr', 'cr_files', 'fw_dead', 'fw_events', 'fw_event', 'fw_bad_len'):
            getattr(L, f).restype = C.c_uint32
        if card:
            assert L.emu_load(str(card).encode()) == 0
        L.emu_fail_write(-1)
        L.t_sd(0, 0, 0x90041810)
        for lba, b in disk:
            L.fw_disk_sector(lba, b)
        S.spi(L)
        self.mem = C.create_string_buffer(bytes(flash), 2 * MB)
        S.flash(L, self.mem, jedec=jedec)
        L.fw_new(self.mem, er, pg)
        n = S.NorInfo(jedec=(C.c_uint8 * 3)(*jedec), jbytes=2 * MB, wrap=2 * MB, bytes=2 * MB)
        for k, v in (nor or {}).items():
            setattr(n, k, v)
        self.work = (C.c_uint32 * (2 * (HDR + CAL_N) // 4))()
        self.keep = ((C.c_uint32 * 4)(*sid), n, (C.c_uint32 * 9)(*fw) if fw else None)
        self.env = Env(self.keep[0], C.pointer(n), self.keep[2], C.addressof(self.work), C.sizeof(self.work))
        self.init = L.cr_init(C.byref(self.env))
        self.longest = 0

    def flash(self):
        return self.mem.raw

    def journal(self):
        L = self.L
        return [(L.t_jsec(i), C.string_at(L.t_jdat(i), 512)) for i in range(L.t_jlen())]

    def files(self):
        L, d, t = self.L, C.c_uint32(), C.c_uint32()
        r = L.cr_list_begin()
        while r == 0 or r == 1:
            t0 = L.time_us()
            r = L.cr_list_step(C.byref(d), C.byref(t))
            self.longest = max(self.longest, (L.time_us() - t0) & 0xFFFFFFFF)
            if r == 0:
                break
        if r:
            return r
        p = C.POINTER(File)()
        n = L.cr_files(C.byref(p))
        return {p[i].name.decode(): (p[i].state, p[i].same, p[i].other_fw, p[i].automatic) for i in range(n)}

    def restore(self, name, batt=80, stop=None, each=None):
        """-> result; None: the power went (or the step number `stop` was reached)"""
        L, d, t = self.L, C.c_uint32(), C.c_uint32()
        self.steps = phase = 0
        r = L.cr_start(name.encode())
        if r:
            return r
        while True:
            if self.steps == stop:
                return None
            if each:
                each(self.steps)
            t0, begin = L.time_us(), L.cr_phase() == 2 and phase != 2        # bk_save_begin(): starts the card
            phase = L.cr_phase()
            r = L.cr_step(batt, C.byref(d), C.byref(t))
            if not begin:
                self.longest = max(self.longest, (L.time_us() - t0) & 0xFFFFFFFF)
            self.steps += 1
            assert self.steps < 20000
            if L.fw_dead():
                return None
            L.t_time(1000)
            if r != 1:
                self.kb = d.value, t.value
                assert not L.cr_busy() and not L.bk_busy()
                return r

    def bus_ok(self):
        """Nothing on the bus that could disturb it, no command but the seven, none with a wrong length."""
        s = S.spi_stats(self.L)
        assert s['viol'] == s['contention'] == s['too_fast'] == s['high_nor'] == s['low_esp'] == 0, s
        assert S.opcodes(self.L) <= {0x02, 0x03, 0x05, 0x06, 0x20, 0x9F} and self.L.fw_bad_len() == 0

    def events(self):
        """[(kind, address)] of all erases (1) and pages (2)"""
        L = self.L
        return [(L.fw_event(i) & 3, L.fw_event(i) & ~3) for i in range(L.fw_events())]

    def close(self):
        self.L.t_dram_close()
