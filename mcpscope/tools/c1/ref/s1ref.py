"""Reference model of the "FPGA design ↔ CPU" boundary per the S1 interface spec.

Builds, from the S1 text (and only from it), the bytes of:
  * the 0x006C signature, the 0x0001 reply, the button state byte (Pwr-7);
  * the capability table 0x0030…0x003F and the state 0x0040/0x0041;
  * the frame header and the frame on the bus (header, data words, padding to a full line);
  * register exchange sequences of the new exchange: two-byte address, auto-increment, ports;
and computes the bus, power, streaming and CPU timings in SCLK clocks and nanoseconds.

Each rule follows S1. Where S1 is silent or contradicts itself, the reference does not choose for the spec:
the function raises S1Open, it does not take a "default".
Used by: the simulation bench (mcpscope/tools/c1/sim/gen_vectors.py), the model of the FPGA design's service part
(mcpscope/tools/c1/sim/svcmodel.py), the loader and stock firmware tests (mcpscope/tools/c1/sim/test_*.py).
"""
from __future__ import annotations

import math
import os
import sys
from dataclasses import dataclass, field

_HOST = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..', '..', 'host')
if _HOST not in sys.path:
    sys.path.insert(0, _HOST)
from dpos2.frame_header import (FLAG_AUTO, FLAG_FRAC, FLAG_LOCKLOST, FLAG_MISSED, FLAG_NOTRIG, FLAG_OVERFLOW,  # noqa: E402,F401
                                FLAG_TWOCH, FRAME_FAST, FRAME_STREAM, FRAME_STREAM_RICE, HDR_MAGIC, HDR_VERSION,
                                NO_EVENT, Header, S1Violation, event_sample, frame_gap, le_bytes, parse_header, xor)

# ---------------------------------------------------------------- bus clocks
# SCLK = sample rate / 16; acceptance — 850, 950, 1000; 800 — the lower bound.
MSPS = (800, 850, 950, 1000)


def sclk_mhz(msps: float) -> float:
    """SCLK = sample rate / 16."""
    return msps / 16.0


def sclk_ns(msps: float) -> float:
    return 1000.0 / sclk_mhz(msps)


def tacts_ns(n: float, msps: float) -> float:
    return n * sclk_ns(msps)


STROBE_MIN_TACTS = 2          # low and high strobe level with the ADC clock running, SCLK clocks
SLOW_STROBE_NS = 1000         # without the ADC clock and always for the loader — low and high ≥ 1 us
READ_AFTER_STROBE_NS = 1000   # the CPU reads D no earlier than 1 us after the strobe
READ_READY_TACTS = 5          # the design puts the byte out 5 SCLK clocks after the strobe
BLANK_TACTS = 119             # after PE1 falls strobes are not accepted (text before the C1/F1 edit per the port E rules)
PE1_FALL_WAIT_NS = 2500       # the CPU waits ≥ 2.5 us after PE1 = 0
ID_READY_MS = 100             # from load to the reply to 0x0001 ≤ 100 ms
PIT2_TACTS = 0x3E0000         # Pwr-2: a longer press — power off by the button
PIT3_TACTS = 1 << 19          # Pwr-3: released this long in a row — power off by the button is armed
PIT2_RANGE_MS = (50.0, 100.0)  # "Why Pwr-6": timings at another clock — within these limits
PIT3_RANGE_MS = (5.0, 15.0)
FRAME_GAP_TACTS_RESET = 6250  # gap between frames after load, SCLK clocks
LINE_GAP_PCLK = 32            # gap between lines — 32 streaming clocks
LINE_BYTES = 6144             # line length, bytes
WORD_BYTES = 16               # memory word — 128 bits
WORDS_PER_LINE = LINE_BYTES // WORD_BYTES   # 384
MAX_LINES = 8191              # lines per frame — at most 8 191
OUT_MBPS_950 = 118.75         # readout speed at 950 MSa/s


def ms(tacts: int, msps: float) -> float:
    return tacts * sclk_ns(msps) / 1e6


class S1Open(NotImplementedError):
    """S1 does not define this (or contradicts itself): the reference does not choose."""


# ---------------------------------------------------------------- identification
MAP_VERSION = 0x10            # 0x0000 — common map version of this S1 edition
ID_CYCLE = (0xA5, 0xA5, 0x5A, 0x5A)   # 0x0001 — A5 A5 5A 5A wrapping around
SIG_LETTERS = (0x53, 0x39)    # "S9"
STOCK_ID8 = (0xA5, 0xA5, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A)  # not S1: stock design reply (fpga_id.c:44)

# Ports of the common part; S1 names no own ports for the FAST private part.
PORTS = frozenset({0x0001, 0x0024, 0x006C, 0x0103, 0x0104})
# Power registers: a write series does not pass through them.
POWER_REGS = frozenset({0x0003, 0x006C, 0x0B00, 0x0B01, 0x0B02})


def st_byte(pressed: bool, armed: bool, lock: bool, off: bool, charge: bool) -> int:
    """Signature byte 6 (the same — 0x0B01, Pwr-7): bit 0 button pressed, 1 power off armed, 2 lock in effect,
    3 power off requested, 4 input of pin 5 (charge flag), 5…7 — 0."""
    return (int(bool(pressed)) | int(bool(armed)) << 1 | int(bool(lock)) << 2 | int(bool(off)) << 3
            | int(bool(charge)) << 4)


def signature(build: int, st: int, map_ver: int = MAP_VERSION, st_at_byte7: int | None = None) -> bytes:
    """8 signature bytes. Byte 7 — XOR of bytes 0…6; it is computed from the button state at the moment of reading
    byte 7 (st_at_byte7), which may differ from byte 6."""
    b = [SIG_LETTERS[0], SIG_LETTERS[1], map_ver & 0xFF, (build >> 8) & 0xFF, build & 0xFF, 0, st & 0xFF]
    s7 = st if st_at_byte7 is None else st_at_byte7
    b.append(xor(b[:6]) ^ (s7 & 0xFF))
    return bytes(b)


def signature_ok(sig: bytes, maps=(MAP_VERSION,)) -> bool:
    """Valid signature: letters "S9", checksum matches, map version from the list."""
    return len(sig) == 8 and tuple(sig[:2]) == SIG_LETTERS and xor(sig) == 0 and sig[2] in maps


def sig_build(sig: bytes) -> int:
    """Build number — bytes 3, 4, high byte first (the only exception to "low byte first")."""
    return sig[3] << 8 | sig[4]


# ---------------------------------------------------------------- capability table
KIND_BASE, KIND_FAST, KIND_STREAM, KIND_MID, KIND_GEN = 1, 2, 3, 4, 5
COMMON_BITS = {'gen': 0, 'corr': 1, 'dly_read': 2, 'header': 3, 'counter': 4, 'ch2': 5}
TRIG_BITS = {'edge': 0, 'window': 1, 'width': 2, 'runt': 3, 'timeout': 4, 'slope': 5, 'logic': 6, 'seq': 7}
WIDTH_BITS = {8: 0, 6: 1, 4: 2}
EVSRC_BITS = {'trig': 0, 'timer': 1, 'gen': 2}


@dataclass
class Caps:
    """16 bytes 0x0030…0x003F."""
    kind: int
    part_ver: int = 0
    max_adc_mhz: int = 100
    common: set = field(default_factory=set)        # names from COMMON_BITS
    private: int = 0                                 # 0x0035: bits depend on the kind (FAST)
    depth_words: int = 0                             # 0x0036/37, words of 128 bits; 0 — no frame memory
    max_segments: int = 0                            # 0x0038
    trig: set = field(default_factory=set)           # 0x0039
    gen_len_log2: int = 0                            # 0x003A
    widths: set = field(default_factory=lambda: {8})  # 0x003B
    evsrc: set = field(default_factory=set)          # 0x003C

    def to_bytes(self) -> bytes:
        def bits(names, table):
            v = 0
            for n in names:
                v |= 1 << table[n]
            return v
        if not 1 <= self.kind <= 5:
            raise S1Violation('capability table 0x0031: design kind 1…5')
        b = [1, self.kind, self.part_ver & 0xFF, self.max_adc_mhz & 0xFF, bits(self.common, COMMON_BITS),
             self.private & 0xFF, self.depth_words & 0xFF, (self.depth_words >> 8) & 0xFF, self.max_segments & 0xFF,
             bits(self.trig, TRIG_BITS), self.gen_len_log2 & 0xFF, bits(self.widths, WIDTH_BITS),
             bits(self.evsrc, EVSRC_BITS), 0, 0]
        b.append(xor(b))
        return bytes(b)


def parse_caps(b: bytes) -> dict:
    """Parse the table; failure — S1Violation (wrong 0x003F checksum, format version not 1, 0x003D/3E not 0,
    bits 6, 7 of 0x0034 not 0)."""
    if len(b) != 16:
        raise S1Violation('capability table: 16 bytes')
    if xor(b) != 0:
        raise S1Violation('capability table 0x003F: XOR of bytes 0x0030…0x003E does not match')
    if b[0] != 1:
        raise S1Violation('capability table 0x0030: table format version must be 1')
    if b[13] or b[14]:
        raise S1Violation('capability table 0x003D, 0x003E must be 0')
    if b[4] & 0xC0:
        raise S1Violation('capability table 0x0034: bits 6, 7 must be 0')
    if not 1 <= b[1] <= 5:
        raise S1Violation('capability table 0x0031: design kind 1…5')
    inv = lambda v, t: {n for n, i in t.items() if v >> i & 1}  # noqa: E731
    return dict(kind=b[1], part_ver=b[2], max_adc_mhz=b[3], common=inv(b[4], COMMON_BITS), private=b[5],
                depth_words=b[6] | b[7] << 8, max_segments=b[8], trig=inv(b[9], TRIG_BITS), gen_len_log2=b[10],
                widths=inv(b[11], WIDTH_BITS), evsrc=inv(b[12], EVSRC_BITS))


# ---------------------------------------------------------------- state
def state_bytes(locked, started, out_en, pressed, armed, lock, charge, lost, starts) -> bytes:
    """0x0040 — bits 0…7; 0x0041 — number of clock starts since load, low 4 bits."""
    b40 = (int(bool(locked)) | int(bool(started)) << 1 | int(bool(out_en)) << 2 | int(bool(pressed)) << 3
           | int(bool(armed)) << 4 | int(bool(lock)) << 5 | int(bool(charge)) << 6 | int(bool(lost)) << 7)
    return bytes([b40, starts & 0x0F])


# ---------------------------------------------------------------- register exchange
A, W, R, PE1FALL, RESET = 'A', 'W', 'R', 'PE1FALL', 'RESET'   # address byte, data byte, read, PE1 falling, load


@dataclass
class BusState:
    """State of the design's address logic: address, "the previous byte was an address byte", port byte counts."""
    addr: int = 0
    last_addr_byte: bool = False      # False — after the design loads, after data, after PE1 falls
    port_n: dict = field(default_factory=dict)

    def step(self, op, byte=None):
        """Apply one strobe; → (kind, register address, port byte number or None)."""
        if op == RESET:
            self.addr, self.last_addr_byte, self.port_n = 0, False, {}
            return (RESET, None, None)
        if op == PE1FALL:
            self.last_addr_byte = False           # "forgets the started address" after PE1 falls
            return (PE1FALL, None, None)
        if op == A:
            # the last two address bytes take effect; a single byte — 0x00XX, only if preceded by data,
            # load or PE1 falling
            self.addr = ((self.addr << 8) | byte) & 0xFFFF if self.last_addr_byte else byte & 0xFF
            self.last_addr_byte = True
            self.port_n = {}                      # port byte count — first reset by any address byte
            return (A, self.addr, None)
        if op in (W, R):
            a = self.addr
            n = None
            if a in PORTS:
                n = self.port_n.get(a, 0)
                if op == R:
                    self.port_n[a] = n + 1        # port count — on reads (S1 is silent about writes to a port)
            else:
                self.addr = (a + 1) & 0xFFFF      # after each data byte +1; after 0xFFFF — 0x0000
            self.last_addr_byte = False
            return (op, a, n)
        raise ValueError(op)


def addr_bytes(addr: int):
    """Each exchange — from two address bytes, high byte first."""
    return [(A, (addr >> 8) & 0xFF), (A, addr & 0xFF)]


def _run_targets(addr: int, n: int):
    out, a = [], addr
    for _ in range(n):
        out.append(a)
        if a in PORTS:
            continue
        a = (a + 1) & 0xFFFF
    return out


def check_run(addr: int, n: int, write: bool):
    """Restrictions for a series of n bytes from addr. → list of addresses the bytes go to.
    - a write series does not pass through 0x0003, 0x006C, 0x0B00…0x0B02 (only a separate exchange into one power register);
    - a series does not wrap 0xFFFF → 0x0000;
    - a series does not continue through a port (the address stops at a port); an exchange started at a port goes entirely into the port."""
    if n < 1:
        raise S1Violation('empty exchange')
    t = _run_targets(addr, n)
    if addr not in PORTS:
        if addr + n - 1 > 0xFFFF:
            raise S1Violation('series wraps 0xFFFF → 0x0000')
        for a in t[1:]:
            if a in PORTS:
                raise S1Violation(f'series from 0x{addr:04X} of length {n} continues through port 0x{a:04X}')
    if write:
        hits = [a for a in t if a in POWER_REGS]
        if hits and n != 1:
            raise S1Violation(f'write series from 0x{addr:04X} of length {n} passes through power register '
                              f'0x{hits[0]:04X}; power registers only by a separate exchange')
    return t


def exchange_write(addr: int, data) -> list:
    """Write exchange: two address bytes, then data bytes (low byte first is the caller's business)."""
    data = list(data)
    check_run(addr, len(data), True)
    return addr_bytes(addr) + [(W, b & 0xFF) for b in data]


def exchange_read(addr: int, n: int) -> list:
    check_run(addr, n, False)
    return addr_bytes(addr) + [(R, None)] * n


def targets(ops, st: BusState | None = None):
    """Where the design puts each strobe of the sequence. → [(kind, address, port byte number)]."""
    st = st or BusState()
    return [st.step(op, b) for op, b in ops]


# ---------------------------------------------------------------- frame header
# Header, parse_header, event_sample, frame_gap, FLAG_*, FRAME_* — in one place: host/dpos2/frame_header.py (P-10 Z2); imported here.


# ---------------------------------------------------------------- FAST frame
S_MAX = {8: 0, 6: 3, 4: 1}       # max shift per bit width
SEG_GUARD = 32                    # reserve of 32 memory words in each segment


def mem_words(L: int, bits: int) -> int:
    """M(L) — memory words for L input words from a group boundary: L, ⌈3L/4⌉, ⌈L/2⌉."""
    if bits == 8:
        return L
    if bits == 6:
        return -(-3 * L // 4)
    if bits == 4:
        return -(-L // 2)
    raise S1Violation('bit width must be 8, 6 or 4')


def frame_fits(pre: int, post: int, bits: int, seg_len: int) -> bool:
    """M(before + after + 1 + s_max) + 32 ≤ segment length."""
    return mem_words(pre + post + 1 + S_MAX[bits], bits) + SEG_GUARD <= seg_len


def max_frame_L(bits: int, seg_len: int) -> int:
    """Largest L = before + after + 1."""
    L = 0
    while mem_words(L + 1 + S_MAX[bits], bits) + SEG_GUARD <= seg_len:
        L += 1
    return L


def frame_lines(mem_words_frame: int) -> int:
    """Lines per frame = ⌈(frame memory words + 1) / 384⌉ (the header is one word)."""
    n = -(-(mem_words_frame + 1) // WORDS_PER_LINE)
    if n > MAX_LINES:
        raise S1Violation('at most 8 191 lines per frame')
    return n


def lines_for_setup(pre: int, post: int, bits: int) -> int:
    """The number of lines is set before readout — from the largest shift s_max."""
    return frame_lines(mem_words(pre + post + 1 + S_MAX[bits], bits))


def round_code(code: int, bits: int) -> int:
    """Rounding of an 8-bit code: 6 bits — (code + 2) / 4, at most 63; 4 bits — (code + 8) / 16, at most 15."""
    if bits == 8:
        return code & 0xFF
    if bits == 6:
        return min((code + 2) // 4, 63)
    if bits == 4:
        return min((code + 8) // 16, 15)
    raise S1Violation('bit width must be 8, 6 or 4')


def pack_one_channel(codes, bits: int, shift: int = 0, before=()) -> bytes:
    """Packing of one channel's samples (input words of 16 samples) into 128-bit memory words.
    8 bits — 16 samples per word, byte 0 is the earliest; 6 bits — 64 samples in three consecutive words (a 384-bit group),
    the first in the low bits; 4 bits — 32 samples per word, the first in the low bits. Shift s: in the first group, before
    the frame there are s input words — "memory words as they are", i.e. samples written by the ring before the frame; their
    codes are passed in before (16·s samples). The frame starts at bit 96·s of the group (6 bits), 64·s of the word (4 bits).
    Length — M(L + s) memory words."""
    codes, before = list(codes), list(before)
    if len(codes) % 16:
        raise S1Violation('a frame is a whole number of 16-sample input words')
    if not 0 <= shift <= S_MAX[bits]:
        raise S1Violation('shift s: 0 at 8 bits, 0…3 at 6, 0…1 at 4')
    if len(before) != 16 * shift:
        raise S1Violation('before the frame — s input words (16·s samples)')
    L = len(codes) // 16
    q = [round_code(c, bits) for c in before + codes]
    nw = mem_words(L + shift, bits)
    acc = 0
    for i, v in enumerate(q):
        acc |= v << (bits * i)
    return acc.to_bytes(nw * WORD_BYTES, 'little')


def fast_frame(h: Header, data: bytes, lines: int | None = None) -> bytes:
    """FAST frame on the bus — header word, data words, padding with zero words to a whole line
    (384 words); lines — number of lines 0x0A02/03, set before readout (from s_max); None — the smallest."""
    if h.kind != FRAME_FAST:
        raise S1Violation('frame kind must be 3')
    if len(data) % WORD_BYTES:
        raise S1Violation('data must be whole memory words')
    words = len(data) // WORD_BYTES
    need = frame_lines(words)
    if lines is None:
        lines = need
    if lines < need:
        raise S1Violation('fewer lines than the frame occupies')
    out = h.to_bytes() + data
    return out + bytes(lines * LINE_BYTES - len(out))


def unload_ms(nbytes: int, mbps: float = OUT_MBPS_950) -> float:
    return nbytes / (mbps * 1e6) * 1e3


def ts_hours(msps: float) -> float:
    """40 bits of input words — hours at the given frequency."""
    return (1 << 40) * sclk_ns(msps) / 1e9 / 3600.0


# ---------------------------------------------------------------- values after load (common part, those
# defined by a number)
RESET_VALUES = {
    0x0A00: 0, 0x0A02: 0, 0x0A03: 0, 0x0A07: 0,
    0x0A30: FRAME_GAP_TACTS_RESET & 0xFF, 0x0A31: FRAME_GAP_TACTS_RESET >> 8,
    0x0130: 0, 0x0220: 0, 0x0300: 0, 0x0301: 0, 0x0302: 0, 0x0304: 0, 0x0305: 0, 0x0306: 0, 0x0308: 1, 0x0309: 1,
    0x0310: 1400 & 0xFF, 0x0311: 1400 >> 8, 0x0312: 1400 & 0xFF, 0x0313: 1400 >> 8,
    0x0314: 2600 & 0xFF, 0x0315: 2600 >> 8, 0x0316: 3600 & 0xFF, 0x0317: 3600 >> 8, 0x0900: 0,
}
