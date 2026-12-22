#!/usr/bin/env python3
"""Queue 1 acceptance through MCP v2 itself (queue 1 acceptance norms, item 1.9): dpos2.mcp2 tools are called the same way
the model calls them (mcp.call_tool by name), results and checks → ~/dpos-data/rec/dpos_bench/DATE/mcp2_accept.{json,md}.

  cd host && ../.venv/bin/python ../tools/mcp2_accept.py --dry-run           # what will be called, without the device
  DPOS_SCOPE_PORT=usb2 ../.venv/bin/python ../tools/mcp2_accept.py           # device over USB (P3 over Wi-Fi: --wifi)
  ../.venv/bin/python ../tools/mcp2_accept.py --steps status,p3_usb,p1 --seconds 30

Steps (in order): status, caps, events0, p3_usb, p3_usb_csi, p3_wifi (--wifi), p3_long (by name only; battery ≥ 5/10), p1, capture, p2, p2_upload (upload of the p2 record over USB; USB only), p4, analyze,
spectrum, export, events, generator. C1TEST (--c1test, P-10 Z3): f_usb_on, f_design, f_signal, f_channel, f_timebase, f_trigger, f_series_usb, f_series_wifi, f_c6, f_c10, f_c14. Thresholds follow the queue 1 acceptance norms line by line (each check in the report carries its target).
Battery: scope_status before every step; level ≤ 1/10 or guard (1/10) stops the whole run (steps inside are ≤ --seconds).
Generator (output into the circuit): mcp2 does not have it (queue 2), so the steps with a generator sine (ENOB/SFDR, trigger types) are only
marked "generator needed"; --signal-ready does not switch anything on by itself: it states that a repeating signal is already on the probe (external source), and enables step P4.
A signal the bench cannot produce by itself gives "skipped" with that reason (not "token needed").
A step the device cannot do (refusal per GET_CAPS) gives "skipped" with a reason, not "fail".
"""
import argparse
import asyncio
import datetime
import json
import contextlib
import os
import shutil
import signal
import subprocess
import sys
import threading
import time
import traceback

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'host'))

UNSUPPORTED = ('unavailable', 'cannot do', 'GET_CAPS', 'does not describe', 'E_UNSUPPORTED', 'UNSUPPORTED', 'no such tool',
               'Unknown tool', 'not on this design', 'E_UNKNOWN_CMD', 'UNKNOWN_CMD')
BATT_STOP = 1                                   # battery rule: at 2/10 everything works, stop only at 1/10
STAMP = time.strftime('%H%M%S')                       # run tag in step file names: the previous run is not overwritten (T-019)
_hard_exit = os._exit                                 # replaced in tests


def nm(base):
    return '%s_%s' % (base, STAMP)
CSI_SECONDS = 20.0                                    # P3 FPGA Rice: as in r4 (the "0 gaps" check is not shortened); conversion to .npy ~0.8 MB/s (T-028) does not fit the budget, so n_samples may be None
STEP_TIMEOUT = 300.0                                  # s per step (--step-timeout; 0 means no limit)


class StepTimeout(BaseException):
    """The step did not fit into the timeout. BaseException: not swallowed by `except Exception` in the tools, finally blocks (CLOSE) run."""


def dump_stacks(path, label=''):
    """Stack of all Python threads (sys._current_frames) → file path; plus `py-spy dump` if it is in PATH (with a timeout).
    Called at the moment of the timeout, before the record is cancelled. → path or None (could not write)."""
    names = {t.ident: t.name for t in __import__('threading').enumerate()}
    L = ['# thread stacks, %s %s' % (_now(), label), '']
    for tid, fr in sys._current_frames().items():
        L.append('--- thread %s (%s)%s' % (tid, names.get(tid, '?'), ' [main, captured in the timeout handler]'
                                          if tid == __import__('threading').main_thread().ident else ''))
        L.extend(x.rstrip('\n') for x in traceback.format_stack(fr))
        L.append('')
    spy = shutil.which('py-spy')
    if spy:
        try:
            r = subprocess.run([spy, 'dump', '--nonblocking', '--pid', str(os.getpid())], capture_output=True, text=True, timeout=10)
            L += ['--- py-spy dump --nonblocking (without stopping the process: the record thread does not freeze, SEC-T-017)', r.stdout, r.stderr]
        except KeyboardInterrupt:
            raise
        except BaseException as e:                    # noqa: BLE001
            L.append('--- py-spy: %s' % e)
    try:
        os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
        with open(path, 'w') as f:
            f.write('\n'.join(L) + '\n')
        return path
    except OSError:
        return None


@contextlib.contextmanager
def deadline(sec, on_timeout=None):
    """Block timeout via SIGALRM (POSIX main thread only; otherwise no limit). A blocking call in C is interrupted
    on return from it (USB calls have their own timeouts)."""
    if not sec or not hasattr(signal, 'SIGALRM'):
        yield
        return
    def _alarm(*_):
        e = StepTimeout('step timeout %g s' % sec)
        if on_timeout:
            try:
                e.stack_file = on_timeout()           # the stack is captured BEFORE the record is cancelled
            except KeyboardInterrupt:                 # Ctrl-C while capturing the stack is not swallowed (SEC-T-017)
                raise
            except BaseException:                     # noqa: BLE001
                e.stack_file = None
        raise e

    try:
        old = signal.signal(signal.SIGALRM, _alarm)
    except ValueError:                                # not the main thread
        yield
        return
    signal.setitimer(signal.ITIMER_REAL, sec)
    try:
        yield
    finally:
        signal.setitimer(signal.ITIMER_REAL, 0)
        signal.signal(signal.SIGALRM, old)


def _default_out():
    return os.path.join(os.path.join(os.path.expanduser(os.environ.get('DPOS_DATA', '~/dpos-data')), 'rec/dpos_bench'), datetime.date.today().strftime('%Y%m%d'))


def _now():
    return datetime.datetime.now().isoformat(timespec='seconds')


def _say(*a):
    print(*a, flush=True)                             # under `timeout` the output to a file is otherwise lost in the buffer


def pick(d, *keys):
    """First value found by key names (descending into dicts)."""
    if isinstance(d, dict):
        for k in keys:
            if k in d and d[k] is not None:
                return d[k]
        for v in d.values():
            r = pick(v, *keys)
            if r is not None:
                return r
    return None


class Runner:
    def __init__(self, server, dry=False, log=print):
        self.m, self.dry, self.log = server, dry, log
        self.calls = []
        self.abandoned = []                              # worker threads of calls abandoned on a step timeout

    def call(self, tool, **args):
        """Call a tool like the model: → (ok, result | error text)."""
        self.calls.append(dict(tool=tool, args=args))
        if self.dry:
            return True, {'dry_run': True}
        t0 = time.monotonic()
        # The call runs in a daemon thread, the main thread waits in join(): the SIGALRM step timeout interrupts the wait, and asyncio.run does not
        # wait for the tool worker thread on cancellation (otherwise a hung to_npy would hold both the timeout and the process exit).
        box = {}

        def work():
            try:
                box['r'] = asyncio.run(self.m.mcp.call_tool(tool, args))
            except BaseException as e:               # noqa: BLE001
                box['e'] = e
        th = threading.Thread(target=work, name='mcp-call-' + tool, daemon=True)
        th.start()
        try:
            while th.is_alive():
                th.join(0.2)
        except BaseException:
            self.abandoned.append(th)
            raise
        if 'e' in box:
            e = box['e']
            if isinstance(e, Exception):             # ToolError and the rest as text, the way the model sees it
                return False, '%s: %s' % (type(e).__name__, e)
            raise e
        r = box['r']
        dt = round(time.monotonic() - t0, 2)
        if getattr(r, 'is_error', False):
            return False, r.content[0].text if r.content else 'error'
        if getattr(r, 'structured_content', None) is not None:
            out = r.structured_content.get('result', r.structured_content)
        else:
            try:
                out = json.loads(r.content[0].text)
            except (ValueError, IndexError, AttributeError):
                out = {'text': str(r)}
        if isinstance(out, dict):
            out.setdefault('_seconds', dt)
        return True, out


def _ev_account(c, step, s, gaps):
    """Event loss accounting from scope_events replies: s.lost_total (inside a reply + since the previous call); gaps is the number of stream
    gaps in step `step` (they explain a skip, but not more than their number)."""
    ev = c.setdefault('ev', dict(lost=0, explained=0, seen=0, per_step={}))
    lost = int(s.get('lost_total', s.get('lost_between', 0)) or 0)
    ev['lost'] += lost
    ev['explained'] += min(lost, int(gaps or 0))
    ev['seen'] += int(s.get('count') or 0)
    ev['per_step'][step] = (lost, int(gaps or 0))


def _still_converting(f):
    """Background conversion .dps2 → .npy of this file is still running (budget exceeded): the .npy is incomplete."""
    try:
        from dpos2 import usbrec
        base = f[:-4] if f.endswith('.npy') else f
        return (base + '.dps2') in usbrec._PENDING or (base + '.dps2') in usbrec._HANDED
    except Exception:                                 # noqa: BLE001
        return False

# ---- queue 1 acceptance norms: the ONE place with the numbers and the reference to the decision ----
# Rule of 2026-11-15 for line 1.1: the ACHIEVED values are recorded; the former goal of ≥ 45 MB/s is deferred, no limit is written,
# 45 is not pursued for now; a drop below the achieved value is a regression. MB/s here is always 10^6 bytes/s (usbrec: bytes/dt/1e6).
from norms_q1 import NORM_REF, ACHIEVED_USB_STREAM_MBPS, ACHIEVED_P2_UPLOAD_MBPS, not_below   # noqa: E402  (one place for the norms)
WIFI_MIN_MBPS, WIFI_RSSI_MIN = 8.0, -50            # 1.1 Wi-Fi stream: ≥ 8 MB/s at RSSI ≥ −50 dBm
P3_LONG_SECONDS, P3_LONG_BITS, P3_LONG_MIN_BATT = 540.0, 6, 5   # 1.6 P3: 9 min, 6 bits, battery ≥ 5/10 (stop and refusal below)
# Battery at least once every 10 min (battery rule): the interval covers only the 540 s record and closing the stream. There is no conversion to .npy
# in this step at all (scope_record npy=False: .dps2 ≈ 13.7 GB, .npy ≈ 64 GB for 540 s), the .dps2 is not parsed; scope_record reads the battery right
# after closing the stream, still under the device lock; the criteria come from the receiver statistics (kind 3, seq_gaps, CRC) and STREAM_STAT.
P3_LONG_GAP_LIMIT = 600.0                          # battery rule: battery at least once every 10 min
P3_LONG_MIN_SHARE = 0.95                           # receive not shorter than 95 % of the requested time (a short record is not "0 gaps in 540 s")
P3_LONG_MIN_MBPS = 10.0                            # 🟡 lower speed limit for Rice B=6: r5 T-021 (0x83 + Rice B=6) gave 23.35 MB/s, kind3 0;
#                                                   the limit is less than half, a margin for the ADC (noise compresses worse)
P3_LONG_DISK_MARGIN = 2e9                          # space margin on top of the .dps2 estimate


def p3_long_disk_need(sec):
    """Space for the p3_long .dps2, bytes: the stream is not faster than USB (44.4 MB/s achieved) × sec + margin (540 s → 26 GB)."""
    return int(sec * ACHIEVED_USB_STREAM_MBPS * 1e6 + P3_LONG_DISK_MARGIN)


def p3_long_disk_free(r):
    """Free space on the records disk (server data_dir, DPOS_SCOPE_DATA), bytes; None means unknown (dry-run)."""
    return _p3_long_disk_free_real(r)


def _p3_long_disk_free_real(r):
    if getattr(r, 'dry', False):
        return None
    try:
        dd = r.m.data_dir() if hasattr(r.m, 'data_dir') else os.path.expanduser(os.environ.get('DPOS_SCOPE_DATA', '~/dpos-data/dpos350p/scope'))
        while dd and not os.path.exists(dd) and os.path.dirname(dd) != dd:   # the folder does not exist yet: the space is on the same disk higher up
            dd = os.path.dirname(dd)
        return shutil.disk_usage(dd).free
    except OSError:
        return 0                                       # unknown: do not start
U_MBS = 'MB/s (10⁶ B/s)'                           # report units: speed in 10⁶ B/s, P2 record size in MiB (2²⁰ B)
U_MIB = 'MiB (2²⁰ B)'
NORM_TEXT = {
    'p3_usb': 'not below the achieved %.1f %s (%s; goal ≥ 45 deferred)' % (ACHIEVED_USB_STREAM_MBPS, U_MBS, NORM_REF),
    'p2_upload': 'not below the achieved %.1f %s (%s; goal ≥ 45 deferred), on an FPGA counter record 0x83, ADC record for reference (2026-11-16)' % (ACHIEVED_P2_UPLOAD_MBPS, U_MBS, NORM_REF),
    'p3_wifi': '≥ %g %s at RSSI ≥ %d dBm (norm 1.1)' % (WIFI_MIN_MBPS, U_MBS, WIFI_RSSI_MIN),
    'p3_long': '%d s, FPGA Rice %d bits, 0 gaps at an acceptable speed; battery ≥ %d/10 (norm 1.6)' % (
        P3_LONG_SECONDS, P3_LONG_BITS, P3_LONG_MIN_BATT),
}
STEP_NAMES = ('status', 'caps', 'events0', 'p3_usb', 'p3_usb_csi', 'p3_wifi', 'p3_long', 'p1', 'capture', 'p2', 'p2_upload', 'p4',
              'analyze', 'spectrum', 'export', 'events', 'generator')   # step order of step_defs (checked by a test)
C1_STEPS = ('f_usb_on', 'f_design', 'f_signal', 'f_channel', 'f_timebase', 'f_trigger', 'f_series_usb', 'f_series_wifi', 'f_c6', 'f_c10', 'f_c14')
USB_RUN_STEPS = ('status', 'f_usb_on', 'f_signal', 'f_series_usb', 'f_c6', 'f_c14')   # USB run (--usb-run is the only way): USB_MODE and the switch to usb2 first, the signal is already on the USB connection
STEP_NAMES = STEP_NAMES + C1_STEPS                  # P-10 Z3: steps of the C1TEST check app (FAST design), enabled by --c1test
C6_MIN_FPS, C6_F4_FPS, C6_REF_FPS = 450.0, 2151.0, 1500.0   # Ts-6: norm ≥ 450 frames/s; 2151 (F4) and 1500 are for comparison only
FRAME_PAUSE_SCLK = 32                                       # pause between frames, SCLK cycles, as in F4 (SERIES_ARM, Ch-037 §9), explicit in Ts-6 and Ts-14
C10_FRAMES, C14_MBPS = 1000, 45.20                          # Ts-10: 1000 frames, 0 mismatches; Ts-14 ≥ 45.20 MB/s (accepted norm), no tolerance
OPT_IN = ('p3_long',)                              # the step runs only if named in --steps (9 min; not part of "all steps")
MIN_BATT = {'p3_long': P3_LONG_MIN_BATT}           # step → minimum battery level (otherwise refusal and run stop)


def esp_status_rssi():
    """Wi-Fi RSSI (dBm) and ESP state from GET /api/status (DPOS2_ESP). → dict(rssi, channel, ...) | dict(error)."""
    try:
        from dpos2.mcp_server import esp_get
        st = esp_get('/api/status')
        if st is None:
            return dict(error='DPOS2_ESP is not set')
        sta = st.get('sta') or {}
        return dict(rssi=sta.get('rssi'), channel=sta.get('channel'), connected=sta.get('connected'), version=st.get('version'))
    except Exception as e:                         # noqa: BLE001  (bench: no ESP, do not crash)
        return dict(error='%s: %s' % (type(e).__name__, e))


def wifi_checks(s, rssi_before, rssi_after):
    """1.1 Wi-Fi: receive speed in C ≥ 8 MB/s at RSSI ≥ −50; RSSI goes into the report (before and after; the worst is used).
    RSSI not read or below −50: the norm condition is not met → ok None ("not measured"), the speed value is still in the report."""
    mb = s.get('MBps')
    vals = [x for x in (rssi_before, rssi_after) if isinstance(x, (int, float))]
    worst = min(vals) if vals else None
    cond = worst is not None and worst >= WIFI_RSSI_MIN
    why = '' if cond else (' (RSSI not read, the norm does not apply)' if worst is None else
                           ' (RSSI %d < %d, the norm does not apply)' % (worst, WIFI_RSSI_MIN))
    c0 = check('Wi-Fi stream, %s%s' % (U_MBS, why), mb, (mb or 0) >= WIFI_MIN_MBPS if cond else None, NORM_TEXT['p3_wifi'])
    c0['required'] = True                          # without a read RSSI ≥ −50 the step result is "not measured", not "ok"
    return [c0,
            dict(metric='RSSI before / after, dBm (the worst is checked)', value=(rssi_before, rssi_after),
                 target='≥ %d for the norm to apply' % WIFI_RSSI_MIN, ok=None if worst is None else worst >= WIFI_RSSI_MIN),
            check('unrecovered blocks', s.get('unrecoverable_blocks'), s.get('unrecoverable_blocks') == 0, '0')]


def check(name, value, ok, target):
    return dict(metric=name, value=value, target=target, ok=None if value is None or ok is None else bool(ok))


_TRIG_HDR = ('mode', 'coupling', 'seq', 'unit')


def trig_params_from_get(hexs):
    """TRIG_GET reply (hex: 32 header + A 32 + B 32 + levels + seq + applied, fw/core/trig.c cfg_out) → params for TRIG_SET
    (names from fw/core/caps.c D_TRIG_SET; enums as numbers). None means the reply was not parsed."""
    try:
        b = bytes.fromhex(hexs)
    except (TypeError, ValueError):
        return None
    if len(b) < 96:
        return None
    u16 = lambda o: int.from_bytes(b[o:o + 2], 'little')
    u32 = lambda o: int.from_bytes(b[o:o + 4], 'little')
    s32 = lambda o: int.from_bytes(b[o:o + 4], 'little', signed=True)
    p = dict(mode=b[0], coupling=b[1], seq=b[2], unit=b[3], pre_permille=u16(4), holdoff_ns=u32(8), holdoff_events=u32(12),
             delay_ns=u32(16) | u32(20) << 32, b_delay_ns=u32(24), b_count=u32(28))
    for pre, o in (('a_', 32),) + ((('b_', 64),) if b[2] == 1 else ()):
        p.update({pre + 'type': b[o], pre + 'source': b[o + 1], pre + 'slope': b[o + 2], pre + 'sub': b[o + 3], pre + 'op': b[o + 4],
                  pre + 'state_src': b[o + 5], pre + 'state_other': b[o + 6], pre + 'level': s32(o + 8), pre + 'level_b': s32(o + 12),
                  pre + 'hyst': u32(o + 16), pre + 't1_ns': u32(o + 20), pre + 't2_ns': u32(o + 24), pre + 'other_level': s32(o + 28)})
    return p


def p1_segment_checks(npz, level=None, expect_level=None):
    """Line 1.5 "marks ±1 sample" and the count of code 255 from the saved P1 series (T-051, host/dpos2/p1segments.py).
    The mark check is mandatory (required): no record, lanes, rises, too few measured frames, or a parse failure →
    value None and the step is "not measured", not "ok" with an empty line (SEC-T-051 F-3). The norm is not interpreted: the value is σ / largest
    deviation / from which edge point it was read, the verdict follows the current norm (max |d| ≤ 1). Outliers are for reference."""
    try:
        from dpos2 import p1segments as PS
        res = PS.analyze_p1(npz, level=level) if npz else dict(edges=dict(status='no_data', reason='P1 record not captured'),
                                                               glitch=dict(status='no_data', reason='P1 record not captured'))
    except Exception as e:                                      # noqa: BLE001  (parsing must not crash the run)
        err = dict(status='error', reason='record parse failure: %s: %s' % (type(e).__name__, e))
        res = dict(edges=err, glitch=dict(status='no_data', reason=err['reason']))
    e, g = res['edges'], res['glitch']
    good = e['status'] == 'ok'
    val = None
    level_issue = None                                          # SEC-T-056 F-2: the level comes from the record (TRIG_GET); the one set by the bench is only for cross-checking
    if expect_level is not None and good:
        src, lv = e.get('level_source'), e.get('level_value')
        if src == 'set by the caller':
            level_issue = 'trigger level in the record is "set by caller" (the device did not return it, TRIG_GET): the applied level is not confirmed'
        elif lv is not None and abs(lv - float(expect_level)) > 0.5:
            level_issue = 'trigger level from the record %g codes differs from the one set by the bench %g by more than 0.5 code' % (lv, float(expect_level))
    counted_no = e.get('verdict') == 'not_counted'                # rule of 2026-11-16 (3): frames dropped by the core → "not counted"
    if good and e.get('ok') is not None:
        val = 'σ %.2f / largest %.1f, edge from: %s, %s' % (
            e['sigma'], e['max_abs'], e['level'], 'new-format mark, dropped %d' % e['rejected_total']
            if e['label_format'] == 'new' else 'old-format mark')
    c1 = check('P1 mark vs edge: σ / max |d|, samples', val, False if counted_no else (e.get('ok') if good else None),
               'every frame, largest |edge − mark| from the trigger level ≤ 1; the core dropped frames → not counted '
               '(norm 1.5; 2026-11-16)')
    c1['required'] = True
    if level_issue:
        c1['ok'] = None
        c1['value'] = None
        c1['why'] = 'not measured: ' + level_issue
    elif counted_no:
        c1['ok'] = False
        c1['why'] = e.get('not_counted')
    elif not good or e.get('ok') is None:
        c1['why'] = e.get('reason') or e.get('not_measured')
    return [c1,
            check('P1 segments by polarity at the mark (rise/fall)', '%d/%d' % (e['rises'], e['falls']) if good else None,
                  None, 'for reference'),
            check('P1 codes 255 (lanes 0…7), for reference', g['per_lane'] if g['status'] == 'ok' else None, None, 'for reference')]


def strict(name, value, ok, target):
    """Like check, but no value means not passed (not "not evaluated"): p3_long acceptance criteria."""
    return dict(metric=name, value=value, target=target, ok=value is not None and bool(ok))


CPU_COPY_KEYS = ('cpu_copies', 'cpu_copy_bytes', 'copies_cpu')   # keys in the tool reply (if they ever appear); the main source is the record .json, zero_copy.copy_bytes
# RULE of 2026-11-16 (norm 1.1 "CPU copies 0"): copying block headers while uploading a P2 record is not counted as a violation
# of the norm; the norm is about the record data. The core copies only the block head (stream.c zc_bounce: at most 512 − DPS2_HDR bytes per block).
# False: not a violation (ok True if exactly the heads are copied: bytes per block ≤ COPY_HEAD_MAX, blocks > 0, copy + direct = record size);
# True: any copy > 0 is a violation; None: no decision (ok None). Edit only this line.
COPY_HEADS_VIOLATE_NORM = False
DPS2_HDR = 32                                      # fw/core/stream.c:29 (DPS2 header in the first 512-byte packet of a block)
COPY_HEAD_MAX = 512 - DPS2_HDR                     # largest block head copied by the CPU (stream.c:988-991)


def noise_ref_checks(s):
    """T-054: P4 reference numbers (without the lane pattern) as separate lines; they do not affect the step verdict (ok None)."""
    from dpos2.mcp2.refnums import noise_ref_line
    r = s.get('noise_ref') if isinstance(s, dict) else None
    if not r:
        return []
    return [check('P4 for reference: noise without the lane pattern (times) vs √N', r.get('ratio'), None, 'for reference; the norm is unchanged'),
            check('P4 for reference: lane pattern, codes (frame / mean)', (r.get('pattern_codes_single'), r.get('pattern_codes_mean')), None, 'for reference'),
            check('P4 for reference: line', noise_ref_line(r), None, 'for reference')]


def upload_ref_checks(s, tag=''):
    """T-054: reference numbers for the P2 upload (share of USB stuffed bits, packets per microframe, device time). Only for a raw record
    (.npy = stream bytes); no file/field means the line is not added. ok None: does not affect the verdict."""
    from dpos2.mcp2.refnums import upload_ref, upload_ref_line
    import numpy as np
    try:
        npy = s.get('npy') if isinstance(s, dict) else None
        if not npy or not os.path.exists(npy):
            return []
        meta = json.load(open(os.path.splitext(npy)[0] + '.json')) if os.path.exists(os.path.splitext(npy)[0] + '.json') else {}
        raw = meta.get('codec') in (0, 'raw', None) and meta.get('bits') in (8, None)
        up = dict(s.get('upload') or {})
        up.update(meta.get('receive') or {})
        ref = upload_ref(np.load(npy, mmap_mode='r') if raw else None, up, meta.get('device_stat'))
    except Exception as e:                                   # noqa: BLE001: a reference number must not crash the step
        return [check('P2 upload%s for reference' % tag, 'not computed: %s' % e, None, 'for reference')]
    return [check('P2 upload%s for reference: share of USB stuffed bits' % tag, ref.get('stuff_fraction'), None, 'for reference (raw 8-bit record)'),
            check('P2 upload%s for reference: packets per microframe' % tag, ref.get('packets_per_uframe'), None, 'for reference (PC MB/s / 512 / 8000)'),
            check('P2 upload%s for reference: device time, µs' % tag, ref.get('device_us'), None, 'for reference (device_stat[13])'),
            check('P2 upload%s for reference: line' % tag, upload_ref_line(ref), None, 'for reference')]


def adc_upload_checks(s):
    """The ADC record of step p2 during upload is for reference only (2026-11-16 (1)): speed and USB stuffed bits
    are printed, there is no verdict (the ADC record content changes the number of stuffed bits, and the speed depends on it)."""
    tag = ' (ADC record)'
    if not isinstance(s, dict):
        return [check('P2 upload%s for reference: ADC record' % tag, 'no ADC record in this run', None, 'for reference')]
    up = s.get('upload') or {}
    return [check('P2 upload%s for reference, %s' % (tag, U_MBS), pick(up, 'MBps'), None, 'for reference, no verdict (2026-11-16)')] \
        + upload_ref_checks(s, tag)


def counter_record_checks(s):
    """SEC-T-056 F-1: the 1.1 verdict only on a COUNTER record. Mandatory lines: record mode (.json → description.rec.csi_mode == 0x83;
    no field means "not measured") and content (ctrcheck.counter_report on the .npy: checked > 0, errors 0; no file means "not measured")."""
    import numpy as np
    npy = s.get('npy') if isinstance(s, dict) else None
    meta, mode, content = {}, None, None
    try:
        jp = os.path.splitext(npy)[0] + '.json' if npy else None
        if jp and os.path.exists(jp):
            meta = json.load(open(jp))
        mode = ((meta.get('description') or {}).get('rec') or {}).get('csi_mode')
    except Exception:                                        # noqa: BLE001
        mode = None
    c_mode = check('record is the FPGA counter (mode description.rec.csi_mode = 0x83)', mode if mode is None else '0x%02X' % mode,
                   None if mode is None else mode == 0x83, '0x83 (2026-11-16 (1)); no field means not measured')
    c_mode['required'] = True
    try:
        if npy and os.path.exists(npy):
            from dpos2 import ctrcheck as CC
            rec = (meta.get('description') or {}).get('rec') or {}
            holes = meta.get('holes')
            holes = holes if isinstance(holes, list) and all(isinstance(h, (list, tuple)) and len(h) == 2 for h in holes) else None
            rep = CC.counter_report(np.load(npy, mmap_mode='r'), rec.get('frame_bytes') or 0, holes)
            content = (rep.get('errors'), rep.get('checked'))
            good = rep.get('ok') and rep.get('errors') == 0 and bool(rep.get('checked')) and not meta.get('gaps')
    except Exception as e:                                   # noqa: BLE001
        content, good = 'not checked: %s' % e, None
    c_cnt = check('record is the counter: k+c content (errors / checked)', content, None if content is None or isinstance(content, str) else good,
                  'errors 0, checked > 0 (ctrcheck); no file means not measured')
    c_cnt['required'] = True
    return [c_mode, c_cnt]


def _samples(s):
    """Record size in bytes from the .json (samples), for the "copy + direct = record" cross-check."""
    try:
        npy = s.get('npy')
        return json.load(open(os.path.splitext(npy)[0] + '.json')).get('samples')
    except Exception:                                        # noqa: BLE001
        return None


def copy_check(s):
    """The "CPU copies" line (norm 1.1; mandatory). The number is bytes from STREAM_STAT[19], the PC writes them into the record .json as
    zero_copy.copy_bytes (usbrec.zero_copy); no field means "not measured", not "0". copy_bytes == 0 passes; > 0 is judged by COPY_HEADS_VIOLATE_NORM."""
    cb = pick(s, *CPU_COPY_KEYS) if isinstance(s, dict) else None
    zc, note = {}, ''
    try:
        npy = s.get('npy') if isinstance(s, dict) else None
        jp = os.path.splitext(npy)[0] + '.json' if npy else None
        if jp and os.path.exists(jp):
            zc = json.load(open(jp)).get('zero_copy') or {}
    except Exception:                                        # noqa: BLE001
        zc = {}
    if cb is None and isinstance(zc, dict):
        cb = zc.get('copy_bytes')
    if cb is None:
        return dict(check('upload: CPU copies (not measured: no zero_copy.copy_bytes in the record)', None, None, '0 (norm 1.1)'), required=True)
    tot = (zc.get('copy_bytes') or 0) + (zc.get('direct_bytes') or 0) if isinstance(zc, dict) else 0
    share = zc.get('copy_share') if isinstance(zc, dict) and zc.get('copy_share') is not None else (cb / tot if tot else None)
    val = cb
    if cb:
        val = '%d B' % cb + ' (%s of the upload; blocks %s)' % ('%.2f %%' % (100 * share) if share is not None else 'share unknown', zc.get('blocks', '?'))
        if zc.get('blocks'):
            val += '; ~%.0f B per block: block heads are copied, the record data itself goes without a copy (stream.c:1098-1104)' % (cb / zc['blocks'])
    if cb == 0:
        ok = True
    elif COPY_HEADS_VIOLATE_NORM is None:
        ok, val = None, val + '; NEEDS A DECISION: whether copying heads counts as a violation of "0"'
    elif COPY_HEADS_VIOLATE_NORM:
        ok = False
    else:                                                     # block heads are not a violation; but the copy must be exactly the heads
        blocks, direct, samples = zc.get('blocks'), zc.get('direct_bytes'), _samples(s)
        why = None
        if not blocks:
            why = 'number of blocks unknown'
        elif cb > blocks * COPY_HEAD_MAX:
            why = 'copy of %d B is larger than the block heads (%d blocks × at most %d B = %d B): more than the heads is copied' % (cb, blocks, COPY_HEAD_MAX, blocks * COPY_HEAD_MAX)
        elif samples is not None and direct is not None and cb + direct != samples:
            why = 'copy + direct bytes (%d) do not equal the record size (%d)' % (cb + direct, samples)
        if why:
            ok, val = False, val + '; NOT BLOCK HEADS: ' + why
        elif samples is None or direct is None:
            ok, val = None, val + '; not cross-checked with the record size (no samples/direct_bytes)'
        else:
            ok, val = True, val + '; block heads only (≤ %d B per block), copy + direct = record size %d' % (COPY_HEAD_MAX, samples)
    c = check('upload: CPU copies', val, ok, '0 (norm 1.1)')
    if ok is None:
        c['why'] = 'not cross-checked with the record or no decision (COPY_HEADS_VIOLATE_NORM)'
    elif ok is False:
        c['why'] = val
    c['required'] = True
    return c


def upload_checks(s):
    """Checks of the P2 record upload (scope_deep_record reply): the verdict is on an FPGA COUNTER record (0x83): MB/s, receive errors, CPU copies,
    plus the mandatory "record is the counter" lines (mode and content; F-1). The core does not count CPU copies yet: the field is missing →
    value None, ok None ("not measured", the line is mandatory, F-4: half of norm 1.1), not "0"."""
    up = (s.get('upload') or {}) if isinstance(s, dict) else {}
    mbps = pick(up, 'MBps')
    c_copy = copy_check(s)
    return [check('P2 upload over USB, %s' % U_MBS, mbps, not_below(mbps, ACHIEVED_P2_UPLOAD_MBPS), NORM_TEXT['p2_upload']),
            check('upload: bad CRC / gaps', (up.get('bad_crc'), up.get('gaps')),
                  up.get('bad_crc') == 0 and up.get('gaps') == 0, '0 / 0'),
            c_copy] + counter_record_checks(s) + upload_ref_checks(s)


SPEED_TOL = 0.02                                   # tolerance of the P2 record speed against the design source speed (2026-11-14)
SCOPE9_MBPS = 150.0                                # norm 1.6 requirement for scope9 only (2 samples/cycle)


def parse_usercode(v):
    """USERCODE from the device reply ('0xC2DA', '0x0000C2DA', a number) → int | None."""
    try:
        return None if v is None else (int(v, 0) if isinstance(v, str) else int(v)) & 0xFFFF
    except (TypeError, ValueError):
        return None


def p2_speed_target(usercode, rate_hz):
    """P2 record speed norm by design type (norm 1.6): → (MB/s | None, explanation).
    scope8 (USERCODE 0xC2D0..0xC2FF): source speed = sample rate / 8 (ADC clock × 10 / 8 bytes/s for 1 byte per receive
    cycle; 950 MS/s → 118.75) with a −2 % tolerance; scope9 (0xC3xx): 150 MB/s. Rate not read / design unknown → None."""
    if usercode is None:
        return None, 'USERCODE not read'
    if 0xC2D0 <= usercode <= 0xC2FF:
        if not rate_hz:
            return None, 'sample rate not read'
        src = rate_hz / 8e6
        return round(src * (1 - SPEED_TOL), 3), 'scope8: source %.2f MB/s (%.2f MS/s / 8) − 2 %%' % (src, rate_hz / 1e6)
    if 0xC300 <= usercode <= 0xC3FF:
        return SCOPE9_MBPS, 'scope9: 150 MB/s'
    return None, 'design USERCODE 0x%04X unknown' % usercode


def settle_arm(D, hold=1.0, tries=6, step=0.2):
    """Admission on the current connection AFTER the app has processed the departure of the previous client: right after the old connection closes, the app
    may still revoke the admission (fpga_cmds_reset → disarm), a race. Admit and watch GET_CAPS design.admitted for `hold` s; if revoked, admit again
    (up to `tries` times). Stably admitted: return; otherwise RuntimeError (the step will not run on a non-admitted design)."""
    for _ in range(tries):
        D.open()
        D.arm = None
        D.caps = None                                  # admission from a fresh GET_CAPS, not from the cache
        D.ensure_armed()
        t_end, ok = time.monotonic() + hold, True
        while time.monotonic() < t_end:
            time.sleep(step)
            d = (D.get_caps(refresh=True).get('design') or {})
            if not d.get('admitted'):
                ok = False
                break
        if ok:
            return True
    raise RuntimeError('design admission did not hold for %g s in %d attempts (the app revokes it after a client leaves)' % (hold, tries))


def lsusb():
    import subprocess
    return subprocess.run(['lsusb', '-d', '8888:2222'], capture_output=True, text=True).stdout.strip()


def usb_acl(log=_say):
    """Access to the device USB node for the current user (sudo -n setfacl)."""
    import subprocess
    o = lsusb()
    if not o:
        return None
    p = o.split()
    node = '/dev/bus/usb/%s/%s' % (p[1], p[3].rstrip(':'))
    r = subprocess.run(['sudo', '-n', 'setfacl', '-m', 'u:%s:rw' % (os.environ.get('USER') or __import__('getpass').getuser()), node], capture_output=True, text=True)
    log('ACL %s rc=%s %s' % (node, r.returncode, r.stderr.strip()))
    return node if r.returncode == 0 else None


class _StandSig:
    """Bench signal through the MCP server Dpos: `f2frame.Sig` (GEN_SINE 1 → CH1 V/div selection → level and hysteresis); requests go over the LIVE connection
    of the Device (`D.open()` on every access): a connection change does not leave a closed descriptor for GEN_OFF at the end."""

    def __init__(self, D, mvs=None):
        self.D, self.mvs = D, mvs
        self.g_hex = self.levels_result = self.idx = self.vdiv_mv = self._sig = None
        self.steps = []

    def start(self):
        from mcpscope.tools.c1.scen import f2frame as F, scenarios as S
        ctx = S.Ctx(writes=True, build=0xF2FA, log=lambda s: None)
        self._sig = F.Sig(self.D.open(), ctx).__enter__()
        self.g_hex = self._sig.g.hex()
        res = S.Result('lv')
        self.levels_result = self._sig.levels(res)
        self.steps = res.steps
        self.idx = self._sig.ranges[-1] if self._sig.ranges else None
        if self.idx is not None and self.mvs and self.idx < len(self.mvs):
            self.vdiv_mv = self.mvs[self.idx]
        return self

    def again(self):
        """New connection: admission and relays/generator were reset by the app (fpga_cmds_reset → disarm + fpga_gen_safe); admission and generator again."""
        self.D.ensure_armed()
        self.g_hex = self.D.open().request(0x0F5D, bytes([1])).hex()

    def stop(self):
        if self._sig is None:
            return
        try:
            try:
                dev = self.D.open()
            except Exception:                          # noqa: BLE001: the connection died: reopen, admit, switch off
                self.D.drop()
                dev = self.D.open()
            self.D.ensure_armed()
            self._sig.link = dev                       # Sig.__exit__ takes link: the live one, not the one at start
            self._sig.__exit__()                       # GEN_OFF 0x0F5B and CH1 at the coarsest
        finally:
            self._sig = None


def make_sig(D, mvs=None):
    return _StandSig(D, mvs)


def step_defs(a):
    """Step: (name, what is checked per the norms, function(runner, ctx) → (calls, checks, files))."""
    S = a.seconds

    def status(r, c):
        ok, s = r.call('scope_status')
        if not ok:
            return s, [], {}
        c['status0'] = s
        b = pick(s, 'battery') or {}
        return s, [check('battery, level', b.get('level'), (b.get('level') or 0) > BATT_STOP, '> %d/10' % BATT_STOP),
                   check('battery guard', b.get('guard'), b.get('guard') in (None, 'ok', 'low'), 'ok/low')], {}

    def caps(r, c):
        ok, s = r.call('scope_caps')
        if ok:
            c['caps'] = s
        return s, [], {}

    def events0(r, c):
        ok, s = r.call('scope_events', wait_s=0.2)
        return s, [], {}

    def p3_usb(r, c):
        if r.m.D.spec != 'usb2' and not r.dry:
            return 'skipped: control is not over USB (DPOS_SCOPE_PORT=usb2)', [], {}
        ok, s = r.call('scope_record', source='pattern', seconds=S, name=nm('acc_p3_usb_pattern'))
        if not ok:
            return s, [], {}
        rx = s.get('receive') or {}
        return s, [check('USB pattern stream, %s' % U_MBS, rx.get('MBps'), not_below(rx.get('MBps'), ACHIEVED_USB_STREAM_MBPS),
                         NORM_TEXT['p3_usb']),
                   check('bad CRC', rx.get('bad_crc'), rx.get('bad_crc') == 0, '0'),
                   check('block number gaps', rx.get('seq_gaps'), rx.get('seq_gaps') == 0, '0'),
                   check('gaps (kind 3)', s.get('gaps'), s.get('gaps') == 0, '0')], {'npy': s.get('npy')}

    def p3_usb_csi(r, c):
        if r.m.D.spec != 'usb2' and not r.dry:
            return 'skipped: control is not over USB', [], {}
        ok, s = r.call('scope_record', source='csi', csi_mode=0x81, codec='rice-fpga', bits=6, seconds=min(S, getattr(a, 'csi_seconds', CSI_SECONDS)),
                       name=nm('acc_p3_csi_rice6'))
        if not ok:
            return s, [], {}
        c['adc_file'] = None if s.get('partial') or s.get('n_samples') is None else s.get('npy')   # an incomplete .npy is not used (B5)
        return s, [check('P3 ADC FPGA Rice 6 bits, gaps in %g s (norm 1.6: 1 h is not the 1.6 acceptance)' % min(S, getattr(a, 'csi_seconds', CSI_SECONDS)), s.get('gaps'), s.get('gaps') == 0,
                         '0 at an acceptable speed'),
                   check('samples received', s.get('n_samples'), (s.get('n_samples') or 0) > 0, '> 0')], {'npy': s.get('npy')}

    def p3_wifi(r, c):
        if not a.wifi and not r.dry:
            return 'skipped: without --wifi', [], {}
        keep = r.m.D.spec
        rs0 = rs1 = None
        old_esp = os.environ.get('DPOS2_ESP')
        ip = a.wifi.split(':', 1)[1] if (a.wifi or '').startswith('wifi:') else None
        if not r.dry:
            r.m.D.drop()
            r.m.D.spec = a.wifi
            if ip:                                     # stream and RSSI from the same ESP as in --wifi wifi:IP (otherwise the RSSI of another module)
                os.environ['DPOS2_ESP'] = ip
            rs0 = esp_status_rssi()                    # RSSI before the record (ESP /api/status)
        try:
            ok, s = r.call('scope_record', source='pattern', seconds=S, name=nm('acc_p3_wifi_pattern'))
            if not r.dry:
                rs1 = esp_status_rssi()                # and after: the channel could change during the record
        finally:
            if not r.dry:
                r.m.D.drop()
                r.m.D.spec = keep
                if ip:
                    if old_esp is None:
                        os.environ.pop('DPOS2_ESP', None)
                    else:
                        os.environ['DPOS2_ESP'] = old_esp
        if not ok:
            return s, [], {}
        c['wifi_esp'] = dict(before=rs0, after=rs1, host=ip or old_esp)
        return s, wifi_checks(s, (rs0 or {}).get('rssi'), (rs1 or {}).get('rssi')), {'npy': s.get('npy')}

    def p3_long(r, c):
        """Norm 1.6 P3: 9 min, FPGA Rice 6 bits, battery ≥ 5/10 (refusal below, in _one_step). Acceptance over USB; check
        with the strict stream criterion (flow criterion: LOG --json <record json>)."""
        if r.m.D.spec != 'usb2' and not r.dry:
            return 'skipped: control is not over USB (DPOS_SCOPE_PORT=usb2)', [], {}
        sec = min(getattr(a, 'long_seconds', P3_LONG_SECONDS), P3_LONG_SECONDS)   # at most 540 s (9 min; the battery is read at least once every 10 min)
        need = p3_long_disk_need(sec)
        free = p3_long_disk_free(r)
        if free is not None and free < need:          # .dps2 for 540 s is up to ~24 GB: no space, do not start
            return dict(refused='not enough space'), [check('free space for .dps2, GB (before start)', round(free / 1e9, 1), False,
                                                      '≥ %.1f' % (need / 1e9))], {}
        t_b0 = time.monotonic()                        # last battery read is in _one_step before the step
        ok, s = r.call('scope_record', source='csi', csi_mode=0x81, codec='rice-fpga', bits=P3_LONG_BITS, seconds=sec,
                       name=nm('acc_p3_long_rice%d' % P3_LONG_BITS), npy=False)
        ba = (s.get('battery_after') or {}) if ok and isinstance(s, dict) else {}
        if ba.get('level') is not None:                # read in scope_record right after closing the stream, before the summary
            lvl = ba['level']
        else:                                          # not read (or the record failed): read it ourselves anyway (battery rule)
            ok2, st = r.call('scope_status')
            lvl = ((st.get('battery') or {}).get('level') if ok2 and isinstance(st, dict) else None)
        gap = time.monotonic() - t_b0                  # interval between battery reads (battery rule: at least every 10 min), upper bound
        if lvl is None or lvl <= BATT_STOP:            # battery rule: ≤ 1/10 or not read stops the run
            c['stop_run'] = ('battery after p3_long %s/10: run stopped (battery rule)' % lvl) + (
                '; 1/10, for the operator: battery procedure (close all checks, one short press with the ESP key, make sure the device '
                'has switched off; the bench does not press the button itself)' if lvl is not None and lvl <= 1 else '')
            _say('!!! ' + c['stop_run'])
        batt = [check('battery after the record, level (≤ 1 stops the run and starts the battery procedure)', lvl, lvl is not None and lvl > BATT_STOP,
                      '> %d/10 after (≥ %d/10 before start)' % (BATT_STOP, P3_LONG_MIN_BATT)),
                dict(metric='interval between battery reads, s (battery rule: ≤ 600, more fails; the record runs without polling, the channel is busy with the stream)',
                     value=round(gap), target='≤ 600', ok=gap <= 600)]
        if not ok:
            return s, batt, {}
        rcv = s.get('receive') or {}
        end_s = (s.get('phases') or {}).get('receive_end_s')
        return s, [strict('P3 ADC FPGA Rice %d bits, gaps (kind 3) in %g s' % (P3_LONG_BITS, sec), s.get('gaps'), s.get('gaps') == 0,
                         NORM_TEXT['p3_long']),
                   strict('block number gaps (seq_gaps)', rcv.get('seq_gaps'), rcv.get('seq_gaps') == 0, '0'),
                   strict('bad CRC', rcv.get('bad_crc'), rcv.get('bad_crc') == 0, '0'),
                   strict('stream not closed early by the core (closed_by_core; None: old core, unknown)', s.get('closed_by_core'),
                          s.get('closed_by_core') is False, 'no'),
                   strict('stream end block received (end_seen)', s.get('end_seen'), s.get('end_seen') is True, 'yes'),
                   strict('receive duration, s (receive_end_s)', end_s, (end_s or 0) >= P3_LONG_MIN_SHARE * sec,
                         '≥ %.0f (%.0f %% of %g)' % (P3_LONG_MIN_SHARE * sec, 100 * P3_LONG_MIN_SHARE, sec)),
                   strict('stream speed, MB/s (receive statistics; .npy is not converted)', rcv.get('MBps'),
                         (rcv.get('MBps') or 0) >= P3_LONG_MIN_MBPS, '≥ %g' % P3_LONG_MIN_MBPS)] + batt, \
            {'dps2': s.get('dps2')}

    def set_trigger(r):
        """TRIG_SET: rising edge, level a.trig_level (ADC code; the Bare core refuses P4 without it and does not check the P1 mark position). → error text or None."""
        ok, t = r.call('scope_trigger', source='CH1', mode='auto', params=dict(a_slope='rise', a_level=int(a.trig_level) * 256, unit='codes_q8'))
        return None if ok else 'trigger not set (scope_trigger): %s' % (t if isinstance(t, str) else json.dumps(t, ensure_ascii=False)[:300])

    def save_trigger(r):
        """The previous trigger (TRIG_GET) before the step, to restore it afterwards (SEC-T-053 F-4). → params | None (not read)."""
        ok, t = r.call('scope_command', name='TRIG_GET')
        rep = (t.get('reply') or {}) if ok and isinstance(t, dict) else {}
        return trig_params_from_get(rep.get('_tail_hex')) if not r.dry else None

    def keep_trigger(fn):
        """A step that sets its own trigger: restore the previous one after the step (also on error), the result as a separate line."""
        def wrapped(r, c):
            saved = save_trigger(r) if a.signal_ready else None
            try:
                res, chk, files = fn(r, c)
            finally:
                note = None
                if a.signal_ready:
                    if saved is None:
                        note = check('previous trigger restored', 'not read before the step: the one set by the bench remains (rising edge, %d, auto)' % a.trig_level,
                                     None, 'for reference')
                    else:
                        ok, t = r.call('scope_command', name='TRIG_SET', params=saved)
                        note = check('previous trigger restored', 'yes' if ok else 'NOT RESTORED: %s' % (t if isinstance(t, str) else json.dumps(t, ensure_ascii=False)[:200]),
                                     ok, 'yes')
            if isinstance(res, str):
                return (res + ('; ' + str(note['value']) if note and note['ok'] is not True else ''), chk, files)
            return res, chk + ([note] if note else []), files
        return wrapped

    @keep_trigger
    def p1(r, c):
        if a.signal_ready:                                # a signal is on the probe → set the trigger, otherwise the core will not check the mark position
            bad = set_trigger(r)
            if bad:
                return bad, [], {}
        ok, s = r.call('scope_frame_capture', segments=a.segments, timeout_s=5.0, name=nm('acc_p1'),
                       **(dict(trigger_level_code=float(a.trig_level)) if a.signal_ready else {}))
        if not ok:
            return s, [], {}
        c['p1_file'] = s.get('npz')
        fps = s.get('frames_per_s')                       # p1.capture: segments / series time
        return s, [check('P1 frame rate (series %d), /s' % a.segments, fps, (fps or 0) >= 450, '≥ 450'),
                   check('P1 segments ready', s.get('segments'), s.get('segments') == a.segments, str(a.segments))] \
            + p1_segment_checks(c['p1_file'], expect_level=a.trig_level if a.signal_ready else None), {'file': c['p1_file']}

    def capture(r, c):
        ok, s = r.call('scope_capture', timeout_ms=3000, name=nm('acc_capture'))
        if not ok:
            return s, [], {}
        dv, pc = s.get('measurements_device') or {}, s.get('measurements_pc_codes') or {}
        out = [check('CAPTURE: samples in the frame', s.get('samples'), (s.get('samples') or 0) >= 40000, '≈ 49 000')]
        if not dv:
            out.append(check('MEAS_READ for this frame', None, False, 'present (CAPTURE frame)'))
        for k in ('min', 'max', 'mean', 'rms'):           # norm 1.5: match with the PC computation within 1 code
            v = None if dv.get(k) is None or pc.get(k) is None else round(abs(dv[k] - pc[k]), 3)
            out.append(check('MEAS_READ %s − PC, codes' % k, v, v is not None and v <= 1, '≤ 1'))
        v = None if not dv.get('period_samples') or not pc.get('period_samples') else \
            round(abs(dv['period_samples'] - pc['period_samples']), 3)
        out.append(check('MEAS_READ period − PC, samples', v, v is not None and v <= 1, '≤ 1 (1 counting period)'))
        c['capture_file'] = s.get('npy')
        c.setdefault('any_file', s.get('npy'))
        return s, out, {'npy': s.get('npy')}

    def p2(r, c):
        c['p2_tried'] = True
        uc, rate_hz = None, None
        if not r.dry:                                  # design and sample rate come from the device replies before the record
            ok0, st0 = r.call('scope_status')
            if ok0:
                rate_hz = pick(st0, 'sample_rate')
                uc = parse_usercode(pick(pick(st0, 'fpga_arm') or {}, 'usercode'))
            ok1, cp = r.call('scope_caps', raw=True)
            if ok1 and uc is None:
                uc = parse_usercode(pick(pick(cp, 'fpga') or {}, 'usercode'))
        tgt, why = p2_speed_target(uc, rate_hz)
        ok, s = r.call('scope_deep_record', bytes=a.deep_mb << 20, pre_pct=10, trigger_after_s=1.0, name=nm('acc_p2'))
        if not ok:
            return s, [], {}
        c['p2_result'] = s                                # step p2_upload takes the upload of this record
        return s, [check('P2 recorded, %s' % U_MIB, s.get('record_MB'), (s.get('record_MB') or 0) >= a.deep_mb * 0.95, '≈ %d MiB' % a.deep_mb),
                   check('P2 record speed, %s (USERCODE %s, expected %s, actual %s; %s)' % (
                       U_MBS, '0x%04X' % uc if uc is not None else '—', '%.2f' % tgt if tgt else 'not determined',
                       s.get('record_MBps'), why),
                       s.get('record_MBps') if tgt else None, (s.get('record_MBps') or 0) >= (tgt or 0),
                       '≥ %s %s (design norm; with an unknown design or rate: not measured)' % (tgt, U_MBS) if tgt else 'not measured'),
                   check('CSI lost / FIFO errors / late polls', (s.get('csi_lost'), s.get('fifo_errors'), s.get('polls_late')),
                         s.get('ok') is True, '0 / 0 / 0'),
                   check('trigger frame in the record (pre-trigger 10 %)', s.get('trigger_frame'), s.get('trigger_frame') is not None,
                         'present (±1 sample accuracy: by the generator signal)'),
                   ], {'npy': s.get('npy')}

    def p2_upload(r, c):
        """Norm 1.1 "USB DMA from the capture buffer": upload of a P2 record over USB not below the achieved value (ACHIEVED_P2_UPLOAD_MBPS), CPU copies 0 (T-032).
        Rule of 2026-11-16 (1): the norm is computed on a record with identical content, the FPGA counter (fpga_mode 0x83), which this step
        records itself; the ADC record of step p2 (if any) is for reference (speed, USB stuffed bits), without a verdict."""
        if r.m.D.spec != 'usb2' and not r.dry:
            return 'skipped: control/upload is not over USB (DPOS_SCOPE_PORT=usb2)', [], {}
        adc = c.get('p2_result')
        if adc is None and c.get('p2_tried'):             # p2 failed in this run: do not make a new record (do not load the device again)
            return 'skipped: step p2 gave no record in this run (failed/timeout), the upload is not checked', [], {}
        ok, s = r.call('scope_deep_record', bytes=a.deep_mb << 20, pre_pct=10, trigger_after_s=1.0, fpga_mode=0x83, name=nm('acc_p2ctr'))
        if not ok:
            return s, [], {}
        return s, upload_checks(s) + adc_upload_checks(adc), {'npy': s.get('npy')}

    @keep_trigger
    def p4(r, c):
        if not a.signal_ready and not r.dry:             # without a repeating signal the √N gain cannot be checked (r2b: input noise)
            return 'skipped: P4 needs a repeating signal on the probe, and the bench cannot produce it by itself (the Bare core has no generator, T-043); apply it from an external source and run with --signal-ready', [], {}
        bad = set_trigger(r)                                     # the Bare core without TRIG_SET refuses P4 (E_STATE)
        if bad:
            return bad, [], {}
        ok, s = r.call('scope_accum_run', frames=64, compare_single=True, name=nm('acc_p4'))
        if not ok:
            return s, [], {}
        nz = s.get('noise') or {}                         # modes.accum: noise.ratio, noise.expected_ratio = √(summed)
        ratio, exp = nz.get('ratio'), nz.get('expected_ratio')
        return s, [check('P4 noise ↓ (times) vs √N', ratio, ratio is not None and exp and ratio >= 0.7 * exp,
                         '≈ √N = %s (≥ 0,7·√N)' % exp),
                   check('P4 frames dropped (fall at the position / no rise at the position), for reference',
                         (s.get('rejected_fall'), s.get('rejected_no_rise')) if s.get('rejected_fall') is not None else None,
                         None, 'for reference')] + noise_ref_checks(s), {}

    def _file(c):
        """The .npy record for analysis: P3 ADC → CAPTURE frame → any. A P1 series (.npz) is not a record for scope_analyze (T-027:
        run r4 looked for `acc_p1_HHMMSS.npz.npy`); the file must exist (the conversion may not have finished: partial)."""
        for k in ('adc_file', 'capture_file', 'any_file'):
            f = c.get(k)
            if f and not f.endswith('.npz') and os.path.exists(f if f.endswith('.npy') else f + '.npy') \
                    and not _still_converting(f):
                return f
        return None

    def analyze(r, c):
        f = _file(c)
        if not f and not r.dry:
            return 'skipped: no record (P3 CSI / P1 not done)', [], {}
        ok, s = r.call('scope_analyze', file=f or nm('acc_p3_csi_rice6'))
        return s, [], {}

    def spectrum(r, c):
        f = _file(c)
        if not f and not r.dry:
            return 'skipped: no record', [], {}
        ok, s = r.call('scope_spectrum', file=f or nm('acc_p3_csi_rice6'))
        if not ok:
            return s, [], {}
        return s, [check('ENOB from the record (without the generator: for reference)', s.get('enob'), True, 'ENOB ≥ 5.4 with the generator sine')], {}

    def export(r, c):
        f = _file(c)
        if not f and not r.dry:
            return 'skipped: no record', [], {}
        out, chk = {}, []
        for fmt in ('csv', 'wav', 'sigrok'):
            ok, s = r.call('scope_export', file=f or nm('acc_p3_csi_rice6'), format=fmt, start=0, stop=100000)
            out[fmt] = s
            if ok:
                chk.append(check('export %s, bytes' % fmt, s.get('bytes'), (s.get('bytes') or 0) > 0, '> 0'))
            else:
                chk.append(dict(metric='export %s' % fmt, value=str(s)[-160:], target='file', ok=False))
        return out, chk, {}

    def events(r, c):
        ok, s = r.call('scope_events', wait_s=1.0)
        if not ok:
            return s, [], {}
        _ev_account(c, 'events', s, 0)
        ev = c['ev']
        lost, expl = ev['lost'], ev['explained']
        # Loss = skipped numbers. While a stream is being recorded, the PC does not read events (no scope_events call): a skip lying
        # inside a step with stream gaps is explained by them (a gap event per gap); the rest is an unexplained loss.
        return s, [check('events received (per run, including receive after steps)', ev['seen'], ev['seen'] > 0, '> 0 (P1/settings/battery)'),
                   check('event number skips per run (total)', lost, True, 'for reference'),
                   check('of them inside steps with stream gaps (≤ their number)', expl, True, 'for reference'),
                   check('events lost without explanation', lost - expl, lost - expl == 0, '0')], {}

    def generator(r, c):
        return 'skipped: mcp2 has no generator tool (queue 2); ENOB/SFDR, trigger types, jitter wait for a generator command ' \
               'in the core (T-043)', [], {}


    # ---------------- P-10 Z3: C1TEST (FAST design) through MCP; the required settings are set by a person: probe (--probe), signal on CH1 ----------------
    def f_design(r, c):
        ok, s = r.call('scope_design')
        if not ok:
            return s, [], {}
        return s, [check('design', s.get('kind'), s.get('kind') == 'FAST', 'FAST'),
                   check('build', s.get('build'), s.get('build') is not None, 'named by the capability table')], {}


    def f_signal(r, c):
        """Signal on CH1 in THE SAME connection as MCP (the server Device): GEN_SINE 0x0F5D, selection of V/div, level and hysteresis the same way as
        the bench (f2frame.Sig.levels). The generator is switched off at the end of the run (GEN_OFF 0x0F5B). There is no separate connection."""
        if not a.signal_ready and not r.dry:
            return 'skipped: a signal on CH1 is needed (--signal-ready): the generator is switched on here, in the MCP connection', [], {}
        if r.dry:
            return 'skipped: dry-run (the generator is not switched on)', [], {}
        D = r.m.D
        D.open()
        D.ensure_armed()
        ok, tb = r.call('scope_timebase', rate_ksps=a.rate_ksps)       # the rate BEFORE the level selection (otherwise frames back to back)
        if not ok:
            return 'rate not set before the level selection: %s' % tb, [], {}
        mvs = None
        for f in D.get_caps()['commands']['CH_SET']['params']:
            if f['name'] == 'vdiv_mV':
                mvs = f.get('index_of')
        sig = make_sig(D, mvs)
        c['sig'] = sig
        sig.start()
        lv = sig.levels_result
        if not lv:
            return 'level from the signal not found: %s' % '; '.join(map(str, sig.steps)), [], {}
        a.trig_level, a.trig_hyst = lv[0], lv[1]
        remember_sig(r, c)
        apply_sig_state(r, c)
        fired = verify_signal(r)
        return dict(generator=sig.g_hex, level=lv[0], hyst=lv[1], vdiv_idx=sig.idx, vdiv_mV=sig.vdiv_mv, state=c['sigstate']), [
            check('signal: generator on in the MCP connection', sig.g_hex, bool(sig.g_hex), 'GEN_SINE replied'),
            check('trigger level, code', lv[0], True, 'from the signal'), check('hysteresis, code', lv[1], True, 'from the signal'),
            check('a series of 1 frame fires', fired, fired, 'yes')], {}

    def f_channel(r, c):
        mv = a.vdiv_mv
        if c.get('sig') is not None and c['sig'].vdiv_mv:      # V/div chosen by the signal selection (f_signal), do not override
            mv = a.vdiv_mv = c['sig'].vdiv_mv
        ok, s = r.call('scope_channel', ch=1, vdiv_mV=mv, probe=a.probe, coupling='dc')
        if not ok:
            return s, [], {}
        rp = s.get('reply') or {}
        return s, [check('V/div, mV', rp.get('vdiv_mV'), rp.get('vdiv_mV') == a.vdiv_mv, '= the set %d' % a.vdiv_mv),
                   check('probe (set by a person)', rp.get('probe'), rp.get('probe') == a.probe, '= %d' % a.probe)], {}

    def f_timebase(r, c):
        ok, s = r.call('scope_timebase', rate_ksps=a.rate_ksps)
        if not ok:
            return s, [], {}
        rp = s.get('reply') or {}
        return s, [check('rate, kS/s', rp.get('rate_ksps'), rp.get('rate_ksps') == a.rate_ksps, '= the set %d' % a.rate_ksps)], {}

    def f_trigger(r, c):
        ok, s = r.call('scope_trigger', params=dict(a_slope='rise', a_level=a.trig_level * 256, a_hyst=a.trig_hyst * 256))
        if not ok:
            return s, [], {}
        rp = s.get('reply') or {}
        return s, [check('level, code', rp.get('level_code'), rp.get('level_code') == a.trig_level, '= %d' % a.trig_level),
                   check('hysteresis, code', rp.get('hyst_code'), rp.get('hyst_code') == a.trig_hyst, '= %d' % a.trig_hyst)], {}


    import contextlib

    @contextlib.contextmanager
    def wifi_link(r, c):
        """Upload over Wi-Fi. If control is already not over USB (--port wifi), do NOT recreate the connection: a new ESP client for the app resets the admission,
        the generator and the CH1 relays (fpga_cmds.c fpga_cmds_reset). With control over usb2: a separate Wi-Fi connection, the USB descriptor stays
        open; after every connection change, admission, channel, rate, trigger and signal again (`resignal`)."""
        D = r.m.D
        if r.dry or D.spec != 'usb2':
            yield False
            return
        keep = (D.dev, D.info, D.caps, D.arm, D.spec)
        D.dev = D.caps = D.arm = None
        D.spec = a.wifi
        ip = a.wifi.split(':', 1)[1] if (a.wifi or '').startswith('wifi:') else None
        if ip:
            os.environ['DPOS2_ESP'] = ip
        try:
            settle_arm(D)                                  # the series is already captured and waits for the upload: do not touch the signal (the signal check arms a new series)
            yield True
        finally:
            D.drop()
            D.dev, D.info, D.caps, D.arm, D.spec = keep
            resignal(r, c)

    def remember_sig(r, c):
        """What f_signal found: V/div (mV), position (duty), probe; also stored in a.vdiv_mv (f_channel will not override it)."""
        sig = c['sig']
        ch = r.m.D.run('CH_GET', {'ch': 1})
        mv = sig.vdiv_mv or ch.get('vdiv_mV')
        c['sigstate'] = dict(vdiv_mV=mv, duty=ch.get('duty'), probe=a.probe, coupling='dc')
        a.vdiv_mv = mv

    def apply_sig_state(r, c):
        """Exactly what f_signal found: V/div, duty position, probe, coupling; rate; trigger (level, hysteresis, rising edge)."""
        st = c['sigstate']
        kw = dict(duty=st['duty']) if st.get('duty') is not None else {}
        r.call('scope_channel', ch=1, vdiv_mV=st['vdiv_mV'], probe=st['probe'], coupling=st['coupling'], **kw)
        r.call('scope_timebase', rate_ksps=a.rate_ksps)
        r.call('scope_trigger', params=dict(a_slope='rise', a_level=a.trig_level * 256, a_hyst=a.trig_hyst * 256))

    def verify_signal(r):
        """Short check: a series of 1 frame fires (otherwise the signal/channel/trigger are wrong). The memory is released."""
        if r.dry:
            return True
        try:
            ok, s = r.call('scope_series_arm', frames=1, pre=16, post=400, event='wait')
            if not ok:
                r.log('signal check: arming failed: %s' % s)
                return False
            t_end = time.monotonic() + a.verify_wait
            while time.monotonic() < t_end:
                ok, st = r.call('scope_series_stat')
                if ok and isinstance(st, dict) and st.get('state') in ('ready', 'time_limit', 'stopped', 'error'):
                    return st.get('state') == 'ready' and st.get('ready', 0) >= 1
                time.sleep(0.1)
            return False
        finally:
            _stop_free(r)

    def resignal(r, c):
        """After any client change (the app reset the admission, the generator and the CH1 relays): admission, then exactly what f_signal found (channel, position,
        rate, trigger, GEN_SINE) and the check "a series of 1 frame fires"; if it does not fire, f_signal again on the new connection; and if still not, an error."""
        if r.dry or c.get('sig') is None:
            return
        settle_arm(r.m.D)
        if c.get('sigstate'):
            apply_sig_state(r, c)
        c['sig'].again()
        if verify_signal(r):
            return
        r.log('after the client change the signal does not fire: f_signal again')
        c['sig'].start()
        lv = c['sig'].levels_result
        if not lv:
            raise RuntimeError('after the client change the level from the signal was not found')
        a.trig_level, a.trig_hyst = lv[0], lv[1]
        remember_sig(r, c)
        apply_sig_state(r, c)
        if not verify_signal(r):
            raise RuntimeError('after the client change a series of 1 frame does not fire even after a repeated signal selection')

    def _wait_series(r):
        """Wait for the series end → (ok, SERIES_STAT dict | reason text)."""
        if r.dry:
            return True, {}
        t_end = time.monotonic() + a.series_wait
        st = 'no reply'
        while time.monotonic() < t_end:
            ok, st = r.call('scope_series_stat')
            if ok and isinstance(st, dict) and st.get('state') in ('ready', 'time_limit', 'stopped', 'error'):
                return True, st
            time.sleep(0.2)
        return False, 'the series did not finish in %g s (no signal for the trigger?): %s' % (a.series_wait, st)

    def _stop_free(r):
        """SERIES_STOP with memory release, always (a "ready" series holds the memory: the next arm gets E_BUSY); a stop failure does not mask the step result."""
        try:
            r.call('scope_series_stop', free=True)
        except Exception as e:                           # noqa: BLE001
            r.log('SERIES_STOP free failed: %s' % e)

    def _series(r, c, name, frames, pre, post, transport, files_key, measure=False, read=True, pause=None):
        """Arm → wait → (upload) → SERIES_STOP free in finally. → (upload result | text, SERIES_STAT | None on refusal)."""
        try:
            kw = dict(frame_pause_sclk=pause) if pause is not None else {}
            ok, s = r.call('scope_series_arm', frames=frames, pre=pre, post=post, event='wait', measure=measure, **kw)
            if not ok:
                return s, None
            c['arm_pause'] = ((s.get('armed') or {}).get('frame_pause_sclk') if isinstance(s, dict) else None)   # as accepted by the app
            ok, st = _wait_series(r)
            if not ok:
                return st, None
            if not read:
                return st, st
            if transport == 'wifi':
                with wifi_link(r, c):
                    ok, rd = r.call('scope_series_read', transport='wifi', name=nm(name))
            else:
                ok, rd = r.call('scope_series_read', transport=transport, name=nm(name))
            return (rd, st) if ok else (rd, None)
        finally:
            _stop_free(r)

    def _series_checks(rd, frames):
        cn = rd.get('counters') or {}
        return [check('frames in the file', cn.get('frames'), cn.get('frames') == frames, '= %d' % frames),
                check('doubtful (flags 4, 6, header, FIFO, gap; flag 3 separately)', cn.get('doubtful'), cn.get('doubtful') == 0, '0'),
                check('flag 3 (missed triggers), for reference', cn.get('bit3_missed'), True, 'for reference'),
                check('file inconsistencies', len(rd.get('problems') or []), not rd.get('problems'), '0')]

    def f_series_usb(r, c):
        if r.m.D.spec != 'usb2' and not r.dry:
            return 'skipped: control is not over USB (DPOS_SCOPE_PORT=usb2)', [], {}
        rd, st = _series(r, c, 'f6_series_usb', a.frames, 64, 400, 'usb', 'usb')
        if st is None:
            return rd, [], {}
        return rd, _series_checks(rd, a.frames) + [check('receive speed, MB/s (by t_last − t_first)', (rd.get('receive') or {}).get('MBps'), True, 'for reference')], {'dps2': rd.get('dps2')}

    def f_series_wifi(r, c):
        if not a.wifi and not r.dry:
            return 'skipped: without --wifi', [], {}
        rd, st = _series(r, c, 'f6_series_wifi', a.frames, 64, 400, 'wifi', 'wifi')
        if st is None:
            return rd, [], {}
        return rd, _series_checks(rd, a.frames) + [check('receive speed, MB/s', (rd.get('receive') or {}).get('MBps'), True, 'for reference')], {'dps2': rd.get('dps2')}

    def f_c6(r, c):
        """Ts-6 under F4 conditions: 500 full frames pre=16, post=48000, "normal" mode, without measurements and separately with
        measurements on the CPU (flags bit 1); frames/s by the design marks. Norm ≥ 450; 2151 (F4) and 1500 for reference."""
        if not a.signal_ready and not r.dry:
            return 'skipped: a square wave on CH1 is needed (--signal-ready)', [], {}
        out, chk = {}, []
        for meas in (False, True):
            tag = 'with measurements' if meas else 'without measurements'
            st, got = _series(r, c, 'f6_c6', a.c6_frames, 16, 48000, None, None, measure=meas, read=False, pause=FRAME_PAUSE_SCLK)
            if got is None:
                return 'Ts-6 %s: %s' % (tag, st), chk, {}
            out[tag] = st
            fps = st.get('frames_per_s_by_stamps') if isinstance(st, dict) else None
            chk += [check('Ts-6 %s: frames/s by marks' % tag, fps, fps is not None and fps >= C6_MIN_FPS, '≥ %g (norm)' % C6_MIN_FPS),
                    check('Ts-6 %s: for comparison F4 %g, reference point %g' % (tag, C6_F4_FPS, C6_REF_FPS), fps, True, 'for reference'),
                    check('Ts-6 %s: accepted pause between frames, SCLK' % tag, c.get('arm_pause'), c.get('arm_pause') == FRAME_PAUSE_SCLK, '= %d (as F4)' % FRAME_PAUSE_SCLK),
                    check('Ts-6 %s: doubtful' % tag, (st or {}).get('doubtful'), (st or {}).get('doubtful') == 0,
                          '0 (flag 3 separately: %s)' % (st or {}).get('bit3'))]
        return out, chk, {}

    def f_c10(r, c):
        """Ts-10: trigger position from the header = recomputation on the PC from the codes of the same frame, 1000 frames."""
        if not a.signal_ready and not r.dry:
            return 'skipped: a signal on CH1 is needed (--signal-ready)', [], {}
        tr = 'usb' if r.m.D.spec == 'usb2' else 'wifi'
        if tr == 'wifi' and not a.wifi and r.m.D.spec == 'usb2':
            return 'skipped: neither USB nor --wifi', [], {}
        rd, st = _series(r, c, 'f6_c10', C10_FRAMES, 64, 400, tr, tr)
        if st is None:
            return rd, [], {}
        if r.dry:
            return rd, [], {}
        from dpos2 import series as SR
        sd = SR.load(rd['dps2'])
        pl = SR.check_places(sd)                       # F2 rule, thresholds and edge from the regs of the series description
        return dict(places=pl, read=rd), [check('frames checked', pl['checked'], pl['checked'] >= C10_FRAMES * 0.99, '≈ %d' % C10_FRAMES),
                                          check('position: header ≠ PC recomputation', pl['mismatched'], pl['mismatched'] == 0, '0'),
                                          check('position not determined unambiguously', pl['unsure'], True, 'for reference')] + _series_checks(rd, C10_FRAMES)[:1], {'dps2': rd.get('dps2')}


    def f_usb_on(r, c):
        """USB_MODE 1 over the CURRENT MCP connection (Wi-Fi), wait for node 8888:2222 (lsusb), setfacl, switch control to usb2 and resignal (admission, channel,
        rate, trigger, generator: a new app client). At the end of the run, USB_MODE 0 (cleanup). There are no separate connections."""
        D = r.m.D
        if r.dry:
            return 'skipped: dry-run (USB_MODE is not sent)', [], {}
        if D.spec == 'usb2':
            return 'skipped: control is already over USB', [], {}
        try:
            code = int(__import__('dpos2.mcp2.caps', fromlist=['x']).command(D.get_caps(), 'USB_MODE')['cmd'])
        except Exception:                                # noqa: BLE001
            code = 0x0513
        rep = D.open().request(code, b'\x01')
        c['usb_on'] = True
        for _ in range(10):
            time.sleep(1)
            if lsusb():
                break
        if not lsusb():
            return 'device not visible over USB (lsusb 8888:2222) after USB_MODE 1', [], {}
        node = usb_acl(r.log)
        c['wifi_spec'] = D.spec
        D.drop()
        D.spec = 'usb2'
        settle_arm(D)                                    # the old client (Wi-Fi) has left: admission after the app has processed it
        resignal(r, c)
        return dict(usb_mode_reply=bytes(rep).hex(), node=node, spec=D.spec), [
            check('USB node visible', bool(lsusb()), bool(lsusb()), 'lsusb 8888:2222'), check('access to the node (setfacl)', node, node is not None, 'rc 0')], {}

    def f_c14(r, c):
        """Ts-14 under F4 conditions: N = 1024, frame 16 + 48000, upload over USB, MB/s by t_last − t_first; --c14-repeat runs.
        USB only."""
        if r.m.D.spec != 'usb2' and not r.dry:
            return 'skipped: control is not over USB (DPOS_SCOPE_PORT=usb2)', [], {}
        n, out, chk = a.c14_frames, {}, []
        for k in range(1, a.c14_repeat + 1):
            rd, st = _series(r, c, 'f6_c14_%d' % k, n, 16, 48000, 'usb', 'usb', pause=FRAME_PAUSE_SCLK)
            if st is None:
                return 'Ts-14 run %d: %s' % (k, rd), chk, {}
            out[k] = rd
            mb = (rd.get('receive') or {}).get('MBps')
            chk += [check('Ts-14 run %d: accepted pause, SCLK' % k, c.get('arm_pause'), c.get('arm_pause') == FRAME_PAUSE_SCLK, '= %d (as F4)' % FRAME_PAUSE_SCLK),
                    check('Ts-14 run %d: USB speed, MB/s' % k, mb, mb is not None and mb >= C14_MBPS, '≥ %g (accepted norm)' % C14_MBPS)] + \
                _series_checks(rd, n)[:2]
        return out, chk, {}

    return [('status', 'battery, versions', status), ('caps', 'capability description', caps),
            ('events0', 'events before the run', events0), ('p3_usb', '1.1 USB pattern stream, not below the achieved %.1f MB/s' % ACHIEVED_USB_STREAM_MBPS, p3_usb),
            ('p3_usb_csi', '1.6 P3 ADC FPGA Rice', p3_usb_csi), ('p3_wifi', '1.1 Wi-Fi ≥ 8 MB/s at RSSI ≥ −50 (--wifi)', p3_wifi),
            ('p3_long', '1.6 P3 9 min, 6 bits, battery ≥ 5/10 (only in --steps)', p3_long),
            ('p1', '1.5 P1 ≥ 450 frames/s', p1), ('capture', '1.5 CAPTURE + MEAS_READ = PC ±1 code', capture),
            ('p2', '1.6 P2 40+ MiB at the full design speed', p2),
            ('p2_upload', '1.1 P2 upload over USB (counter record), not below the achieved %.1f MB/s, CPU copies 0' % ACHIEVED_P2_UPLOAD_MBPS, p2_upload), ('p4', '1.8 P4 noise ↓ √N', p4),
            ('analyze', 'analysis on the PC', analyze), ('spectrum', 'spectrum', spectrum), ('export', 'CSV/WAV/sigrok', export),
            ('events', 'events §0.5', events), ('generator', '1.2/1.7 with the generator', generator),
            ('f_usb_on', 'C1TEST: USB_MODE 1, USB node, control on usb2', f_usb_on), ('f_design', 'C1TEST: design by the capability table', f_design), ('f_signal', 'C1TEST: signal in the MCP connection, level from the signal', f_signal), ('f_channel', 'C1TEST: channel (V/div, probe)', f_channel),
            ('f_timebase', 'C1TEST: rate', f_timebase), ('f_trigger', 'C1TEST: trigger (edge, level)', f_trigger),
            ('f_series_usb', 'C1TEST: series, upload over USB', f_series_usb), ('f_series_wifi', 'C1TEST: series, upload over Wi-Fi', f_series_wifi),
            ('f_c6', 'Ts-6: frames/s by marks ≥ %g' % C6_MIN_FPS, f_c6), ('f_c10', 'Ts-10: position from the header = PC recomputation, %d frames' % C10_FRAMES, f_c10),
            ('f_c14', 'Ts-14: USB upload ≥ %g MB/s by t_last − t_first' % C14_MBPS, f_c14)]


def _drain_events(r, ctx, name, rec):
    """After a step: scope_events without waiting: a number loss belongs to this step (the number of stream gaps of the step comes from its
    reply, gaps)."""
    try:
        ok, s = r.call('scope_events', wait_s=0.0)
    except Exception:                                 # noqa: BLE001  (StepTimeout and Ctrl-C are BaseException, not swallowed)
        return
    if ok and isinstance(s, dict):
        g = pick(rec.get('result') or {}, 'gaps')
        _ev_account(ctx, name, s, g if isinstance(g, int) else 0)


def p3_long_timeout(a):
    """Timeout of step p3_long, s: record + 50 s, but not more than P3_LONG_GAP_LIMIT − 10 (the battery is read in _one_step inside the
    deadline, the next read is at the end of the step or in the timeout branch; interval ≤ 600 s, battery rule)."""
    sec = min(getattr(a, 'long_seconds', P3_LONG_SECONDS) or P3_LONG_SECONDS, P3_LONG_SECONDS)
    return min(sec + 50.0, P3_LONG_GAP_LIMIT - 10.0)


def _battery_after_timeout(r, log, wait=15.0):
    """Battery read after a step timeout (with its own short timeout) → level or None."""
    try:
        with deadline(wait):
            ok, st = r.call('scope_status')
        lvl = (st.get('battery') or {}).get('level') if ok and isinstance(st, dict) else None
    except StepTimeout:
        lvl = None
    log('battery after timeout: %s/10' % lvl)
    return lvl


def _recover(server, log, wait=None):
    """After a timeout/Ctrl-C: the record running in the tool thread is cancelled by a flag (usbrec.CANCEL → CLOSE → rx_stop);
    the connection is reset ONLY under D.lock, i.e. after the record exits. If it did not finish in time, do not close under a live record.
    → True if the connection was reset."""
    from dpos2 import usbrec
    usbrec.CANCEL.set()
    lock = getattr(server.D, 'lock', None)
    got = True if lock is None else lock.acquire(timeout=wait if wait is not None else 20.0)
    try:
        if not got:
            log('the record did not stop within the allotted time: not closing the connection')
            return False
        try:
            server.D.drop()
        except BaseException as e:                    # noqa: BLE001
            log('connection reset: %s' % e)
        return True
    finally:
        if got:
            if lock is not None:
                lock.release()
            usbrec.CANCEL.clear()                     # the record has stopped; otherwise the flag stays set (it may still be running)


def _final_drop(server, log, wait=20.0):
    """Closing the connection at the end of main(): only under D.lock (with a timeout). The lock is held by a live record: do not close.
    → True if the connection was closed."""
    lock = getattr(server.D, 'lock', None)
    got = True if lock is None else lock.acquire(timeout=wait)
    if not got:
        log('final reset: the record did not release the lock in %.0f s, not closing the connection' % wait)
        return False
    try:
        server.D.drop()
        return True
    except BaseException as e:                        # noqa: BLE001
        log('final connection reset: %s' % e)
        return False
    finally:
        if lock is not None:
            lock.release()


def _one_step(a, r, ctx, name, what, fn):
    if not a.dry_run and name != 'status':            # battery before every step (battery rule: stop at ≤ 1/10)
        ok, st = r.call('scope_status')
        b = (st.get('battery') or {}) if ok and isinstance(st, dict) else {}
        if not ok or b.get('level') is None:          # battery safety rule: not read means stop
            return dict(step=name, what=what, status='not_run', battery=b,
                        reason='battery not read (scope_status %s), run stopped (battery rule)' % ('no reply' if not ok else 'no level'))
        need = MIN_BATT.get(name)
        if need and b['level'] < need:                # step with a higher threshold (norm 1.6: P3 9 min, battery ≥ 5/10): refusal and stop
            return dict(step=name, what=what, status='not_run', battery=b,
                        reason='battery %s/10 < %d/10: step %s refused, run stopped (norm 1.6)' % (b['level'], need, name))
        if b['level'] <= BATT_STOP or b.get('guard') not in (None, 'ok', 'low'):   # 'low' = 2/10: keep working (battery rule)
            return dict(step=name, what=what, status='not_run', battery=b,
                        reason='battery %s/10, guard %s, run stopped' % (b.get('level'), b.get('guard')))
    res, checks, files = fn(r, ctx)
    if isinstance(res, str):
        st = 'skipped' if res.startswith('skipped') or any(k in res for k in UNSUPPORTED) else 'fail'
        return dict(step=name, what=what, status=st, reason=res)
    bad = [c for c in checks if c['ok'] is False]
    unmeasured = [c for c in checks if c.get('required') and c['ok'] is None]   # a mandatory norm not measured → not "ok"
    rec = dict(step=name, what=what, status='dry' if a.dry_run else ('fail' if bad else 'not_measured' if unmeasured else 'ok'), checks=checks,
               files=files, result=_trim(res))
    ph = pick(res, 'phases') if isinstance(res, dict) else None
    if ph:                                            # record phases: receive end, STAT, rx_stop, to_npy (T-019)
        rec['phases'] = ph
    if isinstance(res, dict) and pick(res, 'partial'):
        rec['partial'] = pick(res, 'partial_reason')
    if files.get('npy') and not ctx.get('any_file'):
        ctx['any_file'] = files['npy']
    return rec


def cleanup(a, server, ctx, log):
    """At the end, always, also on an exception: first the generator off (over the live connection), then USB_MODE 0 (if enabled). Errors go to the log."""
    if ctx.get('sig') is not None:
        try:
            ctx['sig'].stop()
        except Exception as e:                           # noqa: BLE001
            log('GEN_OFF failed: %s' % e)
    if ctx.get('usb_on'):
        try:
            D = server.D
            if D.spec == 'usb2' and ctx.get('wifi_spec'):    # USB_MODE 0 over Wi-Fi: after the USB mode is off, USB control disappears
                D.drop()
                D.spec = ctx['wifi_spec']
            rep = D.open().request(0x0513, b'\x00')
            log('USB_MODE 0 -> %s' % bytes(rep).hex())
        except Exception as e:                           # noqa: BLE001
            log('USB_MODE 0 failed: %s' % e)


def run(a, server, log=_say):
    ctx = {}
    try:
        return _run(a, server, log, ctx)
    finally:
        if not a.dry_run:
            cleanup(a, server, ctx, log)


def _run(a, server, log, ctx):
    r = Runner(server, a.dry_run, log)
    want = set(a.steps.split(',')) if a.steps else None
    steps, stop = [], None
    for name, what, fn in step_defs(a):
        if want and name not in want:
            continue
        if not want and name in OPT_IN:               # long steps only by name in --steps
            continue
        if not want and getattr(a, 'c1test', False):
            usb = getattr(a, 'usb_run', False)
            keep_on = 'f_usb_on' if getattr(a, 'port', None) == 'usb2' else None     # control already over USB: f_usb_on first (skip "already over USB")
            allowed = USB_RUN_STEPS if usb else tuple(n for n in C1_STEPS if n != 'f_usb_on' or keep_on) + ('status', 'caps')
            if name not in allowed:
                continue                              # --c1test: C1TEST steps (the USB run has its own short set)
        elif not want and name in C1_STEPS:
            continue                                  # without --c1test: the old steps (old core)
        if stop:
            steps.append(dict(step=name, what=what, status='not_run', reason=stop))
            continue
        t0, started = time.monotonic(), _now()
        from dpos2 import usbrec
        usbrec.CANCEL.clear()
        log('%s start %s' % (name, started))
        sf = os.path.join(getattr(a, 'out', None) or _default_out(), 'mcp2_stack_%s.txt' % name)
        try:
            tmo = getattr(a, 'step_timeout', 0)
            if name == 'p3_long':                     # timeout always, and within the battery rule: battery (in _one_step) → step end ≤ 590 s
                tmo = p3_long_timeout(a)
            with deadline(tmo if not a.dry_run else 0,
                          lambda: dump_stacks(sf, 'step %s, start %s' % (name, started))):
                rec = _one_step(a, r, ctx, name, what, fn)
                if not a.dry_run and name not in ('events', 'events0') and 'checks' in rec:
                    _drain_events(r, ctx, name, rec)      # inside the step try/deadline: Ctrl-C and timeout are handled (B4)
        except StepTimeout as e:                      # the step is marked fail, the next one runs
            rec = dict(step=name, what=what, status='fail', reason='%s (start %s)' % (e, started))
            if usbrec.PHASES:
                rec['phases'] = dict(usbrec.PHASES)   # where it got stuck: receive end / STAT / rx_stop / in_to_npy
            st = getattr(e, 'stack_file', None)
            if st:
                rec['stack_file'] = st
                rec['reason'] += '; thread stacks: %s' % st
                log('thread stacks on timeout: %s' % st)
            else:
                log('could not write the thread stacks on timeout')
            if not _recover(server, log, a.seconds + 30):
                stop = 'step %s did not stop after the timeout' % name
            if name == 'p3_long' and not a.dry_run:   # battery rule: on a timeout too the battery is read immediately (do not wait for the next step)
                lvl = _battery_after_timeout(r, log)
                rec['battery_after_timeout'] = lvl
                if lvl is None or lvl <= BATT_STOP:
                    stop = stop or ('battery after the p3_long timeout %s/10: run stopped (battery rule)' % lvl)
        except KeyboardInterrupt:                     # Ctrl-C: write the report for what has passed, the rest is not_run
            rec = dict(step=name, what=what, status='fail', reason='interrupted (Ctrl-C), start %s' % started)
            stop = 'run interrupted by Ctrl-C at step %s' % name
            _recover(server, log, a.seconds + 30)
        if rec['status'] == 'not_run' and rec.get('reason', '').startswith('battery'):
            stop = rec['reason']
        if ctx.get('stop_run') and not stop:
            stop = ctx['stop_run']
        if name == 'status' and not a.dry_run and ((ctx.get('status0') or {}).get('battery') or {}).get('level') is None:
            stop = 'battery not read at step status, run stopped (battery rule)'
        rec.setdefault('seconds', round(time.monotonic() - t0, 2))
        rec['started'], rec['finished'] = started, _now()
        rec['calls'] = r.calls[-8:]
        r.calls.clear()
        steps.append(rec)
        log('%-11s %-8s %s  [%s – %s, %.1f s]' % (name, rec['status'], rec.get('reason') or ', '.join(
            '%s=%s%s' % (c['metric'], c['value'], '' if c['ok'] is not False else ' ✗') for c in rec.get('checks', [])),
            rec['started'], rec['finished'], rec['seconds']))
    st0 = ctx.get('status0') or {}
    abandoned = [t.name for t in r.abandoned if t.is_alive()]
    return dict(tool='tools/mcp2_accept.py', abandoned_threads=abandoned, time=datetime.datetime.now().isoformat(timespec='seconds'),
                port=getattr(server.D, 'spec', None), wifi=a.wifi, dry_run=a.dry_run, seconds=a.seconds,
                device=dict(app=st0.get('app'), battery=st0.get('battery'), esp_temp_c=st0.get('esp_temp_c'),
                            fpga=pick(ctx.get('caps') or {}, 'fpga'), cal=pick(ctx.get('caps') or {}, 'cal'),
                            esp_wifi=ctx.get('wifi_esp')),
                norms=dict(ref=NORM_REF, units=dict(rate=U_MBS, size=U_MIB), text=NORM_TEXT,
                           achieved=dict(usb_stream_MBps=ACHIEVED_USB_STREAM_MBPS, p2_upload_MBps=ACHIEVED_P2_UPLOAD_MBPS)),
                summary={k: sum(1 for s in steps if s['status'] == k) for k in ('ok', 'fail', 'not_measured', 'skipped', 'not_run', 'dry')},
                steps=steps)


def _trim(x, depth=0):
    """Tool reply without large arrays (as in the report)."""
    if isinstance(x, dict):
        return {k: _trim(v, depth + 1) for k, v in list(x.items())[:60]}
    if isinstance(x, list):
        return [_trim(v, depth + 1) for v in x[:20]] + (['… %d more' % (len(x) - 20)] if len(x) > 20 else [])
    return x


def write_report(rep, out_dir):
    os.makedirs(out_dir, exist_ok=True)
    jp, mp = os.path.join(out_dir, 'mcp2_accept.json'), os.path.join(out_dir, 'mcp2_accept.md')
    with open(jp, 'w') as f:
        json.dump(rep, f, ensure_ascii=False, indent=1, default=str)
    d = rep['device']
    L = ['# MCP v2 acceptance (`tools/mcp2_accept.py`), %s' % rep['time'], '',
         'Port: `%s`; Wi-Fi: `%s`; dry run: %s; step duration ≤ %s s.' % (rep['port'], rep['wifi'],
                                                                                 rep['dry_run'], rep['seconds']),
         'Device: %s; battery %s; FPGA %s; calibration %s; ESP temperature %s.' % (
             json.dumps(d.get('app'), ensure_ascii=False), json.dumps(d.get('battery'), ensure_ascii=False),
             json.dumps(d.get('fpga'), ensure_ascii=False), json.dumps(d.get('cal'), ensure_ascii=False), d.get('esp_temp_c')),
         'Units: speed in %s; P2 record size in %s (not mixed).' % (U_MBS, U_MIB),
         'Wi-Fi/ESP (RSSI before/after step p3_wifi): %s.' % json.dumps(d.get('esp_wifi'), ensure_ascii=False),
         'Norms (%s): ' % (rep.get('norms') or {}).get('ref') + '; '.join(
             '%s — %s' % kv for kv in ((rep.get('norms') or {}).get('text') or {}).items()),
         '', 'Result: ' + ', '.join('%s %d' % kv for kv in rep['summary'].items()), '',
         '| Step | What (norm) | Result | Time | Metrics / reason |', '|---|---|---|---|---|']
    mark = {'ok': '✅', 'fail': '❌', 'skipped': '⏭', 'not_run': '—', 'dry': '🟡', 'not_measured': '🟡'}
    for s in rep['steps']:
        ph = ('; phases, s: ' + ', '.join('%s=%s' % kv for kv in s['phases'].items())) if s.get('phases') else ''
        m = (s.get('reason') or '; '.join('%s: %s (target %s)%s' % (c['metric'], c['value'], c['target'],
                                                                '' if c['ok'] is not False else ' ✗') for c in s.get('checks', []))) + ph
        tm = '%s – %s (%.1f s)' % (s['started'], s['finished'], s.get('seconds', 0)) if s.get('started') else '—'
        L.append('| %s | %s | %s %s | %s | %s |' % (s['step'], s['what'], mark.get(s['status'], ''), s['status'], tm,
                                                  (m or '—').replace('|', '/')))
    with open(mp, 'w') as f:
        f.write('\n'.join(L) + '\n')
    return jp, mp


def _long_seconds(x):
    v = float(x)
    if not 0 < v <= P3_LONG_SECONDS:
        raise argparse.ArgumentTypeError('--long-seconds: 0…%g (9 min; the battery is read at least once every 10 min, battery rule)' % P3_LONG_SECONDS)
    return v


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--port', default=None, help='control (DPOS_SCOPE_PORT): usb2 | wifi | tcp:IP:PORT')
    p.add_argument('--wifi', nargs='?', const='wifi', default=None,
                   help='for step p3_wifi (norm 1.1: ≥ 8 MB/s at RSSI ≥ −50, RSSI in the report): wifi | wifi:IP (control and stream over Wi-Fi); without a value: wifi')
    p.add_argument('--long-seconds', type=lambda x: _long_seconds(x), default=P3_LONG_SECONDS,
                   help='step p3_long (norm 1.6 P3: 9 min, 6 bits, battery ≥ 5/10; runs only with --steps p3_long), s')
    p.add_argument('--steps', default=None, help='comma-separated (default: all except p3_long): %s' % ', '.join(STEP_NAMES))
    p.add_argument('--seconds', type=float, default=60.0, help='duration of the streaming steps, s')
    p.add_argument('--csi-seconds', type=float, default=CSI_SECONDS,
                   help='P3 ADC FPGA Rice: record duration for the gap check, s (default 20, as in r4; do not shorten for the sake of conversion)')
    p.add_argument('--npy-budget', type=float, default=None, help='budget for the .dps2 → .npy conversion, s (DPOS_NPY_BUDGET_S; default max(10, step timeout / 2))')
    p.add_argument('--segments', type=int, default=100, help='P1: frames in the series')
    p.add_argument('--deep-mb', type=int, default=40, help='P2: MB of record')
    p.add_argument('--signal-ready', action='store_true', help='a repeating signal is applied to the probe (external source): enables step P4')
    p.add_argument('--trig-level', type=int, default=183, help='trigger level, ADC code (rising edge), set before steps p1 and p4 with --signal-ready (default 183, the middle of the r8 square wave)')
    p.add_argument('--step-timeout', type=float, default=STEP_TIMEOUT, help='timeout of one step, s (0: none; default %d)' % STEP_TIMEOUT)
    p.add_argument('--no-so-check', action='store_true', help='do not check host/dpos2/_dps2usb.so against the sources (default: check and rebuild; the same as the variable DPOS_SO_CHECK=0)')
    p.add_argument('--c1test', action='store_true', help='C1TEST acceptance (FAST design): f_* steps: design, channel, rate, trigger, USB/Wi-Fi series, Ts-6, Ts-10, Ts-14 (--steps selects any)')
    p.add_argument('--vdiv-mv', type=int, default=500, help='C1TEST: channel 1 V/div at 1X, mV')
    p.add_argument('--probe', type=int, default=1, choices=(1, 10, 100), help='C1TEST: probe (set by a person; the device cannot see it)')
    p.add_argument('--rate-ksps', type=int, default=1000000, help='C1TEST: sample rate, kS/s')
    p.add_argument('--trig-hyst', type=int, default=4, help='C1TEST: trigger hysteresis, codes')
    p.add_argument('--frames', type=int, default=500, help='C1TEST: frames in the series (steps f_series_*, f_c6)')
    p.add_argument('--c14-frames', type=int, default=1024, help='C1TEST Ts-14: frames of 16 + 48000 (as F4)')
    p.add_argument('--c14-repeat', type=int, default=3, help='C1TEST Ts-14: number of runs')
    p.add_argument('--c6-frames', type=int, default=500, help='C1TEST Ts-6: frames of 16 + 48000 (as F4)')
    p.add_argument('--usb-run', action='store_true', help='C1TEST: USB run (the only way): steps status, f_usb_on, f_signal, f_series_usb, f_c6, f_c14; f_usb_on first')
    p.add_argument('--verify-wait', type=float, default=5.0, help='C1TEST: how long to wait for a series of 1 frame during the signal check, s')
    p.add_argument('--series-wait', type=float, default=60.0, help='C1TEST: how long to wait for the series end, s')
    p.add_argument('--dry-run', action='store_true', help='only list the calls, do not touch the device')
    p.add_argument('--out', default=None, help='report directory (default ~/dpos-data/rec/dpos_bench/DATE)')
    a = p.parse_args(argv)
    if a.port:
        os.environ['DPOS_SCOPE_PORT'] = a.port
    from dpos2.mcp2 import server
    if a.port:
        _final_drop(server, _say)
        server.D.spec = a.port
    if a.npy_budget is not None:
        os.environ['DPOS_NPY_BUDGET_S'] = str(a.npy_budget)
    elif a.step_timeout and 'DPOS_NPY_BUDGET_S' not in os.environ:
        os.environ['DPOS_NPY_BUDGET_S'] = str(max(10.0, a.step_timeout / 2))     # the .npy conversion is shorter than the step timeout
    out = a.out = a.out or _default_out()
    if not a.dry_run and not a.no_so_check and os.environ.get('DPOS_SO_CHECK') != '0':
        from dpos2 import so_check                    # T-032: .so from the current sources, otherwise rebuild; if that fails, do not start
        ok, msg = so_check.ensure(log=_say)
        _say('_dps2usb.so: %s' % msg)
        if not ok:
            _say('run not started: _dps2usb.so is not from the current sources (case r5: an old .so crashed)')
            return 2
    rep = run(a, server)
    jp, mp = write_report(rep, out)
    print(json.dumps(dict(summary=rep['summary'], json=jp, md=mp), ensure_ascii=False))
    closed = _final_drop(server, _say, min(a.seconds + 30, 30.0))
    rc = 1 if rep['summary'].get('fail') else 0
    if rep.get('abandoned_threads') or not closed:    # an abandoned call is still in C (to_npy/USB): the process does not wait for it forever
        _say('abandoned threads %s, connection %s: exit without waiting (report written). THE STREAM ON THE DEVICE MAY HAVE STAYED '
             'OPEN: the next STREAM_OPEN resets it (after ~2 s idle) or ESP POST /api/reset' % (
                 rep.get('abandoned_threads'), 'closed' if closed else 'not closed'))
        sys.stdout.flush()
        sys.stderr.flush()
        _hard_exit(rc or 2)
    return rc


if __name__ == '__main__':
    sys.exit(main())
