#!/usr/bin/env python3
"""Reference model of the FAST private part, stage F2-A (trigger, trigger modes 1–3, frame on the bus, comparator of the "edge" kind, header) and run of the tb_fast.v bench.

The reference computes sample by sample, sequentially, without the FPGA pipeline structure — like patch/fpga/scope9/blk/ref_blk.py:
Schmitt comparator, edge ↑ / ↓ / any, the first edge in a word; frame — input words
[x − pre, x + post]; event — the first word x ≥ A + pre with an edge; "auto" — word A + pre + wait, if up to it
inclusive there was no edge (trigger mode 2); header — mcpscope/tools/c1/ref/s1ref.py (the C1 reference, import only);
frame on the bus — header, data words, padding with zero words to a whole line and to 0x0A02/03 lines.
Design constants that the reference takes as a definition (checked by the frames matching bit for bit):
  ARM_LAT = 3 — the first written word A = word number in the 0x0600 write cycle + 3;
  TLAT = 6   — the trigger record about word n reaches the frame memory when the word count is n + 6 (fst_trig.v);
  event count 0x0440: words n ≤ (word number in the read cycle) − 6, the event is enabled from word (number of the 0x0400 write) − 2
  (word number in the read cycle — from the bench log, the cycle after the strobe; the private part takes the snapshot one more cycle later);
  FLAT = −3  — manual trigger (F2-B): a 0x0438 write with number W in the log -> the trigger waits from word W − 3 and fires on the first
               word without its own event (the event takes priority — trig_blk.v:113); counted in 0x0440 and 0x0448;
  RLAT = 2   — re-arm 0x0601 bit 0 (F2-B): the upload has finished (line F of the log, word number F) -> A = F + 2.
F2-I (Ch-016):
  V-1 — with re-arm enabled, an event (own edge or manual trigger) in word k that comes while the written segment waits for
        upload is missed: x + post < k < A of the next arm (re-arm after upload) or k ≤ ("stop" cycle) − 4;
        0x0601 bit 0 takes effect from the write cycle + 2 (the record about word k arrives in cycle k + 6). 0x0650 — the number of such events since
        the last arm BY COMMAND (snapshot on reading 0x0650: words ≤ read cycle − 6, as 0x0440), up to 0xFFFF; flag 3 of
        the next written frame — there was at least one miss after the previous frame (or arm by command).
  V-2 — request 0x0A20 bit 0 written in cycle t waits up to cycle t + 2 + limit × 65 536 inclusive (limit 0x0A2E/2F,
        1 000 after load); if the upload has not started, the request is dropped, 0x0A26 bit 2. The reference estimates the upload start to within
        tens of cycles: a case closer than GUARD cycles to the limit is an error in the case schedule.
F2-R (2026-12-04, Ch-017):
  mode 7 — repeat hold-off H (0x0430…0x0433, input words): H = 0 — off; otherwise after an event in word w the next
        event (own edge or manual trigger) — not before word w + max(H + 1, 12); an edge during the hold-off is not an
        event; a manual trigger waits for the end of the hold-off and a word without its own event. Events — one chain in word order.
  mode 6 — 0x0654/55: write — N and the remainder; arm by command: remainder = N; each written frame — remainder − 1 (with N ≠ 0);
        after the N-th: "series ready" and bit 4 of 0x0610, no re-arm after upload, no miss window. V-12 (after "stop"
        no re-arm) and V-13 (upload of a part of the frame — series uploaded, re-arm) — cases rearm_stop, rearm_part.

F2-T (Ch-019): FAST comparator — per-position thresholds 0x0460 + 2s (s = 0…7 "above" of position s, 8…15 "below" of position s − 8;
        +0 threshold, +1 bit 0 — "256"): sample i of a row (position i mod 8) is "above" at x ≥ thi and not "256", "below" at "256" for tlo or
        x < tlo; after load thi = 256, tlo = 0. The comparator does not read 0x0414/0x0416: setup() writes the thresholds as the app does
        (`thr_regs` = lanecal_thr: c(x) = 128 + (x − 128)·g/16384 + o/256 ≥ level; without correction T = level, lo).
        The thresholds are written before the event is enabled: the reference takes the last written ones for all words.
  python3 ref_blk.py                 # all cases: vectors, iverilog simulation in the run folder (≤ 4 runs: F2_JOBS), comparison
  python3 ref_blk.py edge_r full     # selected ones
  python3 ref_blk.py --check DIR     # only comparison of already captured out.txt / bus.txt in DIR/<case>/
"""
import math
import os
import random
import shlex
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'mcpscope', 'tools', 'c1', 'ref'))
import s1ref  # noqa: E402  (C1 reference: header, FAST frame)

ARM_LAT, TLAT = 3, 6
GUARD = 64                             # V-2: upload start or read not closer than this many cycles to the request limit
FLAT, RLAT = -3, 2
THR_W = 2 * 32                         # F2-T: 32 writes of position thresholds in setup() — 2 bench log words each
F_TIE = 143 + THR_W - ARM_LAT + 300 + 2 + FLAT   # trigger word of force_tie: 0x0600 in word 140 + THR_W (as one_frame: T 50), T 300, 0x0438
A_ONE = 143 + THR_W                    # A of the one_frame cases: 0x0600 write in word 140 + THR_W (bench log) + ARM_LAT
DEPTH = 3072
LINE_W = s1ref.WORDS_PER_LINE          # 384
OSS = os.path.expanduser(os.environ.get('IV', '~/opt/fpga/oss-cad-suite/bin'))
# Move-B (2026-12-09): the default run folder is under ~/dpos-data/scratch/fpga/mcpscope-f2a (previously /tmp + a copy on a separate build machine)
WORK = os.path.join(os.path.expanduser(os.environ.get('DPOS_DATA', '~/dpos-data')), 'scratch/fpga/mcpscope-f2a')
M40 = (1 << 40) - 1
M48 = (1 << 48) - 1


# ---------------------------------------------------------------- signals (samples 0…255, 16 per input word)
def sig_sine(n, period, amp=100, mid=128, noise=2, seed=1):
    rnd = random.Random(seed)
    return [max(0, min(255, int(round(mid + amp * math.sin(2 * math.pi * i / period) + rnd.gauss(0, noise))))) for i in range(n)]


def sig_flat(n, mid=120, noise=3, seed=5):
    rnd = random.Random(seed)
    return [max(0, min(255, int(round(mid + rnd.gauss(0, noise))))) for _ in range(n)]


def sig_pulses(n, seed=2, lo=40, hi=210, noise=2, wmin=3, wmax=120, gmin=200, gmax=5000):
    rnd = random.Random(seed)
    out = []
    while len(out) < n:
        rise = rnd.randint(1, 6)
        out += [lo + (hi - lo) * (k + 1) / rise for k in range(rise)]
        out += [hi] * rnd.randint(wmin, wmax)
        fall = rnd.randint(1, 6)
        out += [hi - (hi - lo) * (k + 1) / fall for k in range(fall)]
        out += [lo] * rnd.randint(gmin, gmax)
    return [max(0, min(255, int(round(v + rnd.gauss(0, noise))))) for v in out[:n]]


def sig_step(n, at, lo=40, hi=200, width=40):
    """Flat level lo, pulses hi from samples at (a number or a list) of width width."""
    ats = at if isinstance(at, (list, tuple)) else [at]
    return [hi if any(a <= i < a + width for a in ats) else lo for i in range(n)]


def to_words(samples):
    return [bytes(samples[16 * w:16 * w + 16]) for w in range(len(samples) // 16)]


# ---------------------------------------------------------------- trigger
def schmitt(x, th):
    """F2-T: th — 16 thresholds (9 bits, 256 — "never"): [p] "above" of position p, [8 + p] "below"; position of sample i — i mod 8."""
    s, st = 0, []
    for i, v in enumerate(x):
        p = i & 7
        if th[p] < 256 and v >= th[p]:
            s = 1
        elif th[8 + p] >= 256 or v < th[8 + p]:
            s = 0
        st.append(s)
    return st


def edge_words(words, th, esel):
    """-> {word number (index in words): sample number of the first edge}."""
    x = [b for w in words for b in w]
    st = schmitt(x, th)
    res, p = {}, 0
    for i, s in enumerate(st):
        r, f = s & (1 - p), (1 - s) & p
        p = s
        e = r if esel == 0 else f if esel == 1 else (r | f)
        if e and i // 16 not in res:
            res[i // 16] = i % 16
    return res


def thr_one(L, o8, g14):
    """lanecal_thr (lanecal_calc.c) of one threshold: min{x : (x − 128)·g + 64·o ≥ (L − 128)·16384}, 256 — no such x."""
    for x in range(256):
        if (x - 128) * g14 + 64 * o8 >= (L - 128) * 16384:
            return x
    return 256


def thr_regs(lvl, hyst, coef=None):
    """16 position thresholds by level, hysteresis and position correction [(o8, g14)] × 8 (None — no correction: T = level, lo)."""
    coef = coef or [(0, 16384)] * 8
    lo = lvl - hyst if lvl > hyst else 0
    return [thr_one(lvl, *coef[p]) for p in range(8)] + [thr_one(lo, *coef[p]) for p in range(8)]


def thr_cmd(th):
    c = []
    for k, t in enumerate(th):
        c += ['W %04x %02x' % (0x0460 + 2 * k, t & 0xFF), 'W %04x %02x' % (0x0461 + 2 * k, t >> 8)]
    return c


# ---------------------------------------------------------------- design model from the bench log
class Model:
    def __init__(self, words, wbase):
        self.words, self.B = words, wbase
        self.reg = {}                       # last written value
        self.en_from = None                 # index of the word from which the event is enabled (0x0400 bit 0 write)
        self.fcount = 0                     # number of the next written segment (since load)
        self.row = None                     # table row of the written segment
        self.arm = None                     # (A, frame or None) of the current arm
        self.stopped = False
        self.segs = 0
        self.upl = 0
        self.req = False
        self.pe1 = 0
        self.unl = False
        self.cur = None                     # upload in progress: (start — word number, frame, length in cycles)
        self.last_up = None                 # (data words sent, padding words) of the last started upload
        self.was = False
        self.frames = []                    # expected bus frames in order: ['full'|'part', bytes]
        self._edges = None
        self.filling = False
        self.row_pending = None
        self.stop_w = 1 << 60               # word of the "stop" command (an event after it is not counted)
        self.st_done = False                # 0x0610 bit 1: series ready (cleared by arm and "stop")
        self.freq = []                      # manual trigger writes: word from which the trigger waits (write cycle − B + FLAT)
        self._chain = None
        self.hw = []                        # F2-R2: writes of 0x0430…0x0433: (write word t − B, H after the write)
        # F2-R, mode 6
        self.nrem = 0                       # 0x0654/55 read: series remainder
        self.ncnt = False                   # series count is running (N ≠ 0 at arm by command)
        self.cstop = False                  # stopped by the counter
        self._lfo = 0
        # F2-I, V-1
        self.miss = 0                       # 0x0650: events missed since the last arm by command
        self.mf = False                     # there was a miss after the previous written frame
        self.mlo = None                     # miss window open: the first word after the frame
        self.rearm_w = []                   # writes of 0x0601: (write cycle, value)
        # F2-I, V-2
        self.req_exp = None                 # the last cycle in which the request can still start an upload
        self.rov = False                    # 0x0A26 bit 2
        self.pe1_t = 0
        self.rows = []                      # written frames: (row, flag 3)

    def r(self, a, n=1):
        dflt = {0x0A2E: 1000 & 0xFF, 0x0A2F: 1000 >> 8}         # request limit after load (F2-I)
        dflt.update({0x0461 + 2 * k: 1 for k in range(8)})      # F2-T: "above" — 256 after load
        return sum(self.reg.get(a + i, dflt.get(a + i, 0)) << (8 * i) for i in range(n))

    def trig_ok(self):
        return self.r(0x0410) == 0 and (self.r(0x0400) >> 4) & 3 == 0 and not (self.r(0x0411) >> 5) & 1

    def edges(self):
        key = (tuple(self.r(0x0460 + 2 * k) | (self.r(0x0461 + 2 * k) & 1) << 8 for k in range(16)), (self.r(0x0411) >> 1) & 3)
        if self._edges is None or self._edges[0] != key:
            self._edges = (key, edge_words(self.words, *key))
        return self._edges[1]

    def ev_on(self, w):
        return self.en_from is not None and w >= self.en_from and self.trig_ok()

    def gap(self, e=None):
        """F2-R, mode 7: after an event in word e the next one — not before e + gap (H = 0 — the next word). F2-R2: H — from
        the last write of 0x0430…33 with write word − 2 ≤ e (hold -> hon/gm1 — two cycles after the write cycle + 1)."""
        h = 0
        if e is None:
            h = self.r(0x0430, 4)
        else:
            for tw, v in self.hw:
                if tw - 2 <= e:
                    h = v
        return max(h + 1, 12) if h else 1

    def hold_end(self, e, nok):
        """F2-R2: a write of 0x0430…33 clears the hold-off from write word − 3 (whq takes priority over loading the hold-off in the same cycle)."""
        for tw, _ in self.hw:
            r = tw - 3
            if r > e:
                nok = min(nok, r)
        return nok

    def chain(self):
        """Events (own edges and manual triggers) in word order with hold-off: [(word, sample number, manual)].
        An own edge is an event if the word is not in hold-off; a trigger waits from its word until the first word outside the hold-off without its own
        edge (own edge takes priority — trig_blk.v:113); trigger writes that arrive while the trigger waits merge with it (one flag)."""
        ed = self.edges()
        key = (self._edges[0], self.en_from, self.trig_ok(), tuple(self.hw), tuple(self.freq))
        if self._chain is not None and self._chain[0] == key:
            return self._chain[1]
        own = sorted(k for k in ed if self.ev_on(k))
        ownset = set(own)
        fq = sorted(self.freq)
        res, nok, i, j, fp = [], -(1 << 60), 0, 0, None
        horizon = len(self.words) + 16
        while True:
            while i < len(own) and own[i] < nok:
                i += 1
            if fp is None and j < len(fq):
                fp = fq[j]
                j += 1
            o = own[i] if i < len(own) else None
            f = None
            if fp is not None:
                f = max(fp, nok)
                while f in ownset:
                    f += 1
            if o is None and f is None:
                break
            if f is None or (o is not None and o < f):
                e = (o, ed[o], 0)
                i += 1
            else:
                e = (f, 0, 1)
                fp = None
                while j < len(fq) and fq[j] <= f:
                    j += 1
            if e[0] > horizon:
                break
            res.append(e)
            nok = self.hold_end(e[0], e[0] + self.gap(e[0]))
        self._chain = (key, res)
        return res

    @property
    def fired(self):
        return [k for k, _, fo in self.chain() if fo]

    def frame_at(self, A):
        """Frame of the arm with first word A: the first event x ≥ A + pre, or "auto" (A + pre + wait) if earlier than the event."""
        pre, post, seg, auto_w = self.r(0x0606, 2), self.r(0x0608, 2), self.r(0x0604, 2), self.r(0x060C, 4)
        auto_on = (self.r(0x0600) >> 1) & 1
        w, aw = A + pre, A + pre + auto_w
        cand = [e for e in self.chain() if e[0] >= w]
        x, idx, fa, fo = None, 0, 0, 0
        if cand and (not auto_on or cand[0][0] <= aw):
            x, idx, fo = cand[0]
        elif auto_on:
            x, fa = aw, 1
        if x is None:
            return None
        return dict(A=A, x=x, idx=idx, fa=fa, fo=fo, pre=pre, post=post, seg=seg, c_end=max(x + post, x + TLAT))

    def fire_force(self, t):
        """A 0x0438 write in cycle t: the trigger waits from word t − B + FLAT; the frame of the write in progress — recomputed from the event chain."""
        self.freq.append(t - self.B + FLAT)
        if self.filling and self.arm is not None:
            fr = self.frame_at(self.arm[0])
            self.arm = (self.arm[0], fr)
            self.row_pending = fr

    def events_upto(self, w):
        """Events (own and manual triggers) in words ≤ w: [(word, sample number, manual)]."""
        return [e for e in self.chain() if e[0] <= w]

    # ---- F2-I, V-1: missed events while the written segment waits for upload
    def rearm_at(self, c):
        """0x0601 bit 0 in cycle c (a write in cycle t takes effect from cycle t + 2)."""
        v = 0
        for t, x in self.rearm_w:
            if t + 2 <= c:
                v = x & 1
        return v

    def missed(self, lo, hi):
        """Missed events in words lo…hi (the "segment waits for upload" window)."""
        return [e for e in self.events_upto(hi) if e[0] >= lo and self.rearm_at(self.B + e[0] + TLAT)]

    def close_miss(self, hi):
        if self.mlo is not None:
            n = len(self.missed(self.mlo, hi))
            self.miss = min(0xFFFF, self.miss + n)
            self.mf = self.mf or n > 0
            self.mlo = None

    # arm: the frame is computed at once (the settings stay fixed while the design is armed)
    def do_arm(self, t, lat=ARM_LAT):
        A = t - self.B + lat
        if lat == ARM_LAT:                  # arm by command: miss count and flag — from scratch; mode 6: remainder = N
            self.mlo = None
            self.miss, self.mf = 0, False
            self.nrem = self.r(0x0654, 2)
            self.ncnt = self.nrem != 0
            self.cstop = False
        else:                               # re-arm after upload: the window ends with word A − 1
            self.close_miss(A - 1)
        fr = self.frame_at(A)               # c_end — the word at whose write the segment ends
        self.arm = (A, fr)
        self.filling = True
        self.st_done = False
        self.stopped = False
        self.stop_w = 1 << 60
        self.segs = 0
        self.upl = 0
        self.unl = False
        self.row_pending = fr

    def settle(self, t):
        """Is the segment written by cycle t (word index)?"""
        if self.filling and self.row_pending is not None and self.row_pending['c_end'] + 2 <= t - self.B:
            fr = self.row_pending
            self.row = dict(fr, no=self.fcount & 0xFFFF, w8=0, mf=self.mf)
            self.rows.append((self.row, self.mf))
            self.mf = False
            self.mlo = fr['x'] + fr['post'] + 1
            if self.ncnt:                   # mode 6: the N-th frame — the series is over, no miss window
                self.nrem -= 1
                if self.nrem == 0:
                    self.cstop, self.ncnt, self.mlo = True, False, None
            self.fcount += 1
            self.segs = 1
            self.row_pending = None
            self.filling = False
            self.st_done = True

    def hdr(self):
        fr = self.row
        h = s1ref.Header(kind=s1ref.FRAME_FAST, flags=(s1ref.FLAG_AUTO if fr['fa'] else 0) | (s1ref.FLAG_NOTRIG if fr['fo'] else 0)
                         | (s1ref.FLAG_MISSED if fr.get('mf') else 0), frame_no=fr['no'],
                         ts_word=(self.B + fr['x'] - fr['pre']) & M40, src_idx=fr['idx'], shift=0,
                         event_word=fr['pre'], frac=0)
        return h.to_bytes()

    def bus_frame(self):
        fr = self.row
        flen = fr['pre'] + fr['post'] + 1
        fw, cnt = self.r(0x0A22, 2), self.r(0x0A24, 2)
        left = cnt if cnt else (flen - fw if flen > fw else 0)
        w0 = fr['x'] - fr['pre']
        data = b''.join(self.words[w0 + fw + j] for j in range(left))
        fl = self.r(0x0A02, 2) & 0x1FFF
        total = 1 + left
        lines = max(fl, -(-total // LINE_W))
        out = self.hdr() + data
        pads = lines * LINE_W - total
        self.last_up = (left, pads)
        return out + bytes(16 * pads)

    def expire(self, t, s=None, guard=0):
        """V-2: the request is dropped if its limit has passed by cycle t (or by the upload start estimate s). guard — closer than this many cycles to the limit
        the outcome is not known to the reference (upload start estimate, read delay): an error in the case schedule."""
        x = t if s is None else s
        if self.req and self.req_exp is not None and abs(x - self.req_exp) < guard:
            raise SystemExit('case on the request limit boundary: cycle %d, limit %d (case schedule)' % (x, self.req_exp))
        if self.req and self.req_exp is not None and x > self.req_exp:
            self.req = False
            self.rov = True

    def try_start(self, t):
        if self.cur or not self.pe1 or not (self.r(0x0A00) & 1) or ((self.r(0x0A00) >> 2) & 3) != 1:
            self.expire(t)
            return
        self.settle(t)
        rdy = self.segs and not self.unl
        if self.req and self.segs:          # upload by request — not before the PE1 rise and the segment being ready
            # limit 0: the request is dropped in the write cycle + 2, while PE1 rises after the write (3 more cycles to the start) — the outcome is known
            # PE1 -> start: two synchronizer registers and go_ok — not before the rise cycle + 3
            self.expire(t, max(self.pe1_t + 3, self.B + self.row['c_end'] + 2), GUARD if self.r(0x0A2E, 2) else 0)
        else:
            self.expire(t)
        if (self.req and self.segs) or ((self.r(0x0A2B) & 1) and rdy):
            if self.req:
                self.req = False
            b = self.bus_frame()
            self.cur = [t, b, len(b) // 16 * 8 + 64]
            self.was = True

    def finish_upto(self, t):
        pass

    def unload_done(self, t):
        """The upload has finished (log line F: up_done pulse): the frame in progress is fully sent; re-arm 0x0601 bit 0."""
        self.try_start(t)                # the start may have happened without a command: the segment completed with PE1 = 1
        if self.cur:
            self.frames.append(['full' if self.r(0x0A02, 2) & 0x1FFF else 'open', self.cur[1]])
            self.upl += 1
            self.unl = True
            self.cur = None
        self.settle(t)
        if (self.r(0x0601) & 1) and self.st_done and not self.cstop:
            self.do_arm(t, RLAT)

    def write(self, t, a, v):
        self.finish_upto(t)
        self.reg[a] = v
        if a == 0x0400:
            self.en_from = (t - self.B - 2) if v & 1 else None
        if a == 0x0600 and v & 1:
            self.do_arm(t)
        if a == 0x0600 and v & 4:
            self.settle(t + 1)
            if self.st_done:
                self.close_miss(t - self.B - 4)     # "stop": the miss window ends (stop_p in cycle t + 2)
            if self.filling or self.st_done:
                self.stop_w = t - self.B
                self.stopped = True
                self.filling = False
                self.st_done = False
                self.row_pending = None
        if a == 0x0438:
            self.fire_force(t)
        if a == 0x0601:
            self.rearm_w.append((t, v))
        if a in (0x0654, 0x0655):           # mode 6: a write sets remainder = new N; F2-R2: counting — only with N ≠ 0
            self.settle(t)
            self.nrem = self.r(0x0654, 2)
            self.ncnt = self.nrem != 0
        if 0x0430 <= a <= 0x0433:           # F2-R2: a write clears the hold-off, the new H — from the event after the write
            self.hw.append((t - self.B, self.r(0x0430, 4)))
        if a == 0x0A20 and v & 1:
            self.req = True
            self.rov = False
            self.req_exp = t + 2 + self.r(0x0A2E, 2) * 65536
        self.try_start(t)

    def set_pe1(self, t, v):
        self.finish_upto(t)
        if not v and self.cur:
            self.frames.append(['part', self.cur[1]])
            self.cur = None
        if v and not self.pe1:
            self.pe1_t = t
        self.pe1 = v
        self.try_start(t)

    def read(self, t, a):
        """Expected read byte or None (not checked)."""
        self.finish_upto(t)
        self.settle(t)
        w = t - self.B
        self.expire(t, guard=16 if a in (0x0A20, 0x0A26) else 0)
        if a in (0x0650, 0x0651):
            if a == 0x0650:
                n = self.miss
                if self.mlo is not None:
                    n = min(0xFFFF, n + len(self.missed(self.mlo, w - 6)))
                self._ms = n
            return (self._ms >> (8 * (a - 0x0650))) & 0xFF
        if a == 0x0A20:
            return (2 if self.req else 0) | (1 if self.cur else 0)
        if a in (0x0A2E, 0x0A2F):
            return (self.r(0x0A2E, 2) >> (8 * (a - 0x0A2E))) & 0xFF
        if 0x0640 <= a <= 0x064F:
            return self.hdr()[a - 0x0640] if self.row else None
        if a == 0x0610:
            fill = self.filling
            done = self.st_done
            fr = self.arm[1] if self.arm is not None else None
            evs = fr is not None and min(w, self.stop_w) >= fr['x'] + TLAT + 1
            return (1 if fill else 0) | (2 if done else 0) | (4 if evs else 0) | (16 if self.stopped or self.cstop else 0) | \
                (32 if self.cur else 0)
        if a in (0x0654, 0x0655):
            return (self.nrem >> (8 * (a - 0x0654))) & 0xFF
        if 0x0430 <= a <= 0x0433:
            return self.r(a)
        if a in (0x0612, 0x0613):
            return self.segs if a == 0x0612 else 0
        if 0x0628 <= a <= 0x0639 and self.row:
            fr = self.row
            fs = (fr['x'] - fr['pre'] - fr['A']) % fr['seg']
            samp = ((self.B + fr['x']) * 16 + fr['idx']) & M48
            w0 = (self.B + fr['x'] - fr['pre']) & M48
            f = {0x28: fs & 0xFF, 0x29: fs >> 8, 0x2A: (4 if fr['fa'] else 0) | (2 if fr['fo'] else 0), 0x2B: 0}
            for i in range(6):
                f[0x2C + i] = (samp >> (8 * i)) & 0xFF
                f[0x34 + i] = (w0 >> (8 * i)) & 0xFF
            return f.get(a & 0xFF, 0)
        if a in (0x0A2C, 0x0A2D):
            return (self.upl >> (8 * (a - 0x0A2C))) & 0xFF
        if a == 0x0A26:
            return (4 if self.rov else 0) | (2 if self.was else 0) | (1 if self.cur else 0)
        if 0x0A27 <= a <= 0x0A2A and self.last_up and not self.cur:
            v = self.last_up[0] if a < 0x0A29 else self.last_up[1]
            return (v >> (8 * ((a - 0x0A27) & 1))) & 0xFF
        if a == 0x044F:
            return (0 if self.trig_ok() else 0x80) | (2 if self._lfo else 0)
        if a == 0x0450:
            return 5                                            # F2-T: bit 2 — per-position thresholds
        if 0x0460 <= a <= 0x047F:
            return self.r(a) & (0xFF if a % 2 == 0 else 1)
        if 0x0440 <= a <= 0x0443:
            if a == 0x0440:
                self._cnt = len(self.events_upto(w - 6))
            return (self._cnt >> (8 * (a - 0x0440))) & 0xFF
        if 0x0448 <= a <= 0x044E:
            if a == 0x0448:
                ev = self.events_upto(w - 6)
                self._ls = (((self.B + ev[-1][0]) * 16 + ev[-1][1]) & M48) if ev else 0
                self._lfo = ev[-1][2] if ev else 0
                return 0
            return (self._ls >> (8 * (a - 0x0449))) & 0xFF
        if a in (0x0618, 0x0619, 0x061A):
            return {0x0618: DEPTH & 0xFF, 0x0619: DEPTH >> 8, 0x061A: 1}[a]
        if a == 0x0652:
            return 8
        if a == 0x0600:
            return self.r(0x0600) & 2
        if a == 0x0601:
            return self.r(0x0601) & 3
        if a == 0x0400:
            return self.r(0x0400) & 0x31
        if a in (0x0602, 0x0603, 0x0604, 0x0605, 0x0606, 0x0607, 0x0608, 0x0609, 0x060C, 0x060D, 0x060E, 0x060F,
                 0x0A21, 0x0A22, 0x0A23, 0x0A24, 0x0A25) or 0x0410 <= a <= 0x041F:
            dflt = {0x0602: 1, 0x0604: 0x00, 0x0605: 0x0C, 0x0607: 0x04, 0x0609: 0x04, 0x060E: 0x01}
            return self.reg.get(a, dflt.get(a, 0))
        if a == 0x0A2B:
            return self.r(0x0A2B) & 1
        return None


# ---------------------------------------------------------------- cases
def w16(a, v):
    return ['W %04x %02x' % (a, v & 0xFF), 'W %04x %02x' % (a + 1, (v >> 8) & 0xFF)]


def setup(pre, post, seg=3072, auto=0, auto_w=0, lvl=150, hyst=6, esel=0, typ=0, en=1, lines=None, pause=6250,
          autou=0, fw=0, cnt=0, hold=None, nser=None, coef=None, th=None):
    c = ['W 0a00 05'] + w16(0x0A30, pause)
    if lines is not None:
        c += w16(0x0A02, lines)
    c += ['W 0414 %02x' % lvl, 'W 0416 %02x' % hyst, 'W 0411 %02x' % (esel << 1), 'W 0410 %02x' % typ]
    c += thr_cmd(th or thr_regs(lvl, hyst, coef))            # F2-T: position thresholds — as the app writes them after writing 0x0414/0x0416
    if hold is not None:                   # F2-R, mode 7: repeat hold-off — before the event is enabled
        c += w16(0x0430, hold & 0xFFFF) + w16(0x0432, hold >> 16)
    if nser is not None:                   # F2-R, mode 6: series of N frames
        c += w16(0x0654, nser)
    c += ['W 0400 %02x' % en]
    c += w16(0x0604, seg) + w16(0x0606, pre) + w16(0x0608, post) + w16(0x060C, auto_w & 0xFFFF) + w16(0x060E, auto_w >> 16)
    c += w16(0x0A22, fw) + w16(0x0A24, cnt) + ['W 0a2b %02x' % autou]
    return c, auto


def arm(auto):
    return ['W 0600 %02x' % (1 | (auto << 1))]


READ_ROW = ['R 0610', 'R 0612'] + ['R %04x' % a for a in range(0x0640, 0x0650)] + \
           ['R %04x' % a for a in list(range(0x0628, 0x0632)) + list(range(0x0634, 0x063A))]
READ_THR = ['R %04x' % a for a in range(0x0460, 0x0480)]
READ_UP = ['R 0a2c', 'R 0a2d', 'R 0a26', 'R 0a27', 'R 0a28', 'R 0a29', 'R 0a2a']
READ_MISC = ['R 0440', 'R 0441', 'R 0442', 'R 0443', 'R 0448', 'R 0449', 'R 044a', 'R 044b', 'R 044c', 'R 044d', 'R 044e',
             'R 044f', 'R 0450', 'R 0618', 'R 0619', 'R 061a', 'R 0652', 'R 0600', 'R 0400', 'R 0411', 'R 0414', 'R 0416',
             'R 0606', 'R 0607', 'R 0608', 'R 0609', 'R 060c', 'R 060d', 'R 060e', 'R 060f', 'R 0602', 'R 0a2b', 'R 0601',
             'R 0654', 'R 0655', 'R 0430', 'R 0431', 'R 0432', 'R 0433']


def one_frame(pre, post, **k):
    c, auto = setup(pre, post, **k)
    return c + ['T 50'] + arm(auto) + ['S'] + READ_ROW + ['W 0a20 01', 'P 1', 'U'] + READ_UP + ['P 0', 'T 200'] + READ_MISC + ['E']


def cases():
    N = 16 * 60000
    sine = sig_sine(N, 333.3)
    flat = sig_flat(N)
    pul = sig_pulses(N)
    c = {}
    c['edge_r'] = (sine, 0, one_frame(200, 300, lvl=150, hyst=6, esel=0, lines=2))
    c['edge_f'] = (sine, 0, one_frame(1000, 50, lvl=100, hyst=10, esel=1, lines=3))
    c['edge_any'] = (sine, 0, one_frame(0, 500, lvl=128, hyst=3, esel=2, lines=2))
    # F2-T: per-position thresholds from the lane correction (offsets ±6 codes, gains ±2 % — like the device, positions in time), any edge
    cf = [(int(o * 256), int(16384 * g)) for o, g in zip([0.2, 0.9, 13.1, -1.6, -5.4, -5.6, 0.6, -2.1],
                                                         [1.0, 0.997, 0.983, 1.015, 1.02, 0.99, 1.0, 0.993])]
    c['thr_cor'] = (sine, 0, one_frame(300, 600, lvl=150, hyst=30, esel=2, lines=3, coef=cf)[:-1] + READ_THR + ['E'])
    # limits: position 0 "above" never (256), position 1 "below" never (256), position 2 "above" 0, position 3 "below" 255; full swing
    big = sig_sine(N, 777.7, amp=127, noise=1, seed=7)
    tl = thr_regs(200, 100)
    tl[0], tl[8 + 1], tl[2], tl[8 + 3] = 256, 256, 0, 255
    c['thr_lim'] = (big, 0, one_frame(200, 900, lvl=200, hyst=100, esel=2, lines=3, th=tl)[:-1] + READ_THR + ['E'])
    # threshold 255 without correction: a 255 / 40 square wave gives an event
    c['thr_top'] = ([255 if (i % 32) >= 16 else 40 for i in range(N)], 0, one_frame(100, 200, lvl=255, hyst=4, lines=1))
    # after load the thresholds are not written ("above" — 256): no events, 0x0460… read as after load
    s0, auto0 = setup(100, 100, lvl=128, hyst=4, lines=1)
    s0 = [x for x in s0 if not ('W 046' in x or 'W 047' in x)]
    c['thr_reset'] = ([200 if (i % 32) >= 16 else 40 for i in range(N)], 0, READ_THR + s0 + arm(auto0) + ['T 2000'] + READ_MISC
                      + READ_THR + ['W 0600 04', 'E'])
    c['full'] = (sine, 0, one_frame(1520, 1519, lvl=140, hyst=4, esel=0, lines=8))           # Ts-3: 3 040 words = 48 640 samples
    c['late0'] = (sine, 0, one_frame(2000, 0, lvl=150, hyst=6, esel=0, lines=6))
    c['late3'] = (sine, 0, one_frame(30, 3, lvl=150, hyst=6, esel=1))
    c['auto'] = (flat, 0, one_frame(100, 100, auto=1, auto_w=500, lvl=250, hyst=2, lines=1))
    c['auto_trig'] = (sine, 0, one_frame(100, 100, auto=1, auto_w=1000, lvl=150, hyst=6, lines=1))
    c['auto_edge'] = (pul, 0, one_frame(64, 700, auto=1, auto_w=900, lvl=128, hyst=8, lines=2))
    # event and "auto" in the same word: the event takes priority (trigger mode 2 — "on an event or when the wait expires"); the
    # "auto" word = A + pre + wait, A = 143 for all one_frame cases (the bench schedule is constant; check_case verifies it against the log)
    aw = A_ONE + 100 + 500
    c['auto_tie'] = (sig_step(N, 16 * aw + 5), 0, one_frame(100, 100, auto=1, auto_w=500, lvl=128, hyst=4, lines=1))
    c['auto_tie1'] = (sig_step(N, 16 * (aw + 1) + 5), 0, one_frame(100, 100, auto=1, auto_w=500, lvl=128, hyst=4, lines=1))
    # "pre" boundary: an edge in word A + pre is valid, in word A + pre − 1 — not (the "pre" record is not yet complete)
    ap = A_ONE + 300
    c['pre_at'] = (sig_step(N, 16 * ap + 9), 0, one_frame(300, 100, lvl=128, hyst=4, lines=2))
    c['pre_before'] = (sig_step(N, [16 * (ap - 1) + 9, 16 * (ap + 40) + 2]), 0, one_frame(300, 100, lvl=128, hyst=4, lines=2))
    c['auto0'] = (sine, 0, one_frame(50, 70, auto=1, auto_w=0, en=0, lines=1))              # mode 4 without re-arm
    c['seg_wrap'] = (pul, 0, one_frame(300, 400, seg=1000, lvl=128, hyst=8, esel=0, lines=2))
    c['partial'] = (sine, 0, one_frame(400, 400, lvl=150, hyst=6, fw=100, cnt=50, lines=1))
    c['lines4'] = (sine, 0, one_frame(10, 20, lvl=150, hyst=6, lines=4))
    c['lines0'] = (sine, 0, one_frame(10, 20, lvl=150, hyst=6, lines=0))
    c['wrap40'] = (sine, (1 << 40) - 900, one_frame(700, 600, lvl=150, hyst=6, lines=4))
    c['reject'] = (sine, 0, one_frame(100, 100, auto=1, auto_w=200, lvl=150, hyst=6, typ=1, lines=1))
    # stop without an event: waits without a time limit, stopped by command
    s, auto = setup(100, 100, lvl=255, hyst=2)
    c['stop'] = (flat, 0, s + arm(auto) + ['T 3000', 'R 0610', 'W 0600 04', 'T 20', 'R 0610', 'R 0612', 'E'])
    # PE1 falling edge in the middle of a frame and a repeated upload; pause between frames: the second frame — not earlier than P cycles
    s, auto = setup(500, 1500, lvl=150, hyst=6, lines=6, pause=2000)
    c['pe1_drop'] = (sine, 0, s + arm(auto) + ['S', 'W 0a20 01', 'P 1', 'M 9000', 'P 0', 'T 300', 'R 0a2c', 'R 0610',
                                               'W 0a20 01', 'P 1', 'U', 'P 0', 'W 0a20 01', 'P 1', 'U'] + READ_UP + ['P 0', 'E'])
    # upload without a request (0x0A2B): after a PE1 falling edge in the middle of a frame — again by itself, with the same number; the second arm — number + 1
    s, auto = setup(200, 200, lvl=150, hyst=6, lines=2, autou=1, pause=300)
    c['autou'] = (sine, 0, s + arm(auto) + ['S', 'P 1', 'M 3000', 'P 0', 'T 100', 'P 1', 'U', 'P 0', 'T 50', 'R 0a2c']
                  + arm(auto) + ['S'] + READ_ROW + ['P 1', 'U'] + READ_UP + ['P 0', 'E'])
    # ---- F2-B: manual trigger (0x0438, mode 5)
    # trigger after the "pre" record: the event is disabled (no edges) — the frame by the trigger, flag 1, sample number 0
    s, auto = setup(200, 300, en=0, lines=2)
    c['force'] = (sine, 0, s + arm(auto) + ['T 600', 'W 0438 01', 'S'] + READ_ROW + ['W 0a20 01', 'P 1', 'U'] + READ_UP
                  + ['P 0', 'T 200'] + READ_MISC + ['E'])
    # trigger before the end of "pre" — lost (the "pre" record is not complete), but the event count included it; the second trigger — a frame
    s, auto = setup(2000, 100, en=0, lines=6)
    c['force_early'] = (sine, 0, s + arm(auto) + ['T 300', 'W 0438 01', 'T 3000', 'R 0610', 'W 0438 55', 'S'] + READ_ROW
                        + ['W 0a20 01', 'P 1', 'U'] + READ_UP + ['P 0', 'T 200'] + READ_MISC + ['E'])
    # trigger in a word with its own edge: the edge takes priority, the trigger fires one word later (the frame is already by the edge; in 0x0440 — both)
    s, auto = setup(100, 100, lvl=128, hyst=4, lines=1)
    c['force_tie'] = (sig_step(N, 16 * F_TIE + 3), 0, s + ['T 50'] + arm(auto) + ['T 300', 'W 0438 01', 'S'] + READ_ROW
                      + ['W 0a20 01', 'P 1', 'U'] + READ_UP + ['P 0', 'T 200'] + READ_MISC + ['E'])
    # "auto" and trigger: the trigger before the wait expires — the frame by the trigger (flag 1, not 2)
    s, auto = setup(100, 200, auto=1, auto_w=3000, lvl=250, hyst=2, lines=1)
    c['force_auto'] = (flat, 0, s + arm(auto) + ['T 900', 'W 0438 01', 'S'] + READ_ROW + ['W 0a20 01', 'P 1', 'U']
                       + READ_UP + ['P 0', 'T 200'] + READ_MISC + ['E'])
    # ---- F2-B: re-arm after upload (0x0601 bit 0)
    # by request: frame 0 -> upload -> re-arm by itself -> frame 1 (number + 1, A = end of upload + RLAT) -> upload -> armed again;
    # disable re-arm and stop
    s, auto = setup(300, 400, lvl=150, hyst=6, lines=2, pause=500)
    c['rearm_req'] = (sine, 0, s + ['W 0601 01'] + arm(auto) + ['S'] + READ_ROW + ['W 0a20 01', 'P 1', 'U', 'P 0', 'R 0610', 'S']
                      + READ_ROW + ['W 0601 00', 'W 0a20 01', 'P 1', 'U', 'P 0', 'T 3000', 'R 0610', 'R 0612', 'W 0600 04',
                                    'T 20', 'R 0610'] + READ_UP + READ_MISC + ['E'])
    # mode 4 "frames back to back": event disabled, "auto" with zero wait, re-arm and upload without request — 4 frames in a row
    s, auto = setup(50, 70, auto=1, auto_w=0, en=0, lines=1, autou=1, pause=400)
    c['rearm_auto0'] = (sine, 0, s + ['W 0601 01'] + arm(auto) + ['P 1', 'U', 'U', 'U', 'U', 'P 0', 'W 0601 00', 'T 300']
                        + READ_ROW + READ_UP + ['E'])
    # PE1 falling edge in the middle of an upload: no re-arm (the series is not uploaded), the repeat is full, re-arm after it
    s, auto = setup(500, 1500, lvl=150, hyst=6, lines=6, autou=1, pause=300)
    c['rearm_drop'] = (sine, 0, s + ['W 0601 01'] + arm(auto) + ['S', 'P 1', 'M 5000', 'P 0', 'T 3000', 'R 0610', 'R 0a2c',
                                                                 'P 1', 'U', 'P 0', 'T 20', 'R 0610', 'W 0601 00', 'S']
                       + READ_ROW + ['E'])
    # "stop" with a ready series: series not ready (bit 1 = 0, bit 4 = 1), the segment is uploaded by request, no re-arm
    s, auto = setup(200, 200, lvl=150, hyst=6, lines=2)
    c['rearm_stop'] = (sine, 0, s + ['W 0601 01'] + arm(auto) + ['S', 'W 0600 04', 'T 20', 'R 0610', 'W 0a20 01', 'P 1', 'U',
                                                                 'P 0', 'T 3000', 'R 0610', 'R 0612'] + READ_UP + ['E'])
    # ---- F2-I (Ch-016), V-1: events while the written frame waits for upload (re-arm 0x0601 bit 0)
    # edge ↑ in every word (sample 8): number of misses = window length in words — a shift of any window boundary by one word is visible
    sq = [200 if (i % 16) >= 8 else 40 for i in range(N)]
    s, auto = setup(100, 200, lvl=128, hyst=4, lines=1, pause=500)
    c['miss_dense'] = (sq, 0, s + ['W 0601 01'] + arm(auto) + ['S', 'T 2000', 'R 0650', 'R 0651'] + READ_ROW
                       + ['W 0a20 01', 'P 1', 'U', 'P 0', 'S'] + READ_ROW + ['R 0650', 'R 0651', 'W 0a20 01', 'P 1', 'U', 'P 0',
                                                                       'T 500', 'R 0650', 'R 0651', 'S'] + READ_ROW
                       + ['W 0601 00', 'T 300', 'W 0600 04', 'T 20', 'R 0650', 'R 0651', 'R 0610'] + READ_UP + ['E'])
    # "post" ≤ TLAT (the frame ends on the event itself): the window — from word x + post + 1
    s, auto = setup(100, 3, lvl=128, hyst=4, lines=1, pause=500)
    c['miss_short'] = (sq, 0, s + ['W 0601 01'] + arm(auto) + ['S', 'T 700', 'R 0650', 'R 0651'] + READ_ROW
                       + ['W 0a20 01', 'P 1', 'U', 'P 0', 'S'] + READ_ROW + ['R 0650', 'R 0651', 'W 0601 00', 'W 0600 04',
                                                                       'T 20', 'R 0650', 'R 0651'] + ['E'])
    # without re-arm (mode 3): the design stands still — no misses; arm by command — a frame without flag 3
    s, auto = setup(300, 400, lvl=150, hyst=6, lines=2, pause=500)
    c['miss_norearm'] = (sine, 0, s + arm(auto) + ['S', 'T 3000', 'R 0650', 'R 0651', 'W 0a20 01', 'P 1', 'U', 'P 0']
                         + arm(auto) + ['S'] + READ_ROW + ['R 0650', 'R 0651', 'W 0a20 01', 'P 1', 'U', 'P 0'] + READ_UP + ['E'])
    # "stop" does not reset the count, arm by command does (and flag 3 of the next frame)
    s, auto = setup(100, 200, lvl=128, hyst=4, lines=1, pause=500)
    c['miss_reset'] = (sq, 0, s + ['W 0601 01'] + arm(auto) + ['S', 'T 1000', 'R 0650', 'R 0651', 'W 0600 04', 'T 500',
                                                                'R 0650', 'R 0651'] + arm(auto) + ['S'] + READ_ROW
                       + ['R 0650', 'R 0651', 'W 0601 00', 'W 0600 04', 'T 20', 'R 0650', 'R 0651'] + ['E'])
    # no misses: one pulse — frame 0 by it; after re-arm there are no edges — frame 1 by "auto", without flag 3
    s, auto = setup(100, 200, auto=1, auto_w=3000, lvl=128, hyst=4, lines=1, pause=500)
    c['miss_none'] = (sig_step(N, 16 * (A_ONE + 300) + 3), 0, s + ['W 0601 01'] + arm(auto) + ['S', 'T 1000', 'R 0650']
                      + ['W 0a20 01', 'P 1', 'U', 'P 0', 'S'] + READ_ROW + ['R 0650', 'R 0651', 'W 0a20 01', 'P 1', 'U', 'P 0',
                                                                      'W 0601 00', 'W 0600 04'] + READ_UP + ['E'])
    # a manual trigger while the frame waits for upload is also an event: missed
    s, auto = setup(200, 200, en=0, lines=2, pause=500)
    c['miss_force'] = (sine, 0, s + ['W 0601 01'] + arm(auto) + ['T 600', 'W 0438 01', 'S', 'T 200', 'W 0438 01', 'T 200',
                                                                  'R 0650', 'R 0651', 'W 0a20 01', 'P 1', 'U', 'P 0',
                                                                  'T 600', 'W 0438 01', 'S'] + READ_ROW
                       + ['R 0650', 'R 0651', 'W 0601 00', 'W 0600 04', 'T 20', 'R 0650', 'E'])
    # ---- F2-I, V-2: request for a frame that has not been captured yet
    # (between the PE1 fall and rise — not less than 200 cycles: a short 3-cycle fall is not per the interface spec, ≥ 2.5 µs; mcb_out outputs
    # an empty frame on it, this is not the private part) — waits not longer than the limit 0x0A2E/2F (× 65 536 SCLK cycles)
    NL = 16 * 90000
    flatl = sig_flat(NL)
    lim = lambda v: ['W 0a2e %02x' % (v & 0xFF), 'W 0a2f %02x' % (v >> 8)]
    # limit after load (1 000): the request waits before the frame, the frame is captured by a manual trigger — uploaded by the same request
    s, auto = setup(100, 100, en=0, lines=1)
    c['req_wait'] = (flatl, 0, s + ['R 0a2e', 'R 0a2f'] + arm(auto) + ['W 0a20 01', 'P 1', 'T 3000', 'P 0', 'R 0a20', 'R 0a26',
                                                                       'W 0438 01', 'P 1', 'U', 'P 0', 'R 0a20'] + READ_UP + ['E'])
    # limit 1 (65 536 cycles): the frame is captured after 50 000 cycles — within the limit, uploaded
    s, auto = setup(100, 100, en=0, lines=1)
    c['req_late'] = (flatl, 0, s + lim(1) + arm(auto) + ['W 0a20 01', 'P 1', 'T 50000', 'P 0', 'T 200', 'W 0438 01', 'T 200', 'P 1', 'U', 'P 0']
                     + READ_UP + ['E'])
    # limit expired: the request is dropped (0x0A26 bit 2), the frame is captured later — with PE1 = 1 nothing goes to the bus; a new request — upload
    s, auto = setup(100, 100, en=0, lines=1)
    c['req_exp'] = (flatl, 0, s + lim(1) + arm(auto) + ['W 0a20 01', 'P 1', 'T 70000', 'P 0', 'R 0a20', 'R 0a26', 'W 0438 01',
                                                        'S', 'P 1', 'T 3000', 'P 0', 'R 0a26', 'R 0a2c', 'R 0610', 'W 0a20 01',
                                                        'R 0a20', 'R 0a26', 'P 1', 'U', 'P 0'] + READ_UP + ['E'])
    # limit boundary: 36 cycles before it the request waits, 16 and more after it — dropped
    s, auto = setup(100, 100, en=0, lines=1)
    c['req_edge'] = (flatl, 0, s + lim(1) + arm(auto) + ['W 0a20 01', 'T 65500', 'R 0a20', 'R 0a26', 'T 60', 'R 0a20', 'R 0a26',
                                                         'W 0600 04', 'E'])
    # limit 0: the request is dropped at once — the frame is ready, PE1 = 1, nothing on the bus
    s, auto = setup(100, 100, en=0, lines=1)
    c['req_lim0'] = (sine, 0, s + lim(0) + arm(auto) + ['T 300', 'W 0438 01', 'S', 'W 0a20 01', 'P 1', 'T 3000', 'P 0', 'R 0a20', 'R 0a26',
                                                        'R 0a2c', 'R 0a2e', 'R 0a2f', 'E'])
    # without a request (0x0A2B bit 0) the limit does not apply: the frame is captured after 70 000 cycles — uploaded by itself
    s, auto = setup(100, 100, en=0, lines=1, autou=1)
    c['autou_lim'] = (flatl, 0, s + lim(1) + arm(auto) + ['P 1', 'T 70000', 'P 0', 'T 200', 'W 0438 01', 'T 200', 'P 1', 'U', 'P 0']
                      + READ_UP + ['E'])
    # F2-K: 0x0A26 bit 1 "there was an upload" — since load, a new arm does not clear it; "uploaded since arm" — 0x0A2C (cleared by arm)
    s, auto = setup(100, 100, en=0, lines=1)
    c['was_sticky'] = (sine, 0, s + arm(auto) + ['R 0a26', 'T 300', 'W 0438 01', 'S', 'W 0a20 01', 'P 1', 'U', 'P 0', 'R 0a26', 'R 0a2c']
                       + arm(auto) + ['T 50', 'R 0a26', 'R 0a2c', 'R 0a2d', 'W 0600 04', 'T 20', 'R 0a26', 'E'])
    # ---- F2-R, mode 7: repeat hold-off (0x0430)
    # edge ↑ in every word, H = 20: events every 21 words (phase — from enabling the event); three frames with re-arm and upload
    # without request — the event position of each frame on the chain; misses in the windows — only chain events
    s, auto = setup(100, 200, lvl=128, hyst=4, lines=1, pause=500, autou=1, hold=20)
    c['hold_sq'] = (sq, 0, s + ['W 0601 01'] + arm(auto) + ['P 1', 'U', 'U', 'U', 'P 0', 'W 0601 00', 'T 300', 'R 0650', 'R 0651']
                    + READ_ROW + READ_MISC + ['W 0600 04', 'E'])
    # H = 1: hold-off not shorter than 12 words
    s, auto = setup(100, 200, lvl=128, hyst=4, lines=1, hold=1)
    c['hold_min'] = (sq, 0, s + ['T 50'] + arm(auto) + ['S'] + READ_ROW + ['W 0a20 01', 'P 1', 'U', 'P 0', 'T 200'] + READ_MISC + ['E'])
    # H = 300: edge in word 1 000 — an event; edge in 1 100 — in hold-off, not an event; a manual trigger written during hold-off —
    # in word 1 301 (end of hold-off); 0x0440 = 2, the last event — the trigger
    s, auto = setup(100, 100, lvl=128, hyst=4, lines=1, hold=300)
    c['hold_force'] = (sig_step(N, [16 * HF_E0 + 3, 16 * (HF_E0 + 100) + 3]), 0,
                       s + ['T %d' % (HF_E0 - 30), 'W 0438 01', 'T 1500'] + READ_MISC + ['E'])
    # ---- F2-R, mode 6: series of N frames (0x0654), V-11
    # N = 3, re-arm and upload without request, edge in every word: remainder 3 -> 2 -> … -> 0; after the 3rd frame — series ready and
    # bit 4, no more frames, no misses after the 3rd frame; arm by command — N = 3 again, a frame without flag 3
    s, auto = setup(100, 200, lvl=128, hyst=4, lines=1, pause=500, autou=1, nser=3)
    c['ser_n3'] = (sq, 0, s + ['R 0654', 'R 0655', 'W 0601 01'] + arm(auto)
                   + ['S', 'R 0654', 'R 0610', 'P 1', 'U', 'U', 'U', 'P 0', 'T 3000', 'R 0654', 'R 0655', 'R 0610', 'R 0612',
                      'R 0650', 'R 0651'] + READ_ROW + READ_UP
                   + ['P 1', 'T 20000', 'P 0', 'R 0a2c', 'R 0610', 'R 0650', 'R 0651', 'R 0654'] + arm(auto)
                   + ['R 0654', 'S', 'R 0654', 'P 1', 'U', 'P 0', 'R 0654', 'R 0610', 'W 0601 00', 'W 0600 04', 'T 20', 'R 0610',
                      'R 0654', 'E'])
    # N = 2 by request: after the 2nd frame upload by request, no re-arm, series ready
    s, auto = setup(300, 400, lvl=150, hyst=6, lines=2, pause=500, nser=2)
    c['ser_req'] = (sine, 0, s + ['W 0601 01'] + arm(auto) + ['S', 'R 0654', 'R 0610', 'W 0a20 01', 'P 1', 'U', 'P 0', 'S', 'R 0654',
                                                            'R 0610'] + READ_ROW + ['W 0a20 01', 'P 1', 'U', 'P 0', 'T 3000',
                                                                                    'R 0610', 'R 0612', 'R 0654'] + READ_UP + ['E'])
    # N = 2 without re-arm: after the frame remainder 1 (series not finished — bit 4 = 0); arm by command — remainder 2 again
    s, auto = setup(300, 400, lvl=150, hyst=6, lines=2, pause=500, nser=2)
    c['ser_norearm'] = (sine, 0, s + arm(auto) + ['R 0654', 'S', 'R 0654', 'R 0610'] + arm(auto) + ['R 0654', 'R 0610', 'S',
                                                                                                    'R 0654', 'R 0610']
                        + ['W 0a20 01', 'P 1', 'U', 'P 0'] + READ_ROW + READ_UP + ['E'])
    # ---- F2-R2: write of 0x0654 in the middle of a series and of 0x0430 in the middle of a hold-off
    # N = 256, after the 1st frame a one-byte write 0x0655 = 0 (N = 0) — "no limit" at once: remainder 0, frames go on,
    # bit 4 = 0 (one byte — the high byte write path separately)
    s, auto = setup(100, 200, lvl=128, hyst=4, lines=1, pause=500, autou=1, nser=0x100)
    c['ser_zero'] = (sq, 0, s + ['W 0601 01'] + arm(auto) + ['S', 'R 0654', 'R 0655', 'W 0655 00', 'R 0654', 'R 0655', 'R 0610', 'P 1',
                     'U', 'U', 'U', 'U', 'U', 'P 0', 'R 0654', 'R 0655', 'R 0610', 'R 0612', 'W 0601 00', 'W 0600 04', 'T 20',
                     'R 0610', 'R 0654', 'E'])
    # N = 0 at arm (no limit); after the 1st frame a one-byte write 0x0654 = 2 (N = 2) — counting from this point: 2 more frames,
    # then series ready and bit 4 (the low byte write path separately)
    s, auto = setup(100, 200, lvl=128, hyst=4, lines=1, pause=500, autou=1)
    c['ser_set'] = (sq, 0, s + ['W 0601 01'] + arm(auto) + ['S', 'R 0654', 'W 0654 02', 'R 0654', 'R 0610', 'P 1', 'U', 'U',
                    'U', 'P 0', 'T 3000', 'R 0654', 'R 0655', 'R 0610', 'R 0612', 'R 0650', 'R 0651'] + READ_UP + ['E'])
    # H = 100 000 (longer than the run): after the 1st event a write H = 0 (event enabled) — the hold-off is cleared at once, events
    # again in every word (the reference knows one "event enabled" window — hence without disabling)
    s, auto = setup(100, 200, lvl=128, hyst=4, lines=1, hold=100000)
    c['hold_clr'] = (sq, 0, s + ['T 100'] + w16(0x0430, 0) + w16(0x0432, 0) + ['T 300'] + READ_MISC + ['E'])
    # H = 3 000, event enabled; after the frame event a write H = 40 byte by byte: each write clears the hold-off (events
    # after 201 and 2 words — the write step), then every 41 words; the number of events and the last event — bit for bit
    s, auto = setup(100, 200, lvl=128, hyst=4, lines=1, hold=3000)
    c['hold_chg'] = (sq, 0, s + ['T 50'] + arm(auto) + ['S'] + w16(0x0430, 40) + w16(0x0432, 0) + ['T 500'] + READ_MISC + ['E'])
    # a write of 0x0430 in the cycle where the hold-off ends and an event is accepted (write word − 4): the reset takes priority over loading
    # the hold-off — the event is accepted, no hold-off after it, the next one — in the next word (HT_H — fitted to the bench schedule)
    s, auto = setup(100, 200, lvl=128, hyst=4, lines=1, hold=HT_H)
    c['hold_tie'] = (sq, 0, s + ['T 300', 'W 0430 28', 'T 300'] + READ_MISC + ['E'])
    # V-13: upload of a part of the frame (0x0A22…25 ≠ 0) — series uploaded, re-arm
    s, auto = setup(400, 400, lvl=150, hyst=6, fw=100, cnt=50, lines=1, pause=500)
    c['rearm_part'] = (sine, 0, s + ['W 0601 01'] + arm(auto) + ['S', 'W 0a20 01', 'P 1', 'U', 'P 0', 'T 20', 'R 0610', 'S']
                       + READ_ROW + ['W 0a20 01', 'P 1', 'U', 'P 0', 'W 0601 00', 'T 3000', 'R 0610'] + READ_UP + ['E'])
    return c


HF_E0 = 1000                           # hold_force: word of the first edge
HT_H = int(os.environ.get('F2_HT_H', '109'))   # hold_tie: H before the write (the event exactly in write word − 4)


# what each F2-I case must show (otherwise the case does not check its own thing — the bench schedule has changed)
EXPECT = {
    'thr_cor': lambda m: bool(m.rows),
    'thr_lim': lambda m: bool(m.rows),
    'thr_top': lambda m: bool(m.rows),
    'thr_reset': lambda m: not m.rows and not m.chain(),
    'miss_dense': lambda m: m.rows and m.rows[0][1] is False and all(f for _, f in m.rows[1:]) and m.miss > 0,
    'miss_short': lambda m: len(m.rows) == 2 and m.rows[1][1] is True,
    'miss_norearm': lambda m: [f for _, f in m.rows] == [False, False] and m.miss == 0,
    'miss_reset': lambda m: len(m.rows) == 2 and m.rows[1][1] is False,
    'miss_none': lambda m: [f for _, f in m.rows] == [False, False] and m.miss == 0 and m.rows[1][0]['fa'] == 1,
    'miss_force': lambda m: len(m.rows) == 2 and m.rows[1][1] is True and m.miss >= 1,
    'req_wait': lambda m: m.upl == 1 and not m.rov,
    'req_late': lambda m: m.upl == 1 and not m.rov,
    'req_exp': lambda m: m.upl == 1 and m.frames and len(m.frames) == 1,
    'req_edge': lambda m: m.rov and m.upl == 0,
    'req_lim0': lambda m: m.rov and not m.frames,
    'autou_lim': lambda m: m.upl == 1,
    'was_sticky': lambda m: m.was and m.upl == 0 and len(m.frames) == 1,
    # F2-R
    'hold_sq': lambda m: len(m.rows) >= 3 and all((r['x'] - m.chain()[0][0]) % 21 == 0 for r, _ in m.rows[:3]) and
    [f for _, f in m.rows[:3]] == [False, True, True],
    'hold_min': lambda m: len(m.rows) == 1 and [b[0] - a[0] for a, b in zip(m.chain()[:3], m.chain()[1:4])] == [12, 12, 12],
    'hold_force': lambda m: [(k, fo) for k, _, fo in m.chain()][:2] == [(HF_E0, 0), (HF_E0 + 301, 1)] and len(m.chain()) == 2,
    'ser_n3': lambda m: [f for _, f in m.rows] == [False, True, True, False] and len(m.frames) == 4,
    'ser_req': lambda m: len(m.rows) == 2 and len(m.frames) == 2 and m.cstop,
    'ser_norearm': lambda m: len(m.rows) == 2 and not m.cstop,
    'ser_zero': lambda m: len(m.rows) >= 5 and not m.cstop and not m.ncnt and m.nrem == 0,
    'ser_set': lambda m: len(m.rows) == 3 and m.cstop and m.nrem == 0,
    'hold_clr': lambda m: len(m.chain()) > 100 and m.chain()[1][0] - m.chain()[0][0] > 100,
    'hold_chg': lambda m: [b[0] - a[0] for a, b in zip(m.chain()[-4:], m.chain()[-3:])] == [41, 41, 41] and
    [b[0] - a[0] for a, b in zip(m.chain()[1:6], m.chain()[2:7])] == [201, 2, 2, 2, 41],
    'hold_tie': lambda m: m.hw[-1][0] - 4 in [k for k, _, _ in m.chain()] and m.hw[-1][0] - 3 in [k for k, _, _ in m.chain()],
    'rearm_part': lambda m: len(m.rows) >= 2 and len(m.frames) == 2 and all(k == 'full' for k, _ in m.frames),
}


# ---------------------------------------------------------------- run and comparison
def write_case(d, samples, wbase, cmd):
    os.makedirs(d, exist_ok=True)
    words = to_words(samples)
    with open(os.path.join(d, 'words.hex'), 'w') as f:
        for b in words:
            f.write(b[::-1].hex() + '\n')
    with open(os.path.join(d, 'cmd.txt'), 'w') as f:
        f.write('\n'.join(cmd) + '\n')
    with open(os.path.join(d, 'wbase.txt'), 'w') as f:
        f.write('%d\n' % wbase)


def check_case(d, samples, wbase):
    words = to_words(samples)
    m = Model(words, wbase)
    errs = []
    reads = 0
    vf, vr = [], []
    for ln in open(os.path.join(d, 'out.txt')):
        p = ln.split()
        if not p:
            continue
        if p[0] == 'W':
            m.write(int(p[1]), int(p[2], 16), int(p[3], 16))
        elif p[0] == 'P':
            m.set_pe1(int(p[1]) + 1, int(p[2]))
        elif p[0] == 'R':
            exp = m.read(int(p[1]), int(p[2], 16))
            got = int(p[3], 16)
            reads += 1
            if exp is not None and exp != got:
                errs.append('R %s: design %02x, reference %02x' % (p[2], got, exp))
        elif p[0] == 'VF':
            vf.append(int(p[1]))
        elif p[0] == 'VB':
            vr.append(int(p[1]))
        elif p[0] == 'F':
            m.unload_done(int(p[1]))
        elif p[0] == 'U':
            m.try_start(int(p[1]))
        elif p[0] == 'END':
            pass
        elif p[0].startswith('TIMEOUT'):
            errs.append(ln.strip())
    # bus frames
    segs, cur = [], []
    for ln in open(os.path.join(d, 'bus.txt')):
        s = ln.strip()
        if s == 'E':
            segs.append(('full', list(cur))); cur = []
        elif s == 'P0':
            if cur:
                segs.append(('part', list(cur)))
            cur = []
        elif s:
            cur.append(int(s, 16) if all(ch in '0123456789abcdefABCDEF' for ch in s) else -1)   # x/z — a mismatch
    if cur:
        segs.append(('tail', list(cur)))
    tie = TIES.get(os.path.basename(d.rstrip('/')))
    if tie is not None and m.row is not None:
        got_tie = ('event' if not m.row['fa'] else 'auto', m.row['x'] - (m.row['A'] + m.row['pre']))
        if got_tie != tie:
            errs.append('wrong case: the reference gives %s, needed %s (the bench schedule has changed, A_ONE)' % (got_tie, tie))
    ft = FORCE_TIE.get(os.path.basename(d.rstrip('/')))
    if ft is not None:
        got = ('trigger' if (m.row or {}).get('fo') else 'edge', (m.row or {}).get('x', 0) - 0, m.fired[0] if m.fired else None)
        if got != ft:
            errs.append('wrong case: (frame kind, word, trigger word) %s, needed %s (bench schedule, F_TIE)' % (got, ft))
    ex = EXPECT.get(os.path.basename(d.rstrip('/')))
    if ex is not None and not ex(m):
        errs.append('the case did not show its point (EXPECT): frames %s, 0x0650 %d, dropped %s, uploaded %d'
                    % ([(r['no'], f) for r, f in m.rows], m.miss, m.rov, m.upl))
    exp = [[k, list(b)] for k, b in m.frames]
    if len(segs) != len(exp):
        errs.append('frames on the bus %d, reference %d (%s / %s)' % (len(segs), len(exp), [s[0] for s in segs], [e[0] for e in exp]))
    for i, (g, e) in enumerate(zip(segs, exp)):
        if e[0] == 'open' and g[0] in ('part', 'tail'):
            g = ('open', g[1])
        if g[0] != e[0]:
            errs.append('frame %d: %s, reference %s' % (i, g[0], e[0]))
        if e[0] in ('full', 'open') and g[1] != e[1]:
            errs.append('frame %d: %d bytes vs %d, first mismatch %s' % (i, len(g[1]), len(e[1]), first_diff(g[1], e[1])))
        if e[0] == 'part' and (not g[1] or e[1][:len(g[1])] != g[1]):
            errs.append('frame %d (interrupted): %d bytes — not the start of the reference (%s)' % (i, len(g[1]), first_diff(g[1], e[1][:len(g[1])])))
    # pause between frames: from the falling edge of the frame flag to the rise of the next one — not less than 0x0A30 SCLK cycles
    pause = m.r(0x0A30, 2)
    gaps = [min(r_ for r_ in vr if r_ > f_) - f_ for f_ in vf if any(r_ > f_ for r_ in vr)]
    short = [g for g in gaps if g < pause]
    if short:
        errs.append('pause between frames %s < %d cycles' % (short, pause))
    nfull = sum(1 for s in segs if s[0] == 'full')
    info = 'frames %d (full %d), reads %d, smallest pause %s' % (len(segs), nfull, reads, min(gaps) if gaps else '-')
    return errs, info


TIES = {'auto_tie': ('event', 500), 'auto_tie1': ('auto', 500), 'pre_at': ('event', 0), 'pre_before': ('event', 40)}
FORCE_TIE = {'force_tie': ('edge', F_TIE, F_TIE + 1)}     # frame by the edge in the trigger word, the trigger — one word later


def first_diff(a, b):
    for i in range(max(len(a), len(b))):
        x = a[i] if i < len(a) else None
        y = b[i] if i < len(b) else None
        if x != y:
            return 'byte %d (word %d): design %s, reference %s' % (i, i // 16, x, y)
    return '-'


SRC = ['mcpscope/fpga/fast/trig_cmpp.v', 'mcpscope/fpga/fast/fst_trig.v', 'mcpscope/fpga/fast/fst_ring.v',
       'mcpscope/fpga/fast/fst_frm.v', 'mcpscope/fpga/fast/frm_pclk.v', 'mcpscope/fpga/fast/fst_part.v',
       'mcpscope/fpga/mcb_out.v', 'mcpscope/tools/f1/models_f1.v', 'mcpscope/tools/f2/tb_fast.v']


def run_sim(names, local, jobs=int(os.environ.get('F2_JOBS', '4'))):
    """The tb_fast.v bench (iverilog oss-cad-suite) right in the run folder: sources — in local/src, tb.vvp — in local, run of case n —
    in local/n (the write_case vectors are there too). Move-B (2026-12-09): previously a copy on a separate build machine over ssh (fpga-work/mcpscope-f2a)."""
    srcdir = os.path.join(local, 'src')
    os.makedirs(srcdir, exist_ok=True)
    for s in SRC:
        subprocess.run(['cp', os.path.join(ROOT, s), srcdir], check=True)
    # mutant to check the bench itself: F2_MUT='file|sed expression' (the bench must give a mismatch)
    mut = os.environ.get('F2_MUT')
    if mut:
        fn, ex = mut.split('|', 1)
        p = os.path.join(srcdir, fn)
        before = open(p).read()
        subprocess.run(['sed', '-i', ex, p], check=True)
        if open(p).read() == before:
            raise SystemExit('mutant not inserted: %s' % mut)
        print('MUTANT:', mut)
    vs = ' '.join(os.path.basename(s) for s in SRC)
    r = subprocess.run('%s/iverilog -g2012 -o ../tb.vvp -s tb %s 2>&1 | grep -v -E \'sorry|timescale\' | head -40'
                       % (shlex.quote(OSS), vs), shell=True, cwd=srcdir, capture_output=True, text=True)
    if r.stdout.strip():
        print(r.stdout)
    plan = '\n'.join('%s %s' % (n, open(os.path.join(local, n, 'wbase.txt')).read().strip()) for n in names)
    with open(os.path.join(local, 'plan.txt'), 'w') as f:
        f.write(plan + '\n')
    subprocess.run('cat plan.txt | xargs -P %d -L 1 sh -c "cd \\$0 && timeout 3600 %s/vvp -n ../tb.vvp +MSPS=950 +WBASE=\\$1 > log.txt 2>&1; echo done \\$0"'
                   % (jobs, shlex.quote(OSS)), shell=True, cwd=local, check=True)
    # vvp processes of this run — by folder (vvp runs through ld-linux: pgrep -a vvp does not see it)
    r = subprocess.run(['pgrep', '-f', 'libexec/vvp'], capture_output=True, text=True)
    n = 0
    for pid in r.stdout.split():
        try:
            n += os.readlink('/proc/%s/cwd' % pid).startswith(os.path.realpath(local) + '/')
        except OSError:
            pass
    print('vvp processes of this run:', n)


def main():
    args = sys.argv[1:]
    check_dir = None
    if args[:1] == ['--check']:
        check_dir, args = args[1], args[2:]
    out_dir = os.environ.get('F2_SIM_OUT')
    cs = cases()
    names = [n for n in cs if not args or n in args]
    if not (check_dir or out_dir):
        os.makedirs(WORK, exist_ok=True)
    local = check_dir or out_dir or tempfile.mkdtemp(prefix='f2a.', dir=WORK)
    if not check_dir:
        for n in names:
            samples, wbase, cmd = cs[n]
            write_case(os.path.join(local, n), samples, wbase, cmd)
        run_sim(names, local)
    ok = True
    for n in names:
        samples, wbase, _ = cs[n]
        try:
            errs, info = check_case(os.path.join(local, n), samples, wbase)
        except FileNotFoundError as e:
            errs, info = ['no bench output: %s' % e], ''
        log = os.path.join(local, n, 'log.txt')
        if os.path.exists(log):
            bad = [ln.strip() for ln in open(log) if 'ERROR' in ln]
            errs += bad
        ok &= not errs
        print('%-10s %-4s %s %s' % (n, 'ok' if not errs else 'FAIL', info, '; '.join(errs[:4])))
    print('run folder:', local)
    print('RESULT:', 'all matched bit for bit' if ok else 'there are mismatches')
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
