"""CAPTURE 0x0030 + MEAS_READ 0x0300 (`45` §2, §0.3; core fw/core/capmeas.c, docs/53 §7): one P1 frame from the trigger,
the device itself opens the frame stream (8 lanes × 6 144 B) over the command's transport → reception in C (USB: usbrec, Wi-Fi:
stream_cli.record_native) → NAME.npy (full-rate series, float32 codes, lane assembly p1.merge) + NAME.json (+ .cal),
then MEAS_READ — the device's measurements for this frame. Registration: server.py → register(...)."""
import json
import os
import struct
import time

import numpy as np

from .. import proto2 as P2
from . import p1 as P1


class CaptureError(RuntimeError):
    pass


def _meas(D):
    return D.run('MEAS_READ', {}) if 'MEAS_READ' in (D.get_caps().get('commands') or {}) else None


def _recv_usb(D, dev, out, req, rep, timeout_ms):
    """Frame reception over USB EP1 in C. End — a kind 2 block; without it — a silence limit (frame did not arrive: no trigger) with
    the reason from MEAS_READ.capture_err. Reception is always stopped (try/finally), including when CAPTURE is refused."""
    tr = dev.tr
    from .. import usbnative as U
    if not isinstance(tr, U.NativeUsb):
        raise CaptureError('usb2 transport with _dps2usb.so is needed (dpos2/build_dps2usb.sh)')
    tr.rx_start(out + '.dps2')
    try:
        rep.update(D.run('CAPTURE', req, timeout=3.0))
        t0 = time.monotonic()
        limit = timeout_ms / 1000.0 + 3.0             # trigger timeout on the device + 49 KB upload
        while True:
            time.sleep(0.05)
            st = tr.stats()
            if st['end_seen']:
                break
            if not st['running']:
                raise CaptureError('USB reception stopped (errno %s)' % st.get('last_errno'))
            if time.monotonic() - t0 > limit and not st['blocks']:
                m = _meas(D) or {}
                why = ('CAPTURE error %d: %s' % (m['capture_err'], m.get('_text') or '')
                       if m.get('capture_err') and m.get('capture_frame') == rep.get('frame_id') else
                       'no frame arrived within %.1f s (no trigger? normal/single mode without a signal)' % limit)
                raise CaptureError(why)
            if time.monotonic() - t0 > limit + 10:
                raise CaptureError('frame arrived incomplete: no end block within %.0f s' % (limit + 10))
    finally:
        tr.rx_stop()
    n, info = tr.to_npy(out + '.dps2', out + '.npy', 0, 8)
    return dict(receive=tr.stats(), convert=info)


def _recv_wifi(D, dev, out, req, rep, esp):
    from ..stream_cli import record_native

    def opener():                                     # CAPTURE reply (8 B) → as STREAM_OPEN for the receiver
        rep.update(D.run('CAPTURE', req, timeout=3.0))
        return P2.unpack_open(struct.pack('<BBBBIIII', rep.get('sid', 1), 0, 8, 0, 0, 0, 0, 0))
    return record_native(dev, esp['esp_host'], out, udp_port=esp['udp_port'], get_cal=False, quiet=True,
                         pc_ip=esp['pc_ip'], opener=opener, idle=max(3.0, req['timeout_ms'] / 1000 + 3))


def _pc_period(series):
    """Series period in full-rate samples from midpoint crossings (dposlib.analysis.frequency, fs = 1)."""
    from dposlib.analysis import frequency
    f, n = frequency(np.asarray(series, np.float64), 1.0)
    return (1.0 / f) if f else None


def pc_period_p1meas(lanes0, order=None):
    """Period and edge count exactly per the core's definition (fw/core/p1meas.c p1m_edges + p1frame.c measure): hysteresis
    mean8 ± max(1, rms/2) (mean8 = round(frame mean), rms — over the frame), samples in time order 8·m + l (lanes in
    ORDER), an edge — an upward crossing of hi; period = (last − first edge) / (edges − 1), in full-rate samples.
    lanes0 — (8, N) uint8. → (period_samples | None, edges). Only for a frame measured by the processor (MEAS_READ flag 2)."""
    order = P1.ORDER if order is None else order
    a = np.asarray(lanes0, np.uint8)
    n = a.size
    mean_q8 = (int(a.sum(dtype=np.uint64)) << 8) // n
    var_q16 = int(((int((a.astype(np.uint64) ** 2).sum()) << 16) - ((int(a.sum(dtype=np.uint64)) ** 2 << 16) // n)) // n)
    rms_q8 = int(var_q16 ** 0.5)
    for _ in range(2):                                  # integer square root without float error
        while rms_q8 * rms_q8 > var_q16:
            rms_q8 -= 1
        while (rms_q8 + 1) ** 2 <= var_q16:
            rms_q8 += 1
    h = max(1, rms_q8 >> 9)
    mean8 = (mean_q8 + 128) >> 8
    hi, lo = mean8 + h, (mean8 - h if mean8 > h else 0)
    seq = a[list(order)].T.ravel()                      # index 8·m + l
    idx = np.flatnonzero((seq > hi) | (seq < lo))
    above = bool(seq[0] > hi)
    edges, first, last = 0, 0, 0
    for i in idx:
        v = int(seq[i])
        if not above and v > hi:
            above = True
            if not edges:
                first = int(i)
            last = int(i)
            edges += 1
        elif above and v < lo:
            above = False
    return ((((last - first) << 8) // (edges - 1)) / 256.0 if edges >= 2 else None), edges


def capture(D, out, usb, timeout_ms=2000, measure=True, esp=None):
    """→ summary. D — Device (mcp2.device), usb — control over USB (then the stream is over USB too)."""
    dev = D.open()
    if not usb and not (esp or {}).get('esp_host'):
        raise CaptureError('Wi-Fi: ESP address not set (DPOS2_ESP or DPOS_ESP_HOST) — nowhere to direct the frame stream')
    req = dict(sid=1, transport='same_as_command', flags=0 if measure else 1, timeout_ms=int(timeout_ms))
    rep = {}
    st0 = D.status()
    res = _recv_usb(D, dev, out, req, rep, timeout_ms) if usb else _recv_wifi(D, dev, out, req, rep, esp)
    raw = np.asarray(np.load(out + '.npy')).astype(np.uint8).ravel() if os.path.exists(out + '.npy') else np.zeros(0, np.uint8)
    if raw.size < P1.SEG_BYTES:
        m = _meas(D) or {}
        raise CaptureError('CAPTURE frame arrived incomplete: %d of %d bytes%s' % (
            raw.size, P1.SEG_BYTES, '; CAPTURE error %d %s' % (m['capture_err'], m.get('_text') or '')
            if m.get('capture_err') else ' (no trigger?)'))
    lanes = P1.lanes_from_bytes(raw.tobytes(), 1)
    cal = D.get_cal()
    calf = None
    if cal.get('data'):
        with open(out + '.cal', 'wb') as f:
            f.write(cal['data'])
        from .. import calfile as CF
        try:
            calf = CF.CalFile.from_bytes(cal['data'])
        except CF.CalError:
            calf = None
        cal = dict(state=cal['state'], id=cal['id'], file=os.path.basename(out) + '.cal')
    meas = _meas(D)
    cav = []
    mine = bool(meas) and meas.get('frame_id') == rep.get('frame_id') and meas.get('capture_frame') == rep.get('frame_id') \
        and bool(meas.get('flags', 0) & 4)
    if meas and not mine:
        cav.append('MEAS_READ refers to another frame (frame %s, CAPTURE %s, "from CAPTURE" flag %s) — device measurements are not '
                   'shown' % (meas.get('frame_id'), rep.get('frame_id'), bool(meas.get('flags', 0) & 4)))
    rate_hz = (meas or {}).get('rate_ksps', 0) * 1000.0 if mine and (meas or {}).get('rate_ksps') else None
    if not rate_hz:
        rate_hz = st0.get('sample_rate')                # GET_STATUS v2: rate just before the capture
    if not rate_hz:
        cav.append('sample rate unknown (neither MEAS_READ nor GET_STATUS): time in samples only')
    series = P1.merge(lanes, calf, int(rate_hz) if rate_hz else None)[0]
    np.save(out + '_lanes.npy', lanes[0])
    np.save(out + '.npy', series)                      # the series instead of raw bytes (raw — _lanes.npy)
    m = json.load(open(out + '.json')) if os.path.exists(out + '.json') else {}
    m.update(description=dict(source='capture', bits=8, sample_rate=rate_hz or 0, layout='single', nch=1,
                              note='full-rate series from 8 lanes (p1.merge); float32 codes'),
             capture=dict(request=req, reply=rep), meas=meas, meas_matches_frame=mine, calibration=cal,
             settings=D.settings(), status_before=st0, tool='dpos2.mcp2.scope_capture')
    with open(out + '.json', 'w') as f:
        json.dump(m, f, ensure_ascii=False, indent=1, default=str)
    if calf is None:
        cav.append('no calibration: the lane seam is visible, values are codes')
    mv = None
    if mine:
        mv = dict(min=meas.get('min'), max=meas.get('max'), mean=meas.get('mean_q8', 0) / 256,
                  rms=meas.get('rms_q8', 0) / 256, edges=meas.get('edges'),
                  period_samples=meas.get('period_q8', 0) / 256 or None,
                  freq_hz=meas.get('freq_mHz', 0) / 1000 or None, frame_id=meas.get('frame_id'))
    pc = dict(min=float(lanes.min()), max=float(lanes.max()), mean=round(float(lanes.mean()), 3),
              rms=round(float(lanes.std()), 3), period_samples=_pc_period(series))
    pc['period_midspan'] = pc['period_samples']          # midpoint ± 10 % (dposlib.analysis): reference
    src = (meas or {}).get('source')                    # MEAS_READ: the source of the numbers is the source byte (1 cpu, 2 fpga), not flags (capmeas.c:115)
    src = {'cpu': 1, 'fpga': 2, 'none': 0}.get(src, src)
    if mine and src == 1:
        # the device counts edges by its own definition (hysteresis around the mean): compare against the same definition,
        # not against the "signal period by the midpoint" (T-027: 7.996 vs 1216 — different quantities)
        pe, ed = pc_period_p1meas(lanes[0])
        pc.update(period_samples=pe, edges=ed, period_def='p1meas: hysteresis mean ± max(1, rms/2), as in the core')
    elif mine:
        pc['period_def'] = ('midpoint ± 10 %% (device measurement source %s: the device edge definition is not '
                            'reproduced, the period may differ)' % ({2: 'FPGA'}.get(src, src)))
    if pc['period_samples'] and rate_hz:
        pc['freq_hz'] = rate_hz / pc['period_samples']
    r = res.get('receive') if isinstance(res.get('receive'), dict) else res
    return dict(npy=out + '.npy', json=out + '.json', samples=int(series.size), sample_rate=rate_hz,
                frame_id=rep.get('frame_id'), measurements_device=mv, measurements_pc_codes=pc,
                receive={k: r.get(k) for k in ('MBps', 'bad_crc', 'seq_gaps', 'blocks', 'unrecoverable_blocks') if k in r},
                caveats=cav)


def register(tool, D, data_dir, RO, ACT, ToolError):
    @tool(annotations=ACT)
    def scope_capture(timeout_ms: int = 2000, measure: bool = True, name: str | None = None) -> dict:
        """CAPTURE: one frame by the current trigger (scope_trigger) — the device itself streams it over the same channel as
        the command; → NAME.npy (950 MS/s series, codes) + NAME.json (+ .cal) and the device measurements (MEAS_READ) next to the
        same quantities computed on the PC from the received data (cross-check). Frame series — scope_frame_capture."""
        caps = D.get_caps()
        if 'CAPTURE' not in (caps.get('commands') or {}):
            raise ToolError('CAPTURE unavailable: the device does not describe it in GET_CAPS')
        st = D.status()
        if st['battery_guard'] == 'streams_stopped':
            raise ToolError('battery: %s' % st['battery_text'])
        out = os.path.join(data_dir(), name or time.strftime('cap_%H%M%S'))
        esp = None
        if D.spec != 'usb2':
            from ..mcp_server import esp_host
            esp = dict(esp_host=esp_host(), udp_port=int(os.environ.get('DPOS2_UDP_PORT', '5003')),
                       pc_ip=os.environ.get('DPOS2_PC_IP') or None)
        try:
            return capture(D, out, D.spec == 'usb2', timeout_ms, measure, esp)
        except (CaptureError, RuntimeError) as e:
            raise ToolError(str(e)) from None
    return scope_capture
