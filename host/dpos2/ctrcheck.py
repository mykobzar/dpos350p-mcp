"""Check of a recording of the FPGA test counter 0x83 (byte k = k + phase, modulo 256) — shared by `tools/deep_rec.py` and `tools/usb_rec_test.py`.

What it does honestly (ESK-3, T-A):
  - the counter phase — **by majority in each frame**, not by x[0] (the recording may corrupt the first byte: "89 %" in r6 was a
    checking error, the real share was 26.5 %);
  - empty frames (all bytes equal — the PC inserts them in place of a lost CSI frame) are counted separately and are not errors;
  - errors — broken down by bit (how many times a bit is wrong: 0→1 and 1→0) and by type:
      next  — all differing bits are taken from the NEXT counter value (the CSI strobe hit the byte change),
      prev  — from the previous value,
      both  — either fits (the differing bits of the neighbours coincide),
      other — neither;
    a byte repeat — separately: the byte equals the previous received one and the next is 1 larger (an extra FIFO clock pulse,
    the phase after it is shifted by -1: `csi.npy` 1200 MSa/s). Repeats are counted as events and do not break the phase;
  - stream gaps (known holes, [first, length)) are excluded from the count.

What the check does NOT see (a limitation of the 8-bit counter, honestly): loss, repeat or reordering of a chunk whose length is a multiple of
256 bytes — a line (6144), a frame, a repeat of a stale buffer, 256 bytes in the middle of a line: after such a chunk the counter continues
with the same phase. Only frame/block numbers catch that (reception seq, kind3, the device's frames_total/rec_frames), not ctrcheck.
Gaps marked by the receiver (including 1 byte at the start of each line) disable the phase-change check on them — the correctness
of the marking is the responsibility of the device/receiver.
Frame — `frame_bytes` bytes (lines × 6144). The last incomplete frame is counted by the same rule."""
import numpy as np

LINE = 6144
# Share of bytes in declared gaps above which the recording fails (review c9a8070, finding 3): "99 % in gaps + one clean frame"
# is not a check. Threshold 0.8: in all 34 passed csi 0x83 recordings r3–r6 (the "CSI raw counter" lines)
# 49…62 % was in gaps — USB takes less than CSI delivers, the device drops the extra frames and declares a gap; 0.8 leaves
# a margin of ≈ 18 pp and requires checking ≥ 20 % of the recording.
MAX_HOLE_SHARE = 0.8


def holes_of(gaps):
    """Recording gaps → [(first, length)]. Two formats: USB reception (usbrec: first/length) and dpos2-stream
    (stream_cli.record_native, Wi-Fi: index/n_samples) — for 8-bit raw, sample = byte."""
    out = []
    for g in gaps or []:
        if 'first' in g:
            out.append((int(g['first']), int(g['length'])))
        else:
            out.append((int(g['index']), int(g['n_samples'])))
    return out
SLIP_SHARE = 1e-3          # repeats count as a phase shift only if they are ≥ 0.1 % of the frame bytes (otherwise chance coincidences)


def _slips(x):
    """Positions of confirmed repeats in frame x (int32): x[k]==x[k-1], around it — steps of +1 (a clean shift, not a bit error)."""
    if len(x) < 4:
        return np.zeros(len(x), bool)
    dx = (x[1:] - x[:-1]) & 255                       # dx[i] = x[i+1]-x[i]
    r = np.zeros(len(x), bool)
    # k: dx[k-1]==0, dx[k-2]==1 (before), dx[k]==1 (after)
    r[2:-1] = (dx[1:-1] == 0) & (dx[:-2] == 1) & (dx[2:] == 1)
    return r


def _fit(diff, other):
    """Are all differing bits of diff taken from the neighbouring value (other = exp ^ neighbor)?"""
    return (diff != 0) & ((diff & ~other & 255) == 0)


def frame_phase(x):
    """x: frame (int32) → (phase c, repeats, error mask, expected). Expected exp[k] = (k + c - s[k]) & 255, s — number of repeats before k."""
    n = len(x)
    k = np.arange(n, dtype=np.int64)
    r = _slips(x)
    s = np.zeros(n, np.int64)
    use = r.sum() >= max(3, int(SLIP_SHARE * n))
    if use:
        s = np.cumsum(r)
    ph = (x - k + s) & 255
    c = int(np.bincount(ph, minlength=256).argmax())
    exp = (k + c - s) & 255
    return c, (int(r.sum()) if use else 0), exp


def counter_report(x, frame_bytes, holes=None):
    """x — array of recording bytes (np.ndarray/memmap), frame_bytes — frame size, holes — list of (first, length) holes. → dict."""
    n = len(x)
    L = int(frame_bytes) if frame_bytes else LINE
    row = LINE if L % LINE == 0 else L                      # the phase shift from repeats starts over with each CSI line
    holes = sorted((int(a), int(a) + int(b)) for a, b in (holes or []))
    rep = dict(bytes=int(n), frame_bytes=L, frames=0, empty_frames=0, empty_bytes=0, hole_bytes=0, checked=0, bit_errors=0, errors=0, ok=None,
               error_share=None, repeats=0, by_bit={str(b): dict(up=0, down=0) for b in range(8)},
               types=dict(next=0, prev=0, both=0, other=0), phases={}, phase_changes=0, row_phase_changes=0, frame_phase_breaks=0, type=None, empty_frame_index=[])
    prev_c = None
    last_c = last_len = None                              # phase and length of the last line of the previous non-empty frame without a gap
    for fi, o in enumerate(range(0, n, L)):
        e = min(o + L, n)
        f = np.asarray(x[o:e]).astype(np.int32)
        rep['frames'] += 1
        ok = np.ones(len(f), bool)
        for a0, a1 in holes:
            if a1 > o and a0 < e:
                ok[max(a0, o) - o:min(a1, e) - o] = False
        rep['hole_bytes'] += int((~ok).sum())
        if not ok.any() and len(f):                           # the whole frame inside a declared hole: neither an empty frame nor an error
            last_c = None
            continue
        if len(f) >= 2 and f.min() == f.max():                # equal bytes = empty frame (lost CSI); a 1-byte tail is not
            last_c = None
            rep['empty_frames'] += 1
            rep['empty_bytes'] += int(ok.sum())
            if len(rep['empty_frame_index']) < 50:
                rep['empty_frame_index'].append(fi)
            continue
        exp = np.empty(len(f), np.int64)
        cs = []
        for r0 in range(0, len(f), row):                      # phase — by majority in each line of the frame
            c, slips, exp[r0:r0 + row] = frame_phase(f[r0:r0 + row])
            cs.append(c if ok[r0:r0 + row].all() else None)       # a line with a gap — phase change not counted
            rep['repeats'] += slips
        if last_c is not None and cs and cs[0] is not None and cs[0] != (last_c + last_len) & 255:
            rep['frame_phase_breaks'] += 1                    # loss/insertion of bytes at a frame boundary without a declared gap
        last_c = cs[-1] if cs else None
        last_len = len(f) - (len(cs) - 1) * row if cs else 0
        c = max(set(cs) - {None} or {0}, key=cs.count)                        # frame phase — by majority of lines (for the summary)
        rep['phases'][str(c)] = rep['phases'].get(str(c), 0) + 1
        if prev_c is not None and c != prev_c:
            rep['phase_changes'] += 1
        prev_c = c
        rep['row_phase_changes'] += sum(1 for a, b in zip(cs, cs[1:]) if a is not None and b is not None and a != b)
        bad = (f != exp) & ok
        rep['checked'] += int(ok.sum())
        nb = int(bad.sum())
        rep['bit_errors'] += nb
        if not nb:
            continue
        xb, eb = f[bad], exp[bad]
        diff = xb ^ eb
        up, down = diff & xb, diff & eb
        for b in range(8):
            rep['by_bit'][str(b)]['up'] += int(((up >> b) & 1).sum())
            rep['by_bit'][str(b)]['down'] += int(((down >> b) & 1).sum())
        fn = _fit(diff, eb ^ ((eb + 1) & 255))
        fp = _fit(diff, eb ^ ((eb - 1) & 255))
        # "taken from the neighbour" — not only do the bits differ, they also take its value
        fn &= ((xb ^ ((eb + 1) & 255)) & diff) == 0
        fp &= ((xb ^ ((eb - 1) & 255)) & diff) == 0
        rep['types']['both'] += int((fn & fp).sum())
        rep['types']['next'] += int((fn & ~fp).sum())
        rep['types']['prev'] += int((fp & ~fn).sum())
        rep['types']['other'] += int((~fn & ~fp).sum())
    if rep['checked']:
        rep['error_share'] = round(rep['bit_errors'] / rep['checked'], 6)
    # total: everything that corrupts the recording — bits, repeats, byte loss between lines and empty frames; the breakdown above is diagnostics
    rep['errors'] = rep['bit_errors'] + rep['repeats'] + rep['row_phase_changes'] + rep['frame_phase_breaks'] + rep['empty_frames']
    # passed — only if there was something to check: an empty .npy or the whole recording in declared gaps (PCLK out of window, all frames
    # lost) — is not "0 errors" but "not checked" (review W-1, finding 1)
    rep['hole_share'] = round(rep['hole_bytes'] / n, 6) if n else None
    rep['ok'] = rep['checked'] > 0 and rep['errors'] == 0 and rep['hole_bytes'] <= MAX_HOLE_SHARE * n
    t = rep['types']
    nx, pv = t['next'] + t['both'], t['prev'] + t['both']
    if rep['repeats'] and rep['repeats'] >= rep['bit_errors']:
        rep['type'] = 'byte repeat'
    elif rep['bit_errors']:
        if nx >= 0.9 * rep['bit_errors'] and t['prev'] == 0:
            rep['type'] = 'bit from the next value'
        elif pv >= 0.9 * rep['bit_errors'] and t['next'] == 0:
            rep['type'] = 'bit from the previous value'
        elif t['other'] >= 0.9 * rep['bit_errors']:
            rep['type'] = 'other'
        else:
            rep['type'] = 'mixed'
    elif rep['repeats']:
        rep['type'] = 'byte repeat'
    else:
        rep['type'] = 'no errors'
    return rep


def counter_text(rep):
    """Lines for the log."""
    out = ['counter: bytes %d, frames %d (empty %d, %d bytes), checked %d, bit errors %d%s, byte repeats %d, type: %s' % (
        rep['bytes'], rep['frames'], rep['empty_frames'], rep['empty_bytes'], rep['checked'], rep['bit_errors'],
        (' (%.1f %%)' % (100 * rep['error_share'])) if rep['error_share'] is not None else '', rep['repeats'], rep['type'])]
    out[0] += ' | total errors %d = bit %d + repeats %d + losses between lines %d + losses between frames %d + empty frames %d' % (
        rep['errors'], rep['bit_errors'], rep['repeats'], rep['row_phase_changes'], rep['frame_phase_breaks'], rep['empty_frames'])
    out[0] += ' | ' + verdict(rep)
    if rep['bit_errors']:
        out.append('  per bit (0→1 / 1→0): ' + ', '.join('b%s %d/%d' % (b, v['up'], v['down']) for b, v in rep['by_bit'].items()
                                                         if v['up'] or v['down']))
        out.append('  type: ' + ', '.join('%s %d' % kv for kv in rep['types'].items()))
    out.append('  phase per frame: %s, phase changes %d (per line %d)' % (dict(rep['phases']), rep['phase_changes'], rep['row_phase_changes']))
    return out


def verdict(rep):
    """Verdict in words: with checked == 0 — "FAILED: nothing to check", not "0 errors"."""
    if not rep['checked']:
        return 'FAILED: 0 bytes checked — nothing to check (recording empty or entirely in gaps), this is not "0 errors"'
    if rep['errors']:
        return 'FAILED: %d errors' % rep['errors']
    if not rep['ok']:
        return 'FAILED: %.1f %% of the recording in gaps (more than %d %%) — too little checked' % (
            100 * rep['hole_bytes'] / rep['bytes'], round(100 * MAX_HOLE_SHARE))
    return 'passed'


def raw_line(rep):
    """Summary line for `tools/usb_rec_test.py csi` — it is parsed by `tools/bench_q1.py` (csi_raw, csi_window; do not change the start of the line
    up to "errors outside gaps N"). bench_q1 additionally requires bytes > in gaps (checked > 0)."""
    return ('CSI raw counter: bytes %d, in gaps %d, empty frames %d (%d bytes), errors outside gaps %d '
            '(bit %d, repeats %d, losses between lines %d, losses between frames %d, empty frames %d), checked %d bytes; result: %s' % (
                rep['bytes'], rep['hole_bytes'], rep['empty_frames'], rep['empty_bytes'], rep['errors'], rep['bit_errors'],
                rep['repeats'], rep['row_phase_changes'], rep['frame_phase_breaks'], rep['empty_frames'], rep['checked'], verdict(rep)))
