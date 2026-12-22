"""Frames received on RTL from the app trace (F1-S, `app_trace.py` step 4; `tb_f1.v` scenario ldr, "K" lines) — by the same
rule as the F1-B scenarios (`tools/c1/scen/scenarios.py`): counter — `counter_errors` = 0 and frame length = lines × 6 144;
stream frame with a header — `s1ref.parse_header` (kind 1, checksum), length, the timestamp grows from frame to frame.

    check_app.py csi_frm.txt  → exit 0 — all frames are valid"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'c1', 'ref'))
import s1ref as S  # noqa: E402


def counter_errors(b):                     # like scenarios.counter_errors (F1-B): byte ≠ previous + 1
    return sum(1 for i in range(1, len(b)) if (b[i] - b[i - 1]) & 0xFF != 1)


def parse(path):
    caps, cur = [], None
    for ln in open(path):
        ln = ln.strip()
        if not ln:
            continue
        if ln.startswith('K '):
            _, n, mode = ln.split()
            cur = dict(lines=int(n), mode=int(mode, 16), frames=[[]])
            caps.append(cur)
        elif ln == 'E':
            if cur is not None:
                cur['frames'].append([])
        elif cur is not None:
            cur['frames'][-1].append(int(ln, 16))
    return caps


def check(path, out=print):
    caps = parse(path)
    bad, ts = 0, []
    for k, c in enumerate(caps, 1):
        fr = bytes(c['frames'][0])
        want = c['lines'] * S.LINE_BYTES
        if len(fr) != want:
            bad += 1
            out('capture %d: frame %d bytes, expected %d' % (k, len(fr), want))
            continue
        if c['mode'] & 2:
            e = counter_errors(fr)
            out('capture %d: counter, %d lines, %d bytes, first 0x%02X, errors %d' % (k, c['lines'], len(fr), fr[0], e))
            bad += e != 0
        else:
            try:
                h = S.parse_header(fr[:16])
            except S.S1Violation as x:
                bad += 1
                out('capture %d: header %s — %s' % (k, fr[:16].hex(' '), x))
                continue
            ok = h.kind == S.FRAME_STREAM and h.to_bytes() == fr[:16]
            out('capture %d: stream, header %s → kind %d, number %d, timestamp %d, location 0x%04X, flags 0x%02X — %s' % (
                k, fr[:16].hex(' '), h.kind, h.frame_no, h.ts_word, h.event_word, h.flags, 'valid' if ok else 'INVALID'))
            bad += not ok
            ts.append(h.ts_word)
    if len(ts) >= 2 and not all(b > a for a, b in zip(ts, ts[1:])):
        bad += 1
        out('timestamps do not grow: %s' % ts)
    out('captures %d, invalid %d' % (len(caps), bad))
    return bad == 0 and len(caps) > 0


if __name__ == '__main__':
    sys.exit(0 if check(sys.argv[1]) else 1)
