"""Memory and FPGA checks, header of the calibration file."""
import ctypes as C
import hashlib
import random
import struct
import zlib

import pytest

import svlib as S

LO, HI = 0x40000000, 0x44000000
# never to be touched: stock image, screen, stock capture target, loader area, app + stack + heap + crash record
KEEP = [(LO, 0x40100000), (0x41F00000, 0x42100000), (0x42DF7000, 0x42E09000), (0x43700000, HI)]


@pytest.fixture()
def dram(lib):
    C.memset(LO, 0x5A, HI - LO)
    return lib


def touched(lo, hi):
    m = C.string_at(lo, hi - lo)
    return m.count(0x5A) != len(m)


def test_memory_only_free_ranges(dram):
    r = S.run_check(dram, 'MEMORY')
    assert r[0] == S.OK and r[3] <= 50000, r
    assert not [hex(a) for a, b in KEEP if touched(a, b)]
    free = [(0x40100000, 0x41F00000), (0x42100000, 0x42DF7000), (0x42E09000, 0x43700000)]
    for a, b in free:                                       # every word of the free ranges was written
        w = memoryview(C.string_at(a, b - a)).cast('I')
        assert w[0] != 0x5A5A5A5A and w.tolist().count(0x5A5A5A5A) == 0, hex(a)
    assert r[1] == '%d MB tested' % (sum(b - a for a, b in free) >> 20)


def test_memory_keeps_buffers_screen_and_loader_ranges(dram):
    p = dram.mem_alloc(0x600000, 64)                        # does not fit the heap any more: pool 1
    assert p == 0x42F00000
    dram.t_fb(0x42400000)
    dram.t_used(0x40800000, 0x1234)
    assert S.run_check(dram, 'MEMORY')[0] == S.OK
    for a, b in KEEP + [(p, p + 0x600000), (0x42400000, 0x42400000 + 0x7FC * 600), (0x40800000, 0x40802000)]:
        assert not touched(a, b), hex(a)
    # memory taken while the check runs: stop, do not touch it
    q = []

    def take(n):
        if n == 3:
            q.append(dram.mem_alloc(0x100000, 64))
            C.memset(q[0], 0x33, 0x100000)
    dram.mem_alloc(0x500000, 64)                            # the rest of the heap is too small for the next one
    assert S.run_check(dram, 'MEMORY', during=take)[:2] == (S.FAIL, 'memory was taken during the check')
    assert 0x42F00000 < q[0] < 0x43700000 and C.string_at(q[0], 0x100000) == b'\x33' * 0x100000


def test_memory_fault_is_found(dram):
    """One page answers at two addresses, as with a broken address line."""
    assert dram.t_dram(0, 0x41000000, 0x40900000) == 0
    r = S.run_check(dram, 'MEMORY')
    assert r[0] == S.FAIL and r[1].startswith('memory error at 0x'), r


STOCK = bytes.fromhex('a5a55a5a5a5a5a5a')


@pytest.mark.parametrize('a, b, at, res, text', [
    (STOCK, STOCK, 99, S.OK, 'id a5a55a5a5a5a5a5a'), (STOCK, STOCK[1:] + b'\0', 9, S.FAIL, 'FPGA answers differ'),
    (b'\xff' * 8, STOCK, 99, S.FAIL, 'FPGA does not answer (ff)'), (b'\x01' * 8, STOCK, 99, S.FAIL, 'FPGA does not answer (01)')])
def test_fpga(lib, a, b, at, res, text):
    lib.t_fpga(a, b, at)
    assert S.run_check(lib, 'FPGA')[:2] == (res, text)


def test_one_check_at_a_time(lib):
    lib.t_fpga(STOCK, STOCK, 99)
    d, t = C.c_uint32(), C.c_uint32()
    assert lib.ck_start(4) == 0 and lib.ck_start(1) == -1 and lib.ck_start(9) == -1
    assert lib.ck_step(C.byref(d), C.byref(t)) == 1
    lib.ck_abort()
    assert lib.ck_result(4).contents.res == 0 and lib.ck_step(C.byref(d), C.byref(t)) == 0


def test_calibration_header(lib):
    data = random.Random(3).randbytes(0x15000)
    m = S.CalMeta((1, 2, 3, 0xFFFFFFFE), (0xEF, 0x40, 0x15), tuple(range(100, 109)))
    out = C.create_string_buffer(512)
    lib.cal_header_build(out, C.byref(m), data)
    h = out.raw
    assert struct.unpack_from('<8sII4I3sxII9I32s', h) == (
        b'DPOSCAL1', 1, 512, 1, 2, 3, 0xFFFFFFFE, b'\xef\x40\x15', 0x1EB000, 0x15000, *range(100, 109), hashlib.sha256(data).digest())
    assert not any(h[112:508]) and struct.unpack_from('<I', h, 508)[0] == zlib.crc32(h[:508])
    for n in (0, 1, 55, 56, 63, 64, 65, 119, 1000):
        d = C.create_string_buffer(32)
        lib.sv_sha256(data[:n], n, d)
        assert d.raw == hashlib.sha256(data[:n]).digest(), n
