"""F1.4-K: client of the RXCAL calibration (0x0012) of the C1TEST app and check/creation of the /apps/C1TEST/CAL/ folder.

RXCAL (F1.4-E, F1.4-Z): op 0 — state (100 bytes), op 1 — start (u8 step, u8 frames, u8 method; without parameters — the
rxcal.c defaults: step 4, frames 2, method 1), op 2 — stop at the next step. The protocol has NO write switch: if the
app has a write executor (SID and folder from the loader info block) and the charge is ≥ 40 %, the finished file is written by itself
(`CAL/<SID>_<build>.cal`; no CAL/ folder — RXW_NEW refusal, nothing goes to disk). Therefore "no write" here is the mode in which a write
is NOT expected (no CAL folder, `--rx-cal-absent`), and a "written" result is marked as a scenario failure.

Reading the file back: the app has no command for it (MEM_READ does not know the file address) — only what the RXCAL answer gives: the
calibration number of the written file (CRC-32, bytes 12…15) and sections 8 (3 × 24 bytes)."""
import json
import os
import struct
import time

from mcpscope.tools.c1.scen import scenarios as S
from mcpscope.tools.l1 import link as L

RXCAL = 0x0012
APP = 'C1TEST'
CAL_PATH = '/apps/%s/CAL' % APP
STATE = {0: 'none', 1: 'running', 2: 'done', 3: 'failed', 4: 'stopped'}
WRITE = {0: 'not written (NONE)', 1: 'written (OK)', 2: 'no writer (NO_STORE)', 3: 'charge < 40 % (BATT)', 4: 'SID unknown (NO_SID)',
         5: 'previous file invalid (OLD_BAD)', 6: 'file too big (TOO_BIG)', 7: '.new not written — no CAL/ folder? (NEW)',
         8: 'readback mismatch (READBACK)', 9: 'replace failed — the file may be damaged (REPLACE)', 10: 'not done (NOT_DONE)',
         11: 'FPGA design build number unknown (NO_BUILD)'}
APPLY = {0: 'none', 1: 'applied', 2: 'not calibrated', 3: 'error', 4: 'clock unknown'}
CLK = {0: 'previous clock restored', 1: 'previous clock was unknown (not restored)', 2: 'previous clock NOT restored'}
STAGES = ('start', 'clock', 'swing', 'edge', 'position', 'V/div', 'check', 'clock end', 'write', 'whole shift', 'lane clocks (K3)')
K3_STATE = {0: 'not run', 1: 'all lanes aligned', 2: 'some lanes NOT calibrated by K3', 3: 'K3 check failed'}
K3_WHY = {0: 'aligned', 1: 'did not converge in 60 rounds', 2: 'needs a position outside 0…127', 3: 'step 0x0104 has no effect or goes the wrong way',
          4: 'no sine', 5: 'frames disagree'}
DUTY = {0: '4/4', 1: '5/3', 2: '3/5', 15: '—'}
STATUS_LEN = 404                                  # Sh4: the answer is always 404 bytes (F2-U7b — 336, F2-O3 — 296, F2-O — 272); [98] = 1 — failure data
STATUS_LEN_U7 = 336
STATUS_LEN_O3 = 296
STATUS_LEN_O = 272
RW_OK, RW_NEW = 1, 7
MAX_WAIT_S, POLL_S, STOP_WAIT_S = 900.0, 2.0, 60.0
SEC_LEN = 24


def parse_sec(b):
    """Section 8 version 2 (24 bytes): rate_hz, data_dly[8], edge_mask, early_mask, flags, method, margin[8] → per lane."""
    if len(b) != SEC_LEN:
        raise ValueError('section is 24 bytes, got %d' % len(b))
    rate = struct.unpack_from('<I', b)[0]
    dly, edge, early, flags, method = list(b[4:12]), b[12], b[13], b[14], b[15]
    margin = list(b[16:24])
    lanes = [dict(lane=n, edge=edge >> n & 1, pos=dly[n], margin=margin[n], early=early >> n & 1,
                  calibrated=margin[n] == 255 or margin[n] >= 16) for n in range(8)]
    return dict(rate_hz=rate, ksps=rate // 1000, edge_mask=edge, early_mask=early, flags=flags, taken=bool(flags & 1),
                verified=bool(flags & 2), word_checked=bool(flags & 4), full_scale=bool(flags & 8), method=method, lanes=lanes)


DIAG_END = 164


def parse_diag(o):
    """Failure data (bytes 100…163, F2-Zh; rxcal.c rx_status). check = 1 — the check (J_VER) failed: lane, chosen edge/position,
    frame number 0…7, number of glitches per 12 272 samples and raw, background, clock, address and length of the raw frame (MEM_READ). Lane choices — always."""
    u = lambda k: struct.unpack_from('<I', o, k)[0]   # noqa: E731
    n = o[106]
    return dict(check=bool(o[100]), lane=o[101], edge=o[102], pos=o[103], frame_no=o[104], rate_idx=o[105], lanes_done=n,
                frame_saved=bool(o[107]), bad=u(108), bad_raw=u(112), bg=u(116), frame_addr=u(120), frame_len=u(124), rate_ksps=u(128),
                lanes=[dict(lane=i, why=o[132 + 4 * i], edge=o[133 + 4 * i], pos=o[134 + 4 * i], margin=o[135 + 4 * i]) for i in range(min(n, 8))])


def count_glitches(frame, j=32):
    """Glitched samples of a frame as in rxcal_glitches (second difference > j) — without the 16-byte header."""
    x = frame[16:]
    return sum(1 for i in range(1, len(x) - 1) if abs(x[i + 1] - 2 * x[i] + x[i - 1]) > j)


def parse_k3(o):
    """F2-O: K3 per clock (bytes 164…259, 32 each): lane clock positions (= section 1 "timing" dly), result, rounds, mask of
    uncalibrated lanes, rot/duty during capture, spread of places (1/1000 sample), step (Q16), lane fraction from the median (1/100), reasons per lane;
    application of section 1 of the current clock (260…271)."""
    out = []
    for i in range(4):
        q = bytes(o[164 + 32 * i:196 + 32 * i]) if i < 3 else bytes(o[360:392])
        out.append(dict(dly=list(q[:8]), state=q[8], state_text=K3_STATE.get(q[8], '?'), rounds=q[9], bad=q[10],
                        rot=q[11] & 7, duty=DUTY.get(q[11] >> 4, '?'), spread=struct.unpack_from('<h', q, 12)[0] / 1000.0,
                        tap=struct.unpack_from('<H', q, 14)[0] / 65536.0, e=[v / 100.0 for v in struct.unpack('8b', q[16:24])],
                        why=list(q[24:32]),
                        # F2-O3: time of tone 1 (1.12 MHz) minus time of the measuring tone (21.9 MHz) relative to the reference, samples; None — none
                        lf=[None if v == -128 else v / 100.0 for v in struct.unpack('8b', bytes(o[272 + 8 * i:280 + 8 * i] if i < 3 else o[392:400]))]
                        if len(o) >= STATUS_LEN_U7 else None))
    ap = dict(state=o[260], state_text=APPLY.get(o[260], '?'), rot=o[261], duty=DUTY.get(o[262], '—'), dly=list(o[264:272]),
              mask=o[263] if o[99] & 1 else None)       # F2-O: section version 2 mask (bit l — lane calibrated by K3); None — none
    return out, ap


def parse_status(o):
    """RXCAL answer (336 bytes since F2-U7b, 296 — F2-O3, 272 — F2-O; the older 100/164 — too) → dict (layout — rxcal.c rx_status; what is not in the answer is not invented)."""
    if len(o) not in (100, DIAG_END, STATUS_LEN_O, STATUS_LEN_O3, STATUS_LEN_U7, STATUS_LEN):
        raise ValueError('RXCAL answer: expected 100, %d, %d, %d, %d or %d bytes, got %d' % (DIAG_END, STATUS_LEN_O, STATUS_LEN_O3, STATUS_LEN_U7, STATUS_LEN, len(o)))
    u = lambda k: struct.unpack_from('<I', o, k)[0]   # noqa: E731
    ap = u(20)
    st = dict(state=o[0], state_text=STATE.get(o[0], '?'), stage=o[1], stage_text=STAGES[o[1]] if o[1] < len(STAGES) else '?',
                rate_idx=o[2], lane=o[3], edge=o[4], pos_idx=o[5], write=o[6], write_text=WRITE.get(o[6], '?'),
                apply=o[7], apply_text=APPLY.get(o[7], '?'), frames=u(8), cal_id=u(12), cal_id_hex='%08X' % u(12), apply_ksps=u(16),
                applied=dict(edge=ap & 255, early=ap >> 8 & 255, flags=ap >> 16 & 255, ver=ap >> 24),
                sections=[parse_sec(bytes(o[24 + SEC_LEN * i:48 + SEC_LEN * i])) for i in range(3)],
                clock_after=o[96], clock_text=CLK.get(o[96], '?'), bus_reset=o[97])
    st['diag'] = parse_diag(o) if len(o) == DIAG_END or (len(o) >= STATUS_LEN_O and o[98]) else None
    st['k3'], st['timing_apply'] = parse_k3(o) if len(o) >= STATUS_LEN_O else (None, None)
    if st['diag'] is not None and len(o) >= STATUS_LEN:
        st['diag']['verify'] = parse_verify(o) if st['diag']['check'] else None
    if len(o) >= STATUS_LEN:                        # Sh4: two separate outputs and the K5 word
        st['sections'].append(parse_sec(bytes(o[336:360])))
        st['out'] = dict(data_ok=struct.unpack_from('<I', o, 324)[0], pos_ok=struct.unpack_from('<I', o, 328)[0],
                         span_short=struct.unpack_from('<I', o, 332)[0], word={0: 'not checked (no FAST frame)', 1: 'checked', 2: 'failed'}.get(struct.unpack_from('<I', o, 400)[0], '?'))
    return st


def parse_verify(o):
    """Sh4: lane data check failure (bytes 296…323): wrong samples (|x − sine| > T) over n samples of 8 frames, threshold T and the largest
    residual (codes), smallest and largest code of the check; reason: bit 0 — wrong samples, bit 1 — the frame is not a sine of a known frequency.
    The decision is absolute (0 wrong), there is no background and no glitch kind."""
    k, n, t16, em16, lo, hi, why = struct.unpack_from('<7I', o, 296)
    rule = ', '.join(t for b, t in ((1, 'wrong samples (absolute decision: 0 allowed)'), (2, 'frame is not a sine of a known frequency')) if why & b)
    return dict(wrong=k, n=n, t=t16 / 16.0, emax=em16 / 16.0, lo=lo, hi=hi, span=hi - lo, why=why, rule=rule)


def job_why(link):
    """job_why — from GET_CAPS rx_cal (the RXCAL answer has no text)."""
    c = json.loads(link.request(S.GET_CAPS).decode()).get('rx_cal', {})
    return c.get('job_why', ''), c


def _poll_model(link):
    if getattr(link, 'kind', '') == 'model':          # the model runs only when driven (on the device the main loop runs by itself)
        link.ctl(26, *struct.pack('<I', 3000))


def s_rxcal(link, ctx, write=False, cal_absent=False, step=None, reps=None, max_wait=MAX_WAIT_S, poll_s=POLL_S, stop_wait=STOP_WAIT_S,
            pairs=None, duty=None):
    """Start RXCAL (duty — F2-U5: capture duty '4/4' or '3/5', None — the FPGA design reset value) → wait polling (op 0 every poll_s) → on exceeding max_wait stop (op 2) → parsing and files in --out-dir."""
    r = S.Result('RXCAL calibration')
    logf = os.path.join(ctx.out_dir, 'rxcal.log') if ctx.out_dir else None
    if logf:
        os.makedirs(ctx.out_dir, exist_ok=True)

    def log(t):
        t = '%s %s' % (time.strftime('%H:%M:%S'), t)
        ctx.log(t)
        if logf:
            with open(logf, 'a') as f:
                f.write(t + '\n')

    if not write and not cal_absent:
        r.step('"no write" mode only with --rx-cal-absent (no CAL/ folder — checked by --cal-dir check): otherwise the file will be written; '
               'nothing sent', False)
        return r.finish()
    if not ctx.admitted:
        r.step('family FPGA design not admitted (FPGA_ARM): RXCAL will not start; nothing sent', False)
        return r.finish()
    if not ctx.out_dir:
        r.step('--out-dir is required (raw bytes and log); nothing sent', False)
        return r.finish()
    polls, t0 = [], ctx.now()
    dcode = {None: 0, '4/4': 1, '3/5': 3}.get(duty)
    if dcode is None:
        r.step('capture duty %r: only 4/4 or 3/5; nothing sent' % (duty,), False)
        return r.finish()
    req = bytes([1] + ([step or 0, reps or 0, 0, pairs or 0, dcode] if dcode else
                       [step or 0, reps or 0, 0, pairs or 0] if pairs else [step or 0, reps or 0] if step or reps else []))
    log('RXCAL op 1 %s: %s; write %s' % (req.hex(), 'app default parameters (step 4, frames 2, method 1, K3 — 16 pairs)'
                                          if len(req) == 1 else 'step %s frames %s K3 pairs %s duty %s' % (step, reps, pairs, duty or 'reset'),
                                          'expected' if write else 'NOT expected (no CAL/)'))
    first = link.request(RXCAL, req)
    open(os.path.join(ctx.out_dir, 'rxcal_start.bin'), 'wb').write(first)
    st = parse_status(first)
    stopped, deadline = False, max_wait
    try:
        while st['state'] == 1:
            _poll_model(link)
            ctx.sleep(poll_s)
            raw = link.request(RXCAL, b'\0')
            st = parse_status(raw)
            polls.append(dict(t=round(ctx.now() - t0, 1), raw=raw.hex(), stage=st['stage_text'], rate=st['rate_idx'], lane=st['lane'],
                              edge=st['edge'], pos=st['pos_idx'], frames=st['frames']))
            log('t=%.0f s: %s, stage %s, clock %d lane %d edge %d position %d, frames %d' % (
                polls[-1]['t'], st['state_text'], st['stage_text'], st['rate_idx'], st['lane'], st['edge'], st['pos_idx'], st['frames']))
            if st['state'] == 1 and ctx.now() - t0 > deadline:
                if stopped:
                    r.step('after the stop (op 2) the state is "running" for longer than %.0f s' % stop_wait, False)
                    break
                log('run longer than %.0f s — stopping (op 2)' % max_wait)
                st = parse_status(link.request(RXCAL, bytes([2])))
                stopped, deadline = True, ctx.now() - t0 + stop_wait
    except BaseException as e:                       # link lost, Ctrl-C: stop as far as the link allows; do not lose data
        log('interrupted: %s %s — trying stop (op 2)' % (type(e).__name__, e))
        try:
            link.request(RXCAL, bytes([2]))
        except Exception as e2:                      # noqa: BLE001
            log('stop not delivered: %s' % e2)
        ctx.save('rxcal_polls.json', polls)
        raise
    raw = link.request(RXCAL, b'\0')
    open(os.path.join(ctx.out_dir, 'rxcal_final.bin'), 'wb').write(raw)
    st = parse_status(raw)
    why, caps = job_why(link)
    ctx.save('rxcal_polls.json', polls)
    st['job_why'], st['caps_rx_cal'], st['stopped_by_client'], st['write_mode'] = why, caps, stopped, 'write' if write else 'nowrite'
    d = st['diag']
    if d:                                            # F2-Zh: failure data — to the log, json (already in st) and the frame file
        if d['check']:
            log('DATA CHECK FAILED: lane %d, chosen edge Q%d, position %d, saved check frame %d of 8, clock %d kS/s (index %d): wrong '
                'on average %d per 12 272 (in the frame %d), background not used (%d)' % (d['lane'], d['edge'], d['pos'], d['frame_no'] + 1, d['rate_ksps'], d['rate_idx'],
                                                          d['bad'], d['bad_raw'], d['bg']))
            v = d.get('verify')
            if v:                                    # F2-U7: frequency comparison (Ch-013)
                log('  lane data INVALID (position chosen): wrong samples %d of %d (|x − sine| > %.3f code), largest residual %.1f, codes %d…%d '
                    '(span %d); reason: %s' % (v['wrong'], v['n'], v['t'], v['emax'], v['lo'], v['hi'], v['span'], v['rule']))
        else:
            log('failure not at the check; lane choices of the clock (%d done)' % d['lanes_done'])
        for ln in d['lanes']:
            log('  lane %d choice: %s, edge Q%d, position %d, margin %d' % (ln['lane'], ('valid', 'narrow', 'glitches everywhere', 'no data')[ln['why'] & 3],
                                                                   ln['edge'], ln['pos'], ln['margin']))
        if d['frame_saved'] and d['frame_len']:
            try:
                fr = S.mem(link, d['frame_addr'], d['frame_len'])
                open(os.path.join(ctx.out_dir, 'rxcal_fail_frame.bin'), 'wb').write(fr)
                d['frame_file'] = 'rxcal_fail_frame.bin'
                d['frame_glitches_pc'] = count_glitches(fr)
                d['cells'] = S.glitch_cells([fr], hdr=0)          # frame byte index (with header) mod 32 and bit
                log('glitches of the failed frame: by byte index mod 32 %s; by bit %s' % (
                    {k: v for k, v in enumerate(d['cells']['by_mod']) if v} or 'none', {k: v for k, v in enumerate(d['cells']['by_bit']) if v} or 'none'))
                log('raw failure frame saved: rxcal_fail_frame.bin, %d bytes (second difference > 32 counted by the PC: %d — not the decision measure)' % (len(fr), d['frame_glitches_pc']))
            except Exception as e:                   # noqa: BLE001
                d['frame_file'] = None
                log('raw failure frame NOT read: %s' % e)
    r.data.update(st)
    ctx.save('rxcal.json', st)
    log('result: %s; %s; write: %s; apply: %s; clock after: %s; calibration number %s; frames %d' % (
        st['state_text'], why, st['write_text'], st['apply_text'], st['clock_text'], st['cal_id_hex'], st['frames']))
    for s in st['sections']:
        log('  %d kS/s: taken %s, verified %s, method %d, edge 0x%02X, early 0x%02X' % (
            s['ksps'], s['taken'], s['verified'], s['method'], s['edge_mask'], s['early_mask']))
        for ln in s['lanes']:
            log('    lane %d: edge Q%d, position %3d, margin %3d%s, early %d' % (
                ln['lane'], ln['edge'], ln['pos'], ln['margin'], ' (255 — no bands)' if ln['margin'] == 255 else
                '' if ln['calibrated'] else ' NOT calibrated', ln['early']))
    k3bad = []
    if st['k3']:                                     # F2-O: section 1 "timing" (K3) per clock and its application
        for s, k in zip(st['sections'], st['k3']):
            log('  %d kS/s, K3 (section 1 "timing"): %s, rounds %d, step %.4f sample, spread of places %.3f sample; rot %d, duty %s' % (
                s['ksps'], k['state_text'], k['rounds'], k['tap'], k['spread'], k['rot'], k['duty']))
            log('    lane clocks 0x0118+n: %s' % ' '.join('%d' % v for v in k['dly']))
            log('    fraction from the median, samples: %s' % ' '.join('%+.2f' % v for v in k['e']))
            if k['lf'] is not None and k['state']:       # F2-O3: display only — not part of the calibration
                log('    time of the 1.12 MHz tone − time of the 21.9 MHz tone relative to the reference (lane phase at low frequency), samples: %s'
                    % ' '.join('—' if v is None else '%+.2f' % v for v in k['lf']))
            for ln in range(8):
                if k['bad'] >> ln & 1:
                    log('    lane %d NOT calibrated by K3: %s (clock — FPGA design reset value)' % (ln, K3_WHY.get(k['why'][ln], '?')))
                    k3bad.append((s['ksps'], ln))
        ta = st['timing_apply']
        log('  application of section 1 at %d kS/s: %s; clocks %s, rot %s, duty %s; %s' % (
            st['apply_ksps'], ta['state_text'], ' '.join('%d' % v for v in ta['dly']), ta['rot'] if ta['rot'] != 255 else '—', ta['duty'],
            'no mask (section version 1)' if ta['mask'] is None else 'all lanes calibrated by K3' if ta['mask'] == 0xFF else
            'NOT calibrated by K3 (clock — reset): lanes %s' % ', '.join(str(l) for l in range(8) if not ta['mask'] >> l & 1)))
    r.step('RXCAL: %s — %s' % (st['state_text'], why), st['state'] == 2)
    r.step('frames %d, lanes at reset values due to margin < 16: %d' % (st['frames'], st['bus_reset']), st['bus_reset'] == 0)
    if st['k3'] is not None and st['state'] == 2:
        r.step('K3 (lane clocks): %s' % ('all lanes aligned at three clocks (residual ≤ 1 step)' if not k3bad else
                                      'NOT calibrated: %s' % ', '.join('%d: lane %d' % x for x in k3bad)), not k3bad)
    r.step('clock after calibration: %s' % st['clock_text'], st['clock_after'] != 2)   # 1 — the clock after boot was unknown: not an error
    if write:
        r.step('write: %s' % st['write_text'], st['write'] == RW_OK)
    else:
        r.step('write not expected (no CAL/): %s' % st['write_text'], st['write'] != RW_OK)
    if stopped:
        r.step('stopped by the client on timeout', False)
    return r.finish()


S.ALL.update(rxcal=s_rxcal)
RX_STEPS = {'rxcal': ('ident', 'rxcal')}


# ======================================================================================== CAL/ folder (loader, not the app)
def _ctx(link, out_dir, log):
    from mcpscope.tools.l3 import guard as G
    from mcpscope.tools.l3 import installer as I
    os.makedirs(out_dir, exist_ok=True)
    stamp = time.strftime('%Y%m%d-%H%M%S')
    return I.make_ctx(link, G.AppPolicy(APP), out_dir, log=log, stamp=stamp,
                      journal=os.path.join(out_dir, '%s-cal-dir.log' % stamp))


def cal_dir(link, mode, out_dir, yes=False, log=print, env=None):
    """mode 'check' — read only (GET_INFO, battery, FILE_LIST); 'create' — one write: MKDIR /apps/C1TEST/CAL (the standard path of
    the l3 installer: `mkdir_idem` under `AppPolicy`, `gate_loader`: battery ≥ 40 %, /apps required; empty — no files). Requires the loader
    (not the app). Only with yes and DPOS_ROLLOUT_OK=1. → exit code (0 done, 1 refused, 2 failure after a write, 4 not started)."""
    from mcpscope.tools.l1.installer import Failed, Refused
    from mcpscope.tools.l3 import installer as I
    env = os.environ if env is None else env
    if mode == 'create' and yes and env.get('DPOS_ROLLOUT_OK') != '1':
        log('DPOS_ROLLOUT_OK=1 is required after confirmation: the device was not accessed')
        return 4
    ctx = _ctx(link, out_dir, log)
    try:
        try:
            I.gate_loader(ctx)
        except L.DeviceError as e:
            raise Refused('the device does not answer as the loader (app? no file commands): %s' % e) from None
        if L.file_list(ctx.link, '/apps/' + APP) is None:
            raise Refused('folder /apps/%s does not exist: it must not be created here (Zap-1 installer)' % APP)
        lst = L.file_list(ctx.link, CAL_PATH)
        log('%s: %s' % (CAL_PATH, 'NONE' if lst is None else 'present, files %d: %s' % (len(lst), ', '.join(n for n, _, _ in lst) or '—')))
        if mode == 'check':
            return 0
        if lst is not None:
            log('the folder already exists — doing nothing')
            return 0
        plan = I.Plan('create %s (no files)' % CAL_PATH)
        plan.add('create folder %s' % CAL_PATH, lambda: I.mkdir_idem(ctx, CAL_PATH))
        for i, t in enumerate(plan.texts(), 1):
            log('  %d. %s' % (i, t))
        if not yes:
            log('without --yes nothing was written')
            return 0
        I.execute(ctx, plan)
        after = L.file_list(ctx.link, CAL_PATH)
        log('after: %s' % ('NONE — creation not confirmed' if after is None else 'present, files %d' % len(after)))
        return 0 if after is not None and not after else 2
    except Refused as e:
        log('REFUSED (nothing changed on the device): %s' % e)
        return 1
    except Failed as e:
        log('FAILURE: %s' % e)
        return 2
    except (L.LinkLost, L.DeviceError) as e:
        log('LINK/DEVICE: %s. %s' % (e, ctx.state()))
        return 2 if ctx.changed or ctx.inflight else 1
