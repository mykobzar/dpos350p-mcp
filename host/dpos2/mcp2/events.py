"""Core event frames (docs/45 §0.5, fw/core/events.h) → dicts. Common part: u32 device time in ms, u32 event number
(skipped numbers = lost events; state is restored via GET_STATUS / *_STAT)."""
import struct

CODES = {0x0E01: 'frame', 0x0E02: 'deep_done', 0x0E03: 'trigger', 0x0E04: 'gap', 0x0E05: 'settings',
         0x0E06: 'battery', 0x0E07: 'error', 0x0E08: 'accum'}
P1_STATES = ['none', 'armed', 'reading', 'ready', 'timeout', 'error', 'stopped']
GUARD = ['ok', 'low', 'streams_stopped']


def parse_event(code, p):
    p = bytes(p)
    out = dict(code=hex(code), name=CODES.get(code, 'unknown'))
    if len(p) < 8:
        out['raw_hex'] = p.hex()
        return out
    out['device_ms'], out['number'] = struct.unpack_from('<II', p)
    b = p[8:]
    n = out['name']
    try:
        if n == 'frame':
            fid, st, _, done, nseg = struct.unpack_from('<IBBHH', b)
            out.update(frame_id=fid, state=P1_STATES[st] if st < len(P1_STATES) else st, done=done, segments=nseg)
        elif n == 'trigger':
            fid, seg, hit, tpos, at, frac, tlo, thi = struct.unpack_from('<IHBBQIII', b)
            out.update(frame_id=fid, segment=seg, crossed=bool(hit), sample=at, frac256=frac,
                       timestamp_ticks_24MHz=tlo | thi << 32)
        elif n == 'deep_done':
            out['frames'], out['frame_bytes'] = struct.unpack_from('<II', b)
        elif n == 'gap':
            sid, cause, _, first, ns = struct.unpack_from('<BBHQI', b)
            out.update(stream_id=sid, cause=cause, first_sample=first, n_samples=ns)
        elif n == 'settings':
            out['settings_seq'], out['who'] = struct.unpack_from('<IB', b)
        elif n == 'battery':
            out['level'], g = b[0], b[1]
            out['guard'] = GUARD[g] if g < 3 else g
        elif n == 'error':
            out['error'] = struct.unpack_from('<I', b)[0]
            out['text'] = b[4:].decode('utf-8', 'replace')
        elif n == 'accum':
            out['busy'] = bool(b[0])
        else:
            out['raw_hex'] = b.hex()
    except (struct.error, IndexError):
        out['raw_hex'] = b.hex()
    return out
