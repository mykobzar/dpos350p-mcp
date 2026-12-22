"""Protocol v2: the stream block and the stream command payloads.

Format — as implemented on the device (A3, `fw/core/stream.c`, ESP 0.11.0): one UDP datagram = one block,
payload ≤ 1428 B; LE; CRC-32 zlib over bytes 0..27 and then the payload.
"""
import struct

import numpy as np
import zlib
from dataclasses import dataclass

# ---- commands (control frames — dposlib.proto) ----
GET_CAPS, GET_CAL = 0x0010, 0x0011
STREAM_OPEN, STREAM_CLOSE, STREAM_RESEND, STREAM_STAT = 0x0020, 0x0021, 0x0022, 0x0023
CAPTURE = 0x0030

# ---- stream block ----
MAGIC = b'DPS2'
BLOCK_HDR = struct.Struct('<4sBBBBIQIII')      # magic, stream_id, kind, codec, bits, block_seq, first_sample,
BLOCK_HDR_LEN = BLOCK_HDR.size                 # n_samples, payload_len, crc32  → 32 B
assert BLOCK_HDR_LEN == 32
KIND_DATA, KIND_DESC, KIND_END, KIND_GAP = 0, 1, 2, 3
KIND_NAMES = {0: 'data', 1: 'desc', 2: 'end', 3: 'gap'}
CODEC_RAW, CODEC_RICE, CODEC_MINMAX = 0, 1, 2
PAYLOAD_MAX = 1428                             # as implemented: block ≤ 1460 B
BLOCK_MAX = BLOCK_HDR_LEN + PAYLOAD_MAX

# STREAM_OPEN (§2.1)
SRC_PATTERN, SRC_BUFFER, SRC_SYNTH = 0, 1, 2    # pattern: bits 32, u32 counter; buffer: bits 8 (DRAM bytes); synth: sine+noise
SRC_TEST = SRC_PATTERN
TR_ESP_UDP = 1
TR_USB = 2                      # bare app: blocks on EP1 IN, padded to 512
GAP_OVERWRITTEN = 1                            # kind 3: u32 reason (1 = overwritten), u32 oldest, u32 next_seq, u32 0


@dataclass
class Block:
    stream_id: int
    kind: int
    codec: int
    bits: int
    block_seq: int
    first_sample: int
    n_samples: int
    payload: bytes

    @property
    def bytes_per_sample(self):
        return bytes_per_sample(self.bits)


def bytes_per_sample(bits):
    return 1 if bits <= 8 else 2 if bits <= 16 else 4


class BlockError(ValueError):
    pass


def pack_block(stream_id, kind, codec, bits, block_seq, first_sample, n_samples, payload=b''):
    h = BLOCK_HDR.pack(MAGIC, stream_id, kind, codec, bits, block_seq & 0xFFFFFFFF, first_sample, n_samples,
                       len(payload), 0)[:28]
    crc = zlib.crc32(payload, zlib.crc32(h))
    return h + struct.pack('<I', crc) + payload


def parse_block(buf):
    """One block from a datagram (bytes/memoryview) → Block; BlockError('magic'|'short'|'len'|'crc')."""
    if len(buf) < BLOCK_HDR_LEN:
        raise BlockError('short')
    magic, sid, kind, codec, bits, seq, fs, ns, plen, crc = BLOCK_HDR.unpack_from(buf, 0)
    if magic != MAGIC:
        raise BlockError('magic')
    if BLOCK_HDR_LEN + plen > len(buf):
        raise BlockError('len')
    payload = bytes(buf[BLOCK_HDR_LEN:BLOCK_HDR_LEN + plen])
    if zlib.crc32(payload, zlib.crc32(bytes(buf[:28]))) != crc:
        raise BlockError('crc')
    return Block(sid, kind, codec, bits, seq, fs, ns, payload)


# ---- stream command payloads ----
OPEN_REQ = struct.Struct('<BBBBIII')           # id, source, transport, codec byte, rate_kBps, arg0, arg1
OPEN_REQ_X = struct.Struct('<BBBBIIII')        # + arg2 (codec 1: middle in bits 0..7)
OPEN_REQ_F = struct.Struct('<BBBBIIIII')       # + arg3: R3 stream flow control (flow_flags)
FLOW_GAPS, FLOW_AUTO = 0, 1


FLOW_NO_DATA_CRC = 0x1000                      # arg3 bit 12 (USB only): data block CRC — over the header (USB has its own CRC16)


def flow_flags(policy=FLOW_GAPS, start_log2=0, max_log2=0, pick=False, marks=False, no_data_crc=False):
    """arg3 of STREAM_OPEN (R3, fw/core/stream.c): policy 0 — honest gaps (kind 3 reason 2), 1 — automatic rate
    reduction (kind 3 reason 3 + a new kind 1); decimation 2**start_log2 from the start, at most 2**max_log2 (0 → 64);
    pick — every N-th sample, otherwise the mean of N; marks — trigger marks kind 4 (scope8: E_UNSUPPORTED)."""
    if policy not in (FLOW_GAPS, FLOW_AUTO):
        raise ValueError('flow policy: 0 gaps / 1 auto, got %r' % (policy,))
    if not (0 <= max_log2 <= 10 and 0 <= start_log2 <= (max_log2 or 6)):
        raise ValueError('flow: 0 <= start_log2 <= max_log2 <= 10 (max 0 → 6), got %r, %r' % (start_log2, max_log2))
    return (policy | (4 if marks else 0) | (8 if pick else 0) | start_log2 << 4 | max_log2 << 8 |
            (FLOW_NO_DATA_CRC if no_data_crc else 0))
OPEN_REP = struct.Struct('<BBBBIIII')          # id, codec, bits, 0, payload_max, ring_blocks, block_max, sclk_hz
STAT_FIELDS = ['state', 'id', 'next_seq', 'oldest_seq', 'ring_blocks', 'frames', 'frame_errors', 'resent',
               'unavailable', 'bytes_lo', 'bytes_hi', 'samples_lo', 'samples_hi', 'elapsed_us', 'flow_on',
               'credit_cap', 'credit_wait_us', 'status_fails', 'resend_pending']
# Fields 19..22 (bare app since 2026-11-08, USB without a copy, fw/core/usb_musb.md §11); old replies — 19 fields.
STAT_FIELDS_ZC = ['copy_bytes', 'direct_bytes', 'crc_us', 'zc']
# Fields 23..26 (R3): current decimation, rate changes, frames lost (honest gaps), kind 4 marks.
STAT_FIELDS_FLOW = ['decimation', 'rate_changes', 'lost_frames', 'marks']
# Fields 27..29: VSYNCs merged by a late poll (counted as lost frames), the longest ring polling interval (µs),
# frames with a CSI FIFO overflow (mark 0x103).
STAT_FIELDS_CSI = ['missed_vsync', 'poll_gap_max_us', 'bad_frames']
STAT_FIELDS_USB = ['usb_drops', 'xform_cycles_q4', 'xform', 'usb_dma_idle_us',
                   'dec_us', 'cap_Bps', 'cpu_pm',   # 34–36: R3 — decimation µs, channel capacity for raising, CPU share ‰   # 30 queue resets; 31–32 xform; 33 DMA idle
                   'usb_late_us',   # 37 (T-005): estimate of DMA idle that [33] does not see (STREAM_STAT [37])
                   'usb_tune']      # 38 (T-022): USB A/B switches in effect (TUNE_*, 0 = r3), reply 156 B
STAT_STATES = {0: 'closed', 1: 'data', 2: 'end', 3: 'done'}

# T-022 (r4): USB speed A/B switches (fw/core/usb_musb.h USB_TUNE_*; STREAM_STAT TUNE). 0 = r3 behaviour;
# each bit restores what was in r2f. Set on the fly by STREAM_STAT with 'TUNE' (also mid-stream), visible in [38].
TUNE_MAGIC = b'TUNE'
TUNE_NO_TAIL, TUNE_TAIL_CSI, TUNE_NO_LOOK, TUNE_CRC16K, TUNE_NO_SHORT = 1, 2, 4, 8, 16
TUNE_MASK = 0x1F
TUNE_R3, TUNE_R2F = 0, TUNE_NO_TAIL | TUNE_NO_LOOK | TUNE_CRC16K | TUNE_NO_SHORT
TUNE_NAMES = {'notail': TUNE_NO_TAIL, 'tailcsi': TUNE_TAIL_CSI, 'nolook': TUNE_NO_LOOK, 'crc16k': TUNE_CRC16K,
              'noshort': TUNE_NO_SHORT, 'r3': TUNE_R3, 'r2f': TUNE_R2F}
STAT_TUNE_INDEX = 38


def pack_tune(value, mask=TUNE_MASK, stream_id=0):
    """STREAM_STAT payload with switches: u8 id, 3 × 0, 'TUNE', u32 mask, u32 value (bits outside TUNE_MASK — E_BAD_ARG)."""
    if (value | mask) & ~TUNE_MASK:
        raise ValueError('tune: bits 0..4 (TUNE_*), got value=%#x mask=%#x' % (value, mask))
    return struct.pack('<B3x4sII', stream_id, TUNE_MAGIC, mask, value)


def parse_tune(spec):
    """'0x1d' | '5' | 'r3' | 'r2f' | 'notail,crc16k' → switch word."""
    v = 0
    for part in str(spec).replace('+', ',').split(','):
        part = part.strip().lower()
        if not part:
            continue
        if part in TUNE_NAMES:
            v |= TUNE_NAMES[part]
        else:
            v |= int(part, 0)
    if v & ~TUNE_MASK:
        raise ValueError('tune: bits 0..4 or names %s' % ', '.join(TUNE_NAMES))
    return v


def tune_text(v):
    """Switch word → 'r3' / 'notail+crc16k (0x09)'."""
    if v == TUNE_R3:
        return 'r3 (0x00)'
    names = [k for k, b in TUNE_NAMES.items() if b and b & (b - 1) == 0 and v & b]
    return '%s (%#04x)%s' % ('+'.join(names), v, ' = r2f' if v == TUNE_R2F else '')
RESEND_MAX_RANGES = 32


def pack_open(stream_id=1, source=SRC_PATTERN, transport=TR_ESP_UDP, rate_kBps=0, arg0=0, arg1=0, codec=CODEC_RAW,
              rice_bits=8, order=1, mid=128, flow=None):
    """pattern: arg0 = total bytes (0 — until CLOSE); buffer: arg0 = address, arg1 = length (DRAM);
    synth: arg0 = samples (0 — until CLOSE), arg1 = synth_arg(amp, noise, period).
    codec 1 (Rice): byte 3 = codec | order << 2 | B << 4, arg2 = middle."""
    if flow is not None:                    # arg3 requires arg2 (Rice middle or 128)
        cb = 0 if codec == CODEC_RAW else codec | order << 2 | rice_bits << 4
        return OPEN_REQ_F.pack(stream_id, source, transport, cb, rate_kBps, arg0, arg1, mid & 0xFF, flow)
    if codec == CODEC_RAW:
        return OPEN_REQ.pack(stream_id, source, transport, 0, rate_kBps, arg0, arg1)
    return OPEN_REQ_X.pack(stream_id, source, transport, codec | order << 2 | rice_bits << 4, rate_kBps, arg0, arg1,
                           mid & 0xFF)


def unpack_open_req(p):
    """→ STREAM_OPEN request dict (16 or 20 bytes)."""
    n0 = len(p)
    p = bytes(p) + bytes(max(0, 20 - len(p)))
    sid, source, transport, cb, rate, a0, a1, a2 = OPEN_REQ_X.unpack_from(p)
    return dict(stream_id=sid, source=source, transport=transport, codec=cb & 3, order=(cb >> 2) & 3,
                rice_bits=(cb >> 4) or 8, rate_kBps=rate, arg0=a0, arg1=a1, mid=a2 & 0xFF if n0 >= 20 else 128)


def synth_arg(amp=100, noise=3, period=100):
    return (amp & 0xFF) | (noise & 0xFF) << 8 | (period & 0xFFFF) << 16


def synth_samples(first, n, amp, noise, period):
    """The device's synthetic source 2, v2 (fw/core/stream.c synth_fill) — the same integer computation, numpy.
    Index i — u32 (after 2^32 samples the device and the PC drift in phase; does not occur in practice)."""
    i = (np.arange(first, first + n, dtype=np.uint64) & 0xFFFFFFFF)
    period = max(2, period)
    step = np.uint64((1 << 32) // period)
    ph = ((i % np.uint64(period)) * step) & 0xFFFFFFFF          # v2: exactly periodic (sine of i mod period)
    p = (ph.astype(np.int64) - ((ph >= (1 << 31)).astype(np.int64) << 32)) >> 16
    y = (4 * p * (32768 - np.abs(p))) >> 15
    y = y + (((((y * np.abs(y)) >> 15) - y) * 7373) >> 15)
    h = (i * 0x9E3779B1) & 0xFFFFFFFF
    h ^= h >> 15
    h = (h * 0x85EBCA77) & 0xFFFFFFFF
    h ^= h >> 13
    nz = ((((h & 0xFFFF) + (h >> 16)) * noise) >> 16).astype(np.int64) - noise
    v = 128 + ((amp * y + 16384) >> 15) + nz
    return np.clip(v, 0, 255).astype(np.uint8)


def unpack_open(b):
    sid, codec, bits, _, pmax, ring, bmax, sclk = OPEN_REP.unpack_from(b)
    return dict(stream_id=sid, codec=codec, bits=bits, payload_max=pmax, ring_blocks=ring, block_max=bmax, sclk_hz=sclk)


def pack_open_reply(stream_id, bits, ring_blocks, sclk_hz=0, codec=CODEC_RAW):
    return OPEN_REP.pack(stream_id, codec, bits, 0, PAYLOAD_MAX, ring_blocks, BLOCK_MAX, sclk_hz)


def unpack_stat(b):
    v = struct.unpack_from('<%dI' % len(STAT_FIELDS), b)
    d = dict(zip(STAT_FIELDS, v))
    n = len(STAT_FIELDS) + len(STAT_FIELDS_ZC)
    if len(b) >= 4 * n:
        d.update(zip(STAT_FIELDS_ZC, struct.unpack_from('<%dI' % len(STAT_FIELDS_ZC), b, 4 * len(STAT_FIELDS))))
        zc = d.pop('zc')
        d['zero_copy'] = bool(zc & 1)
        d['zero_copy_blocks'] = zc >> 1
        tot = d['copy_bytes'] + d['direct_bytes']
        d['copy_share'] = d['copy_bytes'] / tot if tot else 0.0
    if len(b) >= 4 * (n + len(STAT_FIELDS_FLOW)):
        d.update(zip(STAT_FIELDS_FLOW, struct.unpack_from('<%dI' % len(STAT_FIELDS_FLOW), b, 4 * n)))
    n2 = n + len(STAT_FIELDS_FLOW)
    if len(b) >= 4 * (n2 + len(STAT_FIELDS_CSI)):
        d.update(zip(STAT_FIELDS_CSI, struct.unpack_from('<%dI' % len(STAT_FIELDS_CSI), b, 4 * n2)))
    n3 = n2 + len(STAT_FIELDS_CSI)
    for i, k in enumerate(STAT_FIELDS_USB):
        if len(b) >= 4 * (n3 + i + 1):
            d[k] = struct.unpack_from('<I', b, 4 * (n3 + i))[0]
    d['bytes'] = d.pop('bytes_lo') | d.pop('bytes_hi') << 32
    d['samples'] = d.pop('samples_lo') | d.pop('samples_hi') << 32
    d['state_name'] = STAT_STATES.get(d['state'], str(d['state']))
    return d


def pack_stat(**kw):
    kw = dict(kw)
    by, sa = kw.pop('bytes', 0), kw.pop('samples', 0)
    kw.update(bytes_lo=by & 0xFFFFFFFF, bytes_hi=by >> 32, samples_lo=sa & 0xFFFFFFFF, samples_hi=sa >> 32)
    return struct.pack('<%dI' % len(STAT_FIELDS), *(kw.get(f, 0) for f in STAT_FIELDS))


def pack_resend(stream_id, ranges):
    """STREAM_RESEND: u8 id, u8 n, u16 0, n × (u32 first_seq, u32 count); n ≤ 32."""
    ranges = list(ranges)[:RESEND_MAX_RANGES]
    return struct.pack('<BBH', stream_id, len(ranges), 0) + b''.join(struct.pack('<II', a, n) for a, n in ranges)


def unpack_resend(b):
    sid, n, _ = struct.unpack_from('<BBH', b)
    return sid, [struct.unpack_from('<II', b, 4 + 8 * i) for i in range(n)]


def unpack_resend_reply(b):
    """→ (queued, of which already overwritten — kind 3 blocks will arrive for them)."""
    return struct.unpack_from('<II', b) if len(b) >= 8 else (0, 0)


def to_ranges(seqs):
    """Sorted numbers → [(first, count)]."""
    out = []
    for s in sorted(seqs):
        if out and out[-1][0] + out[-1][1] == s:
            out[-1][1] += 1
        else:
            out.append([s, 1])
    return [tuple(r) for r in out]
