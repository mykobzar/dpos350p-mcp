"""P-9 B1a: SERIES_ARM 0x0240 / SERIES_STAT 0x0241 / SERIES_STOP 0x0243 byte by byte per Ch-036 — the app protocol spec on the PC bus
model with the real app files (series.c, series_acct.c, fpga_cmds.c, c1_cmds.c, proto.c) and the model of the FAST private part
(c1model.c: re-arm 0x0601, upload without a request 0x0A2B, count 0x0654). The CSI ring here is a model substitute (slot "next in order",
like fpga_csi.c); the ring itself with the interrupt — the bench host/tests/test_series_level_pending.py."""
import json
import struct

import pytest

from mcpscope.tools.c1.scen import f2frame as F, model as M, scenarios as S
from mcpscope.tools.l1 import link as L

ARM, STAT, STOP, READ = 0x0240, 0x0241, 0x0243, 0x0242
FAST_FRAME, CH_SET = 0x0F5E, 0x0100
E_BAD_LEN, E_BAD_ARG, E_UNSUPPORTED, E_BUSY, E_STATE = 2, 4, 5, 7, 8
STAT_F = ('id', 'state', 'reason', 'flags', 'ready', 'total', 'missed', 'doubtful', 'bit3', 'bit4', 'bit6', 'bad_hdr', 'gaps',
          'csi_lost', 'elapsed_us', 'ts_first', 'ts_last', 'fifo', 'bufa_max_us', 'vs_gap_max_us', 'fd_min', 'fd_max', 'ksps',
          'irq_flags', 'lat_max_ticks', 'cnt_used', 'itnl_zero', 'fd_n', 'fd_zero', 'cnt_raw', 'fd_raw', 'misc_before', 'misc_after',
          'csi_en', 'frm_clk_cnt',                # 96…139 — the P-9 B tail
          'fm_lost', 'fm_n', 'fp_min', 'fp_max', 'fp_n')                    # 140…156 — P-9 M


def arm_req(n, pre, post, mode=1, flags=0, bits=0, rsv=0, aw=0, lim=0, hold=0, per=0):
    return struct.pack('<IIIBBBBIIII', n, pre, post, mode, flags, bits, rsv, aw, lim, hold, per)


def stat_of(b):
    assert len(b) == 176                                       # P-10 Z1: + 160…175 CH1 input at arming (Ch-037)
    return dict(zip(STAT_F, struct.unpack_from('<IBBH11IQQ23I', b)))


def code(fn):
    try:
        fn()
    except L.DeviceError as e:
        return e.status, e.detail
    return 0, 0


def run(m, steps=2000, us=200):
    b = m.ctl(80, *struct.pack('<II', steps, us))
    return b[0]


def events(m):
    b = m.ctl(82)
    n = struct.unpack_from('<I', b)[0]
    return n, [(struct.unpack_from('<H', b, k)[0], b[k + 2:k + 18]) for k in range(4, len(b), 18)]


@pytest.fixture
def fast():
    m = M.ModelLink()
    m.set_design(M.D_FAMILY, caps=M.CAPS_FAST)
    ok, _ = S.arm(m, S.Ctx(writes=True, build=M.MODEL_BUILD, log=lambda s: None))
    assert ok
    S.tb_set(m, 950000)
    m.set_fast_signal()
    F.setup(m, 64, 100, lvl=129, hyst=2)     # event (sine edge), segment 3 072, N segments 1 — the PC path (Ch-036)
    yield m
    m.close()


def test_example_2_1_bytes(fast):
    """Ch-036: the request byte by byte as recorded; the answer byte by byte the same ("will fit" 938 = 640 + 298: two chunks, P-9 B1b)."""
    req = M.frame(ARM, 1, arm_req(500, 24320, 24304, lim=10000))
    assert req.hex(' ') == ('a5 35 02 00 40 02 01 00 00 00 20 00 00 00 07 5c f4 01 00 00 00 5f 00 00 f0 5e 00 00 01 00 00 00 '
                            '00 00 00 00 10 27 00 00 00 00 00 00 00 00 00 00 9b 24 69 f7')
    fast.seq = 1
    r = fast.raw(req)
    assert len(r) == 1 and r[0]['status'] == 0
    want = bytes.fromhex('01000000 005f0000 f05e0000 00be0000 aa030000 f4010000 f005 ef05 0800 01 08 00c00000 00000000')
    got = r[0]['payload']
    assert got[:40] == want and M.frame(ARM, 1, got[:40], flags=1)[-4:].hex(' ') == '4e fd 78 b7'
    assert got[40:] == struct.pack('<I', 32)                    # P-10 Z1 (Ch-037): + the default pause 0x0A30


def test_series_to_done_safe_state_and_events(fast):
    """N = 5, normal: the answer before the capture (state "waiting"), frames by interrupt, "ready" at N, output off and the FPGA design
    stopped at the end (app protocol spec, safety rule item 26), events "frame ready" (right at the first) and "series ready"."""
    o = fast.request(ARM, arm_req(5, 64, 100))
    sid, pre, post, flen, fit, n, pw, qw, lines, ch, bits, fb, aw = struct.unpack_from('<6I3H2B2I', o)
    assert (pre, post, pw, qw, lines, ch, bits, fb) == (64, 112, 4, 7, 1, 1, 8, 6144) and flen == 12 * 16 and n == 5
    assert fit == 1024                       # 30 MiB / 6 144 = 5 120 > 1 024 series slots (CSI_SER_MAX)
    st = stat_of(fast.request(STAT))
    assert st['id'] == sid and st['state'] in (1, 2) and st['flags'] & 32      # the ARM answer — before the capture; then the frames go by themselves
    assert run(fast) == 0
    st = stat_of(fast.request(STAT))
    assert (st['state'], st['reason'], st['ready'], st['total'], st['doubtful'], st['gaps'], st['bad_hdr']) == (3, 1, 5, 5, 0, 0, 0)
    assert st['flags'] == 32 | 64 and st['ksps'] == 950000 and st['ts_last'] > st['ts_first'] and st['fd_min'] <= st['fd_max']
    assert S.r16(fast, 0x0A00, 1)[0] == 0 and S.r16(fast, 0x0610, 1)[0] & 0x10
    assert S.r16(fast, 0x0654, 2) == b'\0\0'          # the mode 6 count is exhausted: the FPGA design stopped by itself after the N-th
    n, ev = events(fast)
    codes = [c for c, _ in ev]
    assert codes[0] == 0x0E10 and codes[-1] == 0x0E11 and 0x0E12 not in codes
    assert struct.unpack_from('<4I', ev[-1][1]) == (sid, 5, 0, 0)


def test_ring_keeps_last_n_and_stop_frees(fast):
    """Ring (flag bit 0): runs until SERIES_STOP, keeps the last N, "wrapped"; STOP 1 frees the memory."""
    fast.request(ARM, arm_req(4, 64, 100, flags=1))
    assert run(fast, steps=300) == 1
    st = stat_of(fast.request(STOP))
    assert (st['state'], st['reason'], st['ready']) == (5, 2, 4) and st['total'] > 10
    assert st['flags'] & (1 | 4 | 32) == 1 | 4 | 32 and S.r16(fast, 0x0A00, 1)[0] == 0
    assert stat_of(fast.request(STOP, b'\x01'))['flags'] & 32 == 0
    assert events(fast)[1][-1][0] == 0x0E12


def test_gap_bad_header_flags_counted(fast):
    """App protocol spec, 2026-12-18: a gap (+3 numbers, CSI counted 3 merges) — field 40 = field 44 = 3, no doubtful ones;
    a corrupted checksum — the frame is in the series, corrupted 1, doubtful; flag 3 — field 24, not doubtful; flag 4 — doubtful."""
    fast.request(ARM, arm_req(40, 64, 100))
    run(fast, steps=1)                       # a gap before the first frame is not visible by numbers — the faults come after it
    for kind, arg in ((1, 3), (2, 0), (3, 0x08), (3, 0x10)):
        fast.ctl(81, kind, *struct.pack('<I', arg))
        run(fast, steps=1)
    run(fast)
    st = stat_of(fast.request(STAT))
    assert st['state'] == 3 and st['gaps'] == st['csi_lost'] == 3 and st['bad_hdr'] == 1
    assert st['bit3'] == 1 and st['bit4'] == 1 and st['doubtful'] == 2 and st['ready'] == 37 and st['flags'] & 8 == 0


def test_time_limit_and_no_events(fast):
    """Time limit (field 20): no frames (a constant signal, no events) — "limit expired", reason 3, output off."""
    fast.set_fast_signal(kind=1)
    fast.request(ARM, arm_req(3, 64, 100, lim=5))
    assert run(fast, steps=100, us=1000) == 0
    st = stat_of(fast.request(STAT))
    assert (st['state'], st['reason'], st['ready']) == (4, 3, 0) and S.r16(fast, 0x0A00, 1)[0] == 0


def test_battery_stops_series(fast):
    """Battery 10 %: the series is stopped (state 5, reason 4); ARM — E_STATE."""
    fast.request(ARM, arm_req(50, 64, 100))
    fast.ctl(83, 2)
    run(fast, steps=5)
    st = stat_of(fast.request(STAT))
    assert (st['state'], st['reason']) == (5, 4)
    assert code(lambda: fast.request(ARM, arm_req(5, 64, 100)))[0] == E_STATE
    fast.ctl(83, 0)


@pytest.mark.parametrize('how,reason', [(83, 4), (84, 6)])
def test_battery_or_reboot_stop_series_after_client_left(fast, how, reason):
    """P-9 B1b: the ESP client left (no admission), the series goes on; battery 10 % (series_poll) or REBOOT (fpga_gen_safe(1)) — the series stops
    by its own right: 0x0A00 = 0, 0x0600 = 4, generator 0x0900 = 0; state 5, reason 4 / 6."""
    fast.request(S.GEN_SINE, bytes([1]))
    fast.request(ARM, arm_req(50, 64, 100, flags=1))
    run(fast, steps=10)
    fast.ctl(40)
    k = len(fast.writes())
    if how == 83:
        fast.ctl(83, 2)
        run(fast, steps=5)
    else:
        fast.ctl(84)
    assert _writes_after(fast, k)[:3] == [(0x0A00, 0), (0x0600, 4), (0x0900, 0)], _writes_after(fast, k)
    st = stat_of(fast.request(STAT))
    assert (st['state'], st['reason']) == (5, reason)
    fast.ctl(83, 0)


def test_manual_start_mode5(fast):
    """Mode 5: start by a PC command — FPGA_REGW16 0x0438 = 1 during the series (PE1 down, write, up); in another mode — E_BUSY."""
    fast.set_fast_signal(kind=1)
    fast.request(ARM, arm_req(2, 64, 100, mode=5))
    run(fast, steps=20)
    assert stat_of(fast.request(STAT))['ready'] == 0
    for _ in range(2):
        S.w16(fast, 0x0438, [1])
        run(fast, steps=20)
    st = stat_of(fast.request(STAT))
    assert st['state'] == 3 and st['ready'] == 2
    fast.request(ARM, arm_req(2, 64, 100))
    assert code(lambda: S.w16(fast, 0x0438, [1]))[0] == E_BUSY
    assert code(lambda: S.w16(fast, 0x0438, [2]))[0] == E_BUSY


def test_repeat_request_not_executed_twice(fast):
    """App protocol spec: the same code and number — the previous answer, a second series is not armed."""
    req = M.frame(ARM, 77, arm_req(5, 64, 100))
    a, b = fast.raw(req), fast.raw(req)
    assert a[0]['payload'] == b[0]['payload'] and a[0]['status'] == 0
    assert stat_of(fast.request(STAT))['id'] == struct.unpack_from('<I', a[0]['payload'])[0] == 1


def test_busy_while_running(fast):
    """The series is running: a second ARM, FAST_FRAME, register writes, FPGA_ARM, channels, TB_SET — E_BUSY; STAT/STOP work."""
    fast.request(ARM, arm_req(50, 64, 100))
    for c, p in ((ARM, arm_req(5, 64, 100)), (FAST_FRAME, struct.pack('<4I', 1, 100, 0, 0)),
                 (S.REGW16, struct.pack('<HB', 0x0606, 1)), (S.FPGA_ARM, struct.pack('<I', M.MODEL_BUILD)),
                 (CH_SET, b'\0' * 8), (S.TB_SET, struct.pack('<IBBBBI', 950000, 0xFF, 0, 0, 0, 0))):
        assert code(lambda: fast.request(c, p))[0] == E_BUSY, hex(c)
    assert stat_of(fast.request(STOP))['state'] == 5
    assert S.r16(fast, 0x0A00, 1)[0] == 0


@pytest.mark.parametrize('req,want', [
    (arm_req(5, 64, 100)[:31], (E_BAD_LEN, 0)),
    (arm_req(5, 64, 100, mode=3), (E_BAD_ARG, 0)), (arm_req(5, 64, 100, mode=6), (E_BAD_ARG, 0)),
    (arm_req(5, 64, 100, mode=8), (E_BAD_ARG, 0)), (arm_req(5, 64, 100, flags=4), (E_BAD_ARG, 0)),
    (arm_req(5, 64, 100, rsv=1), (E_BAD_ARG, 0)), (arm_req(5, 64, 100, bits=7), (E_BAD_ARG, 0)),
    (arm_req(5, 64, 100, aw=10), (E_BAD_ARG, 0)), (arm_req(5, 64, 100, mode=2), (E_BAD_ARG, 0)),
    (arm_req(5, 64, 100, mode=2, aw=60000001), (E_BAD_ARG, 0)), (arm_req(5, 64, 100, lim=86400001), (E_BAD_ARG, 0)),
    (arm_req(5, 64, 100, per=5), (E_BAD_ARG, 0)), (arm_req(5, 64, 100, mode=9), (E_BAD_ARG, 0)),
    (arm_req(0, 64, 100), (E_BAD_ARG, 0)), (arm_req(939, 24320, 24304), (E_BAD_ARG, 0)),
    (arm_req(937, 24320, 24304, flags=1), (E_BAD_ARG, 0)),            # ring: N + 2 slots
    (arm_req(5, 24320, 24320), (E_BAD_ARG, 0)),                       # before + after + 1 + 32 > segment
    (arm_req(5, 0, 100, mode=4), (E_BAD_ARG, 0)),                     # without trigger: "before" ≥ 1 word (S1 B3)
    (arm_req(5, 64, 100, bits=6), (E_UNSUPPORTED, 0)), (arm_req(5, 64, 100, bits=4), (E_UNSUPPORTED, 0)),
])
def test_arm_refusals(fast, req, want):
    """Ch-036: each SERIES_ARM refusal has its own code; after a refusal there is no series, the FPGA design is not armed."""
    assert code(lambda: fast.request(ARM, req)) == want
    assert stat_of(fast.request(STAT))['id'] == 0


def test_arm_limits_accepted(fast):
    """Limits inclusive: N = "will fit" (938 full frames, two chunks), ring 936, "auto" 60 000 000 µs, limit 86 400 000 ms.
    Modes 9 and 10 — since P-10 Z1 only with a source in 0x003C (test_p10_z1.py)."""
    for req in (arm_req(938, 24320, 24304, lim=86400000), arm_req(936, 24320, 24304, flags=1),
                arm_req(5, 64, 100, mode=2, aw=60000000), arm_req(5, 64, 100, mode=4)):
        o = fast.request(ARM, req)
        assert struct.unpack_from('<I', o, 20)[0] == struct.unpack_from('<I', req)[0]
        fast.request(STOP, b'\x01')
    o = fast.request(ARM, arm_req(5, 64, 100, mode=2, aw=1))
    assert struct.unpack_from('<I', o, 36)[0] >= 1                     # the "auto" wait is rounded up to a word
    fast.request(STOP)


def test_stop_and_stat_without_series(fast):
    """STOP and STAT without a series — result 0, series number 0; STOP with bits 1–7 and length 2 — refusal; STAT with data — E_BAD_LEN."""
    assert stat_of(fast.request(STOP)) == stat_of(bytes(176))
    assert code(lambda: fast.request(STOP, b'\x02'))[0] == E_BAD_ARG
    assert code(lambda: fast.request(STOP, b'\x01\x00'))[0] == E_BAD_LEN
    assert code(lambda: fast.request(STAT, b'\x00'))[0] == E_BAD_LEN


def test_refusals_by_design():
    """No FPGA_ARM — E_STATE; the FPGA design is not FAST — E_UNSUPPORTED, detail 0x0202; FAST without the generator — event 10 E_UNSUPPORTED 0x0202."""
    m = M.ModelLink()
    try:
        m.set_design(M.D_FAMILY, caps=M.CAPS_FAST)
        assert code(lambda: m.request(ARM, arm_req(5, 64, 100)))[0] == E_STATE
        m.set_design(M.D_FAMILY, caps=M.CAPS_BASE)
        assert S.arm(m, S.Ctx(writes=True, build=M.MODEL_BUILD, log=lambda s: None))[0]
        assert code(lambda: m.request(ARM, arm_req(5, 64, 100))) == (E_UNSUPPORTED, 0x0202)
        caps = bytearray(M.CAPS_FAST)
        caps[4] &= ~1
        m.set_design(M.D_FAMILY, caps=bytes(caps))
        assert S.arm(m, S.Ctx(writes=True, build=M.MODEL_BUILD, log=lambda s: None))[0]
        assert code(lambda: m.request(ARM, arm_req(5, 64, 100, mode=10))) == (E_UNSUPPORTED, 0x0202)
    finally:
        m.close()


def test_caps_names_and_version(fast):
    """GET_CAPS: the names SERIES_ARM/STAT/STOP/READ/TABLE in commands, protocol 2.4 (P-10 Z1), the series mode is available on FAST (app protocol spec)."""
    c = json.loads(fast.request(S.GET_CAPS).decode())
    assert c['proto'] == '2.4'
    assert {k: c['commands'][k]['cmd'] for k in ('SERIES_ARM', 'SERIES_STAT', 'SERIES_STOP')} == \
        dict(SERIES_ARM=ARM, SERIES_STAT=STAT, SERIES_STOP=STOP)
    assert c['commands']['SERIES_READ']['cmd'] == 0x0242 and c['commands']['SERIES_TABLE']['cmd'] == 0x0244
    assert c['modes']['series']['available'] is True


# ---- Return 1 (safety review of P-9 B1a)
def _writes_after(m, k):
    return m.writes()[k:]


@pytest.mark.parametrize('how,reason', [(40, 2), (84, 6)])
def test_n1_client_change_or_reboot_stops_series_and_generator(fast, how, reason, tmp_path):
    """N1 as revised in P-9 B1b (app protocol spec; 2026-12-18): a change/departure of the ESP client
    (fpga_cmds_reset, control 40) does NOT stop the series and does NOT touch the generator — no writes, frames and numbers go on;
    a new client without FPGA_ARM: SERIES_STOP — writes EXACTLY 0x0A00 = 0, 0x0600 = 4 and generator 0x0900 = 0 (the series' own right, the client
    has no admission); SERIES_READ — all frames. A processor reset (REBOOT → sys_reset → fpga_gen_safe(1), control 84) — still
    stops the series, then the generator off (safety rule items 23, 26)."""
    from host.dpos2 import series_rx as R
    fast.request(S.GEN_SINE, bytes([1]))
    fast.request(ARM, arm_req(50, 64, 100, flags=1))
    run(fast, steps=20)
    k = len(fast.writes())
    fast.ctl(how)
    w = _writes_after(fast, k)
    if how == 84:
        assert (0x0A00, 0) in w and (0x0600, 4) in w and (0x0900, 0) in w, w
        assert w.index((0x0A00, 0)) < w.index((0x0900, 0))
        st = stat_of(fast.request(STAT))
        assert (st['state'], st['reason']) == (5, reason)
        assert S.r16(fast, 0x0A00, 1)[0] == 0 and S.r16(fast, 0x0900, 1)[0] & 1 == 0
        return
    assert w == [], w                                # the client left: no writes, the series and the generator as they were
    st0 = stat_of(fast.request(STAT))
    assert run(fast, steps=40) == 1                  # the series is running
    st1 = stat_of(fast.request(STAT))
    assert st0['state'] in (1, 2) and st1['state'] == 2 and st1['total'] > st0['total'] and st1['ts_last'] > st0['ts_last']
    assert code(lambda: fast.request(S.FPGA_ARM, struct.pack('<I', M.MODEL_BUILD)))[0] == E_BUSY   # a new client: no admission until the end of the series
    k = len(fast.writes())
    st = stat_of(fast.request(STOP))
    assert _writes_after(fast, k) == [(0x0A00, 0), (0x0600, 4), (0x0900, 0)], _writes_after(fast, k)
    assert (st['state'], st['reason'], st['ready']) == (5, 2, 50) and st['flags'] & 4
    fast.request(READ, R.read_request(2))
    blocks, bad = R.ep1_to_blocks(fast.ctl(85, *struct.pack('<I', 64 << 20)))
    R.write_blocks(str(tmp_path / 's.dps2'), blocks)
    s = R.read_series(str(tmp_path / 's.dps2'))
    assert bad == 0 and s['problems'] == [] and len(s['frames']) == 50



def test_abort_reentry_does_not_repeat_finish(fast):
    """P-9 review N2: a fault inside finish (crash_handler → sys_reset → series_abort) does not repeat finish — only csi_ring_stop;
    without the flag a repeated finish would call csi_ring_stop again (3 calls), and stop the output and the FPGA design twice."""
    fast.request(ARM, arm_req(500, 64, 100, flags=1))
    run(fast, steps=20)
    fast.ctl(88, 1)
    fast.request(STOP)
    n = struct.unpack('<I', fast.ctl(89))[0]
    assert n == 2, n                                  # the outer finish + the re-entry: only csi_ring_stop
    st = stat_of(fast.request(STAT))
    assert st['state'] == 5 and S.r16(fast, 0x0A00, 1)[0] == 0
    fast.request(ARM, arm_req(5, 64, 100))            # the flag is cleared: the next series stops the usual way again
    run(fast)
    fast.ctl(88, 0)
    fast.request(ARM, arm_req(50, 64, 100, flags=1))
    fast.request(STOP)
    assert struct.unpack('<I', fast.ctl(89))[0] == 1
