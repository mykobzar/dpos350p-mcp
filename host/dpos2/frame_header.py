"""FPGA design frame header (16 bytes) — parsing and building. The ONE place for the PC library and the bench (P-10 Z2, task item 3):
`host/dpos2/series.py` and `mcpscope/tools/c1/ref/s1ref.py` take `Header`/`parse_header` from here; there is no second version.
Rules follow the FPGA interface spec (S1; the violated rule is named in the message). A malformed header — `S1Violation` with the received bytes."""
from dataclasses import dataclass


class S1Violation(ValueError):
    """The sequence violates an obligation of the FPGA interface spec (S1); the rule is named in the text."""


def xor(bs) -> int:
    x = 0
    for b in bs:
        x ^= b & 0xFF
    return x


def le_bytes(v: int, n: int) -> list:
    """Multi-byte values — least significant byte first."""
    return [(v >> (8 * i)) & 0xFF for i in range(n)]


HDR_MAGIC = (0x46, 0x23)
HDR_VERSION = 1
FRAME_STREAM, FRAME_STREAM_RICE, FRAME_FAST = 1, 2, 3
FLAG_FRAC, FLAG_NOTRIG, FLAG_AUTO, FLAG_MISSED, FLAG_LOCKLOST, FLAG_TWOCH, FLAG_OVERFLOW = (1 << i for i in range(7))
NO_EVENT = 0xFFFF


@dataclass
class Header:
    kind: int
    flags: int
    frame_no: int
    ts_word: int          # 40 bits, index of the input word where the frame data starts
    src_idx: int          # index of the source-channel sample inside the event's input word
    shift: int            # frame start shift s
    event_word: int       # index of the event's input word from the start of the frame data; 0xFFFF — no position
    frac: int = 0         # 1/256 of a sample

    def to_bytes(self) -> bytes:
        if self.flags & 0x80:
            raise S1Violation('frame header byte 3: bit 7 must be 0')
        two = bool(self.flags & FLAG_TWOCH)
        if not 0 <= self.src_idx <= (7 if two else 15):
            raise S1Violation('frame header byte 11: sample index 0…15 (one channel), 0…7 (two)')
        if not 0 <= self.shift <= 15:
            raise S1Violation('frame header byte 11: shift is 4 bits')
        if self.flags & (FLAG_NOTRIG | FLAG_AUTO) and (self.src_idx or self.flags & FLAG_FRAC):
            raise S1Violation('frame header byte 3, bits 1, 2: byte 11 (sample index) = 0, fractional part invalid')
        if self.event_word == NO_EVENT and self.kind == FRAME_FAST:
            raise S1Violation('frame header bytes 12, 13: 0xFFFF only for stream frames without a mark')
        b = [HDR_MAGIC[0], HDR_MAGIC[1], HDR_VERSION << 4 | (self.kind & 0x0F), self.flags & 0xFF]
        b += le_bytes(self.frame_no & 0xFFFF, 2)
        b += le_bytes(self.ts_word & ((1 << 40) - 1), 5)
        b.append((self.shift & 0x0F) << 4 | (self.src_idx & 0x0F))
        b += le_bytes(self.event_word & 0xFFFF, 2)
        b.append(self.frac & 0xFF)
        b.append(xor(b))
        return bytes(b)


def parse_header(b: bytes) -> Header:
    if len(b) < 16:
        raise S1Violation('frame header: 16 bytes, received %d (%s)' % (len(b), bytes(b).hex(' ')))
    if tuple(b[:2]) != HDR_MAGIC:
        raise S1Violation('frame header bytes 0, 1: received %02X %02X, expected %02X %02X' % (b[0], b[1], HDR_MAGIC[0], HDR_MAGIC[1]))
    if xor(b[:16]) != 0:
        raise S1Violation('frame header byte 15: received %02X, XOR of bytes 0…14 gives %02X (received bytes: %s)' % (b[15], xor(b[:15]), bytes(b[:16]).hex(' ')))
    if b[2] >> 4 != HDR_VERSION:
        raise S1Violation('frame header byte 2: received version %d, expected %d' % (b[2] >> 4, HDR_VERSION))
    return Header(kind=b[2] & 0x0F, flags=b[3], frame_no=b[4] | b[5] << 8,
                  ts_word=int.from_bytes(bytes(b[6:11]), 'little'), src_idx=b[11] & 0x0F, shift=b[11] >> 4,
                  event_word=b[12] | b[13] << 8, frac=b[14])


def event_sample(h: Header) -> int:
    """Event position in source-channel samples from the start of the frame data = word × 16 (+ index) with one
    channel, × 8 with two."""
    return h.event_word * (8 if h.flags & FLAG_TWOCH else 16) + h.src_idx


def frame_gap(no_a: int, no_b: int) -> int:
    """Frame number difference — modulo 65 536."""
    return (no_b - no_a) & 0xFFFF


