"""MCP tools for the FAST design of the C1TEST test app (P-10 Z2/Z3, F6): a frame series (arm, state, stop, upload over
USB and Wi-Fi), viewing a frame in volts, the design (reading DESIGN_GET/DESIGN_LIST). Library — `dpos2.series`; commands — per GET_CAPS.
Registration: server.py → register(...). A "design X required" refusal is handled by `Device.run` (R-5: the server sends DESIGN_SWITCH itself)."""
import json
import os
import struct
import time

from .. import calfile as CF
from .. import series as SR
from . import caps as C

KIND = ['none', 'BASE', 'FAST', 'STREAM', 'MID', 'GENERATOR']
RESULT = ['no_id', 'stock', 'family', 'not_S9', 'bad_sig_sum', 'bad_map', 'bad_table', 'bus']


def _design(D):
    """DESIGN_GET + DESIGN_LIST → dict (no writes to the design, the commands never refuse with E_BUSY/E_STATE — Ch-034 §2)."""
    g = D.run('DESIGN_GET', {})
    out = dict(result=g.get('result'), kind=g.get('kind'), build='0x%04X' % g.get('build', 0), map='0x%02X' % g.get('map', 0),
               read_now=bool(g.get('flags', 0) & 1), clock_lost_seen=bool(g.get('flags', 0) & 2),
               loads=g.get('loads'), rate_ksps=g.get('rate_ksps'),
               table=''.join('%02X' % g.get('r%02X' % (0x30 + i), 0) for i in range(16)),
               calibration=dict(design=dict(state=g.get('cal_state'), applied=g.get('cal_apply'), id=g.get('cal_id')),
                                device=dict(state=g.get('dev_state'), applied=g.get('dev_apply'), id=g.get('dev_id'))))
    lst = D.run('DESIGN_LIST', {})
    tail = bytes.fromhex(lst.get('_tail_hex', ''))
    n, ln = lst.get('n', 0), lst.get('rec_len', 32) or 32
    designs = []
    for i in range(n):
        r = tail[i * ln:(i + 1) * ln]
        if len(r) < 32:
            break
        kind, fl, _, build, flen, fcrc = struct.unpack_from('<BBHIII', r)
        designs.append(dict(kind=KIND[kind] if kind < 6 else kind, runs_now=bool(fl & 1), default=bool(fl & 2),
                            build='0x%04X' % build, name=r[16:28].rstrip(b'\0').decode('ascii', 'replace'),
                            calibration_file=bool(fl & 16), calibration_good=bool(fl & 32)))
    out['designs'] = designs
    out['designs_source'] = {0: 'none', 1: 'APP.INF', 2: 'loader', 3: 'running only'}.get(lst.get('source'), lst.get('source'))
    return out


def _esp(D):
    from ..mcp_server import esp_host
    return dict(esp_host=esp_host(), udp_port=int(os.environ.get('DPOS2_UDP_PORT', '5003')),
                pc_ip=os.environ.get('DPOS2_PC_IP') or None)


def _stem(path):
    for ext in ('.dps2', '.npy', '.frames.json', '.json'):
        if path.endswith(ext):
            return path[:-len(ext)]
    return path


def register(tool, D, data_dir, RO, ACT, ToolError):
    @tool(annotations=RO)
    def scope_design() -> dict:
        """FPGA design: which one is running (kind, build, capability table), which are known (DESIGN_LIST), what it can do (GET_CAPS
        design.caps) and which modes are available with the reason and the required design. Read-only. Switching the design is not a separate tool:
        on a "design X required" refusal the server sends DESIGN_SWITCH itself (decision R-5); while the device answers "via the loader" — shows the refusal."""
        caps = D.get_caps()
        di = C.design_info(caps)
        if di is None:
            raise ToolError('the device does not describe the design (GET_CAPS without design): an app without the design family')
        out = dict(design=di, modes=C.design_modes(caps), sample_rates=caps.get('sample_rates'))
        out.update(_design(D))
        out['auto_switch'] = dict(enabled=os.environ.get('DPOS_SCOPE_AUTOSWITCH', '1') != '0', done_this_session=D.switches,
                                  max=D.MAX_SWITCHES)
        return out

    @tool(annotations=ACT)
    def scope_series_arm(frames: int, pre: int = 64, post: int = 400, event: str = 'wait', ring: bool = False,
                         measure: bool = False, auto_wait_us: int = 0, limit_ms: int = 0, hold_words: int = 0,
                         period_words: int = 0, frame_pause_sclk: int | None = None) -> dict:
        """FAST frame series (SERIES_ARM): frames frames, pre samples before the trigger and post after it (the app rounds up to
        a 16-word boundary and returns what it accepted). event: wait (normal — by the scope_trigger condition), auto (+auto_wait_us), none (no trigger),
        command (start by PC command), timed (+period_words), generator. ring — keep the last frames; measure — measurements on
        the processor (slower). limit_ms — series time limit. The reply comes before capture starts: capture runs without the PC; state —
        scope_series_stat, upload — scope_series_read. frame_pause_sclk — pause between frames, SCLK cycles (32…65535; not set — the app uses 32; the accepted value is in the reply). Set channel, rate and trigger BEFORE arming (scope_channel/timebase/trigger)."""
        st = D.status()
        if st['battery_guard'] == 'streams_stopped':
            raise ToolError('battery: %s' % st['battery_text'])
        try:
            r = SR.arm(D, frames, pre, post, event, ring, measure, 0, auto_wait_us, limit_ms, hold_words, period_words, frame_pause_sclk)
        except SR.SeriesError as e:
            raise ToolError(str(e)) from None
        cav = []
        if r.get('pre') != pre or r.get('post') != post:
            cav.append('lengths rounded by the app to a 16-word boundary: pre %s, post %s (requested %d / %d)' % (r.get('pre'), r.get('post'), pre, post))
        if r.get('_tail_hex'):
            cav.append('the reply has fields the library does not know (at the end): %s' % r['_tail_hex'])
        return dict(armed=r, caveats=cav, next='scope_series_stat — readiness; scope_series_read — upload to a file')

    @tool(annotations=RO)
    def scope_series_stat() -> dict:
        """Series state (SERIES_STAT): state, frames ready, suspect ones (flags 4, 6, corrupted header, FIFO, gap)
        and separately flag 3 (missed triggers, normal during upload), time, timestamps of the first and last frame, frames/s by timestamps."""
        r = SR.stat(D)
        rate = None
        if r.get('ready', 0) > 1 and r.get('rate_ksps'):
            rate = SR.rate_by_stamps(r['ts_first'], r['ts_last'], r['ready'], r['rate_ksps'] * 1000.0)
        r['frames_per_s_by_stamps'] = round(rate, 1) if rate else None
        return r

    @tool(annotations=ACT)
    def scope_series_stop(free: bool = False) -> dict:
        """Stop the series (SERIES_STOP): the design output is turned off. free=True — also free the memory (frames are lost)."""
        return SR.stop(D, free)

    @tool(annotations=ACT)
    def scope_series_read(transport: str = 'auto', first: int = 0, count: int = 0, name: str | None = None) -> dict:
        """Upload the series to a file: NAME.dps2 (blocks in a row) + NAME.dps2.json (summary) + NAME.npy (codes: frames × samples, uint8) +
        NAME.frames.json (per frame: number, flags, marks, suspicion, trigger position, timestamp; channel settings and calibration) +
        NAME.cal. transport: auto (by the server port: usb2 → USB, otherwise Wi-Fi), usb, wifi. count 0 — all ready frames.
        Suspect frames are not discarded — they are marked (reasons). Rate — by t_last − t_first. Viewing — scope_series_view."""
        st = D.status()
        if st['battery_guard'] == 'streams_stopped':
            raise ToolError('battery: %s' % st['battery_text'])
        tr = ('usb' if D.spec == 'usb2' else 'wifi') if transport == 'auto' else transport
        if tr not in ('usb', 'wifi'):
            raise ToolError('transport: auto, usb or wifi')
        base = os.path.join(data_dir(), name or time.strftime('series_%H%M%S'))
        cav = []
        cal = D.get_cal()
        cal_info = {k: v for k, v in cal.items() if k != 'data'}
        if cal.get('data'):
            with open(base + '.cal', 'wb') as f:
                f.write(cal['data'])
            cal_info['file'] = os.path.basename(base) + '.cal'
        else:
            cav.append('no calibration (%s): values are codes' % cal.get('error'))
        t0 = time.time()
        summ = SR.read_to_file(D, base + '.dps2', tr, first, count, esp=_esp(D) if tr == 'wifi' else None)
        sd = SR.load(base + '.dps2')
        sett = sd.input or {}
        files = SR.save(sd, base, extra=dict(settings=sett, calibration=cal_info, transport=tr))
        if not sd.input:
            cav.append('scale unknown: the series description has no input.ch1 (old app) — no volts, codes only')
        rx = summ.get('receive') or {}
        if not sd.frames:
            cav.append('no frames in the file: %s' % '; '.join(sd.problems[:3]))
        if sd.bit3:
            cav.append('flag 3 (missed triggers) on %d frames: with a fast signal this is normal — events during upload '
                       'are skipped (rule V-1); not counted as "suspect"' % sd.bit3)
        if sd.problems:
            cav.append('file inconsistencies: %s' % '; '.join(sd.problems[:5]))
        if sett.get('probe') is not None:
            cav.append('scale from the series description (input at arming): %s mV/div at 1X, probe %sX — as stated by the user' % (sett.get('vdiv_mV'), sett['probe']))
        return dict(transport=tr, dps2=base + '.dps2', **files, cal=cal_info.get('file'), counters=sd.counters(),
                    doubtful_frames=sd.doubtful[:50], frame_samples=int(sd.codes.shape[1]) if sd.frames else 0,
                    receive=dict(MBps=rx.get('MBps'), blocks=rx.get('blocks'), bad_crc=rx.get('bad_crc'),
                                 missing=rx.get('missing', summ.get('missing_blocks'))),
                    frames_per_s_by_stamps=sd.stamps_rate(), problems=sd.problems, settings=sett,
                    wall_seconds=round(time.time() - t0, 2), caveats=cav,
                    next="scope_series_view(file=%r, frame=0)" % os.path.basename(base))

    @tool(annotations=RO)
    def scope_series_view(file: str, frame: int = 0, points: int = 200, units: str = 'auto') -> dict:
        """Frame of an uploaded series: peak-to-peak and envelope up to points points (min/max per bin), trigger position (from the frame header),
        flags and suspicion. units: auto (volts with calibration, V/div and probe, otherwise codes), volts, codes."""
        p = file if os.path.isabs(file) else os.path.join(data_dir(), file)
        base = _stem(p)
        if not os.path.exists(base + '.dps2'):
            raise ToolError('no file %s.dps2' % base)
        sd = SR.load(base + '.dps2')
        cal = None
        if os.path.exists(base + '.cal'):
            try:
                cal = CF.CalFile.from_bytes(open(base + '.cal', 'rb').read())
            except CF.CalError as e:
                raise ToolError('calibration file unusable: %s' % e) from None
        try:
            return sd.view(frame, points, cal, units)
        except SR.SeriesError as e:
            raise ToolError(str(e)) from None
