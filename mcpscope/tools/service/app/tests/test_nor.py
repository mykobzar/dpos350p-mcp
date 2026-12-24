"""nor.c and the flash checks on a model of SPI0 with the flash and the Wi-Fi module on one bus."""
import ctypes as C
import os
import random
import struct
import sys

import pytest

import svlib as S

sys.path.insert(0, os.path.join(S.ROOT, 'tools'))
import fnirsi_iso  # noqa: E402

MB = 1 << 20
FOUR = {0x03, 0x05, 0x5A, 0x9F}


def content(n, seed=1):
    """Like a real flash: data at the start, some blank stretches."""
    b = bytearray(random.Random(seed).randbytes(n))
    b[n // 2 + 0x1000:n // 2 + 0x3000] = b'\xff' * 0x2000
    return bytes(b)


def sfdp(size):
    return (b'SFDP\x05\x01\x00\xff' + b'\x00\x05\x01\x10\x80\x00\x00\xff').ljust(0x80, b'\xff') + \
        struct.pack('<II', 0xFFF920E5, size * 8 - 1) + b'\xff' * 56


def probe(L):
    i = S.NorInfo()
    before = S.spi_regs(L)
    assert L.nor_open() == 0
    assert L.nor_probe(C.byref(i)) == 0
    L.nor_close()
    assert S.spi_regs(L)[:5] == before[:5]
    s = S.spi_stats(L)
    assert s['viol'] == s['contention'] == s['too_fast'] == 0 and s['high_nor'] == s['low_esp'] == 0
    assert S.opcodes(L) <= FOUR
    return i


def read_all(L, n, step=65536):
    buf = C.create_string_buffer(n)
    assert L.nor_open() == 0
    for a in range(0, n, step):
        assert L.nor_read(a, C.byref(buf, a), min(step, n - a)) == 0
    L.nor_close()
    return buf.raw


@pytest.mark.parametrize('size, code, wrap', [(MB, 0x14, 1), (2 * MB, 0x15, 1), (4 * MB, 0x16, 1), (16 * MB, 0x18, 1), (2 * MB, 0x15, 0)])
def test_sizes_agree(lib, size, code, wrap):
    d = content(size)
    S.spi(lib)
    S.flash(lib, d, wrap=wrap, jedec=bytes([0xEF, 0x40, code]), sfdp=sfdp(size))
    i = probe(lib)
    assert (i.sfdp, i.jbytes, i.bytes) == (size, size, size)
    assert i.wrap == (size if wrap and size < 16 * MB else 0)
    assert not (i.undetermined or i.incomplete or i.silent)
    assert read_all(lib, size) == d
    assert S.opcodes(lib) == FOUR and S.spi_stats(lib)['viol'] == 0


def test_size_sources_disagree_or_missing(lib):
    d = content(2 * MB)

    def go(data=d, **k):
        S.spi(lib)
        S.flash(lib, data, **k)
        i = probe(lib)
        return i.bytes, i.wrap, i.undetermined, i.incomplete, i.silent
    ff = b'\xff\xff\xff'
    # no SFDP: the code and the repeat; no code, no SFDP: only the repeat; nothing at all: everything reachable
    assert go() == (2 * MB, 2 * MB, 0, 0, 0)
    assert go(jedec=ff) == (2 * MB, 2 * MB, 0, 0, 0)
    assert go(jedec=ff, wrap=0) == (16 * MB, 0, 1, 0, 0)
    # the largest of the claims
    assert go(jedec=b'\xef\x40\x16', sfdp=sfdp(2 * MB)) == (4 * MB, 2 * MB, 0, 0, 0)
    assert go(jedec=b'\xef\x40\x14', sfdp=sfdp(MB)) == (2 * MB, 2 * MB, 0, 0, 0)
    # other data behind the claimed end, nothing repeats: the claim is too small
    assert go(content(16 * MB), jedec=b'\xef\x40\x15') == (16 * MB, 0, 1, 0, 0)
    # larger than a 3-byte address reaches
    assert go(content(16 * MB), jedec=b'\xef\x40\x19') == (16 * MB, 0, 0, 1, 0)


def test_repeat_needs_all_places(lib):
    """Two equal places are not a repeat of the whole flash."""
    d = bytearray(content(16 * MB))
    d[2 * MB:2 * MB + 4096] = d[:4096]
    S.spi(lib)
    S.flash(lib, bytes(d), jedec=b'\xff\xff\xff')
    i = probe(lib)
    assert (i.bytes, i.wrap, i.undetermined) == (16 * MB, 0, 1)


def test_foreign_clock_is_put_back(lib):
    S.spi(lib)
    S.flash(lib, content(2 * MB))
    lib.t_clk(0x81010004, 0x1007)
    assert probe(lib).bytes == 2 * MB                    # probe() compares the registers before and after


@pytest.mark.parametrize('level', [0x00, 0xFF])
def test_silent_chip(lib, level):
    S.spi(lib)
    S.flash(lib, b'\0' * 16, blank=level, jedec=bytes([level] * 3), silent=1)
    i = probe(lib)
    assert i.silent and i.bytes == 0 and i.jbytes == i.sfdp == i.wrap == 0
    assert S.run_check(lib, 'FIRMWARE')[:2] == (S.FAIL, 'flash does not answer')


def test_unfinished_operation_is_waited_for(lib):
    d = content(2 * MB)
    S.spi(lib)
    S.flash(lib, d, busy=200)
    assert read_all(lib, 4096) == d[:4096]


def test_odd_addresses_and_limits(lib):
    d = content(2 * MB)
    S.spi(lib)
    S.flash(lib, d)
    b = C.create_string_buffer(40000)
    assert lib.nor_read(0, b, 16) < 0                     # not open
    assert lib.nor_open() == 0
    assert lib.nor_open() < 0                             # nobody opens it twice
    for a, off, n in ((1, 0, 1), (0x1234F, 1, 33333), (5, 3, 6), (2 * MB - 3, 2, 3)):
        assert lib.nor_read(a, C.byref(b, off), n) == 0
        assert b.raw[off:off + n] == d[a:a + n]
    assert lib.nor_read(16 * MB, b, 1) < 0 and lib.nor_read(16 * MB - 1, b, 2) < 0
    lib.nor_close()


def test_bus_not_free(lib):
    """No opening while clocks run, while the chip select is low, with foreign pins, or while the module may drive MISO."""
    S.flash(lib, content(2 * MB))
    for tcr in (0x44, 0x80000000 | 0xC4, 0xC0):
        S.spi(lib, tcr)
        r = S.spi_regs(lib)
        assert lib.nor_open() == -1
        assert S.spi_regs(lib) == r and S.spi_stats(lib)['selects'] == 0
    S.spi(lib)
    lib.t_pins(0x77772333)
    assert lib.nor_open() == -1
    S.spi(lib)
    lib.nor_bus_hold(3025)
    assert lib.nor_open() == -2
    lib.t_time(3000 * 1000)
    assert lib.nor_open() == -2
    lib.t_time(27 * 1000)
    assert lib.nor_open() == 0
    lib.nor_close()


def test_dead_controller_ends(lib):
    S.spi(lib)
    S.flash(lib, content(2 * MB))
    b = C.create_string_buffer(16)
    assert lib.nor_open() == 0
    lib.t_stuck(1)
    assert lib.nor_read(0, b, 16) < 0
    lib.nor_close()
    assert S.spi_regs(lib)[1] == S.IDLE_TCR and S.spi_stats(lib)['viol'] == 0


# ------------------------------------------------------------------ Wi-Fi module on the same bus
@pytest.mark.parametrize('mode, none, res, text', [
    (1, 1, S.OK, 'version 0.15.0'), (2, 1, S.OK, 'older firmware, version not told'), (0, 1, S.ABSENT, 'no answer'),
    (0, 0, S.ABSENT, 'no answer'), (0, 2, S.ABSENT, 'no answer'), (3, 1, S.FAIL, 'Wi-Fi module answers with errors'),
    (4, 1, S.ABSENT, 'no answer')])
def test_wifi_then_flash(lib, mode, none, res, text):
    """The module check, then at once the flash: the flash waits for the reply window, so the two never drive MISO together."""
    S.spi(lib)
    S.flash(lib, content(2 * MB))
    lib.t_esp(mode, none)
    before = S.spi_regs(lib)
    r = S.run_check(lib, 'WIFI', during=lambda n: lib.nor_open() == -2 or pytest.fail('flash opened in the reply window'))
    assert r[:2] == (res, text) and r[3] <= 50000
    assert lib.ck_wifi_version() == (b'0.15.0' if mode == 1 else b'')
    assert S.spi_regs(lib)[:5] == before[:5]
    s = S.spi_stats(lib)
    assert s['low_nor'] == s['low_esp'] == 0 and not S.opcodes(lib)      # not one clock for the flash
    assert s['f11'] == 0                                                   # settings are never asked for
    assert S.run_check(lib, 'CAL')[0] == S.OK
    s = S.spi_stats(lib)
    assert s['contention'] == s['viol'] == s['low_esp'] == s['high_nor'] == 0 and s['low_nor'] > 50000
    if mode in (1, 2):                                                     # and the module still answers after the flash
        assert S.run_check(lib, 'WIFI')[0] == S.OK


# ------------------------------------------------------------------ firmware and calibration
def fake_flash(fw_len):
    """A 2 MB flash with a firmware of any length; the checksum comes from tools/fnirsi_iso.py, not from the code under test."""
    r = random.Random(5)
    b = bytearray(r.randbytes(2 * MB))
    iso = bytes(0x1000) + r.randbytes(fw_len) + bytes(36)
    s = fnirsi_iso.compute(iso)
    b[0x58000:0x58000 + fw_len + 36] = iso[0x1000:-36] + struct.pack('>9I', *s)
    return b, s


@pytest.mark.parametrize('n', [4097, 0xE6833, 0x1EB000 - 0x58000 - 36])
def test_firmware_sum_any_length(lib, n):
    b, s = fake_flash(n)
    S.spi(lib)
    S.flash(lib, bytes(b))
    r = S.run_check(lib, 'FIRMWARE')
    f = lib.ck_firmware().contents
    assert r[0] == S.OK and r[3] <= 50000, r
    assert (f.found, f.start, f.end, list(f.sum)) == (1, 0x58000, 0x58000 + n, s)
    k = C.c_uint32()
    assert C.string_at(lib.ck_image(C.byref(k)), k.value) == bytes(b)
    b[0x58000 + n // 3] ^= 1
    S.flash(lib, bytes(b))
    assert S.run_check(lib, 'FIRMWARE')[:2] == (S.FAIL, 'no valid firmware checksum in the flash')
    assert not lib.ck_firmware().contents.found


def test_firmware_reads_differ(lib):
    b, _ = fake_flash(50000)
    S.spi(lib)
    S.flash(lib, bytes(b))
    lib.t_flip(0x123456, 2)                      # the second read of this byte, whoever makes it
    r = S.run_check(lib, 'FIRMWARE')
    assert r[:2] == (S.FAIL, 'two reads of the flash differ near 0x123000')
    assert not lib.ck_image(C.byref(C.c_uint32()))


BLOCKS = {0x1EB000: 0x1000, 0x1EC000: 0x4000, 0x1F0000: 0x2000, 0x1F2000: 0x1000, 0x1FB000: 0x5000}


def test_calibration_blocks(lib):
    b = content(2 * MB)
    S.spi(lib)
    S.flash(lib, b)
    assert S.run_check(lib, 'CAL')[0] == S.OK
    for a, n in BLOCKS.items():
        for v in (b'\xff', b'\0'):
            S.flash(lib, b[:a] + v * n + b[a + n:])
            r = S.run_check(lib, 'CAL')
            assert r[0] == S.FAIL and r[1].startswith('calibration block is empty'), hex(a)
            S.flash(lib, b[:a] + v * (n - 1) + b'\x55' + b[a + n:])
            assert S.run_check(lib, 'CAL')[0] == S.OK
    S.flash(lib, b[:0x1F3000] + b'\xff' * 0x8000 + b[0x1FB000:])           # settings may be empty
    assert S.run_check(lib, 'CAL')[0] == S.OK


@pytest.mark.skipif(not os.path.exists(S.DUMP), reason='own flash dump is not on this PC')
def test_own_dump(lib):
    d = open(S.DUMP, 'rb').read()
    S.spi(lib)
    S.flash(lib, d, sfdp=sfdp(2 * MB))
    i = probe(lib)
    assert (i.bytes, i.wrap) == (2 * MB, 2 * MB)
    assert read_all(lib, 2 * MB) == d
    assert S.run_check(lib, 'FIRMWARE')[:2] == (S.OK, 'checksum at 0x13e832')
    f = lib.ck_firmware().contents
    assert list(f.sum) == fnirsi_iso.compute(d[0x57000:f.end + 36]) == fnirsi_iso.stored(d[:f.end + 36])
    assert S.run_check(lib, 'CAL')[0] == S.OK
