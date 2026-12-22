"""Frames on the CSI bus from the bench (tb_f1.v, scenario frm) against the S1 reference (tools/c1/ref/s1ref.py: stream frame header) — bit for bit.

  check_frames.py csi_frm.txt csi_ts.txt      → exit 0 — all bytes of all frames match

Record sections (S n):
  1 — test counter, header, 2 lines per frame, pause of 200 SCLK cycles: each full frame = stream frame header (kind 1,
      frame number since output was enabled, timestamp — count of input words at the cycle of the first data byte, event location 0xFFFF)
      + counter bytes continuing from frame to frame; the difference of timestamps of adjacent frames = (2P + 64 + 4 + 16 + data) / 2;
  2 — the same stream, PE1 falling edge in the middle of a frame: the start of a frame (header with the continued number, counter from 0) — no mismatches;
  3 — output again without re-enabling 0x0A00: frame numbers continue, counter from 0;
  4 — lane 3, data XOR 0x55, no header, 1 line: each byte = 0x43 ^ 0x55.
Timestamps and numbers in the header come from the bench record (TS: word count, number, flags); the reference builds the bytes itself."""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'c1', 'ref'))
import s1ref as S  # noqa: E402

LINE = S.LINE_BYTES
P1 = 200


def parse(path):
    secs, cur = {}, None
    for ln in open(path):
        ln = ln.strip()
        if not ln:
            continue
        if ln.startswith('S '):
            cur = int(ln[2:]); secs[cur] = {'frames': [[]], 'N': None, 'ts': []}
        elif ln == 'E':
            secs[cur]['frames'].append([])
        elif ln.startswith('N '):
            secs[cur]['N'] = int(ln[2:])
        elif ln.startswith('TS '):
            a = ln.split(); secs[cur]['ts'].append((int(a[1]), int(a[2]), int(a[3])))
        else:
            secs[cur]['frames'][-1].append(int(ln, 16))
    return secs


def header(fn, ts, flags):
    return S.Header(kind=S.FRAME_STREAM, flags=flags, frame_no=fn, ts_word=ts, src_idx=0, shift=0,
                    event_word=S.NO_EVENT, frac=0).to_bytes()


def main():
    fr = parse(sys.argv[1])
    ts = parse(sys.argv[2])
    errs = []
    nbytes = 0
    # section 1
    f1 = fr[1]['frames']; t1 = ts[1]['ts']
    full = f1[:-1]                       # the last one is not closed by the frame flag
    data_len = 2 * LINE - 16
    cnt = 0
    for k, b in enumerate(full):
        if len(b) != 2 * LINE:
            errs.append('1: frame %d — %d bytes, expected %d' % (k, len(b), 2 * LINE)); continue
        w, fn, fl = t1[k]
        exp = header(fn, w, fl) + bytes((cnt + j) & 0xFF for j in range(data_len))
        if fn != k or fl != 0:
            errs.append('1: frame %d: number %d, flags %d' % (k, fn, fl))
        if bytes(b) != exp:
            i = next(i for i in range(len(b)) if b[i] != exp[i])
            errs.append('1: frame %d: byte %d = %02x, reference %02x' % (k, i, b[i], exp[i]))
        cnt += data_len
        nbytes += len(b)
    if len(full) < 3:
        errs.append('1: full frames %d < 3' % len(full))
    dts = [t1[k + 1][0] - t1[k][0] for k in range(len(t1) - 1)]
    want = (2 * P1 + 64 + 4 + 16 + data_len) // 2
    if any(d != want for d in dts):
        errs.append('1: timestamp differences %s, expected %d' % (dts, want))
    if fr[1]['N'] is None or not (len(full) <= fr[1]['N'] <= len(t1) + 1):
        errs.append('1: 0x0A32 = %s with %d full and %d started' % (fr[1]['N'], len(full), len(t1)))
    # sections 2, 3 — the frame number continues (output was not re-enabled), the counter starts from 0 in each pass
    fn_next = fr[1]['N'] if fr[1]['N'] is not None else len(t1)      # 0x0A32 — started frames (including the one stuck in preparation)
    for sec in (2, 3):
        fs = fr[sec]['frames']; tt = ts[sec]['ts']
        cnt = 0
        fs = [b for b in fs[:-1] if b] + [fs[-1]]          # empty ones (frame flag without bytes) are not counted
        for k, b in enumerate(fs):
            if not b:
                continue
            if k >= len(tt):
                errs.append('%d: frame %d without a timestamp' % (sec, k)); break
            w, fn, fl = tt[k]
            if fn != fn_next + k:
                errs.append('%d: frame number %d, expected %d' % (sec, fn, fn_next + k))
            exp = header(fn, w, fl) + bytes((cnt + j) & 0xFF for j in range(data_len))
            closed = k < len(fs) - 1
            if closed and len(b) != 2 * LINE:
                errs.append('%d: frame %d — %d bytes' % (sec, k, len(b)))
            if bytes(b) != exp[:len(b)]:
                i = next(i for i in range(len(b)) if b[i] != exp[i])
                errs.append('%d: frame %d: byte %d = %02x, reference %02x' % (sec, k, i, b[i], exp[i]))
            cnt += data_len
            nbytes += len(b)
        fn_next += len(tt)
        if sec == 3 and len([b for b in fs[:-1] if b]) < 2:
            errs.append('3: fewer than 2 full frames')
    # section 4
    fs = fr[4]['frames']
    for k, b in enumerate(fs[:-1]):
        if len(b) != LINE or any(x != (0x43 ^ 0x55) for x in b):
            errs.append('4: frame %d: %d bytes, wrong %d' % (k, len(b), sum(1 for x in b if x != 0x16)))
        nbytes += len(b)
    if len(fs) - 1 < 3:
        errs.append('4: full frames %d' % (len(fs) - 1))
    for e in errs:
        print(e)
    print('bytes compared %d; mismatches %d' % (nbytes, len(errs)))
    sys.exit(1 if errs else 0)


if __name__ == '__main__':
    main()
