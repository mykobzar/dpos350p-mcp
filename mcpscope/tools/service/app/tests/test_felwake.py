"""The wake program (fel/felwake.bin) in Unicorn over a model of SPI0 and the flash chip (felemu.py)."""
import os
import struct
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
FEL = os.path.join(os.path.dirname(HERE), 'fel')
sys.path[:0] = [HERE, FEL]
from felemu import Cpu, Flash  # noqa: E402

DATA = bytes((i * 7 + (i >> 8) * 13 + 1) & 0xFF for i in range(1 << 21))
MAGIC, ID, READ, LEAVE, OK, REQUEST, BUS, SILENT = 0x57414B45, 1, 2, 3, 0, 1, 2, 3


def start(**kw):
    c = Cpu(Flash(DATA, **kw))
    c.write(0x8000, open(os.path.join(FEL, 'felwake.bin'), 'rb').read())
    return c


def run(c, action, addr=0, n=0, magic=MAGIC):
    c.write(0x9000, struct.pack('<8I', magic, action, addr, n, 0xFFFFFFFF, 0, 0, 0))
    c.execute(0x8000)
    assert c.errors == []
    assert set(c.flash.ops) <= {0xAB, 0x9F, 0x03}
    m, _a, _b, _c, status, jedec, _w, tcr = struct.unpack('<8I', c.read(0x9000, 32))
    assert m == ~magic & 0xFFFFFFFF
    return status, jedec, tcr


def test_binary_is_built_from_the_source(tmp_path):
    import build_fel
    build_fel.build(str(tmp_path))
    assert (tmp_path / 'felwake.bin').read_bytes() == open(os.path.join(FEL, 'felwake.bin'), 'rb').read()


def test_wake():
    c = start()
    status, jedec, tcr = run(c, ID)
    assert (status, jedec, c.flash.asleep, c.flash.ops[0]) == (OK, 0xEF4015, False, 0xAB)
    # the state xfel starts from: idle, chip select high, mode 0, bit 13 clear, module clock on
    assert tcr == c.reg[0x01C68008] == 0xC4 and c.reg[0x01C200A0] >> 31 and not c.wdog


def test_second_try():
    assert run(start(wakes_after=2), ID)[0] == OK


@pytest.mark.parametrize('miso', [0, 0xFF])
@pytest.mark.parametrize('action', [ID, READ, LEAVE])
def test_silent_chip(action, miso):
    c = start(silent=True, miso=miso)
    assert run(c, action, 0, 16)[0] == SILENT
    assert not c.wdog                                         # no reset: the device would come back here again


@pytest.mark.parametrize('addr, n', [(0, 0x4000), (0x1FC001, 0x3FFF), (0x12345, 1), (0x1FFFFF, 1)])
def test_read(addr, n):
    c = start(asleep=False)
    c.write(0xA000, b'\x5A' * 0x4000)
    assert run(c, READ, addr, n)[0] == OK
    assert c.read(0xA000, 0x4000) == DATA[addr:addr + n].ljust(0x4000, b'\x5A')


@pytest.mark.parametrize('action, addr, n', [(0, 0, 0), (4, 0, 0), (0xB9, 0, 0), (READ, 0, 0), (READ, 0, 0x4001), (READ, 0xFFFFFF, 2),
                                             (READ, 0x1000000, 1), (READ, 0xFFFFFFFF, 1)])
def test_bad_request(action, addr, n):
    c = start()
    assert run(c, action, addr, n)[0] == REQUEST
    assert c.flash.ops == [] and not c.wdog


def test_no_magic():
    c = start()
    c.write(0x9000, bytes(32))
    c.execute(0x8000)
    assert c.flash.ops == [] and c.read(0x9000, 32) == bytes(32)


def test_leave():
    c = start()
    assert run(c, LEAVE)[0] == OK
    assert not c.flash.asleep and c.reset_armed()


def test_controller_stuck():
    c = start()
    c.stuck = True
    assert run(c, LEAVE)[0] == BUS and not c.wdog
