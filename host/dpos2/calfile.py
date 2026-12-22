"""Device calibration file S3 (format: `docs/05-scope/calibration.md`): `/cal/<SID>_<USERCODE>.cal`.

Built by the PC, put on the device disk by the installer (S7), read by the core (`fw/core/cal.c`) and returned via GET_CAL.
All numbers are fixed-point integers (the core has no floating-point arithmetic), byte order little-endian.

  python3 -m dpos2.calfile show FILE.cal                       # parse and check
  python3 -m dpos2.calfile import --sid HEX32 --usercode C2DA --probe 1 --dc scope8_dc_cal.json \\
          --clocks cal_d6b30000.json --pe 96270000_pe.json --lut 96270000_lut.npy -o DIR
          # build from already measured data (--probe — probe switch position when the scale was measured: set by a person, never guessed)

API: CalFile (sections → bytes and back), volts(codes, ...) — codes → volts at the BNC input per the file.
"""
import json
import struct
import time
import zlib

MAGIC = b'DPOSCAL\0'
VERSION = 1
HDR_SIZE = 64
HDR = struct.Struct('<8sHHI4IIIHHI12sI')                      # 64 bytes
SEC = struct.Struct('<HHI')                                    # type, section version, payload length

T_TIMING, T_BUSCORR, T_AUTOZERO, T_SCALE, T_LUT, T_METRICS, T_NOTE = 1, 2, 3, 4, 5, 6, 7
T_RXDELAY = 8                   # lane data delays and receive edge mask (added 2026-11-08; old readers skip it)
T_PCLK = 9                      # PCLK window per sample rate (T-038; old readers skip it)
T_LANES = 10                    # time positions of the 8 scope8 lanes from R1 frames (T-055; old readers skip it)
TYPE_NAMES = {1: 'timing', 2: 'buscorr', 3: 'autozero', 4: 'scale', 5: 'lut', 6: 'metrics', 7: 'note', 8: 'rxdelay', 9: 'pclk',
              10: 'lanes'}

# Calibration state in the core / GET_CAL (fw/core/cal.h enum cal_state)
STATES = {0: 'none', 1: 'ok', 2: 'bad_format', 3: 'bad_crc', 4: 'sid_mismatch', 5: 'usercode_mismatch'}

TIMING = struct.Struct('<I8sBBBBHHHHHHI')                     # 32 bytes
BUSCORR_HEAD = struct.Struct('<I')
AZ_HEAD = struct.Struct('<BBH')
AZ_ENTRY = struct.Struct('<BBHii')                             # 12 bytes
SC_HEAD = struct.Struct('<BBH')
SC_ENTRY = struct.Struct('<BBHiiHH')                           # 16 bytes
LUT_HEAD = struct.Struct('<IBBHB3x')                           # 12 bytes
METRICS = struct.Struct('<IIHHHHHHI')                          # 24 bytes
RXDELAY = struct.Struct('<I8sB3x')                              # 16 bytes: rate_hz, data_dly[8], edge_mask
PCLK = struct.Struct('<IHHHHHBx')                               # 16 bytes: rate_hz, fifo, win_lo, win_hi, rice, ring, step
LANES = struct.Struct('<I8b8B8hHH')                              # 40 bytes: rate_hz, cycles[8], order[8], skew_q8[8], flags, frames
ORDER8 = [1, 4, 0, 7, 3, 6, 2, 5]   # default time order of the lanes (scope8, p1frame.c order8)
LANES_CYC_MAX = 2               # cal.h CAL_LANES_CYC_MAX: the core does not apply a larger shift (the section is not used)
L8_Q = 4                        # cal.h CAL_L8_Q: lane correction table — code × 16 (the fraction is not lost in the R4 mean)

assert HDR.size == HDR_SIZE and TIMING.size == 32 and AZ_ENTRY.size == 12 and SC_ENTRY.size == 16
assert LUT_HEAD.size == 12 and METRICS.size == 24 and RXDELAY.size == 16 and PCLK.size == 16 and LANES.size == 40


class CalError(ValueError):
    pass


def norm_usercode(uc):
    """USERCODE as in the core (FPGA_ARM): int.from_bytes(jtag(0x13, 32), 'little') → 0x0000C2DA.
    Accepts int, 'C2DA', '0xC2DA' and the JTAG byte form 'dac20000' (as in file names of ~/dpos-data/dpos350p/scope_cal)."""
    if isinstance(uc, int):
        return uc & 0xFFFFFFFF
    s = uc.lower().removeprefix('0x')
    v = int(s, 16)
    if len(s) == 8 and v & 0xFFFF == 0 and v >> 16:             # 'dac20000' = bytes da c2 00 00
        v = int.from_bytes(bytes.fromhex(s), 'little')
    return v


def parse_sid(sid):
    """SID: 4 words (as U-Boot sunxi_get_sid reads them: readl(SID_BASE + 4·i)) or a 32-hex string (word 0 first, %08X)."""
    if isinstance(sid, (list, tuple)):
        if len(sid) != 4:
            raise CalError('SID must be 4 words')
        return tuple(int(w) & 0xFFFFFFFF for w in sid)
    s = sid.replace('-', '').replace(' ', '').lower().removeprefix('0x')
    if len(s) != 32:
        raise CalError('SID must be 32 hex characters')
    return tuple(int(s[8 * i:8 * i + 8], 16) for i in range(4))


def sid_hex(sid):
    return ''.join('%08X' % w for w in sid)


def sid_from_status(p):
    """SID from the GET_STATUS answer of the bare app (`fw/core/esp_link.c`: bytes 40…55 — 4 u32 words little-endian, byte 57 —
    source: 1 read by the app, 2 from the launcher) → 4 words or None (short answer, no source, all zeros).
    The file name is `sid_hex(words)`, NOT bytes 40…55 in a row: the byte-wise form (r7: "0200C012…") swaps the bytes in each
    word, the launcher does not find such a file, and the core rejects it by the SID in the header (W-9)."""
    p = bytes(p)
    if len(p) < 58 or p[57] not in (1, 2):
        return None
    w = struct.unpack_from('<4I', p, 40)
    return tuple(w) if any(w) else None


def file_name(sid, usercode):
    """Name on the device disk: /cal/<SID 32 hex>_<USERCODE 8 hex>.cal (FatFs long file names are available)."""
    return '%s_%08X.cal' % (sid_hex(parse_sid(sid)), norm_usercode(usercode))


def q(x, bits):
    return int(round(float(x) * (1 << bits)))


def _clamp(v, lo, hi, what):
    if not lo <= v <= hi:
        raise CalError('%s out of range: %r' % (what, v))
    return v


# ---------- sections: dict ↔ bytes ----------

def pack_timing(d):
    dly = bytes(_clamp(int(x), 0, 255, 'dly') for x in d['dly'])
    if len(dly) != 8:
        raise CalError('timing.dly must have 8 values')
    return TIMING.pack(int(d.get('rate_hz', 0)), dly, int(d.get('rot', 0)), int(d.get('duty_num', 0)),
                       int(d.get('duty_den', 0)), int(d.get('channels', 0)), int(d.get('pclk_ring', 0)),
                       int(d.get('pclk_fifo', 0)), int(d.get('pclk_win_lo', 0)), int(d.get('pclk_win_hi', 0)),
                       int(d.get('pclk_rice', 0)), 0, 0)


def unpack_timing(b):
    r, dly, rot, dn, dd, ch, ring, fifo, lo, hi, rice, _, _ = TIMING.unpack_from(b)
    return dict(rate_hz=r, dly=list(dly), rot=rot, duty_num=dn, duty_den=dd, channels=ch, pclk_ring=ring,
                pclk_fifo=fifo, pclk_win_lo=lo, pclk_win_hi=hi, pclk_rice=rice)


def pack_buscorr(d):
    """y = 128 + (x − 128)·gain + offset; gain Q2.14 (16384 = 1), offset Q8 codes. One pair per lane."""
    off, gain = d['offset'], d['gain']
    if len(off) != 8 or len(gain) != 8:
        raise CalError('buscorr must have 8 lanes')
    out = BUSCORR_HEAD.pack(int(d.get('rate_hz', 0)))
    for o, g in zip(off, gain):
        out += struct.pack('<hH', _clamp(q(o, 8), -32768, 32767, 'offset'), _clamp(q(g, 14), 0, 65535, 'gain'))
    return out


def unpack_buscorr(b):
    r, = BUSCORR_HEAD.unpack_from(b)
    pairs = [struct.unpack_from('<hH', b, 4 + 4 * i) for i in range(8)]
    return dict(rate_hz=r, offset=[o / 256 for o, _ in pairs], gain=[g / 16384 for _, g in pairs])


def pack_autozero(d):
    """For a channel: at each V/div the PWM value pwm gives code `code` at 0 V input; slope — codes per PWM step."""
    rows = d['rows']
    out = AZ_HEAD.pack(int(d['channel']), int(d.get('coupling', 255)), len(rows))
    for r in rows:
        out += AZ_ENTRY.pack(int(r['vdiv_idx']), 0, _clamp(int(r['pwm']), 0, 4095, 'pwm'), q(r['code'], 8),
                             q(r['slope'], 16))
    return out


def unpack_autozero(b):
    ch, cp, n = AZ_HEAD.unpack_from(b)
    rows = []
    for i in range(n):
        vd, _, pwm, c, s = AZ_ENTRY.unpack_from(b, AZ_HEAD.size + AZ_ENTRY.size * i)
        rows.append(dict(vdiv_idx=vd, pwm=pwm, code=c / 256, slope=s / 65536))
    return dict(channel=ch, coupling=cp, rows=rows)


def pack_scale(d):
    """Scale at the BNC input: volts = (code − zero) / codes_per_volt at PWM pwm. probe_used — probe setting during measurement (info only)."""
    rows = d['rows']
    out = SC_HEAD.pack(int(d['channel']), 0, len(rows))
    for r in rows:
        out += SC_ENTRY.pack(int(r['vdiv_idx']), int(r.get('points', 0)), _clamp(int(r['pwm']), 0, 4095, 'pwm'),
                             q(r['codes_per_volt'], 16), q(r['zero'], 8), _clamp(q(r.get('max_dev', 0), 8), 0, 65535, 'max_dev'),
                             int(r.get('probe_used', 1)))
    return out


def unpack_scale(b):
    ch, _, n = SC_HEAD.unpack_from(b)
    rows = []
    for i in range(n):
        vd, pts, pwm, k, z, md, pr = SC_ENTRY.unpack_from(b, SC_HEAD.size + SC_ENTRY.size * i)
        rows.append(dict(vdiv_idx=vd, points=pts, pwm=pwm, codes_per_volt=k / 65536, zero=z / 256, max_dev=md / 256,
                         probe_used=pr))
    return dict(channel=ch, rows=rows)


def pack_lut(d):
    """ADC nonlinearity: correction in codes, added to the code: y = x + corr[lane][parity ^ flip][x]."""
    import numpy as np
    t = np.asarray(d['corr'], dtype=float)
    if t.shape != (8, 2, 256):
        raise CalError('lut.corr must have shape (8, 2, 256)')
    qv = np.round(t * 256)
    if qv.min() < -32768 or qv.max() > 32767:
        raise CalError('lut: correction exceeds ±128 codes')
    return LUT_HEAD.pack(int(d.get('rate_hz', 0)), 8, 2, 256, int(d.get('flip', 0))) + qv.astype('<i2').tobytes()


def unpack_lut(b):
    import numpy as np
    r, nb, npar, nc, flip = LUT_HEAD.unpack_from(b)
    t = np.frombuffer(b, '<i2', nb * npar * nc, LUT_HEAD.size).reshape(nb, npar, nc) / 256
    return dict(rate_hz=r, flip=flip, corr=t)


def pack_metrics(d):
    return METRICS.pack(int(d.get('rate_hz', 0)), int(round(d.get('test_freq_hz', 0))), int(round(d.get('enob', 0) * 100)), int(round(d.get('sfdr', 0) * 100)),
                        int(round(d.get('sinad', 0) * 100)), int(round(d.get('amp', 0) * 100)),
                        int(round(d.get('skew_ns', 0) * 1000)), int(bool(d.get('lut_applied', 0))), int(d.get('date', 0)))


def unpack_metrics(b):
    r, f, e, s, si, a, sk, lu, dt = METRICS.unpack_from(b)
    return dict(rate_hz=r, test_freq_hz=f, enob=e / 100, sfdr=s / 100, sinad=si / 100, amp=a / 100, skew_ns=sk / 1000,
                lut_applied=lu, date=dt)


def pack_note(d):
    return json.dumps(d, ensure_ascii=False, separators=(',', ':')).encode()


def unpack_note(b):
    return json.loads(bytes(b).decode())


def pack_rxdelay(d):
    """Data delays of the 8 lanes (delay line steps 0..127 from zero) and receive edge mask (one bit per lane: 1 = second edge / IDDR Q1)."""
    dly = bytes(_clamp(int(x), 0, 127, 'rxdelay.data_dly') for x in d['data_dly'])
    if len(dly) != 8:
        raise CalError('rxdelay.data_dly must have 8 values')
    return RXDELAY.pack(int(d.get('rate_hz', 0)), dly, _clamp(int(d.get('edge_mask', 0)), 0, 255, 'rxdelay.edge_mask'))


def unpack_rxdelay(b):
    r, dly, mask = RXDELAY.unpack_from(b)
    return dict(rate_hz=r, data_dly=list(dly), edge_mask=mask)


def rxdelay_from_delays(res, rate_hz=0):
    """Result of calproc.proc_delays (latch: mask, steps) → rxdelay section; None if data delays were not measured."""
    lt = (res or {}).get('latch')
    if not lt or lt.get('steps') is None:
        return None
    return dict(rate_hz=int(rate_hz), data_dly=[int(x) for x in lt['steps']], edge_mask=int(lt.get('mask', 0)))


def pack_pclk(d):
    """PCLK window for one sample rate (T-038): center pclk_fifo, edges win_lo…win_hi (delay line steps 0..127), pclk_rice / pclk_ring —
    0 if not measured (the core then uses pclk_fifo); step — sweep step (edge ± step)."""
    v = [_clamp(int(d.get(k, 0)), 0, 127, 'pclk.' + k) for k in ('pclk_fifo', 'win_lo', 'win_hi', 'pclk_rice', 'pclk_ring')]
    if v[1] >= v[2] or not v[1] <= v[0] <= v[2]:       # the core skips an empty window — do not write one (SEC-T-038 item 6)
        raise CalError('pclk: window %d…%d is empty or center %d is outside it' % (v[1], v[2], v[0]))
    return PCLK.pack(int(d.get('rate_hz', 0)), *v, _clamp(int(d.get('step', 0)), 0, 255, 'pclk.step'))


def unpack_pclk(b):
    r, fifo, lo, hi, rice, ring, step = PCLK.unpack_from(b)
    return dict(rate_hz=r, pclk_fifo=fifo, win_lo=lo, win_hi=hi, pclk_rice=rice, pclk_ring=ring, step=step)


def pclk_from_proc(res, rate_hz, step=0):
    """Result of calproc.proc_pclk (timing_part: pclk_fifo, pclk_win_lo/hi) → pclk section; None if there is no window."""
    t = (res or {}).get('timing_part') or {}
    if 'pclk_fifo' not in t:
        return None
    st = int(step or (res or {}).get('step', 0))
    if int(t.get('pclk_win_hi', 0)) - int(t.get('pclk_win_lo', 0)) < 2 * max(st, 1):   # narrower than 2 steps — not a window
        return None
    return dict(rate_hz=int(rate_hz), pclk_fifo=int(t['pclk_fifo']), win_lo=int(t.get('pclk_win_lo', 0)),
                win_hi=int(t.get('pclk_win_hi', 0)), pclk_rice=int(t.get('pclk_rice', 0)), pclk_ring=int(t.get('pclk_ring', 0)),
                step=int(step or (res or {}).get('step', 0)))


def pack_lanes(d):
    """scope8 lane positions (T-055, calproc.lanes_from_frames; section type 10): order — the lane of each time slot (8 slots per
    8 samples, flag 2), cycles — lane l lags by this many of its own samples (8 full-rate samples each): its sample i sits in
    time at 8·(i + cycles) + slot; |cycles| ≤ 2. skew — the remainder after that, in full-rate samples (lagging > 0):
    for reports and lane clock delays (timing.dly); the core does not apply it."""
    cyc = [_clamp(int(x), -LANES_CYC_MAX, LANES_CYC_MAX, 'lanes.cycles') for x in d['cycles']]
    order = [int(x) for x in d.get('order', ORDER8)]
    if sorted(order) != list(range(8)):
        raise CalError('lanes.order is not a permutation of lanes 0…7: %r' % order)
    sk = [_clamp(q(x, 8), -32768, 32767, 'lanes.skew') for x in d.get('skew', [0] * 8)]
    if len(cyc) != 8 or len(sk) != 8:
        raise CalError('lanes must have 8 lanes')
    flags = int(d.get('flags', 1)) | (2 if 'order' in d else 0)
    return LANES.pack(int(d.get('rate_hz', 0)), *cyc, *order, *sk, flags,
                      _clamp(int(d.get('frames', 0)), 0, 65535, 'lanes.frames'))


def unpack_lanes(b):
    v = LANES.unpack_from(b)
    out = dict(rate_hz=v[0], cycles=list(v[1:9]), skew=[x / 256 for x in v[17:25]], flags=v[25], frames=v[26])
    if v[25] & 2:
        out['order'] = list(v[9:17])
    return out


PACK = {T_TIMING: pack_timing, T_BUSCORR: pack_buscorr, T_AUTOZERO: pack_autozero, T_SCALE: pack_scale, T_LUT: pack_lut,
        T_METRICS: pack_metrics, T_NOTE: pack_note, T_RXDELAY: pack_rxdelay, T_PCLK: pack_pclk, T_LANES: pack_lanes}
UNPACK = {T_TIMING: unpack_timing, T_BUSCORR: unpack_buscorr, T_AUTOZERO: unpack_autozero, T_SCALE: unpack_scale,
          T_LUT: unpack_lut, T_METRICS: unpack_metrics, T_NOTE: unpack_note, T_RXDELAY: unpack_rxdelay, T_PCLK: unpack_pclk,
          T_LANES: unpack_lanes}
MIN_LEN = {T_TIMING: TIMING.size, T_BUSCORR: 36, T_AUTOZERO: AZ_HEAD.size, T_SCALE: SC_HEAD.size,
           T_LUT: LUT_HEAD.size + 8192, T_METRICS: METRICS.size, T_NOTE: 0, T_RXDELAY: RXDELAY.size, T_PCLK: PCLK.size,
           T_LANES: LANES.size}


class CalFile:
    def __init__(self, sid, usercode, sections=None, created=None, flags=0, tool='calfile 1'):
        self.sid = parse_sid(sid)
        self.usercode = norm_usercode(usercode)
        self.sections = list(sections or [])          # [(type, dict)]
        self.created = int(created if created is not None else time.time())
        self.flags = flags
        self.tool = tool
        self.crc = None

    def add(self, typ, d):
        self.sections.append((typ, d))
        return self

    def find(self, typ, rate_hz=None, channel=None):
        for t, d in self.sections:
            if t != typ:
                continue
            if rate_hz is not None and d.get('rate_hz', 0) not in (0, rate_hz):
                continue
            if channel is not None and d.get('channel') != channel:
                continue
            return d
        return None

    def pick(self, typ, rate_hz):
        """Section for a sample rate as in the core (`cal.c` pick): exact rate, else "any rate" (0), else the nearest
        (on equal distance — the lower one), on a tie — the first in the file. → (section, its rate_hz) or (None, None)."""
        best, key = None, None
        for t, d in self.sections:
            if t != typ or d.get('unknown'):
                continue
            if typ == T_PCLK and not d.get('win_hi', 0) > d.get('win_lo', 0):
                continue                                       # empty window — as in the core (cal.c pick)
            r = int(d.get('rate_hz', 0))
            k = (0,) if r == rate_hz else (1,) if r == 0 else (2, abs(r - rate_hz), r > rate_hz)
            if key is None or k < key:
                best, key = d, k
        return (best, int(best.get('rate_hz', 0))) if best is not None else (None, None)

    def pclk_for(self, rate_hz, rice=False):
        """PCLK position the core will set (`cal_apply.c` pclk_for): pclk sections if the file has them; otherwise
        timing.pclk_* (single-rate file from before T-038). → dict(pclk, section rate_hz, other_rate, source) or None."""
        d, r = self.pick(T_PCLK, rate_hz)
        src = 'pclk'
        if d is None:
            d, r = self.pick(T_TIMING, rate_hz)
            src = 'timing'
            if d is None or not (d.get('pclk_fifo') or d.get('pclk_win_hi')):
                return None
        elif not (d.get('pclk_fifo') or d.get('win_hi')):
            return None
        v = d.get('pclk_rice') if rice and d.get('pclk_rice') else d.get('pclk_fifo', 0)
        return dict(pclk=int(v), rate_hz=r, other_rate=bool(r and r != rate_hz), source=src)

    def lane_table(self, rate_hz=950_000_000):
        """scope8 lane correction on the CPU — same as the core (`cal.c` cal_lane8_build, bit for bit): from the buscorr / lanes
        sections of the rate (chosen like `pick`) and the lut of the same rate. → dict(tab uint16 (8, 2, 256) — code × 16 (q = 4 fraction bits) per lane
        and parity of its index,
        cyc [8], ord [8] (lane of each time slot), used — bits 1 buscorr, 2 lut, 4 lanes) or None (neither buscorr nor lanes — the core applies no correction either)."""
        import numpy as np
        bc, _ = self.pick(T_BUSCORR, rate_hz)
        ln, lr = self.pick(T_LANES, rate_hz)
        if ln is not None and lr not in (0, rate_hz):
            ln = None                                          # lane positions — only for its own rate or "any" (cal.c, F-3)
        if ln is not None and (any(abs(int(c)) > LANES_CYC_MAX for c in ln['cycles']) or
                               ('order' in ln and sorted(ln['order']) != list(range(8)))):
            ln = None                                          # the core does not use such a section (cal.c cal_lanes)
        if bc is None and ln is None:
            return None
        lut, _ = self.pick(T_LUT, rate_hz)
        x = np.arange(256, dtype=np.int64)
        tab = np.zeros((8, 2, 256), np.uint16)
        for l in range(8):
            g = q(bc['gain'][l], 14) if bc is not None else 16384
            g = g or 16384
            o = q(bc['offset'][l], 8) if bc is not None else 0
            for p in (0, 1):
                lq = np.round(np.asarray(lut['corr'][l][p ^ (lut['flip'] & 1)]) * 256).astype(np.int64) if lut is not None else 0
                d = ((x << 8) + lq - 32768) * g
                y = (32768 + ((d + 8192) >> 14) + o + (1 << (7 - L8_Q))) >> (8 - L8_Q)
                tab[l, p] = np.clip(y, 0, 255 << L8_Q)
        return dict(tab=tab, q=L8_Q, cyc=[int(c) for c in (ln['cycles'] if ln is not None else [0] * 8)],
                    ord=[int(c) for c in ((ln or {}).get('order') or ORDER8)],
                    used=(1 if bc is not None else 0) | (2 if lut is not None else 0) | (4 if ln is not None else 0))

    @property
    def name(self):
        return file_name(self.sid, self.usercode)

    def to_bytes(self):
        body = b''
        for t, d in self.sections:
            p = PACK[t](d)
            body += SEC.pack(t, 1, len(p)) + p + b'\0' * (-len(p) % 4)
        total = HDR_SIZE + len(body)
        tool = self.tool.encode()[:12].ljust(12, b'\0')
        h = HDR.pack(MAGIC, VERSION, HDR_SIZE, total, *self.sid, self.usercode, self.created, len(self.sections),
                     self.flags, 0, tool, 0)
        crc = zlib.crc32(body, zlib.crc32(h)) & 0xFFFFFFFF
        self.crc = crc
        return h[:60] + struct.pack('<I', crc) + body

    @classmethod
    def from_bytes(cls, b, check_crc=True):
        b = bytes(b)
        if len(b) < HDR_SIZE:
            raise CalError('shorter than the header')
        magic, ver, hs, total, s0, s1, s2, s3, uc, created, nsec, flags, _res, tool, crc = HDR.unpack_from(b)
        if magic != MAGIC:
            raise CalError('not a calibration file (magic)')
        if ver != VERSION or hs != HDR_SIZE:
            raise CalError('version %d / header %d not supported' % (ver, hs))
        if total > len(b) or total < HDR_SIZE:
            raise CalError('length %d, have %d' % (total, len(b)))
        b = b[:total]
        calc = zlib.crc32(b[HDR_SIZE:], zlib.crc32(b[:60] + b'\0' * 4)) & 0xFFFFFFFF   # CRC of the whole file, CRC field = 0
        if check_crc and calc != crc:
            raise CalError('CRC: file has %08x, computed %08x' % (crc, calc))
        f = cls((s0, s1, s2, s3), uc, created=created, flags=flags, tool=tool.rstrip(b'\0').decode(errors='replace'))
        f.crc = crc
        pos = HDR_SIZE
        for _ in range(nsec):
            if pos + SEC.size > total:
                raise CalError('section past the end of the file')
            t, sv, ln = SEC.unpack_from(b, pos)
            pos += SEC.size
            if pos + ln > total:
                raise CalError('section %d of length %d past the end of the file' % (t, ln))
            p = b[pos:pos + ln]
            pos += ln + (-ln % 4)
            if t not in UNPACK or sv != 1:
                f.sections.append((t, {'unknown': True, 'version': sv, 'raw': p}))   # new type: skipped, not an error
                continue
            if ln < MIN_LEN[t]:
                raise CalError('section %s shorter than %d' % (TYPE_NAMES[t], MIN_LEN[t]))
            f.sections.append((t, UNPACK[t](p)))
        if pos != total:
            raise CalError('extra bytes after the sections: %d' % (total - pos))
        return f

    def summary(self):
        out = dict(name=self.name, sid=sid_hex(self.sid), usercode='%08X' % self.usercode, created=self.created,
                   crc='%08x' % (self.crc or 0), tool=self.tool, sections=[])
        for t, d in self.sections:
            s = {k: v for k, v in d.items() if k not in ('corr', 'raw')}
            if t == T_LUT:
                s['corr_absmax'] = float(abs(d['corr']).max())
            out['sections'].append(dict(type=TYPE_NAMES.get(t, t), **s))
        return out


# ---------- codes → volts ----------

def volts(codes, cal, channel=0, vdiv_idx=None, pwm=None, rate_hz=None, bus=None, parity0=0, probe=None):
    """ADC codes → volts. probe — probe switch position (1/10/100), set by a person; None — volts at the BNC input.
    Order: nonlinearity table (if there is a lut section and the lane `bus` is known — index 0..7 for samples of one lane),
    scale from the scale section; the zero is shifted by the PWM difference per the autozero section."""
    import numpy as np
    x = np.asarray(codes, dtype=float)
    lut = cal.find(T_LUT, rate_hz)
    if lut is not None and bus is not None:
        c = np.asarray(codes).astype(int).clip(0, 255)
        par = (np.arange(c.shape[-1]) + parity0) % 2
        x = x + lut['corr'][bus][par ^ lut['flip'], c]
    sc = cal.find(T_SCALE, channel=channel)
    if sc is None:
        raise CalError('no scale for channel %d' % channel)
    row = next((r for r in sc['rows'] if r['vdiv_idx'] == vdiv_idx), None)
    if row is None:
        raise CalError('no scale for V/div %r' % vdiv_idx)
    zero = row['zero']
    if pwm is not None and pwm != row['pwm']:
        az = cal.find(T_AUTOZERO, channel=channel)
        ar = az and next((r for r in az['rows'] if r['vdiv_idx'] == vdiv_idx), None)
        if not ar:
            raise CalError('PWM differs from the measured scale, and there is no PWM slope (autozero) for V/div %r' % vdiv_idx)
        zero += ar['slope'] * (pwm - row['pwm'])
    v = (x - zero) / row['codes_per_volt']
    return v * probe if probe else v


# ---------- import of already measured data ----------

def from_records(sid, usercode, probe, dc=None, clocks=None, pe=None, lut=None, rate_hz=950_000_000, channel=0,
                 sources=None):
    """dc — tools/scope_dc.py JSON {vdiv: {rows, slope, zero, pwm}} (source volts at the probe, probe — probe setting during measurement);
    clocks — tools/scope_cal.py JSON (clocks.dly/rot, zero/slope/code of the offset PWM 0x71, quality);
    pe — {ring, fifo} PCLK delays; lut — array (8, 2, 256) from tools/scope_lut.py."""
    if probe not in (1, 10, 100):
        raise CalError('probe: probe switch position during scale measurement, 1/10/100 — set by a person')
    f = CalFile(sid, usercode)
    if clocks is not None:
        ck = clocks.get('clocks', clocks)
        t = dict(rate_hz=rate_hz, dly=ck['dly'], rot=ck.get('rot', 0))
        if pe:
            t.update(pclk_ring=pe.get('ring', 0), pclk_fifo=pe.get('fifo', 0))
        f.add(T_TIMING, t)
        if 'zero' in clocks and 'slope' in clocks:
            q_ = clocks.get('quality', {})
            f.add(T_AUTOZERO, dict(channel=channel, coupling=255, rows=[dict(vdiv_idx=clocks.get('vdiv_idx', 7),
                                                                         pwm=clocks['zero'], code=clocks.get('code', 128),
                                                                         slope=clocks['slope'])]))
            if q_:
                f.add(T_METRICS, dict(rate_hz=rate_hz, test_freq_hz=q_.get('f', 0), enob=q_.get('enob', 0),
                                      sfdr=q_.get('sfdr', 0), sinad=q_.get('sinad', 0), amp=q_.get('amp', 0),
                                      skew_ns=q_.get('skew_ns', 0), lut_applied=0, date=f.created))
    elif pe:
        raise CalError('pe without clocks: lane delays unknown')
    if dc:
        rows = []
        for vd, r in sorted(dc.items(), key=lambda kv: int(kv[0])):
            pts = r['rows']
            xs = [p[1] for p in pts]
            ys = [sum(p[2]) / len(p[2]) for p in pts]
            k, z = r['slope'], r['zero']
            dev = max(abs(y - (k * x + z)) for x, y in zip(xs, ys))
            # codes per probe volt → per BNC input volt: with a 10X probe the input sees 10 times less
            rows.append(dict(vdiv_idx=int(vd), points=len(pts), pwm=r['pwm'], codes_per_volt=k * probe, zero=z,
                             max_dev=dev, probe_used=probe))
        f.add(T_SCALE, dict(channel=channel, rows=rows))
    if lut is not None:
        f.add(T_LUT, dict(rate_hz=rate_hz, corr=lut, flip=0))
    note = dict(sources=sources or {}, probe_used=probe, rate_hz=rate_hz, note='built by calfile.from_records from PC records')
    q_ = (clocks or {}).get('quality') or {}
    if q_.get('cycles') and q_.get('mid') and q_.get('amps'):
        # merging lanes into one series (host/dposlib/scope8.merge, mcp2/p1.merge): integer shift, midpoint and amplitude of each lane
        note['merge'] = dict(cycles=q_['cycles'], mid=q_['mid'], amps=q_['amps'], rate_hz=rate_hz)
    f.add(T_NOTE, note)
    return f


def main(argv=None):
    import argparse
    import os
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sp = a.add_subparsers(dest='cmd', required=True)
    s = sp.add_parser('show')
    s.add_argument('file')
    m = sp.add_parser('import')
    m.add_argument('--sid', required=True, help='32 hex (4 SID words, word 0 first)')
    m.add_argument('--usercode', required=True)
    m.add_argument('--probe', type=int, required=True, choices=(1, 10, 100),
                   help='probe switch position during scale measurement (set by a person)')
    m.add_argument('--dc')
    m.add_argument('--clocks')
    m.add_argument('--pe')
    m.add_argument('--lut')
    m.add_argument('--rate', type=int, default=950_000_000)
    m.add_argument('-o', '--out', default='.')
    a = a.parse_args(argv)
    if a.cmd == 'show':
        f = CalFile.from_bytes(open(a.file, 'rb').read())
        print(json.dumps(f.summary(), ensure_ascii=False, indent=1))
        return 0
    ld = lambda p: json.load(open(os.path.expanduser(p))) if p else None
    lut = None
    if a.lut:
        import numpy as np
        lut = np.load(os.path.expanduser(a.lut))
    f = from_records(a.sid, a.usercode, a.probe, dc=ld(a.dc), clocks=ld(a.clocks), pe=ld(a.pe), lut=lut, rate_hz=a.rate,
                     sources={k: getattr(a, k) for k in ('dc', 'clocks', 'pe', 'lut') if getattr(a, k)})
    path = os.path.join(a.out, f.name)
    open(path, 'wb').write(f.to_bytes())
    print(path)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
