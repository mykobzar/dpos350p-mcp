"""Protocol v2 stream recording over the bare app's USB: control via dposlib (transport usb2 = NativeUsb), EP1 data —
received in C (usbnative/dps2usb.c) into NAME.dps2, then converted to NAME.npy in C plus a NAME.json summary. Python only controls."""
import json
import os
import struct
import sys
import threading
import time

from . import usbnative as U
from . import flow as F

STREAM_OPEN, STREAM_CLOSE, STREAM_STAT = 0x0020, 0x0021, 0x0023
TR_USB = 2


def open_payload(stream_id, source, codec_byte, arg0=0, arg1=0, arg2=None, rate_kBps=0, flow=None):
    """flow — arg3 of R3 stream flow control (proto2.flow_flags); with it arg2 is mandatory (default 128)."""
    p = struct.pack('<BBBBIII', stream_id, source, TR_USB, codec_byte, rate_kBps, arg0, arg1)
    if flow is not None:
        return p + struct.pack('<II', 128 if arg2 is None else arg2, flow)
    return p + (struct.pack('<I', arg2) if arg2 is not None else b'')


def flow_stat(stat):
    """STREAM_STAT [23..26] (R3): decimation, rate changes, frames lost, marks; None with an old core."""
    if len(stat) < 27:
        return None
    return dict(decimation=stat[23], rate_changes=stat[24], lost_frames=stat[25], marks=stat[26])


def zero_copy(stat):
    """STREAM_STAT [19..22] (fw/core/usb_musb.md §11): copied by the CPU / directly from the source; None with an old core."""
    if len(stat) < 23:
        return None
    cp, di = stat[19], stat[20]
    return dict(on=bool(stat[22] & 1), blocks=stat[22] >> 1, copy_bytes=cp, direct_bytes=di, crc_us=stat[21],
                copy_share=cp / (cp + di) if cp + di else 0.0)


_PENDING, _HANDED, _PLOCK = set(), set(), threading.Lock()   # .dps2 still being received/converted (including by a background to_npy thread)


PEND_WAIT_S = 30.0                                # how long to wait for a background conversion of the same name to finish, then refuse


def _pend_add(key):
    t_end = time.monotonic() + PEND_WAIT_S
    while True:
        with _PLOCK:
            if key not in _PENDING:
                _PENDING.add(key)
                return
        if time.monotonic() >= t_end:
            raise RuntimeError('recording %r is still being converted to .npy (background after exceeding the budget): use another name '
                               'or wait' % key[:-5])
        time.sleep(0.05)


def _pend_del(key):
    with _PLOCK:
        _PENDING.discard(key)


PHASES = {}                                      # phases of the last recording (for the step report on timeout, T-019)

CANCEL = threading.Event()                       # cancel a recording from another thread (mcp2_accept step timeout): the record() loop exits via CLOSE


class Cancelled(RuntimeError):
    pass


def _usb_drops(dev):
    """STREAM_STAT [30] (USB queue resets since boot) before STREAM_OPEN; None — the device did not return it (old core, error)."""
    try:
        sb = dev.request(STREAM_STAT, bytes([0]), timeout=2.0)
    except Exception:                            # noqa: BLE001
        return None
    return struct.unpack_from('<I', sb, 120)[0] if len(sb) >= 124 else None


def closed_by_core(st, stat, drops0):
    """The core closed the stream ("orphaned USB stream"): no end block (after rx_stop), STREAM_STAT state 3 and [30]
    grew during this recording. drops0 None (old core: [30] before opening unknown) or STREAM_STAT shorter than 31 fields → None
    ("unknown": an acceptance requiring False does not pass). End block arrived — False (stream closed normally)."""
    if st.get('end_seen'):
        return False
    if drops0 is None or len(stat) <= 30:
        return None
    return bool(stat[0] == 3 and stat[30] > drops0)


def _close_quiet(dev, sid):
    """STREAM_CLOSE when a recording is aborted: an error (including a repeated Ctrl-C) does not prevent stopping reception."""
    try:
        dev.request(STREAM_CLOSE, bytes([sid]), timeout=2.0)
    except BaseException as e:                   # noqa: BLE001
        print('STREAM_CLOSE on abort failed: %s' % e, file=sys.stderr, flush=True)


def convert_budget(default=120.0):
    """Time budget for .dps2 → .npy conversion, s (T-019): env DPOS_NPY_BUDGET_S; 0 — unlimited (synchronous)."""
    try:
        return float(os.environ.get('DPOS_NPY_BUDGET_S', default))
    except ValueError:
        return default


class Deferred:
    """Tool return: PC work that does not need the device (T-019) — the tool() wrapper calls fn() AFTER releasing D.lock.
    fn must NOT touch the device/D (files and the PC only)."""

    def __init__(self, fn):
        self.fn = fn


class Recorded:
    """Reception result (STREAM_CLOSE, STAT, rx_stop already done; the device and D.lock can be released). finish() — conversion
    to .npy, summary and NAME.json: the long part on the PC, does not need the device."""

    def __init__(self, out, tr, st, stat, rep, extra, t0, phases):
        self.out, self.tr, self.st, self.stat, self.rep, self.extra, self.t0, self.phases = out, tr, st, stat, rep, extra, t0, phases

    def finish(self, budget=None):
        key = self.out + '.dps2'
        try:
            return self._finish(budget)
        finally:                                  # the path is free unless the background to_npy took it (it releases it itself)
            with _PLOCK:
                if key in _HANDED:
                    _HANDED.discard(key)
                else:
                    _PENDING.discard(key)

    def stream_summary(self):
        """Summary WITHOUT conversion to .npy and without reading .dps2 (step p3_long, ~13 GB in 540 s): only receiver statistics (blocks,
        bad CRC, number gaps, kind 3 — count of gap blocks), the device's STREAM_STAT and phases. The .dps2 remains; NAME.json is
        this summary (npy None). The path is released."""
        key = self.out + '.dps2'
        try:
            st = self.st
            dt = (st.get('t_last', 0) - st.get('t_first', 0)) or 1e-9
            kind = list(st.get('kind') or [0, 0, 0, 0])
            summary = dict(tool='dpos2.usbrec/stream_only', npy=None, dps2=key, samples=None, gaps=int(kind[3]) if len(kind) > 3 else None,
                           receive=dict(st, MBps=round(st.get('bytes_in', 0) / dt / 1e6, 3),
                                        payload_MBps=round(st.get('payload', 0) / dt / 1e6, 3)),
                           device_stat=list(self.stat), zero_copy=zero_copy(self.stat), open_reply=list(self.rep),
                           flow_stat=flow_stat(self.stat), phases=dict(self.phases), wall_seconds=round(time.time() - self.t0, 2),
                           closed_by_core=st.get('closed_by_core'), end_seen=bool(st.get('end_seen')),
                           note='no conversion to .npy (npy=False): result from stream statistics; .dps2 — raw stream')
            if self.extra is not None:
                summary['before_stop'] = self.extra
            with open(self.out + '.json', 'w') as f:
                json.dump(summary, f, ensure_ascii=False, indent=1)
            return summary
        finally:
            _pend_del(key)

    def _finish(self, budget):
        out, st = self.out, self.st
        self.phases['in_to_npy'] = True           # on a step timeout it shows where we got stuck
        summary = summarize(out, self.tr, st, 'dpos2.usbrec', MBps_key='bytes_in', budget=budget)
        if self.extra is not None:
            summary['before_stop'] = self.extra
        self.phases.pop('in_to_npy', None)
        self.phases['to_npy_s'] = summary['convert_seconds']
        summary.update(device_stat=list(self.stat), zero_copy=zero_copy(self.stat), open_reply=list(self.rep),
                       flow=F.flow_info(U.read_blocks(out + '.dps2')), flow_stat=flow_stat(self.stat),
                       phases=dict(self.phases), wall_seconds=round(time.time() - self.t0, 2),
                       closed_by_core=bool(st.get('closed_by_core')))
        with open(out + '.json', 'w') as f:
            json.dump(summary, f, ensure_ascii=False, indent=1)
        return summary


def record(dev, payload, seconds, out, idle_end=10.0, quiet=False, opener=None, before_stop=None, convert_budget=None):
    """Reception and conversion to .npy in sequence (as before). convert_budget — s: conversion in a thread with a timeout (partial result)."""
    return record_capture(dev, payload, seconds, out, idle_end, quiet, opener, before_stop).finish(convert_budget)


def record_capture(dev, payload, seconds, out, idle_end=10.0, quiet=False, opener=None, before_stop=None):
    """dev — Dpos('usb2'); payload — STREAM_OPEN body; seconds — then STREAM_CLOSE (0 — the source ends by itself).
    opener() → STREAM_OPEN reply instead of STREAM_OPEN(payload) (DEEP_READ P2, FRAME_READ P1); before_stop(sid) — after the
    end block while reception is still running (e.g. a test re-fetch with STREAM_RESEND)."""
    tr = dev.tr
    if not isinstance(tr, U.NativeUsb):
        raise RuntimeError('needs the usb2 transport with _dps2usb.so (dpos2/build_dps2usb.sh)')
    t0 = time.time()
    _pend_add(out + '.dps2')                     # the same path is still being converted — refuse BEFORE rx_start (otherwise the .npy gets corrupted)
    try:
        return _record_capture(dev, payload, seconds, out, idle_end, quiet, opener, before_stop, t0)
    except BaseException:
        _pend_del(out + '.dps2')
        raise


def _record_capture(dev, payload, seconds, out, idle_end, quiet, opener, before_stop, t0):
    tr = dev.tr
    PHASES.clear()
    fl = struct.unpack_from('<I', payload, 20)[0] if len(payload) >= 24 else 0
    if hasattr(tr, 'set_crc_hdr_only'):
        tr.set_crc_hdr_only(bool(fl & 0x1000))   # arg3 bit 12: data block CRC — over the header
    drops0 = _usb_drops(dev)                     # T-021b: [30] counts since boot — "closed by core" by the increase during the recording
    tr.rx_start(out + '.dps2')
    try:
        rep = struct.unpack('<BBBBIIII', (opener() if opener else dev.request(STREAM_OPEN, payload))[:20])
    except BaseException:
        tr.rx_stop()                             # an open refusal does not leave reception running (check b4e991e no. 2)
        raise
    sid = rep[0]
    log = (lambda *a: None) if quiet else (lambda *a: print(*a, file=sys.stderr, flush=True))
    log('STREAM_OPEN → id %d codec %d bits %d, block %d B' % (rep[0], rep[1], rep[2], rep[4]))
    closed = False
    try:
        last, t_last = 0, time.time()
        seen, t_seen = -1, time.time()               # silence: without CLOSE (seconds = 0) and without an end block — do not wait forever
        while True:
            time.sleep(0.5)
            if CANCEL.is_set():
                raise Cancelled('recording cancelled (step timeout)')
            st = tr.stats()
            t = time.time()
            if t - t_last >= 1.0:
                log('%8.1f MB  %6.2f MB/s (live line, not for comparison)  blocks %d  bad %d  gaps %d' % (
                    st['payload'] / 1e6, (st['payload'] - last) / (t - t_last) / 1e6, st['blocks'], st['bad_crc'],
                    st['kind'][3]))
                last, t_last = st['payload'], t
            if st['end_seen'] or not st['running']:
                break
            if seconds and not closed and t - t0 >= seconds:
                dev.request(STREAM_CLOSE, bytes([sid]))
                closed = True
                t_close = t
            if closed and t - t_close > idle_end:
                log('no end block for %.0f s' % idle_end)
                break
            if st.get('bytes_in', 0) != seen:
                seen, t_seen = st.get('bytes_in', 0), t
            elif not closed and t - t_seen > idle_end:
                log('silence %.0f s without an end block — stop' % idle_end)
                break
        if not closed and not st['end_seen']:        # left on silence/reception stop without CLOSE — close the stream on the device
            _close_quiet(dev, sid)
            closed = True
        t_rx = time.time()
        extra = before_stop(sid) if before_stop else None
        sb = dev.request(STREAM_STAT, bytes([sid]))
        stat = struct.unpack('<%dI' % (len(sb) // 4), sb[:len(sb) // 4 * 4])     # 19 fields, since 2026-11-08 — 23 (without a copy)
        t_stat = time.time()
        tr.rx_stop()
        st = tr.stats()
        st['closed_by_core'] = closed_by_core(st, stat, drops0)   # T-021b, "orphaned stream" contract: into the recording summary
        if st['closed_by_core']:
            log('stream closed by the core without an end block: EP1 not read for 8 s (STREAM_STAT state 3, [30] +%d during the recording)' %
                (stat[30] - drops0))
        t_stop = time.time()
        phases = PHASES
        phases.update(receive_end_s=round(t_rx - t0, 2), stat_s=round(t_stat - t_rx, 2), rx_stop_s=round(t_stop - t_stat, 2))
    except BaseException:                        # Ctrl-C/error/timeout: do not leave the stream open and reception running (SEC-T-003)
        if not closed:
            _close_quiet(dev, sid)
        tr.rx_stop()
        raise
    return Recorded(out, tr, st, stat, rep, extra, t0, phases)


def _npy_budget(conv, args, budget):
    """conv.to_npy(*args) → (n, info, None) or (None, None, reason) if it did not fit in budget s. to_npy is a call into C and
    cannot be interrupted: the daemon thread finishes on its own (the .npy may appear later), it does not hold the process."""
    if not budget:
        n, info = conv.to_npy(*args)
        return n, info, None
    box = {}
    key = args[0]
    with _PLOCK:
        _HANDED.add(key)                         # the path stays busy while the thread is alive

    def run():
        try:
            box['r'] = conv.to_npy(*args)
        except BaseException as e:               # noqa: BLE001
            box['e'] = e
        finally:
            _pend_del(key)
    th = threading.Thread(target=run, name='to_npy', daemon=True)
    th.start()
    th.join(budget)
    if th.is_alive():
        return None, None, 'conversion to .npy did not fit in %g s (continues in the background, the .npy may be incomplete)' % budget
    if 'e' in box:
        raise box['e']
    return box['r'][0], box['r'][1], None


def summarize(out, conv, st, tool, MBps_key='bytes_in', budget=None):
    """Common recording summary from NAME.dps2 (USB and UDP): description (kind 1), end (kind 2), gaps (kind 3), conversion to
    NAME.npy in C (conv.to_npy). st — receiver statistics (dict with t_first/t_last/payload)."""
    blocks = U.read_blocks(out + '.dps2')
    desc = end = None
    gaps = []
    for kind, seq, first, ns, plen, p in blocks:
        if kind == 1 and desc is None:
            try:
                desc = json.loads(p.decode())
            except (UnicodeDecodeError, ValueError):
                desc = {'raw_hex': p.hex()}
        elif kind == 2:
            try:
                end = json.loads(p.decode()) if p else {}
            except (UnicodeDecodeError, ValueError):
                end = {'raw_hex': p.hex()}
        elif kind == 3:
            gaps.append(dict(seq=seq, first=first, length=ns, info=list(struct.unpack('<4I', p[:16].ljust(16, b'\0')))))
    first_data = next((b for b in blocks if b[0] == 0), None)
    codec = {'raw': 0, 'rice': 1, 'rice-fpga': 3}.get((desc or {}).get('codec'),
                                                      first_data_codec(out) if first_data else 0)
    bits = (desc or {}).get('bits') or (first_data_bits(out) if first_data else 8)
    mid = ((desc or {}).get('rice') or {}).get('mid', 128)
    tc = time.time()
    rice = (desc or {}).get('rice') or {}
    if codec == 3:                                        # FPGA Rice v1/v2: B 4..16 — header search after a gap, .npy <u2 for B > 8
        nb = int(rice.get('B') or bits)
    else:
        nb = 32 if bits == 32 else 16 if (bits > 8 and codec == 0) else 8
    n, info, partial = _npy_budget(conv, (out + '.dps2', out + '.npy', codec, nb, mid), budget)
    dt = (st['t_last'] - st['t_first']) or 1e-9
    data = [(first, ns, plen) for kind, seq, first, ns, plen, p in blocks if kind == 0]
    gap_samples = None
    holes = None
    compression = None
    if codec in (0, 1) and data:                          # samples not covered by received blocks (up to the last one)
        bps = 1 if codec == 1 else (4 if bits == 32 else 2 if bits > 8 else 1)
        iv = sorted(set((f, f + (ns or (plen // bps if codec == 0 else 0))) for f, ns, plen in data))
        holes, top = [], 0
        for a, b in iv:
            if a > top:
                holes.append(dict(index=top, n_samples=a - top, cause='no_data'))
            top = max(top, b)
        gap_samples = sum(h['n_samples'] for h in holes)
    if codec in (1, 3) and data:
        pay = sum(plen for f, ns, plen in data)
        B = rice.get('B') or bits
        fmt = rice_format(out) if codec == 3 else 'v1'
        compression = dict(codec='rice' if codec == 1 else 'rice-fpga', format=fmt, B=B, order=rice.get('order'), mid=mid,
                           samples=n, payload_bytes=pay, bits_per_sample=round(8 * pay / n, 4) if n and n > 0 else None,
                           ratio_vs_8bit=round(n / pay, 4) if pay and n else None,
                           ratio_vs_B=round(n * B / 8 / pay, 4) if pay and B and n else None,
                           bad_blocks=(json.loads(info).get('bad_runs') if info else None), decoder='c',
                           note='payload_bytes — Rice data without DPS2 headers (32 B per block)')
    res = dict(tool=tool, npy=out + '.npy' if not partial else None, dps2=out + '.dps2', samples=n, codec=codec, bits=bits,
                convert=json.loads(info) if info else None, convert_seconds=round(time.time() - tc, 2),
                receive=dict(st, MBps=round(st[MBps_key] / dt / 1e6, 3), payload_MBps=round(st['payload'] / dt / 1e6, 3)),
                description=desc, end=end, gaps=gaps, gap_samples=gap_samples, holes=holes, compression=compression,
                note='index i in .npy = sample first_sample i (from the start of the stream); holes are filled with zeros')
    if n is not None and n < 0:                           # T-028: conversion failed (-12 no memory / disk); the .npy is incomplete
        res.update(convert_error=dict(code=n, oom_runs=(json.loads(info).get('oom') if info else None),
                                      reason='no memory or disk space during conversion: runs not written to the .npy are counted in convert.oom'))
    if partial:
        res.update(partial=True, partial_reason=partial, npy_pending=out + '.npy')
    return res


def rice_format(out):
    """FPGA Rice format from the first packet header at the start of the stream (first_sample 0): 0xA5 — v1, 0xA6 — v2."""
    with open(out + '.dps2', 'rb') as f:
        while True:
            h = f.read(32)
            if len(h) < 32:
                return 'unknown'
            kind, first, plen = h[5], struct.unpack_from('<Q', h, 12)[0], struct.unpack_from('<I', h, 24)[0]
            p = f.read(plen)
            if kind == 0 and first == 0 and p:
                return {0xA5: 'v1', 0xA6: 'v2'}.get(p[0], 'unknown')


def _first_hdr(out):
    with open(out + '.dps2', 'rb') as f:
        while True:
            h = f.read(32)
            if len(h) < 32:
                return None
            if h[5] == 0:
                return h
            f.seek(struct.unpack_from('<I', h, 24)[0], 1)


def first_data_codec(out):
    h = _first_hdr(out)
    return h[6] & 3 if h else 0


def first_data_bits(out):
    h = _first_hdr(out)
    return h[7] if h else 8


def keep_rice(out):
    """NAME.rice from NAME.dps2 (CPU Rice, codec 1): records <QII first, n, len> + compressed data — like --keep-rice
    of the Python reception (stream.StreamReceiver). → number of blocks."""
    k = 0
    with open(out + '.dps2', 'rb') as f, open(out + '.rice', 'wb') as o:
        while True:
            h = f.read(32)
            if len(h) < 32:
                break
            sid, kind, codec, bits, seq, first, ns, plen, crc = struct.unpack('<BBBBIQIII', h[4:32])
            p = f.read(plen)
            if kind == 0 and codec & 3 == 1:
                o.write(struct.pack('<QII', first, ns, plen) + p)
                k += 1
    return k
