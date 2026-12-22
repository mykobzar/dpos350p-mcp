"""F2-T: client of the lane offset and gain calibration LANECAL (0x0013) of the C1TEST app and the scenario checking the correction in a FAST frame.

LANECAL (lanecal.h, lanecal.c; method — Ch-019): op 0 — state (92 bytes), op 1 — start (u8 frames per
lane, 0 → 4), op 2 — stop. Required: an FPGA design with the generator and the frame header, section 8 (RXCAL) applied at 850/950/1000, the generator
and CH1 on its output (the probe is always there). The file is written by itself, the same way as RXCAL (the CAL/ folder must exist — it does after RXCAL).

f2_buscor (C-correction of lanes, F2-T criterion): section 2 applied (GET_CAPS lane_cal), the FPGA design place thresholds 0x0460… match the thresholds from
the correction; a FAST frame without trigger with the generator sine, corrected on the PC (`f2frame.pc_correct`) — spread of lane offsets
≤ 1 code, f2_hold level/hysteresis — "span/8" (spread + 6σ not larger). Then f2_hold in full."""
import json
import math
import os
import struct
import time

from mcpscope.tools.c1.scen import f2frame as F, scenarios as S

LANECAL = 0x0013
STATE = {0: 'none', 1: 'running', 2: 'done', 3: 'failed', 4: 'stopped'}
APPLY = {0: 'none', 1: 'applied', 2: 'not calibrated', 3: 'error', 4: 'the FPGA design has no place thresholds'}
STAGES = ('start', 'clock', 'V/div', 'lane frames', 'clock end', 'write')
RATES = (850, 950, 1000)
MAX_WAIT_S, POLL_S = 600.0, 2.0
RW_OK = 1


def parse_status(o):
    if len(o) != 92:
        raise ValueError('LANECAL answer: expected 92 bytes, got %d' % len(o))
    u = lambda k: struct.unpack_from('<I', o, k)[0]   # noqa: E731
    sec = [struct.unpack_from('<hH', o, 60 + 4 * b) for b in range(8)]
    return dict(state=o[0], state_text=STATE.get(o[0], '?'), stage=o[1], stage_text=STAGES[o[1]] if o[1] < len(STAGES) else '?',
                rate_idx=o[2], lane=o[3], pass_=o[4], write=o[5], apply=o[6], apply_text=APPLY.get(o[6], '?'), nfr=o[7], frames=u(8),
                cal_id='%08X' % u(12), apply_ksps=u(16), place_lane=list(o[20:28]),
                spread_codes=[u(28 + 4 * i) / 256.0 for i in range(3)], gain_dev_pct=[u(40 + 4 * i) / 1e4 for i in range(3)],
                clip_mask=u(52), last_rate_hz=u(56),
                last_sec=[dict(bus=b, offset_codes=o8 / 256.0, gain=g14 / 16384.0) for b, (o8, g14) in enumerate(sec)])


def _poll_model(link):
    if getattr(link, 'kind', '') == 'model':
        link.ctl(63, *struct.pack('<I', 3000))


def s_lanecal(link, ctx, frames=None, max_wait=MAX_WAIT_S, poll_s=POLL_S):
    """Start LANECAL → poll → on exceeding max_wait stop (op 2) → parsing, log and json in --out-dir."""
    r = S.Result('LANECAL lane offset and gain calibration')
    if not ctx.admitted:
        r.step('family FPGA design not admitted (FPGA_ARM): nothing sent', False)
        return r.finish()
    if not ctx.out_dir:
        r.step('--out-dir is required; nothing sent', False)
        return r.finish()
    os.makedirs(ctx.out_dir, exist_ok=True)
    logf = os.path.join(ctx.out_dir, 'lanecal.log')

    def log(t):
        t = '%s %s' % (time.strftime('%H:%M:%S'), t)
        ctx.log(t)
        with open(logf, 'a') as f:
            f.write(t + '\n')

    req = bytes([1] + ([frames] if frames else []))
    log('LANECAL op 1 %s' % req.hex())
    st = parse_status(link.request(LANECAL, req))
    t0, stopped, polls = ctx.now(), False, []
    try:
        while st['state'] == 1:
            _poll_model(link)
            ctx.sleep(poll_s)
            raw = link.request(LANECAL, b'\0')
            st = parse_status(raw)
            polls.append(dict(t=round(ctx.now() - t0, 1), raw=raw.hex()))
            log('t=%.0f s: %s, stage %s, clock %d, lane %d, pass %d, frames %d' % (
                polls[-1]['t'], st['state_text'], st['stage_text'], st['rate_idx'], st['lane'], st['pass_'], st['frames']))
            if st['state'] == 1 and not stopped and ctx.now() - t0 > max_wait:
                log('longer than %.0f s — stop (op 2)' % max_wait)
                st = parse_status(link.request(LANECAL, bytes([2])))
                stopped = True
    except BaseException as e:
        log('interrupted: %s — stop (op 2)' % e)
        try:
            link.request(LANECAL, bytes([2]))
        except Exception as e2:                      # noqa: BLE001
            log('stop not delivered: %s' % e2)
        ctx.save('lanecal_polls.json', polls)
        raise
    raw = link.request(LANECAL, b'\0')
    open(os.path.join(ctx.out_dir, 'lanecal_final.bin'), 'wb').write(raw)
    st = parse_status(raw)
    caps = json.loads(link.request(S.GET_CAPS).decode()).get('lane_cal', {})
    st['caps'] = caps
    ctx.save('lanecal_polls.json', polls)
    ctx.save('lanecal.json', st)
    log('result: %s; %s; write %d; apply: %s (%d kS/s), calibration number %s, frames %d' % (
        st['state_text'], caps.get('job_why', ''), st['write'], st['apply_text'], st['apply_ksps'], st['cal_id'], st['frames']))
    for i, k in enumerate(RATES):
        log('  %d: spread of corrected offsets %.2f code, largest amplitude deviation %.3f %%' % (
            k, st['spread_codes'][i], st['gain_dev_pct'][i]))
    for b in st['last_sec']:
        log('  lane %d (%d Hz): offset %+.2f code, gain %.5f' % (b['bus'], st['last_rate_hz'], b['offset_codes'], b['gain']))
    r.data.update(st)
    r.step('LANECAL: %s — %s' % (st['state_text'], caps.get('job_why', '')), st['state'] == 2)
    r.step('file write: code %d' % st['write'], st['write'] == RW_OK)
    r.step('section 2 applied (place thresholds in the FPGA design, data — on the PC): %s' % st['apply_text'], st['apply'] == 1)
    r.step('check by a repeated measurement: offset spread ≤ 1 code, amplitudes ±0.3 %% at 850/950/1000: %s / %s' % (
        st['spread_codes'], st['gain_dev_pct']), all(x <= 1.0 for x in st['spread_codes']) and all(x <= 0.3 for x in st['gain_dev_pct']))
    if stopped:
        r.step('stopped by the client on timeout', False)
    return r.finish()


def s_f2_buscor(link, ctx):
    """C-correction of lanes (F2-T, Ch-019): at the current clock section 2 is applied (GET_CAPS lane_cal); FPGA design place thresholds (0x0460…) = thresholds
    from the correction at the f2_hold level and hysteresis; a FAST frame without trigger, corrected on the PC — spread of lane offsets ≤ 1 code;
    hysteresis of the Sig.levels rule — exactly "span/8" (spread + 6σ not larger). Then f2_hold in full."""
    r = S.Result('FAST lane C-correction: place thresholds in the FPGA design, data — on the PC')
    if not F._need_fast(r, ctx, link):
        return r
    caps = json.loads(link.request(S.GET_CAPS).decode()).get('lane_cal', {})
    thb = S.r16(link, 0x0450, 1)[0]
    r.step('GET_CAPS lane_cal: %s (clock %s kS/s); 0x0450 = 0x%02X (bit 2 — place thresholds)' % (caps.get('apply'), caps.get('rate_ksps'), thb),
           caps.get('apply') == 'applied' and bool(thb & 4))
    bc = F.buscorr_of(link)
    with F.Sig(link, ctx) as sg:
        lv = sg.levels(r)
        d = sg._frame()
        if lv and bc:
            S.w16(link, 0x0414, [lv[0]])
            S.w16(link, 0x0416, [lv[1]])
            th = F.thr_of(link, *lv)
            cor, pl = bc
            want = F.ref_blk.thr_regs(lv[0], lv[1], [cor[pl[p]] for p in range(8)])
            r.data['thresholds'] = th
            r.step('FPGA design place thresholds at level %d, hysteresis %d: %s — from the correction %s' % (lv[0], lv[1], th, want), th == want)
    if d:
        sp, sd = F.lane_spread(d)
        pp = max(d) - min(d)
        r.data.update(spread=sp, sigma=sd, pp=pp)
        r.step('FAST frame without trigger, correction on the PC: lane offset spread %.2f code (≤ 1), noise σ %.2f, span %.1f' % (sp, sd, pp),
               sp <= 1.0)
        if lv:
            r.step('hysteresis %d = span/8 (%d): spread + 6σ = %.1f does not exceed it' % (lv[1], (sg.hi - sg.lo) // 8, sp + 6 * sd),
                   lv[1] == max(1, (sg.hi - sg.lo) // 8))
    else:
        r.step('FAST frame without trigger not received', False)
    r.finish()
    h = S.ALL['f2_hold'](link, ctx)
    r.step('f2_hold with this hysteresis: %s' % ('passed' if h.ok else 'NOT passed'), bool(h.ok))
    r.data['f2_hold'] = h.steps
    return r.finish()


S.ALL.update(lanecal=s_lanecal, f2_buscor=s_f2_buscor)
LC_STEPS = {'lanecal': ('ident', 'lanecal'), 'f2_buscor': ('ident', 'f2_buscor')}
