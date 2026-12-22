"""RDS: group encoder (for the generator) and decoder (blocks -> groups -> fields).

Reference for the future C code (the "RDS channel layer" block + "group parsing").
Sources (from memory, the standard text was not re-read -> 🟡):
  EN 50067:1998 / IEC 62106 — generator polynomial, offset words, groups 0A/0B/2A/2B/4A/3A,
  AF list method A, MJD -> date formula (annex G), character table E.1.
  RT+: «Specification of the Radiotext Plus (RT+) feature», RDS Forum R06/040_1, AID 0x4BD7.
  The RT+ field layout and the syndrome table were checked against redsea (windytan, MIT), only as a reference, no code was copied.
Everything is integer -> ports to C one to one.
"""
import datetime as _dt

POLY = 0x5B9                      # g(x) = x^10 + x^8 + x^7 + x^5 + x^4 + x^3 + 1
OFFSET = {'A': 0x0FC, 'B': 0x198, 'C': 0x168, 'Cp': 0x350, 'D': 0x1B4}
SEQ = ('A', 'B', 'C', 'D')        # block position in the group; C' stands in place of C


def _mod_g(r, nbits):
    """Remainder r(x) mod g(x) for r of nbits bits (long division)."""
    for i in range(nbits - 1, 9, -1):
        if r >> i & 1:
            r ^= POLY << (i - 10)
    return r


def checkword(info16, off):
    return _mod_g(info16 << 10, 26) ^ OFFSET[off]


def block26(info16, off):
    return (info16 << 10) | checkword(info16, off)


def syndrome(r26):
    """For an error-free block the syndrome equals the offset word (r = m*x^10 + (m*x^10 mod g) + off)."""
    return _mod_g(r26, 26)


def _burst_table(max_burst):
    """error syndrome -> error vector, bursts of length <= max_burst (ambiguous ones dropped)."""
    tab, bad = {}, set()
    pats = []
    for L in range(1, max_burst + 1):
        if L == 1:
            pats.append((1, 1))
        else:
            for mid in range(1 << (L - 2)):
                pats.append(((1 << (L - 1)) | (mid << 1) | 1, L))
    for p, L in pats:
        for sh in range(0, 27 - L):
            e = p << sh
            s = _mod_g(e, 26)
            if s in tab and tab[s] != e:
                bad.add(s)
            tab[s] = e
    for s in bad:
        del tab[s]
    return tab


# ---------------- characters (table E.1, partial) ----------------
# 0x20..0x7D as ASCII, except 0x24 (in E.1 it is ¤, kept as '$' 🟡); German letters — 🟡 from memory.
_E1_EXTRA = {0x91: 'ä', 0x97: 'ö', 0x99: 'ü', 0x8D: 'ß', 0xD1: 'Ä', 0xD7: 'Ö', 0xD9: 'Ü',
             0x81: 'à', 0x82: 'é', 0x83: 'è', 0x80: 'á'}
_E1_REV = {v: k for k, v in _E1_EXTRA.items()}


def rds_char(c):
    if 0x20 <= c <= 0x7D:
        return chr(c)
    return _E1_EXTRA.get(c, '?')


def rds_code(ch):
    if ch in _E1_REV:
        return _E1_REV[ch]
    o = ord(ch)
    return o if 0x20 <= o <= 0x7D else 0x3F


# ---------------- MJD (annex G) ----------------
def mjd_from_date(d):
    return d.toordinal() - _dt.date(1858, 11, 17).toordinal()


def date_from_mjd(mjd):
    """The standard formula (integer operations with float as in annex G)."""
    yp = int((mjd - 15078.2) / 365.25)
    mp = int((mjd - 14956.1 - int(yp * 365.25)) / 30.6001)
    d = mjd - 14956 - int(yp * 365.25) - int(mp * 30.6001)
    k = 1 if mp in (14, 15) else 0
    return 1900 + yp + k, mp - 1 - k * 12, d


def af_code(f_mhz):
    return int(round((f_mhz - 87.5) * 10))


# ================= ENCODER (for gen.py) =================
def _bhead(gtype, ver_b, tp, pty, low5):
    return (gtype << 12) | (ver_b << 11) | (tp << 10) | (pty << 5) | (low5 & 0x1F)


def encode_groups(pi, ps, rt, pty=10, tp=1, ta=0, af=(), ct=None, rtplus=None, rt_ab=0, ms=1):
    """Group cycle: list (A,B,C,D) of 16 bits each, 4th tuple element: name of the third block offset.
    ps: 8 characters; rt: up to 64 characters (padded with 0x0D); af: list of MHz;
    ct: (datetime UTC, offset in half-hours); rtplus: [(type, start, length), (type, start, length)]."""
    psb = [rds_code(c) for c in ps.ljust(8)[:8]]
    rtb = [rds_code(c) for c in rt[:64]]
    if len(rtb) < 64:
        rtb.append(0x0D)
    nseg_rt = (len(rtb) + 3) // 4
    rtb += [0x20] * (nseg_rt * 4 - len(rtb))
    # AF method A: first pair (224+N, AF1), then pairs, tail — filler 205
    afc = [224 + len(af)] + [af_code(f) for f in af]
    if len(afc) % 2:
        afc.append(205)
    afpairs = [(afc[i] << 8) | afc[i + 1] for i in range(0, len(afc), 2)] or [(224 << 8) | 205]
    di = (0, 0, 0, 1)                    # d0..d3: stereo (d0=1 means stereo; here d0 is in segment 3) 🟡
    g = []

    def g0a(seg):
        b = _bhead(0, 0, tp, pty, (ta << 4) | (ms << 3) | (di[seg] << 2) | seg)
        return (pi, b, afpairs[seg % len(afpairs)], (psb[2 * seg] << 8) | psb[2 * seg + 1], 'C')

    def g2a(seg):
        b = _bhead(2, 0, tp, pty, (rt_ab << 4) | seg)
        r = rtb[4 * seg:4 * seg + 4]
        return (pi, b, (r[0] << 8) | r[1], (r[2] << 8) | r[3], 'C')

    def g4a():
        t, off = ct
        mjd = mjd_from_date(t.date())
        b = _bhead(4, 0, tp, pty, (mjd >> 15) & 3)
        c = ((mjd & 0x7FFF) << 1) | (t.hour >> 4)
        sign = 1 if off < 0 else 0
        d = ((t.hour & 15) << 12) | (t.minute << 6) | (sign << 5) | (abs(off) & 0x1F)
        return (pi, b, c, d, 'C')

    def g3a():                           # ODA: RT+ in groups 11A
        b = _bhead(3, 0, tp, pty, (11 << 1) | 0)
        return (pi, b, 0x0000, 0x4BD7, 'C')

    def g11a():
        (t1, s1, l1), (t2, s2, l2) = rtplus
        toggle, running = 0, 1
        bits = (toggle << 36) | (running << 35) | (t1 << 29) | (s1 << 23) | ((l1 - 1) << 17) | \
               (t2 << 11) | (s2 << 5) | (l2 - 1)
        b = _bhead(11, 0, tp, pty, bits >> 32)
        return (pi, b, (bits >> 16) & 0xFFFF, bits & 0xFFFF, 'C')

    if ct is not None:
        g.append(g4a())
    if rtplus is not None:
        g.append(g3a())
    for k in range(max(16, nseg_rt)):
        g.append(g0a(k % 4))
        g.append(g2a(k % nseg_rt))
        if rtplus is not None and k % 4 == 3:
            g.append(g11a())
    return g


def groups_to_bits(groups):
    bits = []
    for a, b, c, d, coff in groups:
        for info, off in ((a, 'A'), (b, 'B'), (c, coff), (d, 'D')):
            w = block26(info, off)
            bits.extend((w >> (25 - i)) & 1 for i in range(26))
    return bits


# ================= DECODER =================
RTP_NAMES = {1: 'ITEM.TITLE', 2: 'ITEM.ALBUM', 4: 'ITEM.ARTIST', 31: 'PROGRAMME.HOMEPAGE'}


class RdsDecoder:
    """Bit stream (after differential decoding) -> block synchronization -> groups -> station fields.
    In C: one state machine per bit, correction table ~ 300 entries (10-bit syndrome -> 26 bits)."""

    def __init__(self, max_burst=2, utc_now=None):
        self.tab = _burst_table(max_burst) if max_burst else {}
        self.reg = 0
        self.nbits = 0
        self.synced = False
        self.last_hits = []               # (bit number, position 0..3) sync candidates
        self.pos = 0
        self.cnt = 0
        self.blocks = [None] * 4
        self.hist = []                     # 1 = bad block, window 50
        self.n_blocks = self.n_raw_err = self.n_uncorr = self.n_groups = 0
        # fields
        self.pi = None; self._pi_cand = None
        self.pty = None; self.tp = None; self.ta = None; self.ms = None
        self._ps = [None] * 8; self._ps_n = [0] * 8
        self.ps = None
        self._rt = [None] * 64; self._rt_ab = None; self._rt_cand = [None] * 64; self._rt_seen = [0] * 64; self._rt_tick = 0; self._rt_chg = 0; self.rt = None; self.rt_ab = None
        self.ct = None                     # dict
        self.af = set()
        self.oda = {}                      # group type -> AID
        self.rtplus = {}                   # name -> text
        self._rtp_raw = None
        self._rt_pend = False; self._rt_codes = []   # V6: text is changing; character codes of the text (RT+ tag check)
        self.groups_seen = {}

    # ---------- bit ----------
    def push_bits(self, bits):
        for b in bits:
            self._bit(int(b))

    def _bit(self, b):
        self.reg = ((self.reg << 1) | b) & 0x3FFFFFF
        self.nbits += 1
        if not self.synced:
            if self.nbits < 26:
                return
            s = syndrome(self.reg)
            for p, name in ((0, 'A'), (1, 'B'), (2, 'C'), (2, 'Cp'), (3, 'D')):
                if s == OFFSET[name]:
                    for (n0, p0) in self.last_hits:
                        dn = self.nbits - n0
                        if dn % 26 == 0 and 0 < dn // 26 <= 6 and (p0 + dn // 26) % 4 == p:
                            self.synced = True
                            self.pos = p
                            self.cnt = 0
                            self.hist = []
                            self.blocks = [None] * 4
                            self._block(self.reg, p)
                            break
                    self.last_hits = [h for h in self.last_hits if self.nbits - h[0] < 26 * 7]
                    self.last_hits.append((self.nbits, p))
                    break
            return
        self.cnt += 1
        if self.cnt == 26:
            self.cnt = 0
            self.pos = (self.pos + 1) % 4
            self._block(self.reg, self.pos)

    def _block(self, r, p):
        self.n_blocks += 1
        s = syndrome(r)
        offs = ('C', 'Cp') if p == 2 else (SEQ[p],)
        info, used, bad = None, None, 1
        for o in offs:
            if s == OFFSET[o]:
                info, used, bad = r >> 10, o, 0
                break
        if info is None:
            self.n_raw_err += 1
            for o in offs:
                e = self.tab.get(s ^ OFFSET[o])
                if e is not None:
                    info, used, bad = (r ^ e) >> 10, o, 0
                    break
            if info is None:
                self.n_uncorr += 1
        self.hist.append(bad)
        if len(self.hist) > 50:
            self.hist.pop(0)
        if len(self.hist) >= 20 and sum(self.hist) > 0.7 * len(self.hist):   # loss of sync
            self.synced = False
            self.last_hits = []
            return
        if p == 0:
            self.blocks = [None] * 4
        self.blocks[p] = (info, used) if info is not None else None
        if p == 3:
            self._group(self.blocks)

    # ---------- group ----------
    def _group(self, bl):
        self.n_groups += 1
        if bl[0] is not None:
            pi = bl[0][0]
            if pi == self._pi_cand:
                self.pi = pi
            self._pi_cand = pi
        if bl[1] is None:
            return
        B = bl[1][0]
        gt, ver = B >> 12, (B >> 11) & 1
        self.groups_seen['%d%s' % (gt, 'AB'[ver])] = self.groups_seen.get('%d%s' % (gt, 'AB'[ver]), 0) + 1
        self.tp, self.pty = (B >> 10) & 1, (B >> 5) & 0x1F
        C = bl[2][0] if bl[2] is not None else None
        D = bl[3][0] if bl[3] is not None else None
        low = B & 0x1F
        if gt == 0:
            self.ta, self.ms = (low >> 4) & 1, (low >> 3) & 1
            seg = low & 3
            if D is not None:
                for i, c in enumerate((D >> 8, D & 0xFF)):
                    k = 2 * seg + i
                    if c == self._ps[k]:
                        self._ps_n[k] += 1
                    else:
                        self._ps[k], self._ps_n[k] = c, 1
                if all(n >= 2 for n in self._ps_n):          # "stable after 2 repeats"
                    self.ps = ''.join(rds_char(c) for c in self._ps)
            if ver == 0 and C is not None:
                for c in (C >> 8, C & 0xFF):
                    if 1 <= c <= 204:
                        self.af.add(round(87.5 + 0.1 * c, 1))
        elif gt == 2:
            ab, seg = (low >> 4) & 1, low & 0xF
            if self._rt_ab is not None and ab != self._rt_ab:
                self._rt = [None] * 64                          # A/B change -> new text
                self._rt_cand = [None] * 64
                self._rt_chg = 0
                self._rtp_drop()                                # V6: RT+ tags of the previous text are invalid
                self._rt_pend = True
            self._rt_ab = ab
            self._rt_tick += 1
            chars = []
            if ver == 0 and C is not None and D is not None:
                chars = [(4 * seg + i, c) for i, c in enumerate((C >> 8, C & 0xFF, D >> 8, D & 0xFF))]
            elif ver == 1 and D is not None:
                chars = [(2 * seg + i, c) for i, c in enumerate((D >> 8, D & 0xFF))]
            for k, c in chars:                                  # known character — replaced only after two receptions in a row
                if self._rt[k] is None:
                    self._rt[k] = c
                elif self._rt[k] == c:
                    self._rt_cand[k] = None
                elif self._rt_cand[k] == c:
                    self._rt[k] = c; self._rt_cand[k] = None; self._rt_chg = self._rt_tick
                    self._rtp_drop()                            # V6: text changed without the A/B flag
                    self._rt_pend = True
                else:
                    self._rt_cand[k] = c
                self._rt_seen[k] = self._rt_tick
            self._rt_complete()
        elif gt == 4 and ver == 0 and C is not None and D is not None:
            mjd = ((low & 3) << 15) | (C >> 1)
            hour = ((C & 1) << 4) | (D >> 12)
            minute = (D >> 6) & 0x3F
            off = (D & 0x1F) * (-1 if (D >> 5) & 1 else 1)
            if hour < 24 and minute < 60 and mjd > 15079:
                y, m, d = date_from_mjd(mjd)
                utc = _dt.datetime(y, m, d, hour, minute, tzinfo=_dt.timezone.utc)
                loc = utc + _dt.timedelta(minutes=30 * off)
                self.ct = {'utc': utc, 'local': loc.replace(tzinfo=None), 'offset_h': off / 2}
        elif gt == 3 and ver == 0 and D is not None:
            self.oda[low >> 1] = D
        if self.oda.get(gt) == 0x4BD7 and ver == 0 and C is not None and D is not None:
            bits = (low << 32) | (C << 16) | D
            self._rtp_raw = [((bits >> 29) & 0x3F, (bits >> 23) & 0x3F, ((bits >> 17) & 0x3F) + 1),
                             ((bits >> 11) & 0x3F, (bits >> 5) & 0x3F, (bits & 0x1F) + 1)]
            self._rtp_apply()

    def _rt_complete(self):
        txt, codes = [], []
        for k, c in enumerate(self._rt):
            if c is None or self._rt_seen[k] < self._rt_chg:  # after a replacement — the whole text to the end is received anew
                return
            if c == 0x0D:
                break
            txt.append(rds_char(c))
            codes.append(c)
        while codes and codes[-1] == 0x20:
            codes.pop()
        self.rt, self.rt_ab = ''.join(txt).rstrip(), self._rt_ab
        self._rt_codes = codes
        self._rt_pend = False
        self._rtp_apply()

    def _rtp_drop(self):
        self._rtp_raw = None
        self.rtplus = {}

    @staticmethod
    def _alnum(c):
        return 0x30 <= c <= 0x39 or 0x41 <= c <= 0x5A or 0x61 <= c <= 0x7A or c >= 0x80

    def _rtp_apply(self):
        # V6 (RADIO BOB on the device: ARTIST "OB! - D" with RT "RADIO BOB! - DEUTSCHLANDS ROCKRADIO"): tags — only for the text they
        # were sent with: not during a text change, not with a candidate character, and only if the tag does not cut a word (as fm_rds.c)
        if self._rtp_raw is None or self.rt is None or self._rt_pend:
            return
        if any(c is not None for c in self._rt_cand):
            return
        rc, L = self._rt_codes, len(self._rt_codes)
        for t, s, n in self._rtp_raw:
            if not t:
                continue
            e = min(s + n, L)
            if s + n > L + 1 or e <= s or (s > 0 and self._alnum(rc[s - 1]) and self._alnum(rc[s])) or \
               (e < L and self._alnum(rc[e - 1]) and self._alnum(rc[e])):
                self.rtplus = {}                                # tags not from this text
                return
        for t, s, n in self._rtp_raw:
            if t and s + n <= len(self.rt) + 1:
                self.rtplus[RTP_NAMES.get(t, 'type%d' % t)] = self.rt[s:s + n]

    # ---------- statistics ----------
    @property
    def bler(self):
        """(raw BLER before correction, BLER after correction) over blocks in sync."""
        n = max(self.n_blocks, 1)
        return self.n_raw_err / n, self.n_uncorr / n
