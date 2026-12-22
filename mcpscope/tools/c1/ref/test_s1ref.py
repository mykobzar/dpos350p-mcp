"""Tests of the S1 reference model (C1-A, item 1): the reference reproduces the numbers and examples given in the S1 text.
Each test names the S1 topic the example comes from."""
import os
import sys

import pytest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import s1ref as S  # noqa: E402


# ---------------------------------------------------------------- bus timing table
@pytest.mark.parametrize('msps,t,two,s51,b119', [
    (800, 20.0, 40.0, 2.6, 2.38), (850, 18.8, 37.6, 2.7, 2.24), (950, 16.8, 33.7, 3.0, 2.00), (1000, 16.0, 32.0, 3.2, 1.90)])
def test_a21_table(msps, t, two, s51, b119):
    """Table "Two SCLK clocks and 119 clocks in nanoseconds"."""
    assert round(S.sclk_ns(msps), 1) == t
    assert round(S.tacts_ns(S.STROBE_MIN_TACTS, msps), 1) == two
    assert int(51 / S.sclk_ns(msps) * 10 + 0.5) / 10 == s51          # S1 rounds 2.55 up
    assert round(S.tacts_ns(S.BLANK_TACTS, msps) / 1000, 2) == b119
    assert S.tacts_ns(S.BLANK_TACTS, msps) < S.PE1_FALL_WAIT_NS     # 2.5 us is longer than 119 clocks at all frequencies


@pytest.mark.parametrize('msps,mhz', [(800, 50.0), (850, 53.125), (950, 59.375), (1000, 62.5)])
def test_sclk(msps, mhz):
    assert S.sclk_mhz(msps) == mhz                                   # SCLK frequency


@pytest.mark.parametrize('msps,p2,p3', [(1000, 65.0, 8.4), (950, 68.4, 8.8), (850, 76.5, 9.9), (800, 81.3, 10.5)])
def test_pit2_pit3(msps, p2, p3):
    """Pwr-2, Pwr-3: milliseconds at each frequency; both within 50…100 and 5…15 ms."""
    assert round(S.ms(S.PIT2_TACTS, msps), 1) == p2
    assert round(S.ms(S.PIT3_TACTS, msps), 1) == p3
    assert S.PIT2_RANGE_MS[0] <= S.ms(S.PIT2_TACTS, msps) <= S.PIT2_RANGE_MS[1]
    assert S.PIT3_RANGE_MS[0] <= S.ms(S.PIT3_TACTS, msps) <= S.PIT3_RANGE_MS[1]


@pytest.mark.parametrize('msps,us', [(1000, 100), (950, 105), (850, 118), (800, 125)])
def test_frame_gap(msps, us):
    """Gap between frames after load 6 250 clocks = 100 / 105 / 118 / 125 us."""
    assert round(S.tacts_ns(S.FRAME_GAP_TACTS_RESET, msps) / 1000) == us
    assert S.tacts_ns(S.FRAME_GAP_TACTS_RESET, msps) >= 100_000      # "at least 100 us at any frequency"


def test_timestamp_hours():
    """40 bits of input words — 4.9 hours at 1000 MSa/s, 5.7 at 850."""
    assert round(S.ts_hours(1000), 1) == 4.9
    assert int(S.ts_hours(850) * 10) / 10 == 5.7                     # 5.75 — S1 says "5.7"


# ---------------------------------------------------------------- identification and signature
def test_id_cycle():
    assert S.ID_CYCLE == (0xA5, 0xA5, 0x5A, 0x5A)                    # 0x0001


def test_signature_layout():
    """Signature: "S9", map version = 0x0000 (0x10), build number high byte first, byte 5 = 0, byte 6 — state, byte 7 —
    XOR of bytes 0…6."""
    st = S.st_byte(pressed=False, armed=True, lock=True, off=False, charge=True)
    assert st == 0b10110
    sig = S.signature(0xC301, st)
    assert sig[:2] == b'S9' and sig[2] == 0x10 and sig[3] == 0xC3 and sig[4] == 0x01 and sig[5] == 0 and sig[6] == st
    assert sig[7] == S.xor(sig[:7]) and S.xor(sig) == 0
    assert S.signature_ok(sig) and S.sig_build(sig) == 0xC301
    assert sig[6] & 4                                                # bit 2 — lock


def test_signature_byte7_button_race():
    """Byte 7 is computed from the button at the moment it is read — if it changes between 6 and 7 the checksum does not match."""
    sig = S.signature(0x1234, S.st_byte(0, 0, 0, 0, 0), st_at_byte7=S.st_byte(1, 0, 0, 0, 0))
    assert S.xor(sig) == 1 and not S.signature_ok(sig)


def test_signature_rejects():
    sig = bytearray(S.signature(1, 0))
    assert not S.signature_ok(bytes(sig), maps=(0x11,))              # version not in the list
    sig[1] = ord('8')
    sig[7] = S.xor(sig[:7])
    assert not S.signature_ok(bytes(sig))                            # "S8" — the old exchange


@pytest.mark.parametrize('bit,kw', [(0, 'pressed'), (1, 'armed'), (2, 'lock'), (3, 'off'), (4, 'charge')])
def test_st_byte_bits(bit, kw):
    args = dict(pressed=0, armed=0, lock=0, off=0, charge=0)
    args[kw] = 1
    assert S.st_byte(**args) == 1 << bit                             # byte 6 bit table


# ---------------------------------------------------------------- capability table, state
def test_caps_roundtrip():
    c = S.Caps(kind=S.KIND_FAST, part_ver=3, max_adc_mhz=100, common={'header', 'counter'}, private=0x81,
               depth_words=3072, max_segments=32, trig={'edge'}, gen_len_log2=0, widths={8, 6, 4}, evsrc={'trig', 'timer'})
    b = c.to_bytes()
    assert len(b) == 16 and b[0] == 1 and b[1] == 2 and b[6:8] == bytes([0x00, 0x0C]) and S.xor(b) == 0
    assert b[4] == 0b11000 and b[11] == 0b111 and b[12] == 0b011 and b[13] == b[14] == 0
    p = S.parse_caps(b)
    assert p['depth_words'] == 3072 and p['widths'] == {8, 6, 4} and p['common'] == {'header', 'counter'}


def test_caps_rejects():
    b = bytearray(S.Caps(kind=1).to_bytes())
    b[3] ^= 1
    with pytest.raises(S.S1Violation):
        S.parse_caps(bytes(b))                                       # checksum 0x003F
    b = bytearray(S.Caps(kind=1).to_bytes())
    b[0] = 2
    b[15] = S.xor(b[:15])
    with pytest.raises(S.S1Violation):
        S.parse_caps(bytes(b))                                       # format version


def test_state_bytes():
    assert S.state_bytes(1, 1, 0, 0, 1, 0, 1, 0, 0x13) == bytes([0b01010011, 0x03])   # state bytes


# ---------------------------------------------------------------- exchange
def test_two_byte_address_any_state():
    """Two address bytes give the correct address from any previous state."""
    for prev in ([], [(S.A, 0x0B)], [(S.W, 1)], [(S.R, None)], [(S.A, 0x12), (S.A, 0x34)]):
        t = S.targets(prev + S.exchange_write(0x0021, [7]))
        assert t[-1] == (S.W, 0x0021, None)


def test_one_address_byte():
    """A single byte — 0x00XX after data, after load, after PE1 falls; after an address byte — concatenation."""
    assert S.targets([(S.A, 0x6C), (S.R, None)])[-1][1] == 0x006C                      # after load
    assert S.targets([(S.W, 1), (S.A, 0x03), (S.W, 1)])[-1][1] == 0x0003                # after data
    assert S.targets([(S.A, 0x0B), (S.PE1FALL, None), (S.A, 0x02), (S.W, 0xA5)])[-1][1] == 0x0002
    assert S.targets([(S.A, 0x0B), (S.A, 0x02), (S.W, 0xA5)])[-1][1] == 0x0B02          # concatenation {0B, 02}
    assert S.targets([(S.A, 1), (S.A, 2), (S.A, 3), (S.W, 0)])[-1][1] == 0x0203         # the last two


def test_autoincrement_and_wrap():
    t = S.targets([(S.A, 0xFF), (S.A, 0xFF), (S.W, 1), (S.W, 2)])
    assert [x[1] for x in t[2:]] == [0xFFFF, 0x0000]                                    # after 0xFFFF — 0
    with pytest.raises(S.S1Violation):
        S.exchange_write(0xFFFF, [1, 2])                                                 # does not wrap


def test_ports_and_counter_reset():
    """Port — the address does not advance; the port byte count is first reset by any address byte."""
    ops = S.exchange_read(0x006C, 3) + S.addr_bytes(0x0020) + S.exchange_read(0x006C, 2)
    t = S.targets(ops)
    reads = [x for x in t if x[0] == S.R]
    assert [r[1] for r in reads] == [0x6C] * 5 and [r[2] for r in reads] == [0, 1, 2, 0, 1]


def test_example_read5_from_0020_stops_at_port():
    """Example: "a read of five bytes from 0x0020 would stop at 0x0024"."""
    assert [x[1] for x in S.targets(S.addr_bytes(0x20) + [(S.R, None)] * 5)][2:] == [0x20, 0x21, 0x22, 0x23, 0x24]
    with pytest.raises(S.S1Violation):
        S.exchange_read(0x0020, 5)
    assert len(S.exchange_read(0x0020, 4)) == 6


def test_example_series_from_0b00_refused():
    """Example: "a series from 0x0B00 of length 3 with byte 0xA5 would power off the device" — the series is forbidden."""
    with pytest.raises(S.S1Violation):
        S.exchange_write(0x0B00, [0, 0, 0xA5])
    with pytest.raises(S.S1Violation):
        S.exchange_write(0x0002, [0, 0xA5])                        # through 0x0003
    assert [t[1] for t in S.targets(S.addr_bytes(1) + [(S.W, 0)] * 3)][2:] == [1, 1, 1]   # port 0x0001: does not reach 0x0003
    with pytest.raises(S.S1Violation):
        S.exchange_write(0x006C, [1, 1])                            # power register — only a separate 1-byte exchange
    assert S.exchange_write(0x0003, [0xA5]) == [(S.A, 0), (S.A, 3), (S.W, 0xA5)]   # Pwr-5 by a separate exchange
    assert S.exchange_write(0x006C, [1]) == [(S.A, 0), (S.A, 0x6C), (S.W, 1)]      # Pwr-4


def test_le_bytes():
    assert S.le_bytes(0x1234, 2) == [0x34, 0x12]                    # low byte first


# ---------------------------------------------------------------- frame header
def test_header_layout_and_parse():
    h = S.Header(kind=S.FRAME_FAST, flags=S.FLAG_FRAC, frame_no=0xBEEF, ts_word=0x12_3456_789A, src_idx=7, shift=2,
                 event_word=1520, frac=0x80)
    b = h.to_bytes()
    assert b[:2] == b'\x46\x23' and b[2] == 0x13 and b[3] == 1 and b[4:6] == b'\xEF\xBE'
    assert b[6:11] == bytes([0x9A, 0x78, 0x56, 0x34, 0x12]) and b[11] == 0x27 and b[12:14] == bytes([0xF0, 0x05])
    assert b[14] == 0x80 and S.xor(b) == 0
    assert S.parse_header(b) == h
    assert S.event_sample(h) == 1520 * 16 + 7                         # one formula
    h2 = S.Header(S.FRAME_FAST, S.FLAG_TWOCH, 0, 0, 7, 0, 10)
    assert S.event_sample(h2) == 87                                  # × 8 with two channels


def test_header_rules():
    with pytest.raises(S.S1Violation):
        S.Header(S.FRAME_FAST, S.FLAG_TWOCH, 0, 0, 8, 0, 0).to_bytes()            # 0…7 with two channels
    with pytest.raises(S.S1Violation):
        S.Header(S.FRAME_FAST, S.FLAG_AUTO, 0, 0, 3, 0, 0).to_bytes()             # "auto": byte 11 = 0
    with pytest.raises(S.S1Violation):
        S.Header(S.FRAME_FAST, 0, 0, 0, 0, 0, S.NO_EVENT).to_bytes()              # 0xFFFF — stream only
    assert S.frame_gap(65535, 0) == 1                                              # modulo 65 536
    assert 6079 < 1 << 16                                                          # the largest frame fits


# ---------------------------------------------------------------- frame
@pytest.mark.parametrize('bits,L,samples', [(8, 3040, 48640), (6, 4050, 64800), (4, 6079, 97264)])
def test_b3_table_max_frame(bits, L, samples):
    """Table "Consequences with 3 072 words of memory": the largest frame and samples."""
    assert S.max_frame_L(bits, 3072) == L and L * 16 == samples


def test_b3_table_examples():
    assert S.mem_words(3040, 8) + 32 == 3072                                       # 8 bits: 3 040 + 32 = 3 072
    assert S.frame_fits(1520, 1519, 8, 3072) and not S.frame_fits(1520, 1520, 8, 3072)
    assert S.mem_words(4053, 6) == 3040 and S.mem_words(4054, 6) == 3041           # 6 bits, s = 3
    assert S.frame_fits(2025, 2024, 6, 3072)
    assert S.mem_words(6080, 4) == 3040 and S.mem_words(6081, 4) == 3041           # 4 bits, s = 1
    assert S.frame_fits(3040, 3038, 4, 3072)
    assert S.max_frame_L(8, 96) == 64 and 64 * 16 == 1024                          # 32 segments of 96 words


def test_b4_full_frame_example():
    """'Full frame 3 040 words + header = 8 lines = 49 152 bytes = 0.41 ms'."""
    data = S.pack_one_channel([i & 0xFF for i in range(3040 * 16)], 8)
    h = S.Header(S.FRAME_FAST, 0, 5, 1000, 3, 0, 1520)
    f = S.fast_frame(h, data)
    assert S.frame_lines(3040) == 8 and len(f) == 49152 and round(S.unload_ms(len(f)), 2) == 0.41
    assert f[:16] == h.to_bytes() and f[16:32] == bytes(range(16))                 # word byte 0 — the earliest
    assert f[16 + 3040 * 16:] == bytes(49152 - 16 - 3040 * 16)                     # zero padding


def test_b4_32_segments_example():
    """'32 segments of 64 words — 32 frames of one line = 196 608 bytes: 1.66 ms … about 4.9 ms'."""
    total = 0
    for k in range(32):
        f = S.fast_frame(S.Header(S.FRAME_FAST, 0, k, 0, 0, 0, 10), S.pack_one_channel([0] * (64 * 16), 8))
        assert len(f) == S.LINE_BYTES
        total += len(f)
    assert total == 196608 and round(S.unload_ms(total), 2) == 1.66
    assert round(S.unload_ms(total) + 31 * S.tacts_ns(S.FRAME_GAP_TACTS_RESET, 950) / 1e6, 1) == 4.9


def test_b2_packing_6_4():
    """6 bits — 64 samples in three words, the first in the low bits; 4 bits — 32 per word; rounding; shift s."""
    assert S.round_code(255, 6) == 63 and S.round_code(1, 6) == 0 and S.round_code(2, 6) == 1
    assert S.round_code(255, 4) == 15 and S.round_code(8, 4) == 1
    d6 = S.pack_one_channel([4 * (i % 64) for i in range(64)], 6)
    assert len(d6) == 48 and int.from_bytes(d6, 'little') & 63 == 0 and (int.from_bytes(d6, 'little') >> 6) & 63 == 1
    d4 = S.pack_one_channel([16 * (i % 16) for i in range(32)], 4)
    assert len(d4) == 16 and d4[0] == 0x10                                          # the first two: 0, 1
    d4s = S.pack_one_channel([0x10] * 16, 4, shift=1, before=[0xF0] * 16)          # s = 1: frame from bit 64
    assert len(d4s) == 16 and d4s[:8] == b'\xFF' * 8 and d4s[8:] == b'\x11' * 8
    assert S.lines_for_setup(1520, 1519, 8) == 8 and S.lines_for_setup(2025, 2024, 6) == 8
    with pytest.raises(S.S1Violation):
        S.pack_one_channel([0] * 16, 8, shift=1, before=[0] * 16)                  # at 8 bits s = 0


def test_reset_values():
    """Values after load: gap between frames 6 250, positions 1400/1400/2600/3600, one channel."""
    rv = S.RESET_VALUES
    assert rv[0x0A30] | rv[0x0A31] << 8 == 6250 and rv[0x0308] == 1
    assert [rv[a] | rv[a + 1] << 8 for a in (0x0310, 0x0312, 0x0314, 0x0316)] == [1400, 1400, 2600, 3600]
