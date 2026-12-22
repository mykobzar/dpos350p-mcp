"""F1.4-E: receive delay calibration in the device program (app/core/rxcal*.c; Ch-013, K2).

Two parts:
  - the pure computation rxcal_calc.c built on the PC (ctypes): the choice on device data F1.4 (1000) and F1.4b (850, 950) against the bench result
    F1.4-V (lw_lane_verdict), "glitches everywhere", a narrow window, the file (other sections byte for byte), the write — a refusal at each step, charge < 40 %;
  - the app model (c1model.c: the real fpga_cmds.c, c1_cmds.c, rxcal.c): the RXCAL command in full, application after FPGA_ARM and
    TB_SET, the "glitches everywhere" refusal, charge, busy, failed replacement.
Does not access the device or the ESP module."""
import ctypes as C
import json
import os
import shutil
import struct
import subprocess
import tempfile
import zlib

import pytest

from mcpscope.tools.c1.scen import model as M, scenarios as S, calrx
from mcpscope.tools.l1 import link as L

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
CORE = os.path.join(ROOT, 'mcpscope', 'tools', 'c1', 'app', 'core')
MODEL_HW = os.path.join(ROOT, 'mcpscope', 'tools', 'c1', 'scen', 'model', 'hw.h')
RUNS = {1000000: os.path.join(ROOT, 'mcpscope', 'runs', 'F1.4', 'lane_window'),
        850000: os.path.join(ROOT, 'mcpscope', 'runs', 'F1.4b', 'lw850'),
        950000: os.path.join(ROOT, 'mcpscope', 'runs', 'F1.4b', 'lw950')}
RXCAL = 0x0012
NP = 129
J = 32
REF_N = 12272
RXW = dict(NONE=0, OK=1, NO_STORE=2, BATT=3, NO_SID=4, OLD_BAD=5, TOO_BIG=6, NEW=7, READBACK=8, REPLACE=9, NO_BUILD=11)
RXP_OK, RXP_NARROW, RXP_ALL_BAD = 0, 1, 2


class Edge(C.Structure):
    _fields_ = [('n', C.c_uint32), ('pos', C.c_uint8 * NP), ('bad', C.c_uint32 * NP)]


class Pick(C.Structure):
    _fields_ = [(k, C.c_uint32) for k in ('why', 'edge', 'pos', 'dist', 'margin')] + \
               [(k, C.c_uint32 * 2) for k in ('thr', 'bg', 'usable', 'dist_e', 'pos_e')]


class Band(C.Structure):
    _fields_ = [(k, C.c_uint32) for k in ('bg', 'thr', 'usable', 'nruns')] + [('lo', C.c_uint8 * NP), ('hi', C.c_uint8 * NP)]


W_NEW = C.CFUNCTYPE(C.c_int, C.c_char_p, C.POINTER(C.c_uint8), C.c_uint32)
R_NEW = C.CFUNCTYPE(C.c_int, C.c_char_p, C.POINTER(C.c_uint8), C.c_uint32, C.POINTER(C.c_uint32))
REPL = C.CFUNCTYPE(C.c_int, C.c_char_p)


class Store(C.Structure):
    _fields_ = [('write_new', W_NEW), ('read_new', R_NEW), ('replace', REPL), ('remove_new', REPL)]


@pytest.fixture(scope='module')
def calc(tmp_path_factory):
    d = tmp_path_factory.mktemp('rxcalc')
    for f in ('rxcal_calc.c', 'rxcal.h'):
        shutil.copy(os.path.join(CORE, f), d)
    shutil.copy(MODEL_HW, d)
    so = str(d / 'rxcalc.so')
    subprocess.run(['gcc', '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-shared', '-fPIC', '-I' + str(d),
                    str(d / 'rxcal_calc.c'), '-o', so], check=True)
    lib = C.CDLL(so)
    lib.rxcal_glitches.restype = C.c_uint32
    lib.rxcal_pick_lane.restype = C.c_uint32
    lib.rxcal_file_check.restype = C.c_uint32
    lib.rxcal_sec_get.restype = C.c_uint32
    lib.rxcal_store_run.restype = C.c_uint32
    lib.rxcal_file_crc.restype = C.c_uint32
    return lib


# ---------------------------------------------------------------- device data
def device_edge(calc, rate, lane):
    """The bench "up" pass (step 8, 2 frames) → Edge: glitches by the second difference per position, normalized to 12 272 samples."""
    r = json.load(open(os.path.join(RUNS[rate], 'lane_window_L%d_raw.json' % lane)))
    acc = {}
    for row in r['rows']:
        if row['pas'] != 'up':
            continue
        b = bytes.fromhex(row['data'])
        a = acc.setdefault(row['pos'], [0, 0])
        a[0] += calc.rxcal_glitches(b, len(b), J)
        a[1] += len(b)
    e = Edge()
    e.n = len(acc)
    for i, p in enumerate(sorted(acc)):
        e.pos[i] = p
        e.bad[i] = (acc[p][0] * REF_N + acc[p][1] // 2) // acc[p][1]
    return e


def stand_verdict(rate, lane):
    """The F1.4-V bench result per lane: lw_lane_verdict on the summary table (as in the F1.4-V analysis)."""
    s = json.load(open(os.path.join(RUNS[rate], 'lane_window_summary.json')))
    tab = s['lanes'][str(lane)]['table']
    pas = {p: [(x['pos'], x['mean']) for x in rows] for p, rows in tab.items()}
    return S.lw_lane_verdict(pas, s['step'])


@pytest.mark.parametrize('rate', sorted(RUNS))
def test_pick_on_device_data_matches_f14v(calc, rate):
    """The device program choice on raw device frames matches the F1.4-V bench result within the sweep step (8): bands — per
    stretch, position — the difference only from "band edge ±step" (Ch-013 K2) and the middle against maximin; lane 4 at 850 — the bench
    passes disagree (No. 270), only our "no band" is compared."""
    rows = []
    for ln in range(8):
        e = device_edge(calc, rate, ln)
        b = Band()
        calc.rxcal_band(C.byref(e), C.byref(b))
        runs = [(b.lo[i], b.hi[i]) for i in range(b.nruns)]
        p = Pick()
        assert calc.rxcal_pick_lane(C.byref(e), None, 8, C.byref(p)) == RXP_OK
        v = stand_verdict(rate, ln)
        rows.append((ln, runs, v['band'], p.pos, v['suggest'], p.margin))
        assert b.bg <= 120 and p.edge == 0 and p.dist >= 16
        if rate == 850000 and ln == 4:          # No. 270: the bench passes disagree; after F1.4-D (common range) the bench has a band
            assert runs == [] and (not v['agree'] or v['band'] == [(0, 0)])   # "0…0" in one position, we have no band
            continue
        assert v['agree'], rows[-1]
        near = lambda x, y: x[0] <= y[1] + 8 and y[0] <= x[1] + 8
        assert all(any(near(x, y) for y in v['band']) for x in runs), rows[-1]
        assert all(any(near(x, y) for y in runs) for x in v['band']), rows[-1]
        assert abs(p.pos - v['suggest']) <= 8, rows[-1]
    print('\n'.join('%d: %s | %s | %d %s | %d' % r for r in rows))


def mk_edge(vals, step=4):
    e = Edge()
    ps = list(range(0, 128, step)) + ([127] if 127 % step else [])
    e.n = len(ps)
    for i, p in enumerate(ps):
        e.pos[i] = p
        e.bad[i] = vals(p)
    return e


def test_all_bad_refused(calc):
    """Glitches "everywhere" on both edges — refusal (RXP_ALL_BAD); on one edge — the other is taken."""
    bad = mk_edge(lambda p: 900)
    good = mk_edge(lambda p: 2 if p < 60 or p > 90 else 3000)
    p = Pick()
    assert calc.rxcal_pick_lane(C.byref(bad), C.byref(bad), 4, C.byref(p)) == RXP_ALL_BAD
    assert calc.rxcal_pick_lane(C.byref(bad), None, 4, C.byref(p)) == RXP_ALL_BAD
    assert calc.rxcal_pick_lane(C.byref(bad), C.byref(good), 4, C.byref(p)) == RXP_OK and p.edge == 1


def test_narrow_is_reset_values(calc):
    """Margin < 16 after ±step — the lane is "not calibrated": reset values (edge 0, position 0), the margin in margin."""
    e = mk_edge(lambda p: 2000 if p % 24 < 4 else 5)               # bands every 24 positions: after ±4 — 12…16 clean ones each
    p = Pick()
    assert calc.rxcal_pick_lane(C.byref(e), C.byref(e), 4, C.byref(p)) == RXP_NARROW
    assert (p.edge, p.pos) == (0, 0) and p.margin < 16


# ---------------------------------------------------------------- file
SID = (0x11111111, 0x22222222, 0x33333333, 0x44444444)


def sec(t, ver, data):
    return struct.pack('<HHI', t, ver, len(data)) + data + b'\0' * (-len(data) % 4)


def cal_file(secs, sid=SID, uc=M.MODEL_BUILD, tool=b'calproc'):
    body = b''.join(secs)
    h = struct.pack('<IIHHI4IIIHHI12sI', 0x534F5044, 0x004C4143, 1, 64, 64 + len(body), *sid, uc, 1764700000, len(secs), 0, 0,
                    tool.ljust(12, b'\0'), 0)
    crc = zlib.crc32(h[:60] + b'\0\0\0\0' + body) & 0xFFFFFFFF
    return h[:60] + struct.pack('<I', crc) + body


def parse(f):
    n = struct.unpack_from('<H', f, 40)[0]
    out, k = [], 64
    for _ in range(n):
        t, v, l = struct.unpack_from('<HHI', f, k)
        out.append((t, v, f[k:k + 8 + l + (-l % 4)]))
        k += 8 + l + (-l % 4)
    assert k == len(f)
    return out


def rxsec(rate_hz, dly, edge, early=0, flags=3, method=1, margin=(255,) * 8):
    return struct.pack('<I8sBBBB8s', rate_hz, bytes(dly), edge, early, flags, method, bytes(margin))


OLD = cal_file([sec(1, 1, bytes(range(32))), sec(8, 1, struct.pack('<I8sB3x', 850000000, bytes([9] * 8), 0x0F)),
                sec(9, 1, bytes(range(16))), sec(8, 2, rxsec(500000000, [1] * 8, 1)), sec(7, 1, b'{"note":"x"}')])


def build(calc, old, secs):
    out = C.create_string_buffer(65536)
    n = C.c_uint32()
    sid = (C.c_uint32 * 4)(*SID)
    raw = b''.join(secs)
    o = C.create_string_buffer(old, len(old)) if old else None
    r = calc.rxcal_file_build(o, len(old) if old else 0, sid, M.MODEL_BUILD, raw, len(secs), out, 65536, C.byref(n))
    assert r == 0
    return out.raw[:n.value]


def test_file_only_rxdelay_changes(calc):
    """The new file: sections 1, 9, 7 and section 8 of another frequency — byte for byte and in the previous order; section 8 at 850 replaced; new 950/1000
    added; the header — the previous one, except the length, the number of sections and the CRC; the file check — OK."""
    new = [rxsec(r * 1000, [10 + i for i in range(8)], 0x44) for r in (850000, 950000, 1000000)]
    f = build(calc, OLD, new)
    old_s, new_s = parse(OLD), parse(f)
    keep = [x for x in old_s if not (x[0] == 8 and struct.unpack_from('<I', x[2], 8)[0] == 850000000)]
    assert new_s[:len(keep)] == keep
    assert [x[2][8:] for x in new_s[len(keep):]] == new and all(x[:2] == (8, 2) for x in new_s[len(keep):])
    assert f[:12] == OLD[:12] and f[16:40] == OLD[16:40] and f[42:60] == OLD[42:60]
    sid = (C.c_uint32 * 4)(*SID)
    assert calc.rxcal_file_check(f, len(f), sid, M.MODEL_BUILD) == 0
    assert struct.unpack_from('<I', f, 60)[0] == zlib.crc32(f[:60] + b'\0' * 4 + f[64:]) & 0xFFFFFFFF
    s = (C.c_uint8 * 24)()
    assert calc.rxcal_sec_get(f, len(f), 950000000, s) == 2 and bytes(s) == new[1]
    assert calc.rxcal_sec_get(OLD, len(OLD), 850000000, s) == 1 and bytes(s)[12:] == b'\x0f' + b'\0' * 11   # v1: "not verified"
    assert calc.rxcal_file_check(f, len(f), (C.c_uint32 * 4)(1, 2, 3, 4), M.MODEL_BUILD) == 4       # a foreign SID
    assert calc.rxcal_file_check(f, len(f), sid, 0xC402) == 5                                          # a foreign build
    bad = bytearray(f)
    bad[100] ^= 1
    assert calc.rxcal_file_check(bytes(bad), len(bad), sid, M.MODEL_BUILD) == 3


# ---------------------------------------------------------------- write (Ch-013)
class FakeDisk:
    """Disk: the previous file and our own .new; a failure at step fail (write, write_half, readback_bad, read_err, replace)."""

    def __init__(self, old, fail=None):
        self.main, self.new, self.fail, self.ops = old, None, fail, []
        self.st = Store(W_NEW(self.w), R_NEW(self.r), REPL(self.rep), REPL(self.rm))

    def w(self, name, p, n):
        self.ops.append('write_new')
        if self.fail == 'write':
            return -1
        data = C.string_at(p, n)
        if self.fail == 'write_half':
            self.new = data[:n // 2]
            return -1
        self.new = data
        return 0

    def r(self, name, p, cap, n):
        self.ops.append('read_new')
        if self.fail == 'read_err' or self.new is None:
            return -1
        d = bytearray(self.new)
        if self.fail == 'readback_bad':
            d[len(d) // 2] ^= 1
        C.memmove(p, bytes(d), len(d))
        n[0] = len(d)
        return 0

    def rep(self, name):
        self.ops.append('replace')
        if self.fail == 'replace':
            return -1
        self.main, self.new = self.new, None
        return 0

    def rm(self, name):
        self.ops.append('remove_new')
        self.new = None
        return 0


def store(calc, disk, data, pct):
    tmp = C.create_string_buffer(65536)
    return calc.rxcal_store_run(C.byref(disk.st), b'CAL/x.cal', data, len(data), pct, tmp, 65536)


@pytest.mark.parametrize('fail, code', [('write', 'NEW'), ('write_half', 'NEW'), ('readback_bad', 'READBACK'),
                                        ('read_err', 'READBACK'), ('replace', 'REPLACE')])
def test_store_failure_keeps_old(calc, fail, code):
    """A failure at each step — the previous file is the same; our own .new is removed on any failure, also after a failed replacement (
    "no copies", F1.4-Z); no copies."""
    new = build(calc, OLD, [rxsec(850000000, [5] * 8, 0)])
    d = FakeDisk(OLD, fail)
    assert store(calc, d, new, 70) == RXW[code]
    assert d.main == OLD
    assert d.new is None and d.ops[-1] == 'remove_new'
    if fail != 'replace':
        assert 'replace' not in d.ops


def test_store_ok_order(calc):
    new = build(calc, OLD, [rxsec(850000000, [5] * 8, 0)])
    d = FakeDisk(OLD)
    assert store(calc, d, new, 40) == RXW['OK']
    assert d.main == new and d.new is None and d.ops == ['write_new', 'read_new', 'replace']


@pytest.mark.parametrize('pct', [0, 10, 30, 39])
def test_store_low_battery_writes_nothing(calc, pct):
    d = FakeDisk(OLD)
    assert store(calc, d, b'x' * 64, pct) == RXW['BATT'] and d.ops == [] and d.main == OLD


def test_no_store_no_write(calc):
    tmp = C.create_string_buffer(64)
    assert calc.rxcal_store_run(None, b'n', b'x' * 8, 8, 100, tmp, 64) == RXW['NO_STORE']


def test_name(calc):
    b = C.create_string_buffer(64)
    calc.rxcal_name(b, 64, (C.c_uint32 * 4)(0x0123ABCD, 0, 0xFFFFFFFF, 0x10), 0xF101)
    assert b.value == b'CAL/0123ABCD00000000FFFFFFFF00000010_0000F101.cal'


# ---------------------------------------------------------------- app model
@pytest.fixture(scope='module')
def exe(tmp_path_factory):
    return M.build(cache=str(tmp_path_factory.mktemp('c1model')))


@pytest.fixture
def m(exe):
    link = M.ModelLink(exe=exe)
    link.ctl(23, 0, 0, 0, 1)                     # the line follows the counter (the sign after the FPGA design fix, F1.4-A)
    link.ctl(21, 0, 30, 0)                       # F2-O: the data line does not move the sampling (No. 240/248 — it moves the latch); otherwise K3 "fixes" it
    for ln in range(8):                          # F1.4-O: the reset values of the BASE F101 lines — 0 (DAT_DLY, No. 274); the model defaults to 64
        link.ctl(20, ln, 0)
    link.ctl(37, 1)                              # F1.4-L: CLK0 as on the device — at 950 MS/s 94 999 997 Hz
    o = link.request(S.FPGA_ARM, struct.pack('<I', M.MODEL_BUILD))
    assert struct.unpack_from('<I', o)[0] == 1
    yield link
    link.close()


def boot(m, f):
    m._x(2, bytes([29]) + (f or b''))


def disk_set(m, f):
    m._x(2, bytes([32]) + (f or b''))


def disk(m):
    d = m.ctl(31)
    ll = struct.unpack_from('<H', d, 6)[0]
    log = d[8:8 + ll].decode()
    n = struct.unpack_from('<I', d, 8 + ll)[0]
    return dict(main=bool(d[0]), new=bool(d[1]), ops=struct.unpack_from('<I', d, 2)[0], log=log, file=d[12 + ll:12 + ll + n])


def rx_regs(m):
    o = m.ctl(33)
    return dict(edge=o[0], early=o[1], pos=list(o[2:10]), line=list(o[10:18]))


def status(m):
    o = m.request(RXCAL, bytes([0]))
    return dict(state=o[0], write=o[6], apply=o[7], frames=struct.unpack_from('<I', o, 8)[0], id=struct.unpack_from('<I', o, 12)[0],
                ksps=struct.unpack_from('<I', o, 16)[0], secs=[o[24 + 24 * i:48 + 24 * i] for i in range(3)])


def run(m, step=8, reps=1, polls=100000):
    m.request(RXCAL, bytes([1, step, reps]))
    r = m.ctl(26, *struct.pack('<I', polls))
    return status(m), r[4]


def gen_off_ch1_coarse(m):
    st = m.request(S.FPGA_STATUS)
    return st[130] == 0 and S.r16(m, 0x0300, 1)[0] == 0


BANDS = [(2, 0, 30, 50, 30), (6, 0, 0, 60, 30), (6, 1, 90, 127, 30), (5, 0, 100, 127, 40), (5, 1, 0, 20, 40)]


def test_model_calibrate_write_apply(m):
    """RXCAL in full on the model: bands per edge → choice, check, file (other sections byte for byte), write .new → read → replace,
    application; then after TB_SET 950000 — the values of section 950, after TB_SET at a frequency without a section — the reset values."""
    old = cal_file([sec(1, 1, bytes(range(32))), sec(9, 1, bytes(range(16)))])
    boot(m, old)
    disk_set(m, old)
    for b in BANDS:
        m.ctl(36, *b)
    st, busy = run(m)
    assert not busy and st['state'] == 2 and st['write'] == RXW['OK'] and st['apply'] == 1
    d = disk(m)
    assert d['main'] and not d['new'] and d['log'] == 'write_new;read_new;replace;'
    secs = parse(d['file'])
    assert secs[:2] == parse(old) and [x[:2] for x in secs[2:]] == [(8, 2)] * 4 + [(1, 2)] * 4   # F2-O: + sections 1 "timing"
    assert st['id'] == struct.unpack_from('<I', d['file'], 60)[0]
    for i, rate in enumerate((850000000, 950000000, 1000000000, 800000000)):   # Sh4: the fourth clock — 800 (captured first)
        rate_hz, dly, edge, early, flags, method, margin = struct.unpack('<I8sBBBB8s', secs[2 + i][2][8:])
        assert (rate_hz, early, flags, method) == (rate, 0, 9, 1) and (i == 3 or secs[2 + i][2][8:] == st['secs'][i])   # Sh4: flags 9 = taken + "full scale"; no "verified" — BASE does not assemble the word
        if rate == 800000000:                         # Sh4: the band model — for 850…1000; at 800 we check only that the section is taken and the lane 2 position is chosen
            assert edge & 4 and dly[2] == 63, (edge, list(dly))
            continue
        assert edge == 0x64 and dly[2] == 63 and dly[6] == 44 and dly[5] == 75, (edge, list(dly))
        assert all(margin[k] >= 16 for k in range(8))
    assert gen_off_ch1_coarse(m)
    S.tb_set(m, 950000)
    r = rx_regs(m)
    assert r['edge'] == 0x64 and r['pos'] == list(secs[3][2][12:20]) and r['early'] == 0 and status(m)['apply'] == 1
    S.tb_set(m, 900000)
    r = rx_regs(m)
    assert (r['edge'], r['pos'], r['early'], status(m)['apply']) == (0, [0] * 8, 0, 2)


def test_model_all_bad_marks_lane_and_continues(m):
    """P-3v: "glitches everywhere" of a lane on both edges (at all clocks) — the lane is "not calibrated" at each clock, the calibration does not stop: the file
    is written, the clocks are not "verified", the other lanes are valid; generator off, CH1 — the coarsest (the former refusal by stopping — before P-3v)."""
    disk_set(m, None)
    m.ctl(36, 3, 0, 0, 127, 50)
    m.ctl(36, 3, 1, 0, 127, 50)
    st, busy = run(m)
    assert not busy and st['state'] == 2 and st['write'] == RXW['OK']
    secs = calrx.parse_status(m.request(RXCAL, bytes([0])))['sections']
    assert len(secs) == 4 and all(not s['verified'] and not s['lanes'][3]['calibrated'] for s in secs)
    assert all(s['lanes'][l]['calibrated'] for s in secs for l in range(8) if l != 3)
    assert 'NOT calibrated' in calrx.job_why(m)[0] and '3(P)' in calrx.job_why(m)[0]
    assert gen_off_ch1_coarse(m)


def test_model_low_battery(m):
    """< 40 %: the start does not begin; a charge drop during the sweep — stop without a write."""
    m.ctl(27, 39)
    with pytest.raises(L.DeviceError):
        m.request(RXCAL, bytes([1, 8, 1]))
    assert status(m)['state'] == 0
    m.ctl(27, 70)
    m.request(RXCAL, bytes([1, 8, 1]))
    m.ctl(26, *struct.pack('<I', 40))
    m.ctl(27, 30)
    m.ctl(26, *struct.pack('<I', 100000))
    st = status(m)
    assert st['state'] == 3 and st['write'] == RXW['NONE'] and disk(m)['ops'] == 0 and gen_off_ch1_coarse(m)


def test_model_busy_and_stop(m):
    """While the sweep runs — register writes, TB_SET, generator, capture — E_BUSY; the state is readable; stop — generator off."""
    m.request(RXCAL, bytes([1, 8, 1]))
    m.ctl(26, *struct.pack('<I', 20))
    for cmd, p in ((S.REGW16, b'\x00\x01\x00'), (0x0110, struct.pack('<IBBBBI', 850000, 0xFF, 0, 0, 0, 0)), (0x0F5D, b'\x01'),
                   (S.CAPTURE, struct.pack('<B3xIII', 1, 2, 100, 0)), (S.FPGA_ARM, struct.pack('<I', M.MODEL_BUILD))):
        with pytest.raises(L.DeviceError) as x:
            m.request(cmd, p)
        assert x.value.status == 7
    assert status(m)['state'] == 1
    m.request(RXCAL, bytes([2]))
    m.ctl(26, *struct.pack('<I', 10))
    assert status(m)['state'] == 4 and gen_off_ch1_coarse(m) and disk(m)['ops'] == 0


def test_model_replace_fails_old_stays(m):
    """The replacement failed — the previous file is on disk; the app applies the previous one (the values of its section, not the new ones)."""
    old = cal_file([sec(8, 2, rxsec(1000000000, [7] * 8, 0x01))])
    boot(m, old)
    disk_set(m, old)
    m.ctl(30, 1, 4)
    st, _ = run(m)
    dk = disk(m)
    assert st['state'] == 2 and st['write'] == RXW['REPLACE'] and dk['file'] == old
    assert not dk['new'] and dk['log'].endswith('replace;remove_new;')   # .new removed after a replacement failure too
    r = rx_regs(m)
    assert (r['edge'], r['pos']) == (0x01, [7] * 8) and st['ksps'] == 1000000


def test_model_apply_after_arm_and_tb(m):
    """Rule 3: the file from the loader → after TB_SET and after FPGA_ARM — the frequency section; a foreign SID — reset values."""
    f = cal_file([sec(8, 2, rxsec(950000000, [3, 13, 23, 33, 43, 53, 63, 73], 0x81, early=0)),
                  sec(8, 1, struct.pack('<I8sB3x', 850000000, bytes([100] * 8), 0x02))])
    boot(m, f)
    S.tb_set(m, 950000)
    assert rx_regs(m)['pos'] == [3, 13, 23, 33, 43, 53, 63, 73] and rx_regs(m)['edge'] == 0x81
    m.request(S.FPGA_ARM, struct.pack('<I', M.MODEL_BUILD))
    assert rx_regs(m)['pos'] == [3, 13, 23, 33, 43, 53, 63, 73] and status(m)['apply'] == 1
    S.tb_set(m, 850000)                                     # version 1: applied, "not verified"
    assert rx_regs(m)['pos'] == [100] * 8 and rx_regs(m)['edge'] == 0x02
    caps = json.loads(m.request(0x0010))
    assert caps['rx_cal']['apply'] == 'applied' and caps['commands']['RXCAL']['cmd'] == RXCAL
    boot(m, cal_file([sec(8, 2, rxsec(950000000, [9] * 8, 0))], sid=(1, 2, 3, 4)))
    S.tb_set(m, 950000)
    assert rx_regs(m)['pos'] == [0] * 8 and status(m)['apply'] == 2


# ---------------------------------------------------------------- F1.4-E review
def last_w(m, a):
    v = None
    for aa, vv in m.writes():
        if aa == a:
            v = vv
    return v


def test_rev_client_change_mid_run_gen_and_relay_off(m):
    """F1.4-E check item 1 (independent model rev_disc.py): a new ESP module client in the middle of the sweep (esp_link.c take → fpga_cmds_reset) —
    the calibration is stopped, generator 0x0900 = 0 and CH1 0x0300 = 0 are written before the admission is cleared, no disk write."""
    m.request(RXCAL, bytes([1, 8, 1]))
    m.ctl(26, *struct.pack('<I', 6))
    assert last_w(m, 0x0900) == 1 and last_w(m, 0x0300) >= 7         # generator on, CH1 from 100 mV/div (Sh4: the selection goes towards span ≥ 200 — finer)
    m.ctl(40)
    r = m.ctl(26, *struct.pack('<I', 100))
    o = m.request(RXCAL, bytes([0]))
    assert r[4] == 0 and o[0] == 4 and 'client' in json.loads(m.request(0x0010))['rx_cal']['job_why']
    assert last_w(m, 0x0900) == 0 and last_w(m, 0x0300) == 0 and disk(m)['ops'] == 0
    assert m.counters()['gen_on'] == 0


def test_rev_client_change_gen_sine_from_pc(m):
    """The generator switched on from the PC (GEN_SINE) is also switched off on a client change (fpga_cmds_reset → fpga_gen_safe)."""
    m.request(0x0F5D, b'\x01')
    S.w16(m, 0x0300, [7])
    m.ctl(40)
    assert last_w(m, 0x0900) == 0 and last_w(m, 0x0300) == 0 and m.counters()['gen_on'] == 0


def test_rev_gen_off_stops_calibration(m):
    """Review: switching the generator off always works (GEN_OFF and GEN_SINE 0) and stops the calibration."""
    for cmd, p in ((0x0F5B, b''), (0x0F5D, b'\x00')):
        m.request(RXCAL, bytes([1, 8, 1]))
        m.ctl(26, *struct.pack('<I', 6))
        assert status(m)['state'] == 1 and last_w(m, 0x0900) == 1
        m.request(cmd, p)
        st = status(m)
        assert st['state'] == 4 and gen_off_ch1_coarse(m) and disk(m)['ops'] == 0


def test_rev_safe95_refuses_rate(m):
    """Review item 2: MS5351M did not confirm the clock (SAFE95, 95 MHz) — the calibration refuses, data do not go into a section of another frequency."""
    m.ctl(34, 1)
    st, _ = run(m)
    assert st['state'] == 3 and st['secs'] == [bytes(24)] * 3 and disk(m)['ops'] == 0
    o = m.request(RXCAL, bytes([0]))
    assert o[2] == 3                                          # refusal at the first clock (Sh4: 800 is captured first — index 3)


def test_rev_safe95_tb_set_applies_95_section(m):
    """TB_SET with SAFE95: clock 95 MHz — the 950 MS/s section is applied, not the section of the requested frequency."""
    boot(m, cal_file([sec(8, 2, rxsec(950000000, [9] * 8, 0)), sec(8, 2, rxsec(1000000000, [44] * 8, 0))]))
    m.ctl(34, 1)
    o = m.request(0x0110, struct.pack('<IBBBBI', 1000000, 0xFF, 0, 0, 0, 0))
    assert o[8] == 4 and rx_regs(m)['pos'] == [9] * 8 and status(m)['ksps'] == 950000


@pytest.mark.parametrize('kind', ['range', 'flags'])
def test_rev_file_values_checked(m, kind):
    """Review: the file values are checked (a line > 127 — not masked), a section without the "taken" bit — reset values."""
    dly = [5, 6, 7, 200, 9, 10, 11, 12] if kind == 'range' else [5] * 8
    boot(m, cal_file([sec(8, 2, rxsec(950000000, dly, 0x0F, flags=0 if kind == 'flags' else 3))]))
    S.tb_set(m, 950000)
    r = rx_regs(m)
    assert r['pos'] == [0] * 8 and r['edge'] == 0 and status(m)['apply'] == 2


def test_rev_margin_below_16_lane_reset(m):
    """Review: a lane with margin < 16 ("not calibrated") gets the reset values, the others — from the section."""
    mg = [40, 40, 15, 40, 0, 40, 40, 40]
    boot(m, cal_file([sec(8, 2, rxsec(950000000, [20] * 8, 0xFF, early=0x14, margin=mg))]))
    S.tb_set(m, 950000)
    r = rx_regs(m)
    assert r['pos'] == [20, 20, 0, 20, 0, 20, 20, 20] and r['edge'] == 0xEB and r['early'] == 0 and status(m)['apply'] == 1


def test_rev_build_32bit(m):
    """Review: the build number is 32-bit, as at the loader (ldr_apps.c a_hex(d->build, 8)); the high bits differ — the file is not ours."""
    b32 = 0x00070000 | M.MODEL_BUILD
    boot(m, cal_file([sec(8, 2, rxsec(950000000, [9] * 8, 0))], uc=b32))
    m.ctl(35, *struct.pack('<I', b32))
    S.tb_set(m, 950000)
    assert rx_regs(m)['pos'] == [9] * 8
    m.ctl(35, *struct.pack('<I', 0x00080000 | M.MODEL_BUILD))
    S.tb_set(m, 950000)
    assert rx_regs(m)['pos'] == [0] * 8 and status(m)['apply'] == 2
    m.ctl(35, *struct.pack('<I', 0x0000ABCD))                  # the loader loaded another FPGA design (the ESP module changed it): do not write
    m.ctl(30, 1, 0)
    st, _ = run(m)
    assert st['state'] == 2 and st['write'] == RXW['NO_BUILD'] and disk(m)['ops'] == 0


def test_rev_tb_set_error_when_apply_fails(m):
    """Review: the values after TB_SET were not set (the step queue does not move the counter) — TB_SET answers with an error, not OK."""
    boot(m, cal_file([sec(8, 2, rxsec(950000000, [30] * 8, 0))]))
    m.ctl(21, 0xFF, 30, 2)                                     # neither "later" nor "earlier" steps have any effect
    with pytest.raises(L.DeviceError) as x:
        m.request(0x0110, struct.pack('<IBBBBI', 950000, 0xFF, 0, 0, 0, 0))
    assert x.value.status == S.E_STATE and status(m)['apply'] == 3


def test_l_clk0_not_exact_950_calibrates(m):
    """F1.4-L (device): at 950 MS5351M gives CLK0 = 94 999 997 Hz — the clock is compared in kS/s with rounding,
    the calibration passes all three clocks; section 950 is taken."""
    m.ctl(30, 0, 0)
    S.tb_set(m, 950000)
    assert m.counters()['clk_hz'] == 94999997
    st, _ = run(m)
    assert st['state'] == 2, st
    assert [struct.unpack_from('<I', x)[0] for x in st['secs']] == [850000000, 950000000, 1000000000]


def test_o_reset_values_from_design(exe):
    """F1.4-O (No. 307): the reset values — from the FPGA design itself, read at admission before the first application (F14A: lines 88). No file —
    the lines stay 88; a lane with margin < 16 — 88, the others — from the section; a new FPGA_ARM of the same build does not change the reset values."""
    link = M.ModelLink(exe=exe)
    try:
        link.ctl(23, 0, 0, 0, 1)
        link.ctl(37, 1)
        for ln in range(8):
            link.ctl(20, ln, 88)                     # FPGA design reset values (like F14A)
        o = link.request(S.FPGA_ARM, struct.pack('<I', M.MODEL_BUILD))
        assert struct.unpack_from('<I', o)[0] == 1
        S.tb_set(link, 950000)
        assert rx_regs(link)['pos'] == [88] * 8 and status(link)['apply'] == 2
        mg = [40, 40, 15, 40, 40, 40, 40, 40]
        boot(link, cal_file([sec(8, 2, rxsec(950000000, [20] * 8, 0x04, margin=mg))]))
        S.tb_set(link, 950000)
        assert rx_regs(link)['pos'] == [20, 20, 88, 20, 20, 20, 20, 20] and rx_regs(link)['edge'] == 0
        link.request(S.FPGA_ARM, struct.pack('<I', M.MODEL_BUILD))   # the lines are not 88 now — the reset values are the previous ones
        boot(link, None)
        S.tb_set(link, 850000)
        assert rx_regs(link)['pos'] == [88] * 8
    finally:
        link.close()


def test_o_osnova_reset_zero_unchanged(m):
    """BASE F101 (line reset 0): without a file — 0, as before F1.4-O."""
    for ln in range(8):
        m.ctl(20, ln, 30)
    S.tb_set(m, 950000)
    assert rx_regs(m)['pos'] == [0] * 8 and rx_regs(m)['edge'] == 0 and rx_regs(m)['early'] == 0
