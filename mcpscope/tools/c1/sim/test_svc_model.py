"""Check of the service-part model itself (svcmodel.py) — scenarios "signature, capabilities, power and button"
and that the model sees the violations attributed to it (otherwise the loader and stock firmware tests prove nothing).
The CPU here is a short Python driver with knobs (strobe width, number of address bytes, order of D and PE2)."""
import os
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import svcmodel as M  # noqa: E402

sys.path.insert(0, os.path.join(HERE, '..', 'ref'))
import s1ref as S  # noqa: E402


class Cpu:
    """Exchange per the S1 bus with knobs: lo/hi — strobe ns; d_first — D outputs before PE2 = 1 (like the stock firmware)."""

    def __init__(self, b, lo=1000, hi=1000, d_first=False, rd_wait=1000):
        self.b, self.lo, self.hi, self.d_first, self.rd_wait = b, lo, hi, d_first, rd_wait
        M.cpu_after_stock(b)
        self.dout = False

    def dat(self, mask, val):
        self.b.write(M.PE_DAT, (self.b.read(M.PE_DAT) & ~mask) | val)

    def put(self, cmd, byte):
        b = self.b
        if not self.dout:
            if self.d_first:
                b.write(M.PE_CFG1, 0x11111111)
                self.dat(4, 4)
            else:
                self.dat(4, 4)
                b.advance(1000)
                b.write(M.PE_CFG1, 0x11111111)
            self.dout = True
        self.dat(0xFF08, (byte << 8) | (8 if cmd else 0))
        self.dat(1, 0)
        b.advance(self.lo)
        self.dat(1, 1)
        b.advance(self.hi)

    def idle(self):
        self.b.write(M.PE_CFG1, 0)
        self.dout = False
        self.dat(8, 0)
        self.dat(4, 0)

    def addr(self, a, n=2):
        if n == 2:
            self.put(1, a >> 8)
        self.put(1, a & 0xFF)

    def wr(self, a, data, n=2):
        self.addr(a, n)
        for x in data:
            self.put(0, x)
        self.idle()

    def rd(self, a, k, n=2):
        self.addr(a, n)
        self.idle()
        out = []
        for _ in range(k):
            self.dat(1, 0)
            self.b.advance(self.lo)
            self.dat(1, 1)
            self.b.advance(self.rd_wait)
            out.append((self.b.read(M.PE_DAT) >> 8) & 0xFF)
        return out

    def pe1_pulse(self, wait_ns=S.PE1_FALL_WAIT_NS):
        """Enter streaming and leave per P-E3 (inputs, 1 us, PE1 = 1; inputs with pulls, PE1 = 0, wait)."""
        b = self.b
        b.write(M.PE_PUL0, 0xA1)
        b.write(M.PE_CFG0, 0x77770010)
        b.advance(1000)
        self.dat(2, 2)
        b.advance(5000)
        self.dat(2, 0)
        b.advance(wait_ns)
        self.dat(0xD, 1)
        b.write(M.PE_CFG0, 0x77771111)
        b.write(M.PE_PUL0, 0)


def tags(b):
    return set(e[1] for e in b.events)


def test_model_reads_match_ref():
    """Model replies — byte for byte the reference (0x0000, 0x0001 wrapping, 0x0010/11, date, table, signature)."""
    caps = S.Caps(kind=S.KIND_FAST, common={'header', 'counter'}, depth_words=3072, max_segments=32).to_bytes()
    b = M.Bench(M.Svc(build=0xC3A1, caps=caps, date=0x20261128, msps=950))
    c = Cpu(b)
    assert c.rd(0x0000, 1) == [S.MAP_VERSION]
    assert c.rd(0x0001, 6) == list(S.ID_CYCLE) + [0xA5, 0xA5]
    assert c.rd(0x0010, 2) == [0xA1, 0xC3]
    assert c.rd(0x0018, 4) == [0x28, 0x11, 0x26, 0x20]
    assert bytes(c.rd(0x0030, 16)) == caps
    assert bytes(c.rd(0x006C, 9)) == S.signature(0xC3A1, b.svc.st()) + b'S'   # port wraps around
    assert tags(b) == set()


def test_scratch_autoinc_port_counter():
    """Test registers with auto-increment; port 0x0024 and count 0x0025/26 (latch); count reset."""
    b = M.Bench(M.Svc())
    c = Cpu(b, lo=40, hi=40)                                # 2 SCLK cycles at 950 — 33.7 ns; 40 — with margin
    c.wr(0x0020, [1, 2, 3, 4])
    assert c.rd(0x0020, 4) == [1, 2, 3, 4]
    c.wr(0x0024, list(range(300)) and [x & 0xFF for x in range(300)])
    assert c.rd(0x0024, 3) == [299 & 0xFF] * 3
    assert c.rd(0x0025, 2) == [300 & 0xFF, 300 >> 8]
    c.wr(0x0025, [0])
    assert c.rd(0x0025, 2) == [0, 0]
    assert tags(b) == set()


def test_model_flags_short_strobe_and_addr1():
    b = M.Bench(M.Svc(msps=950))
    c = Cpu(b, lo=20, hi=20)                                # < 2 SCLK cycles
    c.wr(0x0020, [7])
    assert 'STROBE_SHORT' in tags(b)
    b = M.Bench(M.Svc(msps=None))
    c = Cpu(b, lo=500, hi=500)                              # without the ADC clock < 1 us
    c.rd(0x0001, 1)
    assert 'STROBE_SHORT' in tags(b)
    b = M.Bench(M.Svc())
    c = Cpu(b)
    c.wr(0x20, [9], n=1)
    assert 'ADDR1' in tags(b)


def test_model_flags_d_contention_like_stock():
    """Port E rules: D outputs before PE2 = 1 with PE1 = PE2 = PE3 = 0 — contention on D (the stock firmware does this)."""
    b = M.Bench(M.Svc())
    c = Cpu(b, d_first=True)
    c.wr(0x0020, [1])
    assert 'CONTENTION_D' in tags(b)


def test_model_blank_after_pe1_fall():
    """After PE1 falls, strobes are not accepted for 119 clocks and a started address is forgotten."""
    b = M.Bench(M.Svc(msps=950))
    c = Cpu(b, lo=100, hi=100)
    c.wr(0x0021, [0x11])
    c.put(1, 0x0B)                                         # broken-off exchange: address byte
    c.idle()
    c.pe1_pulse(wait_ns=500)                               # the CPU did not wait 2.5 us
    c.wr(0x0021, [0x22], n=1)
    assert 'BLANK_DROP' in tags(b)
    b = M.Bench(M.Svc(msps=950))
    c = Cpu(b, lo=100, hi=100)
    c.put(1, 0x0B)
    c.idle()
    c.pe1_pulse()
    c.wr(0x0022, [0x33], n=1)                              # a single byte after PE1 fell — 0x0022, not 0x0B22
    assert c.rd(0x0022, 1) == [0x33] and 'BLANK_DROP' not in tags(b)


def test_power_on_with_button_pressed():
    """Test-list row "load with the button pressed" (Pwr-1, Pwr-3): hold is on; a press from load does not power off."""
    b = M.Bench(M.Svc(msps=950))
    b.button(True)
    b.advance(500e6)
    assert b.hold() and not b.svc.armed
    b.button(False)
    b.advance(S.ms(S.PIT3_TACTS, 950) * 1e6 - 1e5)
    assert not b.svc.armed
    b.advance(2e5)
    assert b.svc.armed


@pytest.mark.parametrize('msps', [850, 950, 1000])
def test_press_70ms(msps):
    """Test-list row "70 ms press" (Pwr-2): shorter than 0x3E0000 clocks — no power off, longer — powers off."""
    b = M.Bench(M.Svc(msps=msps))
    b.advance(20e6)
    t2 = S.ms(S.PIT2_TACTS, msps) * 1e6
    b.button(True)
    b.advance(t2 - 1e5)
    b.button(False)
    assert b.hold()
    b.advance(20e6)
    b.button(True)
    b.advance(t2 + 1e5)
    assert not b.hold()


def test_lock_and_off_values():
    """Test-list rows "lock", "power off by 0xA5 and non-0xA5" (Pwr-4, Pwr-5); 0x0B00, 0x0B02 — the same registers."""
    b = M.Bench(M.Svc(msps=950))
    c = Cpu(b)
    b.advance(20e6)
    c.wr(0x0B00, [1])
    assert b.svc.lock and c.rd(0x0B01, 1)[0] & 4 and c.rd(0x0040, 1)[0] & 0x20
    for v in (0x01, 0x00, 0xFF, 0x5A):
        c.wr(0x0003, [v])
        c.wr(0x0B02, [v])
    assert b.hold()
    c.wr(0x0B02, [0xA5])
    assert not b.hold() and b.svc.lock                     # also while locked


def test_no_adc_clock_a23():
    """Test-list row "no ADC clock": slow exchange — 0x0001, 0x006C, 0x0002, 0x0030, 0x0040 are read, 0x006C and 0x0003
    are written; the rest — 0; the "no clocks" flag — bits 0, 1 of register 0x0040; the button works (Pwr-6)."""
    caps = S.Caps(kind=S.KIND_FAST).to_bytes()
    b = M.Bench(M.Svc(msps=None, caps=caps, charge=True, build=0x0102))
    c = Cpu(b)
    assert c.rd(0x0001, 4) == list(S.ID_CYCLE)
    assert bytes(c.rd(0x006C, 8)) == S.signature(0x0102, b.svc.st())
    assert c.rd(0x0002, 1) == [1]
    assert c.rd(0x0030, 1) == [1]
    st = c.rd(0x0040, 1)[0]
    assert st & 3 == 0 and st & 0x40
    c.wr(0x0020, [5])
    assert c.rd(0x0020, 1) == [0] and c.rd(0x0010, 1) == [0]
    c.wr(0x006C, [1])
    assert b.svc.lock
    c.wr(0x006C, [0])
    b.advance(20e6)
    b.button(True)
    b.advance(80e6)
    assert not b.hold()
    assert tags(b) == set()
