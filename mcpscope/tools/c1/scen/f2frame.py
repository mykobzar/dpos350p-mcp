"""F2, processor and bench side: "one FAST frame per command" scenarios (FAST_FRAME 0x0F5E, `app/core/fpga_cmds.c` fast_frame).

F2 plan, "on the device" criterion: Ts-3 (longest frame), Ts-4 (the edge sits at the requested place in the frame for the
requested "pre" and "post"), Ts-12 (arm and start modes 1–5), Ts-10 in its logic part (the place from the header matches the
PC recomputation from the raw samples of the same frame by the same rule, every frame, nothing discarded).

The recomputation rule is the reference `mcpscope/tools/f2/ref_blk.py` (`edge_words`: comparator with hysteresis — "above" when x ≥ level,
"below" when x < level − hysteresis; edge ↑ / ↓ / any; first edge of a word); it is also the reference for the FPGA design simulation. The
comparator state before the first sample of the frame is unknown to the PC: the frame is recomputed twice — with initial "below" and "above" (a word
of zeros or 0xFF is put before the data), and the place counts as determined only if both recomputations agree. An undetermined place is a
step failure (frames are not discarded); to avoid it, "pre" in Ts-10 is at least 64 words.

The header is parsed twice and independently: by the app (FAST_FRAME mismatch bits) and here (`ref/s1ref.py` parse_header).
The signal is the generator (GEN_SINE 1; CH1 is always on the generator output); the scenario picks CH1 V/div itself from the span of an untriggered frame
(class `Sig`, like `scenarios.sine_frames`); at the end the generator is off and CH1 = 0. On the model, the model's sine is scaled by 0x0300.
"""
import json
import math
import os
import struct
import sys

from mcpscope.tools.c1.scen import scenarios as S
from mcpscope.tools.l1 import link as L

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'ref'))
sys.path.insert(0, os.path.join(HERE, '..', '..', 'f2'))
import s1ref  # noqa: E402
import ref_blk  # noqa: E402

FAST_FRAME, GEN_SINE = 0x0F5E, 0x0F5D
CHK_BITS = ('marker 46 23', 'byte 2 ≠ 0x13', 'byte 15 checksum', 'header ≠ row 0x0640', 'event word ≠ "pre"',
            'shift s ≠ 0', 'padding not zero', 'words given ≠ L', '0x0A26: no upload happened', '0x0610: series not ready')
FLAG_NOTRIG, FLAG_AUTO = s1ref.FLAG_NOTRIG, s1ref.FLAG_AUTO


def chk_text(c):
    return ', '.join(t for i, t in enumerate(CHK_BITS) if c >> i & 1) or 'none'


def fast_frame(link, mode=0, tmo_ms=200, off=0, fdel_us=0, lim=0):
    """FAST_FRAME → dict of reply fields (layout — fpga_cmds.c fast_frame). lim — request limit (mode bit 2, F2-I)."""
    o = link.request(FAST_FRAME, struct.pack('<BxHIII', mode, lim, tmo_ms, off, fdel_us))
    v = struct.unpack_from('<8I', o)
    d = dict(addr=v[0], len=v[1], lines_cap=v[2], err=v[4], res=struct.unpack_from('<I', o, 32)[0],
             chk=struct.unpack_from('<I', o, 36)[0], hdr=bytes(o[40:56]), row=bytes(o[56:72]))
    names = ('pre', 'post', 'L', 'lines', 'st', 'st2', 'a26', 'given', 'pads', 'upl', 'wait_us', 'data', 'no', 'flags',
             'ts_lo', 'ts_hi', 'ev', 'frac')
    for i, n in enumerate(names):
        d[n] = struct.unpack_from('<I', o, 72 + 4 * i)[0]
    d['ts'] = d['ts_lo'] | d['ts_hi'] << 32
    return d


def setup(link, pre, post, seg=3072, lvl=150, hyst=6, esel=0, en=1, auto_w=0):
    """Setup before arming: stop, disable the event, write, enable the event (if en)."""
    S.w16(link, 0x0600, [4])
    S.w16(link, 0x0400, [0])
    S.w16(link, 0x0410, [0])
    S.w16(link, 0x0411, [esel << 1])
    S.w16(link, 0x0414, [lvl])
    S.w16(link, 0x0416, [hyst])
    S.w16(link, 0x0602, [1, 0])
    S.w16(link, 0x0604, struct.pack('<HHH', seg, pre, post))
    S.w16(link, 0x060C, struct.pack('<I', auto_w))
    if en:
        S.w16(link, 0x0400, [1])


def data_of(link, f):
    return S.mem(link, f['data'], 16 * f['L'])


def buscorr_of(link):
    """F2-T (Ch-019): zero and gain correction of the lanes for the PC — GET_CAPS lane_cal: section 2 of the applied rate per lane
    [offset_q8, gain_q14] and place → lane (0x0108). → (buscorr, place_lane) or None (not calibrated)."""
    lc = json.loads(link.request(S.GET_CAPS).decode()).get('lane_cal', {})
    if lc.get('apply') != 'applied' or len(lc.get('buscorr', [])) != 8:
        return None
    return lc['buscorr'], lc['place_lane']


def pc_correct(d, bc):
    """PC correction: sample n — place n mod 8, lane place_lane[place]; y = 128 + (x − 128)·g/16384 + o/256 (floating point)."""
    if not bc:
        return list(d)
    cor, pl = bc
    k = [(cor[pl[p]][1] / 16384.0, cor[pl[p]][0] / 256.0) for p in range(8)]
    return [128.0 + (x - 128) * k[n & 7][0] + k[n & 7][1] for n, x in enumerate(d)]


def thr_of(link, lvl, hyst):
    """F2-T (Ch-019): place comparator thresholds as the FPGA design sees them — read 0x0460…0x047F (16 × (threshold, bit "256")); a design without
    place thresholds (0x0450 bit 2 = 0) — by level and hysteresis (every place has T = level, lo)."""
    if not S.r16(link, 0x0450, 1)[0] & 4:
        return ref_blk.thr_regs(lvl, hyst)
    b = S.r16(link, 0x0460, 32)
    return [b[2 * k] | (b[2 * k + 1] & 1) << 8 for k in range(16)]


def place(data, pre, th, esel):
    """Ts-10: first edge in word `pre` by the reference rule for both initial states → (sample number | None, determined).
    th — place thresholds (thr_of): the FPGA design rule on the RAW samples of the frame."""
    words = ref_blk.to_words(data)
    a = ref_blk.edge_words([bytes(16)] + words, th, esel)
    b = ref_blk.edge_words([bytes([255] * 16)] + words, th, esel)
    ia, ib = a.get(pre + 1), b.get(pre + 1)
    return ia, ia == ib


def edges_in(data, th, esel, lo, hi):
    """Frame words lo…hi (inclusive) with an edge for both initial states; None — undetermined."""
    words = ref_blk.to_words(data)
    a = ref_blk.edge_words([bytes(16)] + words, th, esel)
    b = ref_blk.edge_words([bytes([255] * 16)] + words, th, esel)
    ka = sorted(k - 1 for k in a if lo <= k - 1 <= hi)
    kb = sorted(k - 1 for k in b if lo <= k - 1 <= hi)
    return ka if ka == kb else None


def frame_checks(r, f, what, pre, post):
    """Common frame steps: result, app mismatches, header parse on the PC, length. → parsed header or None."""
    ok = r.step('%s: result %d, app mismatches: %s' % (what, f['res'], chk_text(f['chk'])), f['res'] == 0 and f['chk'] == 0)
    if f['res']:
        return None
    try:
        h = s1ref.parse_header(f['hdr'])
    except s1ref.S1Violation as e:
        r.step('%s: header not parsed on the PC: %s' % (what, e), False)
        return None
    L_ = pre + post + 1
    r.step('%s: PC — kind %d, number %d, timestamp %d, event word %d, sample %d, flags 0x%02X; L %d, rows %d, given %d, '
           'padding %d' % (what, h.kind, h.frame_no, h.ts_word, h.event_word, h.src_idx, h.flags, f['L'], f['lines'],
                             f['given'], f['pads']),
           ok and h.kind == s1ref.FRAME_FAST and h.event_word == pre and f['L'] == L_ and f['given'] == L_ and
           f['lines'] == -(-(L_ + 1) // s1ref.WORDS_PER_LINE) and f['ev'] == s1ref.event_sample(h) and h.frame_no == f['no'])
    return h


# F2-R4: zero offsets of the device's 8 ADC lanes (sample n — lane n mod 8), in codes — measured with f2_lanes_frame (0xF2EA), the same in all
# runs F2-Z…F2-R3 (spread 18.6…20.0); the lane zero mismatch is up to 14–20 codes. The default FAST model is the same.
DEV_LANE_OFF = (0, 1, 13, -2, -5, -6, 1, -2)


def lane_spread(d):
    """Spread of lane zeros in a frame (bytes in time order, sample n — lane n mod 8): residual from a 16-sample moving average,
    mean per lane → (largest − smallest, σ of the residual within a lane). The sine is slow (hundreds of samples per period) —
    a 16-sample average does not distort it."""
    n = len(d)
    if n < 64:
        return 0.0, 0.0
    c = [0]
    for v in d:
        c.append(c[-1] + v)
    res = [[] for _ in range(8)]
    for i in range(8, n - 8):
        res[i % 8].append(d[i] - (c[i + 8] - c[i - 8]) / 16.0)
    m = [sum(x) / len(x) for x in res]
    var = sum(sum((v - m[k]) ** 2 for v in res[k]) for k in range(8)) / sum(len(x) for x in res)
    return max(m) - min(m), math.sqrt(var)


class Sig:
    """Input signal: generator (GEN_SINE 1, CH1 on the generator output; on the model — its sine) and CH1 V/div picked by the span of an
    untriggered frame — like `scenarios.sine_frames` (from index 7 = 100 mV/div, list 5…10, span 40…200 codes without clipping, at
    most 4 relay switches; the relay safety rule 11 is enforced by the app). At the end: generator off, CH1 = 0 (coarsest).
    Trigger level — midway between min and max of the frame at the chosen V/div. Hysteresis — one eighth of the span, but not less than
    the ADC lane zero mismatch in this frame plus noise (F2-R4, `lane_spread`): otherwise on the falling slope a sample of a "high" lane is again above
    the level — an extra ↑ edge every period (as on the device 0xF2EA: lane 2 at +13, lanes 4, 5 at −6 codes, spread 19 > 16).
    The model is like the device: span 130 codes at index 7 and the device lane offsets (`DEV_LANE_OFF`)."""

    def __init__(self, link, ctx, form=1, span_min=0):
        """span_min — Sh4: full-scale signal — finer V/div while the span < span_min codes and there is no clipping (on clipping — one step back)."""
        self.link, self.ctx, self.ranges, self.form, self.span_min = link, ctx, [], form, span_min

    def __enter__(self):
        if hasattr(self.link, 'set_fast_signal'):
            amp = getattr(self.ctx, 'f2_amp', 65) if self.form == 1 else 100      # F2-R4: form 1 — span as on the device (130 at index 7)
            self.link.set_fast_signal(0 if self.form == 1 else 2, amp, 2, getattr(self.ctx, 'f2_period_milli', 1000370))
            self.link.set_fast_lane_offsets(getattr(self.ctx, 'f2_lane_off', DEV_LANE_OFF))
        # F2-E: reply — CLK1 (bytes 1…4) and K (5…8), f = CLK1·K/2048; F2-O3: form 2 (K3) — K of the measuring tone in 5…8, K of tone 1 in 13…16
        self.g = self.link.request(GEN_SINE, bytes([self.form]))
        return self

    def __exit__(self, *a):
        try:
            self.link.request(S.GEN_OFF)                 # safety rule 23: switch the generator off at the end
        finally:
            S.w16(self.link, 0x0300, [0])                # CH1 — back to the coarsest (Ch-010)

    def period(self, r):
        """Sine period in samples and a description: model — its period (1/1000 sample), device — f = CLK1·K/2048 at fs = ADC
        clock × 10. None — ADC clock not set (step r fails)."""
        if hasattr(self.link, 'set_fast_signal'):
            pm = getattr(self.ctx, 'f2_period_milli', 1000370) / 1000.0
            return pm, 'model, period %.3f samples' % pm
        tb = S.tb_get(self.link)
        clk1, kk = struct.unpack_from('<I', self.g, 1)[0], struct.unpack_from('<I', self.g, 5)[0]
        fs = tb['clk0'] * 10.0
        if not fs or not clk1 or not kk:
            r.step('ADC clock not set (TB_GET) — run --f1-step 2 first', False)
            return None
        f = clk1 * kk / 2048.0
        return fs / f, 'CLK1 %d Hz, K %d → %.0f Hz; fs %.0f Hz; %.1f samples per period' % (clk1, kk, f, fs, fs / f)

    def _frame(self):
        """Untriggered frame, corrected on the PC by the lane calibration (if applied: design thresholds — on the corrected values)."""
        setup(self.link, 64, 1000, en=0, auto_w=0)
        f = fast_frame(self.link, mode=1)
        return pc_correct(data_of(self.link, f), buscorr_of(self.link)) if f['res'] == 0 else []

    def levels(self, r):
        idx, d, down = S.CH1_START, b'', False
        for _ in range(6 if self.span_min else 4):
            S.w16(self.link, 0x0300, [idx])
            self.ranges.append(idx)
            d = self._frame()
            if not d:
                break
            pp, clip = max(d) - min(d), min(d) <= 1 or max(d) >= 254
            if self.span_min:                              # Sh4: towards span ≥ span_min without clipping; a jump into clipping — back and stop
                if clip or pp > 250:
                    nxt = idx - 1
                    down = True
                else:
                    nxt = idx + 1 if (pp < self.span_min and not down) else idx
            else:
                nxt = idx - 1 if (clip or pp > S.SINE_PP_MAX) else idx + 1 if pp < S.SINE_PP_MIN else idx
            if nxt == idx or nxt not in S.CH1_LIST:
                break
            idx = nxt
        if not d:
            r.step('untriggered frame for the level not received (CH1 indices %s)' % self.ranges, False)
            return None
        lo, hi = int(math.floor(min(d))), int(math.ceil(max(d)))
        sp, sd = lane_spread(d) if self.form == 1 else (0.0, 0.0)   # form K3 (measuring tone ~22 MHz) — a 16-sample average distorts it
        hl = int(math.ceil(sp + 6 * sd))
        lvl, hyst = (lo + hi + 1) // 2, max(1, (hi - lo) // 8, hl)
        ok = S.SINE_PP_MIN <= hi - lo <= (250 if self.span_min else S.SINE_PP_MAX) and lo > 1 and hi < 254 and hyst <= (hi - lo) // 4
        r.step('CH1 indices %s: min %d, max %d; lane zeros — spread %.1f codes, noise σ %.1f → level %d, hysteresis %d '
               '(not less than span/8 and spread + 6σ = %d; not more than span/4)' % (self.ranges, lo, hi, sp, sd, lvl, hyst, hl), ok)
        self.lo, self.hi = lo, hi
        return (lvl, hyst) if ok else None


def _need_fast(r, ctx, link):
    if not (ctx.writes and ctx.admitted):
        r.step('not applicable: %s' % ('no writes' if not ctx.writes else 'FPGA design not admitted'))
        r.ok = None
        return False
    if S.table(link)['kind'] != 2:
        r.step('not applicable: FPGA design is not FAST (0x0031 ≠ 2)')
        r.ok = None
        return False
    return True


def edge_frame(link, r, what, pre, post, lvl, hyst, esel, mode=0, tmo_ms=200):
    """Frame on an edge + Ts-10 recomputation of the place. → (f, h, matched)."""
    f = fast_frame(link, mode=mode, tmo_ms=tmo_ms)
    h = frame_checks(r, f, what, pre, post)
    if h is None:
        return f, None, False
    if h.flags & (FLAG_AUTO | FLAG_NOTRIG):
        r.step('%s: frame not on an edge (flags 0x%02X)' % (what, h.flags), False)
        return f, h, False
    idx, sure = place(data_of(link, f), pre, thr_of(link, lvl, hyst), esel)
    ok = sure and idx == h.src_idx
    r.step('%s: PC recomputation — first edge in word %d: %s (header — sample %d)%s'
           % (what, pre, 'none' if idx is None else 'sample %d' % idx, h.src_idx, '' if sure else '; UNDETERMINED'), ok)
    return f, h, ok


# ---- Ts-3: longest frame
def s_f2_depth(link, ctx):
    r = S.Result('Ts-3: longest frame')
    if not _need_fast(r, ctx, link):
        return r
    dep = struct.unpack('<H', S.r16(link, 0x0618, 2))[0]
    Lmax = dep - 32                                            # S1: M(pre + post + 1) + 32 ≤ segment length ≤ depth
    pre, post = Lmax // 2, Lmax - Lmax // 2 - 1
    with Sig(link, ctx) as sg:
        lv = sg.levels(r)
        if lv is None:
            return r.finish()
        setup(link, pre, post, seg=dep, lvl=lv[0], hyst=lv[1])
        f, h, ok = edge_frame(link, r, 'L = %d (%d samples)' % (Lmax, 16 * Lmax), pre, post, lv[0], lv[1], 0)
        r.data['max'] = dict(L=Lmax, samples=16 * Lmax, lines=f['lines'], chk=f['chk'])
        setup(link, pre, post + 1, seg=dep, lvl=lv[0], hyst=lv[1])
        e = S.refused(lambda: fast_frame(link))
        r.step('L = %d (one word more): app refusal %d (S1 limit)' % (Lmax + 1, e), e == S.E_BAD_ARG)
    return r.finish()


# ---- Ts-4: "pre" and "post" are set, the edge is at the requested place
C4_PAIRS = ((16, 1000), (64, 64), (100, 2900), (512, 7), (1000, 16), (1519, 1520), (2000, 1007))


def s_f2_prepost(link, ctx, pairs=C4_PAIRS):
    r = S.Result('Ts-4: lengths before and after the trigger')
    if not _need_fast(r, ctx, link):
        return r
    with Sig(link, ctx) as sg:
        lv = sg.levels(r)
        if lv is None:
            return r.finish()
        for pre, post in pairs:
            setup(link, pre, post, lvl=lv[0], hyst=lv[1])
            edge_frame(link, r, 'pre %d, post %d' % (pre, post), pre, post, lv[0], lv[1], 0)
    return r.finish()


# ---- Ts-12: modes 1–5
def s_f2_modes(link, ctx, pre=64, post=200):
    r = S.Result('Ts-12: arm and start modes 1–5')
    if not _need_fast(r, ctx, link):
        return r
    with Sig(link, ctx) as sg:
        lv = sg.levels(r)
        if lv is None:
            return r.finish()
        lvl, hyst = lv
        no_edge = min(255, sg.hi + 10)                            # level above the signal: no edge
        # 1 normal: on an edge; without an edge — no frame, the design is stopped by command
        for esel, nm in ((0, '↑'), (1, '↓'), (2, 'any')):
            setup(link, pre, post, lvl=lvl, hyst=hyst, esel=esel)
            edge_frame(link, r, 'mode 1, edge %s' % nm, pre, post, lvl, hyst, esel)
        setup(link, pre, post, lvl=no_edge, hyst=hyst)
        f = fast_frame(link, tmo_ms=20)
        st = S.r16(link, 0x0610, 1)[0]
        r.step('mode 1 without an edge (level %d): result %d (no frame), 0x0610 = 0x%02X (stopped, bit 4)' % (no_edge, f['res'], st),
               f['res'] == 1 and st & 0x10 and not st & 2)
        # 2 auto: without an edge — a frame when the wait expires; with an edge before the deadline — on the edge
        aw = 2000
        setup(link, pre, post, lvl=no_edge, hyst=hyst, auto_w=aw)
        f = fast_frame(link, mode=1)
        h = frame_checks(r, f, 'mode 2 without an edge, wait %d words' % aw, pre, post)
        if h:
            d = data_of(link, f)
            r.step('mode 2: flag "auto" (0x%02X), event sample 0' % h.flags, h.flags == FLAG_AUTO and h.src_idx == 0)
        setup(link, pre, post, lvl=lvl, hyst=hyst, auto_w=1000000)
        edge_frame(link, r, 'mode 2 with an edge (wait 10^6 words)', pre, post, lvl, hyst, 0, mode=1)
        setup(link, pre, post, lvl=lvl, hyst=hyst, auto_w=aw)
        f = fast_frame(link, mode=1)
        h = frame_checks(r, f, 'mode 2 with an edge, wait %d words' % aw, pre, post)
        if h:
            d = data_of(link, f)
            lo = max(0, pre - aw)
            if h.flags & FLAG_AUTO:                                # "auto": no edge in words ≥ A + pre up to the event word
                k = edges_in(d, thr_of(link, lvl, hyst), 0, lo, pre)
                r.step('mode 2, "auto" frame: edges in words %d…%d by recomputation — %s' % (lo, pre, k), k == [])
            else:
                idx, sure = place(d, pre, thr_of(link, lvl, hyst), 0)
                r.step('mode 2, frame on an edge: recomputation — sample %s (header %d)' % (idx, h.src_idx), sure and idx == h.src_idx)
        # 3 single: after the frame the design stays stopped
        setup(link, pre, post, lvl=lvl, hyst=hyst)
        f, h, _ = edge_frame(link, r, 'mode 3', pre, post, lvl, hyst, 0)
        S.r16(link, 0x0610, 1)
        st, n = S.r16(link, 0x0610, 1)[0], S.r16(link, 0x0612, 2)
        r.step('mode 3: after the frame 0x0610 = 0x%02X (ready, not writing), segments written %d, re-arm 0x0601 = %d'
               % (st, n[0] | n[1] << 8, S.r16(link, 0x0601, 1)[0]), st & 3 == 2 and (n[0] | n[1] << 8) == 1)
        # 4 untriggered: event disabled, "auto" with zero wait — frames back to back
        setup(link, pre, post, en=0, auto_w=0)
        fs = [fast_frame(link, mode=1) for _ in range(3)]
        hs = [frame_checks(r, f, 'mode 4, frame %d' % i, pre, post) for i, f in enumerate(fs)]
        if all(hs):
            r.step('mode 4: flags %s, numbers %s, timestamps grow' % ([h.flags for h in hs], [h.frame_no for h in hs]),
                   all(h.flags == FLAG_AUTO for h in hs) and all(s1ref.frame_gap(a.frame_no, b.frame_no) == 1 for a, b in zip(hs, hs[1:]))
                   and all(b.ts_word > a.ts_word for a, b in zip(hs, hs[1:])))
        # 5 by a PC command: event disabled, start 0x0438
        setup(link, pre, post, en=0)
        f = fast_frame(link, mode=2, fdel_us=100)
        h = frame_checks(r, f, 'mode 5 (manual start after 100 µs)', pre, post)
        if h:
            r.step('mode 5: flag "untriggered" (0x%02X), sample 0' % h.flags, h.flags == FLAG_NOTRIG and h.src_idx == 0)
        setup(link, pre, post, en=0)
        f = fast_frame(link, tmo_ms=20)
        r.step('no event, no "auto", no start: no frame (result %d)' % f['res'], f['res'] == 1)
    return r.finish()


# ---- F2-U: frame data check — glitch samples by the second difference within each lane (sample n — lane n mod 8)
GLITCH_J = 24                  # codes. Along a lane (step 8 samples) lane zero offsets cancel; the Sig sine (≈ 890 samples per period)
                               # gives a second difference ≤ 0.2 code, lane noise σ 1.1 → σ of the difference ≈ 2.5. Device sine frames 0xF2E3…0xF2EA
                               # (runs F2-Z…F2-R4, f2_lanes_frame, 13 frames of 48 640 samples): |difference| ≤ 21; frame 0xF2E9 with an output
                               # FIFO read fault (run F2-R) — up to 95, 4 105 samples > 24. The 0xF2E9 FIFO fault is a sample 32 earlier in bits
                               # 4…7: the error is a multiple of 16, second difference ≈ 2 × 16 = 32 > 24 even with noise. Form K3 (tone 21.9 MHz) gives up to 27 —
                               # the threshold is not valid for it (f2_place does not use it). The long-run background — by running the same check on 0xF2EA.


def lane_glitches(data, j=GLITCH_J):
    """→ (number of samples with |x[n+8] − 2x[n] + x[n−8]| > j; largest |difference|; numbers n of the first 8 such samples)."""
    import numpy as np
    y = np.frombuffer(bytes(data), dtype=np.uint8).astype(np.int16)
    if len(y) < 24:
        return 0, 0, []
    d = np.abs(y[16:] - 2 * y[8:-8] + y[:-16])
    idx = np.nonzero(d > j)[0]
    return int(len(idx)), int(d.max()), [int(i) + 8 for i in idx[:8]]


PM8_D2 = 11                    # F2-T4: ±8 outlier — |x[j+1] − 2x[j] + x[j−1]| > 11 over samples of one place (measure of f2_duty / u_lane7_lw, F2-U)
PM8_GROSS = 32                 # gross — > 32


def pm8_counts(data):
    """F2-T4: FAST frame (sample j — place j mod 8) → per place [±8 outliers, gross ones, second differences] — the F2-U measure (f2_duty,
    u_lane7_lw.py: on a sine the second difference of a place is small, a bit 3 error gives |d2| ≈ 16…24)."""
    import numpy as np
    y = np.frombuffer(bytes(data), np.uint8).astype(np.int16)
    out = []
    for k in range(8):
        v = y[k::8]
        d2 = np.abs(v[2:] - 2 * v[1:-1] + v[:-2])
        out.append([int((d2 > PM8_D2).sum()), int((d2 > PM8_GROSS).sum()), int(len(d2))])
    return out


# ---- Ts-10 in its logic part: place from the header = recomputation from raw samples, every frame
# F2-U: and the data of every frame — lane_glitches (long stream to build up margin: --f2 --only ident,f2_place --f2-place-n 10000)
def s_f2_place(link, ctx, n=1000, pre=64, post=400):
    r = S.Result('Ts-10 (logic): trigger place, %d frames' % n)
    if not _need_fast(r, ctx, link):
        return r
    bad, unsure, lost, prev = [], 0, 0, None
    g_frames, g_total, g_max, g_mod, g_first = 0, 0, 0, [0] * 32, []
    cs_frames, g_keep = [], []                    # F2-U6: frames for missing codes (the first PLACE_CODE_N) and frames with a glitch (up to 50)
    pm8 = [[0, 0, 0] for _ in range(8)]                       # F2-T4: per place — ±8 outliers, gross ones, second differences
    order = list(S.r16(link, 0x0108, 8))                       # place → lane
    with Sig(link, ctx) as sg:
        pr = sg.period(r)
        lv = sg.levels(r)
        if lv is None or pr is None:
            return r.finish()
        for i in range(n):
            esel = i % 3
            if i < 3 or esel != (i - 1) % 3:
                setup(link, pre, post, lvl=lv[0], hyst=lv[1], esel=esel)
            f = fast_frame(link)
            if f['res'] or f['chk']:
                lost += 1
                bad.append((i, 'result %d, mismatches: %s' % (f['res'], chk_text(f['chk']))))
                continue
            h = s1ref.parse_header(f['hdr'])
            if prev is not None and s1ref.frame_gap(prev, h.frame_no) != 1:
                bad.append((i, 'number %d after %d' % (h.frame_no, prev)))
            prev = h.frame_no
            dat = data_of(link, f)
            if len(cs_frames) < PLACE_CODE_N:
                cs_frames.append(dat)
            gn, gm, gp = lane_glitches(dat)
            g_max = max(g_max, gm)
            if gn:
                if len(g_keep) < 50:
                    g_keep.append(dict(i=i, frame_no=h.frame_no, n=gn, max=gm, pos=gp, data=bytes(dat).hex()))
                g_frames += 1
                g_total += gn
                for q in gp:
                    g_mod[q % 32] += 1
                if len(g_first) < 20:
                    g_first.append((i, h.frame_no, gn, gm, gp))
            for k, c in enumerate(pm8_counts(dat)):
                pm8[k] = [a + b for a, b in zip(pm8[k], c)]
            idx, sure = place(dat, pre, thr_of(link, lv[0], lv[1]), esel)
            if not sure:
                unsure += 1
                bad.append((i, 'place undetermined'))
            elif h.event_word != pre or idx != h.src_idx:
                bad.append((i, 'header: word %d sample %d; recomputation: sample %s' % (h.event_word, h.src_idx, idx)))
    r.data.update(n=n, bad=bad[:50], unsure=unsure, lost=lost, glitch_frames=g_frames, glitches=g_total, glitch_max=g_max,
                  glitch_mod32=g_mod, glitch_first=g_first)
    # F2-T4: ±8 count per lane (for comparison with the lane background, F2-U); into the result, an informational step (not a threshold)
    bus = [dict(bus=order[k], place=k, e8=pm8[k][0], gross=pm8[k][1], n=pm8[k][2],
                per1e4=round(1e4 * pm8[k][0] / pm8[k][2], 2) if pm8[k][2] else None) for k in range(8)]
    r.data['pm8'] = sorted(bus, key=lambda x: x['bus'])
    r.step('±8 per lane (|d2| > %d over samples of a place, per 1e4; gross > %d): %s' % (PM8_D2, PM8_GROSS, ', '.join(
        'lane %d: %d (%s), gross %d' % (x['bus'], x['e8'], x['per1e4'], x['gross']) for x in r.data['pm8'])), True)
    r.step('frames %d: mismatches %d, undetermined %d, frames not received %d%s'
           % (n, len(bad) - unsure - lost, unsure, lost, '' if not bad else '; first: %s' % bad[:3]), not bad)
    r.step('data (F2-U): frames with glitch samples %d, glitch samples %d (|lane second difference| > %d), largest difference %d%s'
           % (g_frames, g_total, GLITCH_J, g_max, '' if not g_first else '; first (frame, number, count, max, n): %s' % g_first[:3]),
           g_frames == 0)
    if g_keep:
        ctx.save('f2_place_glitch_frames.json', dict(order=order, frames=g_keep))
    if cs_frames:                                  # F2-U6: the F2-F measure on the same frames (shown; judged by f2_duty/experiment)
        cs = code_stats(cs_frames, pr[0], order)
        r.data.update(code_stats=cs, code_frames=len(cs_frames))
        r.step('shown (F2-U6): missing codes per lane 0…7 / error > %d codes per 10⁴ over the first %d frames: %s' % (
            E4_THR, len(cs_frames), ', '.join('l%d %d/%.1f' % (b_, len(cs[b_]['miss']), cs[b_]['e4']) for b_ in range(8))))
    return r.finish()


# ---- F2-E: mask 0x0130 ("lane one PCLK cycle earlier") by word w128 — untriggered sine frame, lanes by place
EARLY_WORD = 8                 # samples: a mask error shifts a lane by one PCLK cycle = 8 samples (mcb_word.v: ep ? r1 : r2)
FRAC_MAX = 0.1                 # F2-O: |fraction| of a place after K3 (task guideline; Ch-013 K3 — residual ≤ 1 step ≈ 0.03, spread ≤ 0.5)


def place_deltas(data, f_over_fs):
    """FAST frame samples go in time order (byte 0 of a word is the earliest; w128 = {now, old}, place k = j mod 8). For each
    place k a sine is fitted at a known frequency with time t = j (sample number in the frame) — like lanes_sine.fit_lane, δ(k) —
    deviation of the place from its own time. → list of 8 fit_lane records."""
    import numpy as np
    from mcpscope.tools.c1.scen import lanes_sine as LS
    y = np.frombuffer(bytes(data), dtype=np.uint8).astype(float)
    out = []
    for k in range(8):
        yk = y[k::8]
        # fit_lane: tt = ts·16 + 8·j + slot; ts = 0, slot = k → tt = 8·j + k = sample number in the frame
        out.append(LS.fit_lane(yk, 0, k, f_over_fs))
    return out


K3_AMP_MIN = 4.0              # F2-O3: tone of form K3 "present" — like RXCAL_K3_AMP_MIN (rxcal.h)


def place_tones(data, fe1, fe2):
    """F2-O3: form K3 in a FAST frame — for each place k both tones are fitted at once (plus harmonics 2, 3 of the measuring tone) with time t = j.
    Places are compared with place 0 for each tone separately (r1 modulo p1, r2 modulo p2), whole periods of the measuring tone — by tone 1
    (like rxcal_tone2_rel): rel — time of the place by the measuring tone (21.9 MHz on the device) — this is the sampling instant; lf = r1 − rel — how much
    tone 1 (1.12 MHz) "lags" beyond that (lane phase at low frequency, not time). → list of 8 dict(amp1, amp2, resid, rel, lf),
    rel and lf — from the median of the places."""
    import numpy as np
    from mcpscope.tools.c1.scen import lanes_sine as LS
    y = np.frombuffer(bytes(data), dtype=np.uint8).astype(float)
    p1, p2 = 1.0 / fe1, 1.0 / fe2
    fits = []
    for k in range(8):
        yk = y[k::8]
        tt = 8.0 * np.arange(len(yk)) + k
        cols = [np.ones_like(tt)]
        for f in (fe1, fe2, 2 * fe2, 3 * fe2):
            cols += [np.sin(2 * np.pi * f * tt), np.cos(2 * np.pi * f * tt)]
        A = np.column_stack(cols)
        c, *_ = np.linalg.lstsq(A, yk, rcond=None)
        resid = float(np.std(yk - A @ c))
        # y = amp·sin(w·(t + δ)) → a = amp·cos(wδ), b = amp·sin(wδ) (like lanes_sine.fit_lane)
        d1 = np.arctan2(c[2], c[1]) / (2 * np.pi * fe1)
        d2 = np.arctan2(c[4], c[3]) / (2 * np.pi * fe2)
        a2 = float(np.hypot(c[3], c[4]))
        fits.append(dict(amp1=round(float(np.hypot(c[1], c[2])), 2), amp2=round(a2, 2), resid=round(resid / a2, 3) if a2 else None,
                         d1=d1, d2=d2))
    rel, lf = [], []
    for x in fits:
        r1 = LS.wrap(x['d1'] - fits[0]['d1'], p1)
        r2 = LS.wrap(x['d2'] - fits[0]['d2'], p2)
        v = r2 + p2 * round((r1 - r2) / p2)
        rel.append(v)
        lf.append(r1 - v)
    mr, ml = sorted(rel)[3], sorted(lf)[3]
    for x, v, w in zip(fits, rel, lf):
        x['rel'], x['lf'] = v - mr, w - ml
        del x['d1'], x['d2']
    return fits


def s_f2_lanes(link, ctx, L_=None, n=None):
    """F2-O: n FAST frames (default ctx.f2_lanes_n or 8): whole PCLK cycles — checked on every frame (all 0), the fraction
    of a place — on the average over n frames (|average| ≤ FRAC_MAX; σ of a single frame on the device is 0.05–0.07 — F2-N2, the 0.1 threshold cannot
    be checked with one frame). Frame 1 — in f2_lanes_frame.hex (as before), all — in f2_lanes_frames.json.
    F2-O3: signal — form K3 (GEN_SINE 2), place measure — time by the measuring tone (21.9 MHz), whole periods — by tone 1 (place_tones).
    The former measure on the 1.12 MHz sine (phase/ω) mixed the lane phase at low frequency into the sampling time: device F2-O, lane 7 —
    +0.2 sample at 1.12 MHz with 0 at 21.9 MHz. Time of tone 1 beyond the place time (lf) — shown only."""
    import statistics as st
    r = S.Result('mask 0x0130 by word w128 (FAST sine frame)')
    if not _need_fast(r, ctx, link):
        return r
    n = n or getattr(ctx, 'f2_lanes_n', 8)
    order = list(S.r16(link, 0x0108, 8))
    mask = S.r16(link, 0x0130, 1)[0]
    dep = struct.unpack('<H', S.r16(link, 0x0618, 2))[0]
    L_ = L_ or dep - 32                                        # longest frame
    frames = []
    with Sig(link, ctx, form=2) as sg:
        if len(sg.g) < 17:
            r.step('GEN_SINE 2 (form K3): reply %d bytes, 17 needed — app without form K3' % len(sg.g), False)
            return r.finish()
        k2, k1 = struct.unpack_from('<I', sg.g, 5)[0], struct.unpack_from('<I', sg.g, 13)[0]
        if hasattr(link, 'set_fast_signal'):                   # model: tone 1 — period in 1/1000 sample (Sig), measuring tone ×K2/K1
            fe1 = 1000.0 / getattr(ctx, 'f2_period_milli', 1000370)
            fdesc = 'model, tone 1 period %.3f samples' % (1.0 / fe1)
        else:
            tb = S.tb_get(link)
            clk1 = struct.unpack_from('<I', sg.g, 1)[0]
            fs = tb['clk0'] * 10.0                             # sampling rate = ADC clock × 10
            if not fs:
                r.step('ADC clock not set (TB_GET) — run --f1-step 2 first', False)
                return r.finish()
            fe1 = clk1 * k1 / 2048.0 / fs
            fdesc = 'CLK1 %d Hz, K %d and %d → %.0f and %.0f Hz; fs %.0f Hz' % (clk1, k1, k2, clk1 * k1 / 2048.0, clk1 * k2 / 2048.0, fs)
        if not k1 or k2 <= k1:
            r.step('GEN_SINE 2: K of tone 1 %d, of the measuring tone %d — not form K3' % (k1, k2), False)
            return r.finish()
        fe = fe1 * k2 / k1
        if sg.levels(r) is None:
            return r.finish()
        for i in range(n):
            setup(link, 64, L_ - 65, seg=dep, en=0, auto_w=0)    # no event, "auto" with zero wait: frame right away
            f = fast_frame(link, mode=1)
            h = frame_checks(r, f, 'frame %d of %d, L = %d' % (i + 1, n, L_), 64, L_ - 65)
            if h is None:
                return r.finish()
            frames.append(data_of(link, f))
    ctx.save('f2_lanes_frame.hex', frames[0].hex())
    ctx.save('f2_lanes_frames.json', [d.hex() for d in frames])
    from mcpscope.tools.c1.scen import lanes_sine as LS
    rels, lfs, wholes, weak = [], [], [], set()
    for d in frames:
        fits = place_tones(d, fe1, fe)                         # reference — median of the places (one faulty place does not shift it)
        rel = [x['rel'] for x in fits]
        rels.append(rel)
        lfs.append([x['lf'] for x in fits])
        wholes.append([int(round(v / EARLY_WORD)) for v in rel])
        weak |= {k for k, x in enumerate(fits) if x['amp1'] < K3_AMP_MIN or x['amp2'] < K3_AMP_MIN or (x['resid'] or 1) > LS.RESID_MAX}
    fr = [[v - EARLY_WORD * w for v, w in zip(rel, wh)] for rel, wh in zip(rels, wholes)]
    mean = [st.fmean(c[k] for c in fr) for k in range(8)]
    sd = [st.pstdev(c[k] for c in fr) for k in range(8)]
    fmax = getattr(ctx, 'f2_frac_max', FRAC_MAX)
    lf = [st.fmean(c[k] for c in lfs) for k in range(8)]
    r.data.update(order=order, mask=mask, f_over_fs=fe, f1_over_fs=fe1, n=n, rel=[[round(v, 3) for v in x] for x in rels], whole=wholes,
                  frac=[round(v, 3) for v in mean], frac_sd=[round(v, 3) for v in sd], lf=[round(v, 3) for v in lf])
    r.step('form K3: %s; order 0x0108… %s, mask 0x0130 = 0x%02X; frames %d' % (fdesc, order, mask, n))
    r.step('places without a tone (tone amplitude < %g or residual > %g): %s' % (K3_AMP_MIN, LS.RESID_MAX, sorted(weak) or 'none'), not weak)
    r.step('δ of places 0…7 from the median, frame 1, samples: %s' % ', '.join('%d(lane %d) %+.2f' % (k, order[k], v) for k, v in enumerate(rels[0])))
    bad_w = [i + 1 for i, wh in enumerate(wholes) if any(wh)]
    r.step('whole PCLK cycles (±%d samples) per place in all frames 0 (mask 0x0130 correct)%s' % (
        EARLY_WORD, '' if not bad_w else ': NO in frames %s, frame %d: %s' % (bad_w, bad_w[0], wholes[bad_w[0] - 1])), not weak and not bad_w)
    r.step('place fraction, average over %d frames / σ of a frame: %s — all |average| ≤ %.2f samples (Ch-013 K3, after RXCAL with K3)' % (
        n, ', '.join('%d(lane %d) %+.3f/%.3f' % (k, order[k], m, d) for k, (m, d) in enumerate(zip(mean, sd))), fmax),
        not weak and not bad_w and all(abs(m) <= fmax for m in mean))
    r.step('shown (not a check): time of tone 1 beyond the place time (lane phase at low frequency), average over %d frames: %s' % (
        n, ', '.join('%d(lane %d) %+.3f' % (k, order[k], v) for k, v in enumerate(lf))))
    return r.finish()


# ---- F2-I (Ch-016, V-2): a request for a frame not yet captured waits no longer than the limit 0x0A2E/2F
LIM_MS_800 = 65536 / 50e3                                   # limit unit at the slowest rate (SCLK 50 MHz), ms


def s_f2_req(link, ctx, pre=64, post=200, lim=2):
    """The frame is captured on "auto" (event disabled), the request is written right after arming, before the frame is written. An "auto" wait shorter than
    the limit — the frame is uploaded on the waiting request; longer than the limit (the frame is captured while PE1 = 1 and the capture still waits) — the request is withdrawn,
    no frame on the bus (result 3, 0x0A26 bit 2). Then an ordinary frame — the design is back in its normal order."""
    r = S.Result('V-2: request wait limit (Ch-016)')
    if not _need_fast(r, ctx, link):
        return r
    tmo = int(lim * 1311 / 1000) + 10
    unit_words = 65536                                      # limit unit in input words (a word — one SCLK cycle)
    for aw, want in ((unit_words // 2, 0), (unit_words * (lim + 4), 3)):
        setup(link, pre, post, en=0, auto_w=aw)
        f = fast_frame(link, mode=1 | 4, tmo_ms=tmo, lim=lim)
        if want == 0:
            h = frame_checks(r, f, '"auto" wait %d words < limit %d × 65 536' % (aw, lim), pre, post)
            r.step('frame uploaded on a request that waited %d µs: flag "auto" (0x%02X), 0x0A26 = 0x%02X (bit 2 — clear)'
                   % (f['wait_us'], h.flags if h else -1, f['a26']), h is not None and h.flags == FLAG_AUTO and not f['a26'] & 4)
        else:
            st = S.r16(link, 0x0610, 1)[0]
            a26 = S.r16(link, 0x0A26, 1)[0]
            upl = struct.unpack('<H', S.r16(link, 0x0A2C, 2))[0]
            # "not uploaded" — by 0x0A2C (frames since the last arm, reset by arming); 0x0A26 bit 1 "an upload happened" — since the design
            # was loaded, arming does not clear it (as in block scope9/blk/frm_csi.v) — not usable for this check (F2-K)
            r.step('"auto" wait %d words > limit %d × 65 536: result %d (3 — request withdrawn), 0x0A26 = 0x%02X (bit 2), '
                   'uploaded since arming 0x0A2C = %d, 0x0610 = 0x%02X, output 0x0A00 = %d'
                   % (aw, lim, f['res'], a26, upl, st, S.r16(link, 0x0A00, 1)[0]),
                   f['res'] == 3 and a26 & 4 and upl == 0 and S.r16(link, 0x0A00, 1)[0] == 0)
    setup(link, pre, post, en=0, auto_w=0)
    f = fast_frame(link, mode=1)
    h = frame_checks(r, f, 'after: ordinary frame (mode 4)', pre, post)
    r.step('after: request with a ready frame, limit 1 000 (0x0A2E/2F = %d)'
           % struct.unpack('<H', S.r16(link, 0x0A2E, 2))[0], h is not None and struct.unpack('<H', S.r16(link, 0x0A2E, 2))[0] == 1000)
    for e, what in ((S.refused(lambda: fast_frame(link, mode=1 | 4 | 2, tmo_ms=tmo, lim=lim)), 'with manual start'),
                    (S.refused(lambda: fast_frame(link, mode=1 | 4, tmo_ms=tmo, lim=0)), 'limit 0'),
                    (S.refused(lambda: fast_frame(link, mode=1 | 4, tmo_ms=tmo - 1, lim=lim)), 'wait shorter than the limit')):
        r.step('request before ready %s: refusal %d' % (what, e), e == S.E_BAD_ARG)
    return r.finish()


# ---- F2-R (Ch-017): mode 6 "series of N frames" (0x0654) — re-arm after upload, upload without a request, CAPTURE receive
def wait_model(link, s):
    """Pause between requests: on the model — model time forward, on the device — PC time."""
    if hasattr(link, 'advance_us'):
        link.advance_us(int(s * 1e6))
    else:
        import time
        time.sleep(s)


def series_frame(link, r, what, pre, post, lines, lvl, hyst, esel=0):
    """One series frame: CAPTURE of source "FAST frame" (0x0A00 = 5, without a request — 0x0A2B bit 0). → (header | None, err)."""
    c = S.cap(link, 0x04, lines)
    if c['err']:
        return None, c['err']
    L_ = pre + post + 1
    b = S.mem(link, c['addr'], 16 * (L_ + 1))
    try:
        h = s1ref.parse_header(b[:16])
    except s1ref.S1Violation as e:
        r.step('%s: header not parsed on the PC: %s' % (what, e), False)
        return None, 0
    idx, sure = place(b[16:], pre, thr_of(link, lvl, hyst), esel)
    r.step('%s: number %d, flags 0x%02X, event word %d, sample %d; PC recomputation — %s'
           % (what, h.frame_no, h.flags, h.event_word, h.src_idx, idx if sure else 'UNDETERMINED'),
           h.kind == s1ref.FRAME_FAST and h.event_word == pre and sure and idx == h.src_idx and not h.flags & (FLAG_AUTO | FLAG_NOTRIG))
    return h, 0


def s_f2_series(link, ctx, n=4, pre=64, post=200):
    """Ts-mode 6 (0x0654; V-11): N frames on an edge with re-arm after upload and upload without a
    request. Expect: reading 0x0654 — the remainder (after writing N; after the k-th frame N − k or N − k − 1 — the next frame may already
    have been written), exactly N frames, numbers consecutive; after the N-th — 0x0654 = 0, 0x0610: series ready and bit 4, not writing; no frame N + 1;
    skips 0x0650 do not grow after the N-th; arm by command — remainder N again, a frame is there. F2-R3 (Ch-017): writing 0x0654 = 0
    mid-series — series without a limit (N + 2 frames, remainder 0, the series does not stop); writing N' = 2 — exactly N' frames, then the series is ready.
    At the end: "stop", 0x0601, 0x0A2B, 0x0654 = 0."""
    r = S.Result('Ts-mode 6: series of %d frames (0x0654)' % n)
    if not _need_fast(r, ctx, link):
        return r
    L_ = pre + post + 1
    lines = -(-(L_ + 1) // s1ref.WORDS_PER_LINE)
    rd16 = lambda a: struct.unpack('<H', S.r16(link, a, 2))[0]
    try:
        with Sig(link, ctx) as sg:
            lv = sg.levels(r)
            if lv is None:
                return r.finish()
            setup(link, pre, post, lvl=lv[0], hyst=lv[1])
            S.w16(link, 0x0654, struct.pack('<H', n))
            S.w16(link, 0x0601, [1])
            S.w16(link, 0x0A2B, [1])
            S.w16(link, 0x0A21, [0, 0, 0, 0, 0])
            S.w16(link, 0x0620, [0])
            r.step('0x0654 after writing N = %d: %d' % (n, rd16(0x0654)), rd16(0x0654) == n)
            S.w16(link, 0x0600, [1])
            hs, rems = [], []
            for k in range(1, n + 2):
                h, err = series_frame(link, r, 'frame %d' % k, pre, post, lines, lv[0], lv[1])
                rem, st = rd16(0x0654), S.r16(link, 0x0610, 1)[0]
                if k <= n:
                    ok = h is not None and rem in ((n - k, n - k - 1) if k < n else (0,))
                    r.step('after frame %d: 0x0654 = %d (expect %s), 0x0610 = 0x%02X'
                           % (k, rem, '%d or %d' % (n - k, n - k - 1) if k < n else '0', st), ok)
                    hs.append(h)
                    rems.append(rem)
                else:
                    r.step('no frame %d (CAPTURE: error %d); 0x0654 = %d; 0x0610 = 0x%02X (series ready, bit 4, not writing)'
                           % (k, err, rem, st), h is None and err != 0 and rem == 0 and st & 0x13 == 0x12)
            if all(hs):
                r.step('frame numbers %s — consecutive; flags %s (bit 3 on frames 2…N — events while the frame waited for upload, Ch-016)'
                       % ([h.frame_no for h in hs], ['0x%02X' % h.flags for h in hs]),
                       all(s1ref.frame_gap(a.frame_no, b.frame_no) == 1 for a, b in zip(hs, hs[1:])) and
                       all(b.ts_word > a.ts_word for a, b in zip(hs, hs[1:])))
            r.step('the remainder does not grow: %s' % rems, all(b <= a for a, b in zip(rems, rems[1:])))
            m1 = rd16(0x0650)
            wait_model(link, 0.05)
            m2 = rd16(0x0650)
            r.step('after the N-th frame skips 0x0650 do not grow: %d → %d' % (m1, m2), m1 == m2)
            S.w16(link, 0x0400, [0])                     # event disabled: the remainder is read before the first frame of the new arm
            S.w16(link, 0x0600, [1])
            r0 = rd16(0x0654)
            S.w16(link, 0x0400, [1])
            h, err = series_frame(link, r, 'after arming by command', pre, post, lines, lv[0], lv[1])
            r.step('arming by command: 0x0654 = %d (N = %d again); frame %s, flag 3 — %s'
                   % (r0, n, 'present' if h else 'absent (error %d)' % err, 'clear' if h and not h.flags & 8 else 'set'),
                   r0 == n and h is not None and not h.flags & 8)
            # F2-R3 (Ch-017): writing 0x0654 mid-series — the new N as a whole: 0 — series without a limit (more than N frames, 0x0654 = 0,
            # the series does not stop); N' ≠ 0 — remainder N', exactly N' frames, then the series is ready
            S.w16(link, 0x0654, [0, 0])
            r.step('writing 0x0654 = 0 mid-series: 0x0654 = %d' % rd16(0x0654), rd16(0x0654) == 0)
            got = 0
            for k in range(n + 2):
                h, err = series_frame(link, r, 'no limit, frame %d' % (k + 1), pre, post, lines, lv[0], lv[1])
                got += h is not None
            st = S.r16(link, 0x0610, 1)[0]
            r.step('no limit: frames %d of %d (more than N = %d), 0x0654 = %d, 0x0610 = 0x%02X (series not ready, bit 4 clear)'
                   % (got, n + 2, n, rd16(0x0654), st), got == n + 2 and rd16(0x0654) == 0 and not st & 0x10)
            n2 = 2
            S.w16(link, 0x0654, struct.pack('<H', n2))
            got = 0                                      # a frame written before N' was written (waiting for upload) is not counted in N'
            for k in range(1, n2 + 3):
                h, err = series_frame(link, r, 'N\' = %d, frame %d' % (n2, k), pre, post, lines, lv[0], lv[1])
                if h is None:
                    break
                got += 1
            st = S.r16(link, 0x0610, 1)[0]
            r.step('writing N\' = %d mid-series: frames %d (expect N\' or N\' + 1 — the frame before the write), then none; 0x0654 = %d, '
                   '0x0610 = 0x%02X (series ready, bit 4)' % (n2, got, rd16(0x0654), st),
                   got in (n2, n2 + 1) and rd16(0x0654) == 0 and st & 0x13 == 0x12)
    finally:
        S.w16(link, 0x0600, [4])
        S.w16(link, 0x0601, [0])
        S.w16(link, 0x0A2B, [0])
        S.w16(link, 0x0654, [0, 0])
    return r.finish()


# ---- F2-R (Ch-017): mode 7 "repeat hold-off" (0x0430) — average interval between events by count 0x0440 and place 0x0448
def ev_snap(link):
    """One read of 0x0440…0x044E (snapshots at 0x0440 and 0x0448 — microseconds apart) → (event count, sample of the last one)."""
    b = S.r16(link, 0x0440, 15)
    return struct.unpack_from('<I', b)[0], int.from_bytes(b[9:15], 'little')


def ev_period(link, s=0.03):
    """Average interval between events, in input words: (sample of the last₂ − ₁) / 16 / (count₂ − count₁). On the model the pause
    is 10 times shorter: the model counts events only in the last E_CAPW = 400 000 words before the read (c1model.c)."""
    if hasattr(link, 'advance_us'):
        s = s / 10
    c1, s1 = ev_snap(link)
    wait_model(link, s)
    c2, s2 = ev_snap(link)
    n = (c2 - c1) & 0xFFFFFFFF
    return ((s2 - s1) / 16.0 / n if n else None), n


def s_f2_hold(link, ctx, pre=64, post=200, k=3.5):
    """Ts-mode 7 (0x0430; V-8): generator sine, event on edge ↑. Period P0 (words) — from the
    generator frequency and the ADC clock (Sig.period), not from the event count: extra events (receive errors) spoil the count. Without hold-off
    the average event interval = P0 (±2 %, otherwise extra or lost events — a separate failure); with H = ⌊k·P0⌋ the event is the first
    edge no earlier than w + H + 1, i.e. interval ⌈(H + 1)/P0⌉·P0. F2-R3 (Ch-017): writing 0x0430 = 0 during the hold-off
    cancels it at once — with H of ~1 s (longer than the count window), after writing 0 events come every P0 again. A frame with hold-off — on an edge,
    the place from the header = recomputation. At the end: event disabled, 0x0430 = 0."""
    r = S.Result('Ts-mode 7: repeat hold-off (0x0430)')
    if not _need_fast(r, ctx, link):
        return r
    try:
        _hold_body(link, ctx, r, pre, post, k)
    finally:
        S.w16(link, 0x0400, [0])
        S.w16(link, 0x0430, [0, 0, 0, 0])
    hb = struct.unpack('<I', S.r16(link, 0x0430, 4))[0]
    r.step('at the end: 0x0430 = %d, event disabled' % hb, hb == 0)
    return r.finish()


def _hold_body(link, ctx, r, pre, post, k):
    with Sig(link, ctx) as sg:
        lv = sg.levels(r)
        if lv is None:
            return
        pr = sg.period(r)
        if pr is None:
            return
        p0 = pr[0] / 16.0
        S.w16(link, 0x0430, [0, 0, 0, 0])
        setup(link, pre, post, lvl=lv[0], hyst=lv[1])
        pm, n0 = ev_period(link)
        r.step('no hold-off: events %d, average interval %s words; generator period P0 = %.2f words (%s) — ±2 %%' % (
            n0, '%.2f' % pm if pm else '-', p0, pr[1]), pm is not None and n0 >= 100 and abs(pm - p0) <= 0.02 * p0)
        h = int(k * p0)
        want = math.ceil((h + 1) / p0) * p0
        S.w16(link, 0x0400, [0])
        S.w16(link, 0x0430, struct.pack('<I', h))
        hb = struct.unpack('<I', S.r16(link, 0x0430, 4))[0]
        S.w16(link, 0x0400, [1])
        ph, nh = ev_period(link)
        r.step('H = %d words (0x0430 reads %d): events %d, average interval %s words, expect ⌈(H + 1)/P0⌉·P0 = %.2f (±2 %%), '
               'not less than H + 1' % (h, hb, nh, '%.2f' % ph if ph else '-', want),
               hb == h and ph is not None and nh >= 20 and ph >= h + 1 and abs(ph - want) <= max(2.0, 0.02 * want))
        edge_frame(link, r, 'frame with hold-off H = %d' % h, pre, post, lv[0], lv[1], 0)
        # F2-R3: H = 1 s (longer than the ev_period count window), then writing H = 0 during the hold-off — events every P0 again
        hl = 62500000 if not hasattr(link, 'advance_us') else 300000
        S.w16(link, 0x0430, struct.pack('<I', hl))
        c1, _ = ev_snap(link); wait_model(link, 0.003); c2, _ = ev_snap(link)
        S.w16(link, 0x0430, [0, 0, 0, 0])
        pz, nz = ev_period(link)
        r.step('H = %d words (hold-off longer than the window): events in the window %d (expect ≤ 1); writing H = 0 during the hold-off — events %d, '
               'average interval %s words, expect P0 = %.2f (±2 %%)' % (hl, (c2 - c1) & 0xFFFFFFFF, nz, '%.2f' % pz if pz else '-', p0),
               ((c2 - c1) & 0xFFFFFFFF) <= 1 and pz is not None and nz >= 100 and abs(pz - p0) <= 0.02 * p0)


# ---- F2-U4: ADC clock duty cycle (0x0101: 0 = 4/4, 1 = 5/3, 2 = 3/5) — ±8 errors and SINAD per lane on a sine
DUTY_NAME = {0: '4/4', 1: '5/3', 2: '3/5'}


def duty_stats(data, f_over_fs, order):
    """FAST frame (sample n — place n mod 8) → per place: SINAD (dB, a sine of frequency f_over_fs, phase/amplitude/offset — the place's
    own), share of ±8 outliers (|x[j+1] − 2x[j] + x[j−1]| > 11 over samples of a place, per 1e4), gross ones (> 32), place time (samples, from
    the median) and SINAD of the whole frame (common sine, place offsets their own: it also includes the spread of place times)."""
    import numpy as np
    y = np.frombuffer(bytes(data), np.uint8).astype(float)
    n = np.arange(len(y))
    w = 2 * math.pi * f_over_fs
    out, deltas = [], []
    for k in range(8):
        t, v = n[k::8], y[k::8]
        A = np.column_stack([np.sin(w * t), np.cos(w * t), np.ones_like(t, dtype=float)])
        c, *_ = np.linalg.lstsq(A, v, rcond=None)
        res = v - A @ c
        amp = math.hypot(c[0], c[1])
        d2 = np.abs(v[2:] - 2 * v[1:-1] + v[:-2])
        deltas.append(math.atan2(c[1], c[0]) / w)
        out.append(dict(place=k, bus=order[k], sinad=round(20 * math.log10(amp / math.sqrt(2) / max(res.std(), 1e-9)), 2),
                        e8=round(1e4 * float((d2 > 11).sum()) / max(len(d2), 1), 2), gross=int((d2 > 32).sum()), amp=round(amp, 1)))
    per = 1.0 / f_over_fs
    med = sorted(deltas)[4]
    for o, dl in zip(out, deltas):
        o['dt'] = round(((dl - med + per / 2) % per) - per / 2, 3)
    cols = [np.sin(w * n), np.cos(w * n)] + [(n % 8 == k).astype(float) for k in range(8)]
    A = np.column_stack(cols)
    c, *_ = np.linalg.lstsq(A, y, rcond=None)
    amp = math.hypot(c[0], c[1])
    sinad_all = 20 * math.log10(amp / math.sqrt(2) / max((y - A @ c).std(), 1e-9))
    return out, round(sinad_all, 2)


def s_f2_duty(link, ctx, duties=(2, 0, 1, 2), n=4, rate=None):
    """F2-U4: for each duty cycle from the list — 0x0101 ← d (read back), n sine frames (GEN_SINE 1, V/div — once, at the
    previous duty cycle), per lane SINAD, ±8 outliers, gross ones, place time. At the end (and on refusal, link loss) 0x0101 — the previous value.
    The calibration is not touched: lane clocks, 0x0102, data delays — as TB_SET set them (calibration section). Frames — f2_duty_<i>.json.
    rate — clock, kSa/s (800000/850000/950000/1000000), set by TB_SET as in lane_window (with the calibration of this rate); None — do not change."""
    r = S.Result('ADC clock duty cycle: SINAD and ±8 per lane')
    if not _need_fast(r, ctx, link):
        return r
    if not duties or any(d not in DUTY_NAME for d in duties):
        r.step('duty cycle list %r: only 0, 1, 2 are allowed (0x0101)' % (duties,), False)
        return r.finish()
    if rate is not None:
        if rate not in (800000, 850000, 950000, 1000000):
            r.step('clock %s kSa/s: allowed 800000, 850000, 950000, 1000000' % rate, False)
            return r.finish()
        if not S.tb_try(link, r, rate):
            return r.finish()
    old = S.r16(link, 0x0101, 1)[0]
    order = list(S.r16(link, 0x0108, 8))
    dep = struct.unpack('<H', S.r16(link, 0x0618, 2))[0]
    L_ = dep - 32
    res = []
    try:
        with Sig(link, ctx, form=1, span_min=SPAN_MIN) as sg:
            pr = sg.period(r)
            if pr is None:
                return r.finish()
            per, pdesc = pr
            if sg.levels(r) is None:
                return r.finish()
            r.step('sine: %s; previous duty cycle 0x0101 = %d (%s); place order %s; frames per duty cycle %d, L = %d words of 16 samples (%d samples per frame, %d per lane)' % (
                pdesc, old, DUTY_NAME.get(old & 3, '?'), order, n, L_, 16 * L_, 2 * L_))
            for i, d in enumerate(duties):
                S.w16(link, 0x0101, [d])
                back = S.r16(link, 0x0101, 1)[0]
                if back != d:
                    r.step('0x0101 ← %d: read %d' % (d, back), False)
                    break
                od = list(S.r16(link, 0x0108, 8))              # the place order follows 0x0101/0x0102 (mcb_word, K1-G) — read again
                frames = []
                for j in range(n):
                    setup(link, 64, L_ - 65, seg=dep, en=0, auto_w=0)
                    f = fast_frame(link, mode=1)
                    if frame_checks(r, f, 'duty cycle %s, frame %d' % (DUTY_NAME[d], j + 1), 64, L_ - 65) is None:
                        break
                    frames.append(data_of(link, f))
                ctx.save('f2_duty_%d.json' % i, dict(duty=d, period=per, order=od, frames=[x.hex() for x in frames]))
                if len(frames) < n:
                    break
                st = [duty_stats(x, 1.0 / per, od) for x in frames]
                pl = [dict(place=k, bus=od[k], sinad=round(sum(s[0][k]['sinad'] for s in st) / n, 2),
                           e8=round(sum(s[0][k]['e8'] for s in st) / n, 2), gross=sum(s[0][k]['gross'] for s in st),
                           dt=round(sum(s[0][k]['dt'] for s in st) / n, 3)) for k in range(8)]
                sa = round(sum(s[1] for s in st) / n, 2)
                cs = code_stats(frames, per, od)                 # F2-U6: missing codes per lane
                for p_ in pl:
                    p_.update(miss=len(cs[p_['bus']]['miss']), miss_codes=cs[p_['bus']]['miss'], e4=cs[p_['bus']]['e4'])
                res.append(dict(duty=d, name=DUTY_NAME[d], order=od, places=pl, sinad_all=sa))
                r.step('%s: missing codes per lane 0…7 (< %g of expected) / error > %d codes per 10⁴: %s' % (
                    DUTY_NAME[d], MISS_RATIO, E4_THR, ', '.join('l%d %d/%.1f' % (b_, len(cs[b_]['miss']), cs[b_]['e4']) for b_ in range(8))))
                ok_, txt_ = acceptance(cs)
                r.step('%s: data acceptance (Sh4): %s' % (DUTY_NAME[d], txt_), ok_)
                r.step('%s (place order %s): frame SINAD %.2f dB; per lane SINAD / ±8 per 1e4 / gross / place time: %s' % (
                    DUTY_NAME[d], od, sa, '; '.join('l%d %.1f/%.1f/%d/%+.3f' % (p['bus'], p['sinad'], p['e8'], p['gross'], p['dt']) for p in pl)))
    finally:
        S.w16(link, 0x0101, [old])
        now = S.r16(link, 0x0101, 1)[0]
        r.step('0x0101 restored: %d (read %d)' % (old, now), now == old)
    r.data.update(duty=res)
    return r.finish()



# ---- F2-U6: missing ADC codes per lane (sine histogram method, IEEE 1241; see `tools/f2/fa/dnl.py`)
PLACE_CODE_N = 128        # f2_place: frames for missing codes (128 × 464 words ≈ 119 000 samples per lane)
MISS_RATIO = 0.1          # a code is "missing": hits < 10 % of the expected by the sine fit
MISS_EDGE = 4             # codes at the span edges (4 on each side) are not judged: the expected count is small there and depends on the fit
E4_THR = 4                # a sample with an error > 4 codes from the fit (per 10⁴)
WRONG_T = 134 / 16        # Sh4: a wrong sample — farther than T = 8.375 codes from the fit (like rxcal.h RXCAL_WRONG_T16)
SPAN_MIN = 200            # Sh4: full-scale signal — fit span ≥ 200 codes
CODE_SIGMA = 0.9          # code noise for the expected histogram, codes (like dnl.py F2-F)


def _fit_robust(x, n, per):
    import numpy as np
    w = 2 * math.pi / per
    A = np.column_stack([np.sin(w * n), np.cos(w * n), np.ones(len(n))])
    c = np.linalg.lstsq(A, x, rcond=None)[0]
    m = np.abs(x - A @ c) < 4
    if m.sum() > 3:
        c = np.linalg.lstsq(A[m], x[m], rcond=None)[0]
    return A @ c


def code_stats(frames, period, order):
    """FAST frames (bytes; place k = samples k mod 8, lane order[k]) and the sine period in samples → per lane 0…7: missing codes
    (list), weak ones (< 0.5 of expected), share of samples with an error > 4 codes per 10⁴. The sine is fitted per place in each frame (robustly:
    a second pass without samples farther than 4 codes); the expected histogram — the fit blurred by noise σ 0.9 code (no random numbers: the same
    convolution as dnl.py, on average). The same method as F2-F (cross-checked on run F2-U5: the same lists)."""
    import numpy as np
    xs, ys = {}, {}
    for f in frames:
        a = np.frombuffer(bytes(f), np.uint8).astype(float)
        n = np.arange(len(a))
        for k in range(8):
            b = order[k]
            xs.setdefault(b, []).append(a[k::8])
            ys.setdefault(b, []).append(_fit_robust(a[k::8], n[k::8], period))
    g = np.arange(-4, 5)
    ker = np.exp(-0.5 * (g / CODE_SIGMA) ** 2)
    ker /= ker.sum()
    out = {}
    for b in sorted(xs):
        x, y = np.concatenate(xs[b]), np.concatenate(ys[b])
        lo, hi = int(np.rint(y.min())) + MISS_EDGE, int(np.rint(y.max())) - MISS_EDGE
        h = np.bincount(x.astype(int), minlength=256).astype(float)
        he = np.convolve(np.bincount(np.clip(np.rint(y), 0, 255).astype(int), minlength=256).astype(float), ker, mode='same')
        c = np.arange(max(lo, 0), min(hi, 255) + 1)
        r = h[c] / np.maximum(he[c], 1e-9)
        out[b] = dict(miss=[int(v) for v in c[r < MISS_RATIO]], weak=int((r < 0.5).sum()),
                      e4=round(1e4 * float((np.abs(x - y) > E4_THR).mean()), 1),
                      wrong=int((np.abs(x - y) > WRONG_T).sum()), n=int(len(x)), span=int(np.rint(y.max()) - np.rint(y.min())),
                      codes=[int(np.rint(y.min())), int(np.rint(y.max()))])
    return out


def acceptance(cs):
    """Sh4, P8: data acceptance result from code_stats — "passed" names the measure. A lane is good ⇔ wrong samples 0 (|x − sine| > T),
    missing codes 0, span ≥ SPAN_MIN. → (ok, text: what was measured, over what share of the scale, what was not measured)."""
    bad = [b for b in sorted(cs) if cs[b]['wrong'] or cs[b]['miss'] or cs[b]['span'] < SPAN_MIN]
    spans = ['l%d %d…%d' % (b, cs[b]['codes'][0], cs[b]['codes'][1]) for b in sorted(cs)]
    txt = ('measured: wrong samples (> %.3f codes from the sine) %s, missing codes %s (threshold < %g of expected, excluding %d codes at the edges), over %d samples per lane; '
           'fit codes per lane: %s; not measured: codes outside the span, noise, frame-to-frame spread; %s'
           % (WRONG_T, '/'.join(str(cs[b]['wrong']) for b in sorted(cs)), '/'.join(str(len(cs[b]['miss'])) for b in sorted(cs)), MISS_RATIO,
              MISS_EDGE, min(cs[b]['n'] for b in cs), ', '.join(spans),
              'FAILED: lanes %s (wrong / holes / span < %d)' % (bad, SPAN_MIN) if bad else 'all lanes: data good over the whole span'))
    return not bad, txt


# ---- F2-U6: experiments E1/E2 (F2-F) — shift of all lane clocks equally (0x0104) with data compensation (0x0103), 0x0102
SHIFT_MAX = 64            # |shift| of clocks, IODELAY taps
STEP_CHUNK = 16           # steps in one port write (like the app: in chunks ≤ 16, then queue 0x0106 is empty)


def _goto(link, port, base_reg, target):
    """Lines 0…7 of port 0x0103 (data) or 0x0104 (lane clocks, bit 3 = 0) — in steps towards target[l]; → True if the readback = target."""
    cur = [v & 0x7F for v in S.r16(link, base_reg, 8)]
    for ln in range(8):
        k = target[ln] - cur[ln]
        byte = (0x80 if k > 0 else 0) | ln
        k = abs(k)
        while k:
            m = min(k, STEP_CHUNK)
            S.w16(link, port, [byte] * m)
            for _ in range(1000):
                if not S.r16(link, 0x0106, 1)[0] & 1:
                    break
            else:
                return False
            k -= m
    return [v & 0x7F for v in S.r16(link, base_reg, 8)] == list(target)


def s_f2_clkshift(link, ctx, shifts=(0, -60, -30, 30, 0), combos=((2, 0), (0, 0), (2, 1)), n=8, rate=None, comp=-1):
    """F2-U6, experiments E1/E2 (F2-F G1/G2). For each shift s: clocks of all 8 lanes s taps from the initial ones (0x0104, read 0x0118+n),
    data delays — by comp·s (0x0103, read 0x0110+n: −1 — opposite, the receive window stays in place: clock later by s → ADC output later →
    data earlier by s; same in model K4), for each pair (0x0101, 0x0102) from combos — n sine frames (GEN_SINE 1): per lane missing
    codes, error > 4, SINAD, ±8 and gross ones (> 32 — the receive window has moved, do not count the point). A shift at which any line would leave 0…127 is
    skipped without writing. At the end (and on refusal, link loss, exception) — the initial 0x0101, 0x0102, clocks and data delays, readback.
    Frames — f2_shift_<shift>_<duty>_<rot>.json."""
    r = S.Result('E1/E2: lane clock shift and 0x0102 — missing codes per lane')
    if not _need_fast(r, ctx, link):
        return r
    if (not shifts or any(not isinstance(v, int) or abs(v) > SHIFT_MAX for v in shifts) or comp not in (-1, 0, 1) or not combos or
            any(d not in (0, 2) or rot not in range(8) for d, rot in combos) or not 1 <= n <= 16):
        r.step('parameters: shifts |s| ≤ %d, comp −1/0/1, duty cycle 0 or 2 (5/3 — no), 0x0102 0…7, frames 1…16: %r %r %r %r — '
               'nothing written' % (SHIFT_MAX, shifts, combos, comp, n), False)
        return r.finish()
    if rate is not None:
        if rate not in (800000, 850000, 950000, 1000000):
            r.step('clock %s kSa/s: allowed 800000, 850000, 950000, 1000000' % rate, False)
            return r.finish()
        if not S.tb_try(link, r, rate):
            return r.finish()
    duty0, rot0 = S.r16(link, 0x0101, 1)[0], S.r16(link, 0x0102, 1)[0]
    c0 = [v & 0x7F for v in S.r16(link, 0x0118, 8)]
    d0 = [v & 0x7F for v in S.r16(link, 0x0110, 8)]
    dep = struct.unpack('<H', S.r16(link, 0x0618, 2))[0]
    L_ = dep - 32
    r.step('initial: 0x0101 = %d, 0x0102 = %d, lane clocks %s, data delays %s; shifts %s, data compensation %+d·s, pairs %s, frames %d' % (
        duty0, rot0, c0, d0, list(shifts), comp, list(combos), n))
    res = []
    try:
        with Sig(link, ctx, form=1) as sg:
            pr = sg.period(r)
            if pr is None or sg.levels(r) is None:
                return r.finish()
            per = pr[0]
            for s_ in shifts:
                ct, dt = [c + s_ for c in c0], [d + comp * s_ for d in d0]
                if min(ct + dt) < 0 or max(ct + dt) > 127:
                    r.step('shift %+d: a line would leave 0…127 (clocks %s, data %s) — skipped, nothing written' % (s_, ct, dt))
                    res.append(dict(shift=s_, skipped=True))
                    continue
                if not (_goto(link, 0x0104, 0x0118, ct) and _goto(link, 0x0103, 0x0110, dt)):
                    r.step('shift %+d: clocks/data did not arrive (read 0x0118/0x0110: %s / %s)' % (
                        s_, list(S.r16(link, 0x0118, 8)), list(S.r16(link, 0x0110, 8))), False)
                    break
                for d, rot in combos:
                    S.w16(link, 0x0101, [d])
                    S.w16(link, 0x0102, [rot])
                    if S.r16(link, 0x0101, 1)[0] != d or S.r16(link, 0x0102, 1)[0] != rot:
                        r.step('0x0101 ← %d, 0x0102 ← %d: readback differs' % (d, rot), False)
                        raise StopIteration
                    od = list(S.r16(link, 0x0108, 8))
                    frames = []
                    for j in range(n):
                        setup(link, 64, L_ - 65, seg=dep, en=0, auto_w=0)
                        f = fast_frame(link, mode=1)
                        if frame_checks(r, f, 'shift %+d, %s, 0x0102 = %d, frame %d' % (s_, DUTY_NAME[d], rot, j + 1), 64, L_ - 65) is None:
                            raise StopIteration
                        frames.append(data_of(link, f))
                    ctx.save('f2_shift_%+d_%d_%d.json' % (s_, d, rot), dict(shift=s_, duty=d, rot=rot, clk=ct, dat=dt, period=per, order=od,
                                                                         frames=[x.hex() for x in frames]))
                    cs = code_stats(frames, per, od)
                    st = [duty_stats(x, 1.0 / per, od) for x in frames]
                    bus = {}
                    for k in range(8):
                        b_ = od[k]
                        bus[b_] = dict(miss=len(cs[b_]['miss']), miss_codes=cs[b_]['miss'], e4=cs[b_]['e4'],
                                       sinad=round(sum(x[0][k]['sinad'] for x in st) / n, 2), e8=round(sum(x[0][k]['e8'] for x in st) / n, 2),
                                       gross=sum(x[0][k]['gross'] for x in st))
                    res.append(dict(shift=s_, duty=d, rot=rot, order=od, bus=bus))
                    r.step('shift %+d, %s, 0x0102 = %d: missing / > 4 per 10⁴ / SINAD / gross per lane: %s' % (
                        s_, DUTY_NAME[d], rot, '; '.join('l%d %d/%.0f/%.1f/%d' % (b_, bus[b_]['miss'], bus[b_]['e4'], bus[b_]['sinad'], bus[b_]['gross'])
                                                      for b_ in range(8))))
    except StopIteration:
        pass
    finally:
        ok, why = True, []
        try:
            S.w16(link, 0x0101, [duty0])
            S.w16(link, 0x0102, [rot0])
            if not _goto(link, 0x0104, 0x0118, c0):
                ok, why = False, why + ['clocks']
            if not _goto(link, 0x0103, 0x0110, d0):
                ok, why = False, why + ['data']
            if S.r16(link, 0x0101, 1)[0] != duty0 or S.r16(link, 0x0102, 1)[0] != rot0:
                ok, why = False, why + ['0x0101/0x0102']
        except Exception as e:                     # noqa: BLE001 — link lost: say what was not restored
            ok, why = False, why + ['link lost: %s' % e]
        r.step('restore: 0x0101 = %d, 0x0102 = %d, clocks %s, data %s%s' % (duty0, rot0, c0, d0, '' if ok else ' — NOT restored: %s' % ', '.join(why)), ok)
    r.data.update(points=res, base=dict(duty=duty0, rot=rot0, clk=c0, dat=d0))
    return r.finish()

F2_ORDER = ('f2_depth', 'f2_prepost', 'f2_modes', 'f2_place', 'f2_req', 'f2_series', 'f2_hold')
S.ALL.update(f2_depth=s_f2_depth, f2_prepost=s_f2_prepost, f2_modes=s_f2_modes, f2_place=s_f2_place, f2_lanes=s_f2_lanes,
             f2_req=s_f2_req, f2_series=s_f2_series, f2_hold=s_f2_hold, f2_duty=s_f2_duty, f2_clkshift=s_f2_clkshift)

__all__ = ['fast_frame', 'setup', 'place', 'place_deltas', 'F2_ORDER', 'L']
