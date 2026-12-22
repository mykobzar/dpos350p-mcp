"""P-10 Z1 (F6): TRIG_SET 0x0120 / TRIG_GET 0x0123 for FAST, the event by SERIES_ARM mode and SERIES_READ over Wi-Fi — byte by byte per
Ch-037 on the bus model with the real trig_fast.c, chan.c, series.c, series_stream.c, c1_cmds.c, proto.c.
Expectations — from Ch-037 (layout, refusal codes) and the PC computation `host/dpos2/calfile.py` (volts), not from the app code."""
import json
import struct
import zlib

import pytest

from host.dpos2 import calfile as CF
from host.dpos2 import series_rx as R
from mcpscope.tools.c1.scen import model as M, scenarios as S
from mcpscope.tools.c1.scen import f2frame as F
from mcpscope.tools.l1 import link as L
from test_f14e import SID
from test_p8_chan import F_DUTY, F_PROBE, F_VDIV, ch_set

TRIG_SET, TRIG_GET = 0x0120, 0x0123
ARM, STAT, READ, STOP = 0x0240, 0x0241, 0x0242, 0x0243
RESEND = 0x0022
E_BAD_LEN, E_BAD_ARG, E_UNSUPPORTED, E_BUSY, E_STATE, E_RANGE, E_CONFLICT = 2, 4, 5, 7, 8, 13, 14
FAST_UC = 0xF2FA
WIFI_PAY = 1428


def trig_req(unit=0, level=140 * 256, hyst=4 * 256, slope=0, src=0, typ=0, mode=0, coupling=0, seq=0, pre=0, holdoff=0,
             sub=0, level_b=0, t1=0, expect=None):
    """A request of the previous core (fw/core/trig.c cond_in, trig_cmd): header 32 + condition A 32 [+ u32 expect_seq] (Ch-037)."""
    h = struct.pack('<BBBBHHIIQII', mode, coupling, seq, unit, pre, 0, holdoff, 0, 0, 0, 0)
    a = struct.pack('<BBBBBBBBiiIIIi', typ, src, slope, sub, 0, 0, 0, 0, level, level_b, hyst, t1, 0, 0)
    return h + a + (struct.pack('<I', expect) if expect is not None else b'')


def code(fn):
    try:
        fn()
    except L.DeviceError as e:
        return e.status, e.detail
    return 0, 0


def regs(m):
    """0x0400, 0x0410, 0x0411, 0x0414, 0x0416 — as in the FPGA design."""
    b = S.r16(m, 0x0410, 7)
    return S.r16(m, 0x0400, 1)[0], b[0], b[1], b[4], b[6]


def arm_req(n, pre, post, mode=1, flags=0):
    return struct.pack('<IIIBBBBIIII', n, pre, post, mode, flags, 0, 0, 0, 0, 0, 0)


def run(m, steps=4000, us=200):
    return m.ctl(80, *struct.pack('<II', steps, us))[0]


CAPS_FAST_SRC = M.CAPS_FAST[:12] + bytes([7]) + M.CAPS_FAST[13:]   # 0x003C = 7: condition, timer, generator (S1)


def fast_model(caps=M.CAPS_FAST):
    m = M.ModelLink()
    m.set_design(M.D_FAMILY, caps=caps)
    ok, _ = S.arm(m, S.Ctx(writes=True, build=M.MODEL_BUILD, log=lambda s: None))
    assert ok
    S.tb_set(m, 950000)
    m.set_fast_signal()
    F.setup(m, 64, 100, lvl=129, hyst=2)
    return m


@pytest.fixture
def fast_src():
    m = fast_model(CAPS_FAST_SRC)
    yield m
    m.close()


@pytest.fixture
def fast():
    m = M.ModelLink()
    m.set_design(M.D_FAMILY, caps=M.CAPS_FAST)
    ok, _ = S.arm(m, S.Ctx(writes=True, build=M.MODEL_BUILD, log=lambda s: None))
    assert ok
    S.tb_set(m, 950000)
    m.set_fast_signal()
    F.setup(m, 64, 100, lvl=129, hyst=2)
    yield m
    m.close()


# ---------------- TRIG_SET / TRIG_GET: bytes ----------------
def test_set_codes_writes_registers_and_reply_bytes(fast):
    """Ch-037: edge ↓, level 140.4 code (rounding up from ½), hysteresis 6 — 0x0410 = 0, 0x0411 = 1 << 1, 0x0414 = 140,
    0x0416 = 6; event 0x0400 — as it was (before — on); the answer is 128 bytes; TRIG_GET = the TRIG_SET answer."""
    S.w16(fast, 0x0400, [1])
    o = fast.request(TRIG_SET, trig_req(level=140 * 256 + 100, hyst=6 * 256 - 100, slope=1))
    assert regs(fast) == (1, 0, 2, 140, 6)
    assert len(o) == 128 and o == fast.request(TRIG_GET)
    assert o[:4] == bytes([0, 0, 0, 0]) and o[4:32] == bytes(28)
    assert o[32:35] == bytes([0, 0, 1]) and struct.unpack_from('<iiI', o, 40) == (140 * 256, 0, 6 * 256)
    assert o[64:96] == bytes(32) and struct.unpack_from('<i', o, 96)[0] == 140 * 256
    assert o[116] == 1 and o[117:120] == bytes(3)
    assert tuple(o[120:128]) == (140, 6, 2, 0, 1, o[125], 0, 0) and not o[125] & 0x80
    S.w16(fast, 0x0400, [0])                       # the event is off — TRIG_SET does not switch it on
    fast.request(TRIG_SET, trig_req(slope=2))
    assert regs(fast) == (0, 0, 4, 140, 4) and fast.request(TRIG_GET)[34] == 2


def test_raw_write_seen_by_get_and_applied_cleared(fast):
    """One state (error 10): a write to 0x0414 from the PC is visible in TRIG_GET (level, codes), applied = 0."""
    fast.request(TRIG_SET, trig_req())
    S.w16(fast, 0x0414, [150])
    o = fast.request(TRIG_GET)
    assert o[116] == 0 and o[120] == 150 and struct.unpack_from('<i', o, 40)[0] == 150 * 256


REFUSALS = [
    (trig_req()[:63], (E_BAD_LEN, 0)), (trig_req() + b'\0', (E_BAD_LEN, 0)), (trig_req() + bytes(32), (E_BAD_LEN, 0)),
    (trig_req(mode=1), (E_BAD_ARG, 0)), (trig_req(coupling=3), (E_BAD_ARG, 0)), (trig_req(seq=2), (E_BAD_ARG, 0)),
    (trig_req(unit=2), (E_BAD_ARG, 0)), (trig_req(pre=500), (E_BAD_ARG, 0)), (trig_req(holdoff=100), (E_BAD_ARG, 0)),
    (trig_req(typ=7), (E_BAD_ARG, 0)), (trig_req(src=2), (E_BAD_ARG, 0)), (trig_req(slope=3), (E_BAD_ARG, 0)),
    (trig_req(sub=1), (E_BAD_ARG, 0)), (trig_req(level_b=1), (E_BAD_ARG, 0)), (trig_req(t1=10), (E_BAD_ARG, 0)),
    (trig_req(src=1), (E_UNSUPPORTED, 0x0200)), (trig_req(typ=1), (E_UNSUPPORTED, 0x0200)),
    (trig_req(coupling=1), (E_UNSUPPORTED, 0x0200)), (trig_req(seq=1) + bytes(32), (E_UNSUPPORTED, 0x0200)),
    (trig_req(level=65281), (E_RANGE, 0)), (trig_req(level=-1), (E_RANGE, 0)), (trig_req(hyst=65281), (E_RANGE, 0)),
    (trig_req(unit=1, level=1000000), (E_STATE, 0)),                       # µV without a calibration file
]


@pytest.mark.parametrize('req,want', REFUSALS)
def test_set_refusals_write_nothing(fast, req, want):
    """Ch-037: each refusal has its own code and detail; nothing is written to the FPGA design (the model write count is the same)."""
    w0 = fast.counters()['writes']
    assert code(lambda: fast.request(TRIG_SET, req)) == want
    assert fast.counters()['writes'] == w0


def test_get_len_conflict_and_design_refusals(fast):
    """TRIG_GET with data — E_BAD_LEN; the expected settings_seq is wrong — E_CONFLICT, right — OK; not FAST — 0x0202; without FPGA_ARM — E_STATE."""
    assert code(lambda: fast.request(TRIG_GET, b'\0')) == (E_BAD_LEN, 0)
    seq = struct.unpack_from('<I', fast.request(TRIG_GET), 112)[0]
    assert code(lambda: fast.request(TRIG_SET, trig_req(expect=seq + 1)))[0] == E_CONFLICT
    assert fast.request(TRIG_SET, trig_req(expect=seq))[116] == 1
    fast.set_design(M.D_FAMILY, caps=M.CAPS_FAST)          # app restart: admission cleared
    assert code(lambda: fast.request(TRIG_SET, trig_req()))[0] == E_STATE
    assert code(lambda: fast.request(TRIG_GET))[0] == E_STATE
    fast.set_design(M.D_FAMILY, caps=M.CAPS_BASE)
    assert S.arm(fast, S.Ctx(writes=True, build=M.MODEL_BUILD, log=lambda s: None))[0]
    assert code(lambda: fast.request(TRIG_SET, trig_req())) == (E_UNSUPPORTED, 0x0202)
    assert code(lambda: fast.request(TRIG_GET)) == (E_UNSUPPORTED, 0x0202)


def test_repeat_request_same_reply_no_second_write(fast):
    """App protocol spec (Ch-037): a repeat of the last request (the same code and number) — the previous answer with the "from memory" flag (128 ≤ 256 bytes),
    nothing is written to the FPGA design a second time."""
    fr = M.frame(TRIG_SET, 0x7777, trig_req())
    a = fast.raw(fr)
    w1 = fast.counters()['writes']
    b = fast.raw(fr)
    assert a[0]['status'] == 0 and len(a[0]['payload']) == 128 and b[0]['payload'] == a[0]['payload']
    assert b[0]['flags'] & 4 and not a[0]['flags'] & 4 and fast.counters()['writes'] == w1


# ---------------- series: the event by mode, E_BUSY, snapshot ----------------
@pytest.mark.parametrize('mode,ev', [(1, 0x01), (2, 0x01), (4, 0x00), (5, 0x00), (9, 0x11), (10, 0x21)])
def test_series_arm_writes_event_by_mode(fast_src, mode, ev):
    """Ch-037: SERIES_ARM writes 0x0400 by the event mode; the condition (0x0410…0x0416) — from TRIG_SET, not changed (an FPGA design with a timer and
    a generator in 0x003C)."""
    fast = fast_src
    S.w16(fast, 0x0400, [0x01 if ev == 0 else 0x00])
    fast.request(TRIG_SET, trig_req(level=150 * 256, slope=1))
    extra = dict(aw=1000) if mode == 2 else dict(per=100) if mode == 9 else {}
    req = bytearray(arm_req(3, 64, 100, mode=mode))
    if 'aw' in extra:
        struct.pack_into('<I', req, 16, extra['aw'])
    if 'per' in extra:
        struct.pack_into('<I', req, 28, extra['per'])
    fast.request(ARM, bytes(req))
    g = fast.request(TRIG_GET)                       # a series is running: the arming snapshot
    assert g[126] == 1 and g[124] == ev and g[120] == 150 and g[34] == 1 and g[116] == 1
    assert code(lambda: fast.request(TRIG_SET, trig_req()))[0] == E_BUSY
    fast.request(STOP, b'\x01')
    assert regs(fast) == (ev, 0, 2, 150, 4) and fast.request(TRIG_GET)[126] == 0


@pytest.mark.parametrize('mode,per', [(9, 100), (10, 0)])
def test_series_arm_refuses_event_source_missing_in_design(fast, mode, per):
    """Ch-037 No. 2: mode 9 with 0x003C bit 1 = 0, mode 10 with bit 2 = 0 — E_UNSUPPORTED 0x0200 "FPGA design required"
    before writing the FPGA design (0 writes, no series), not a wait until the limit."""
    req = bytearray(arm_req(3, 64, 100, mode=mode))
    struct.pack_into('<I', req, 28, per)
    w0 = fast.counters()['writes']
    assert code(lambda: fast.request(ARM, bytes(req))) == (E_UNSUPPORTED, 0x0200)
    assert fast.counters()['writes'] == w0 and struct.unpack_from('<I', fast.request(STAT))[0] == 0


def test_series_description_has_trigger(fast, tmp_path):
    """Series description (kind 1): the "trigger" object from the arming registers (Ch-037) and "transport"."""
    fast.request(TRIG_SET, trig_req(level=129 * 256, hyst=2 * 256, slope=0))   # the model signal — around 128 (f2frame.setup)
    fast.request(ARM, arm_req(4, 64, 100))
    assert run(fast) == 0
    fast.request(READ, R.read_request(1))
    blocks, bad = R.ep1_to_blocks(fast.ctl(85, *struct.pack('<I', 64 << 20)))
    d = json.loads(blocks[0][32:32 + struct.unpack_from('<I', blocks[0], 24)[0]])
    assert bad == 0 and d['transport'] == 'usb'
    assert d['series']['trigger'] == dict(type='edge', source='CH1', slope='rise', level_code=129, hyst_code=2, level_uV=None,
                                          hyst_uV=None, applied=True)


# ---------------- volts from the calibration ----------------
CPV, ZERO, PWM, SLOPE = 27.5, 62.25, 2000, 0.0625          # exact in q16/q8: the PC computation without file rounding


@pytest.fixture
def cal():
    exe = M.build(family_build=FAST_UC)
    m = M.ModelLink(exe=exe, build_no=FAST_UC, caps=M.CAPS_FAST)
    m.request(0x0F50, struct.pack('<I', FAST_UC))
    c = CF.CalFile(SID, FAST_UC)
    c.add(CF.T_SCALE, dict(channel=0, rows=[dict(vdiv_idx=4, pwm=PWM, codes_per_volt=CPV, zero=ZERO),
                                            dict(vdiv_idx=5, pwm=PWM, codes_per_volt=2 * CPV, zero=ZERO),
                                            dict(vdiv_idx=0, pwm=PWM, codes_per_volt=CPV / 32, zero=ZERO)]))
    c.add(CF.T_AUTOZERO, dict(channel=0, rows=[dict(vdiv_idx=4, pwm=PWM, code=ZERO, slope=SLOPE),
                                               dict(vdiv_idx=0, pwm=PWM, code=ZERO, slope=SLOPE)]))
    m._x(2, bytes([29]) + c.to_bytes())
    m._x(2, bytes([28, 1]) + struct.pack('<4I', *SID))
    assert m.cal_boot_load() == 1
    yield m, c
    m.close()


def pc_code(c, volts, vdiv, duty, probe):
    """PC computation (calfile.volts inverted): code = zero + V / probe · codes/V, the zero shifted by the PWM slope; rounding — Ch-037."""
    row = next(r for r in c.find(CF.T_SCALE, channel=0)['rows'] if r['vdiv_idx'] == vdiv)
    z = row['zero']
    if duty != row['pwm']:
        z += next(r for r in c.find(CF.T_AUTOZERO, channel=0)['rows'] if r['vdiv_idx'] == vdiv)['slope'] * (duty - row['pwm'])
    import math
    return math.floor(z + volts / probe * row['codes_per_volt'] + 0.5)


@pytest.mark.parametrize('uv,duty,probe', [(1000000, PWM, 1), (-1500000, PWM, 1), (900000, 2100, 1), (7000000, PWM, 10),
                                           (2345678, 1900, 1)])
def test_volts_level_equals_pc_calc(cal, uv, duty, probe):
    """Ch-037: level in µV → code by the CH1 calibration = the PC computation; calfile.volts(code) — within ½ code of the set one."""
    m, c = cal
    ch_set(m, 0, F_VDIV | F_DUTY | F_PROBE, vdiv=4, duty=duty, probe=probe)
    o = m.request(TRIG_SET, trig_req(unit=1, level=uv, hyst=50000))
    want = pc_code(c, uv / 1e6, 4, duty, probe)
    assert S.r16(m, 0x0414, 1)[0] == want == o[120]
    assert abs(CF.volts(want, c, 0, 4, pwm=duty, probe=probe) - uv / 1e6) <= 0.5 / CPV * probe + 1e-9
    assert o[3] == 1 and struct.unpack_from('<i', o, 40)[0] == uv and struct.unpack_from('<I', o, 48)[0] == 50000
    assert o[121] == int(0.05 / probe * CPV + 0.5) and o[116] == 1


def test_volts_resync_after_vdiv_and_refusals(cal):
    """Recomputation after a V/div change (like the previous core trig_poll): at V/div 5 (scale ×2) a new code; at V/div 6 without a scale — the registers
    stay, applied = 0; a level outside 0…255 — E_RANGE; a wrong PWM without a slope (V/div 5) — E_STATE."""
    m, c = cal
    ch_set(m, 0, F_VDIV | F_DUTY, vdiv=4, duty=PWM)
    m.request(TRIG_SET, trig_req(unit=1, level=1000000, hyst=0))
    assert S.r16(m, 0x0414, 1)[0] == pc_code(c, 1.0, 4, PWM, 1)
    ch_set(m, 0, F_VDIV, vdiv=5)
    assert S.r16(m, 0x0414, 1)[0] == pc_code(c, 1.0, 5, PWM, 1) and m.request(TRIG_GET)[116] == 1
    before = S.r16(m, 0x0414, 1)[0]
    ch_set(m, 0, F_VDIV, vdiv=6)
    g = m.request(TRIG_GET)
    assert S.r16(m, 0x0414, 1)[0] == before and g[116] == 0 and g[3] == 0
    ch_set(m, 0, F_VDIV, vdiv=4)
    assert code(lambda: m.request(TRIG_SET, trig_req(unit=1, level=10000000)))[0] == E_RANGE
    ch_set(m, 0, F_VDIV | F_DUTY, vdiv=5, duty=PWM + 50)
    assert code(lambda: m.request(TRIG_SET, trig_req(unit=1, level=100000)))[0] == E_STATE


def test_uv_formula_matches_old_core_vector():
    """The Ch-037 example (cpv 27.5, zero 62.25, 1 V → code 90; hysteresis 50 mV → 1) — by the PC formula."""
    c = CF.CalFile(SID, FAST_UC)
    c.add(CF.T_SCALE, dict(channel=0, rows=[dict(vdiv_idx=4, pwm=PWM, codes_per_volt=CPV, zero=ZERO)]))
    assert pc_code(c, 1.0, 4, PWM, 1) == 90 and int(0.05 * CPV + 0.5) == 1


# ---------------- SERIES_READ over Wi-Fi ----------------
def wifi_blocks(data):
    """Bytes of kind-6 ESP module frames → [(header, data)]: a block = 32 + data padded to 4; CRC — over the header and the data (Ch-037)."""
    out, pos = [], 0
    while pos + 32 <= len(data):
        assert data[pos:pos + 4] == b'DPS2'
        plen = struct.unpack_from('<I', data, pos + 24)[0]
        h, d = data[pos:pos + 32], data[pos + 32:pos + 32 + plen]
        assert struct.unpack_from('<I', h, 28)[0] == zlib.crc32(h[:28] + d) & 0xFFFFFFFF
        assert plen <= WIFI_PAY
        out.append((h, d))
        pos += 32 + ((plen + 3) & ~3)
    assert pos == len(data)
    return out


def assemble(blocks):
    """A frame = kind 5 + the following kinds 0; continuation checks: the first sample number continues the count, the sample count = the chunk length."""
    frames, cur = [], None
    for h, d in blocks:
        kind, first, ns = h[5], struct.unpack_from('<Q', h, 12)[0], struct.unpack_from('<I', h, 20)[0]
        if kind == 5:
            cur = dict(first=first, data=bytearray(d), next=first + len(d) - 16)
            assert ns == len(d) - 16
            frames.append(cur)
        elif kind == 0:
            assert cur is not None and first == cur['next'] and ns == len(d) and h[6] == 0 and h[7] == 8
            cur['data'] += d
            cur['next'] += len(d)
        else:
            cur = None
    return frames


def usb_frames(m):
    m.request(READ, R.read_request(1))
    blocks, bad = R.ep1_to_blocks(m.ctl(85, *struct.pack('<I', 64 << 20)))
    assert bad == 0
    return [bytes(b[32:32 + struct.unpack_from('<I', b, 24)[0]]) for b in blocks if b[5] == 5]


@pytest.mark.parametrize('pre,post', [(24320, 24304), (64, 100), (0, 1400)])
def test_wifi_frames_bit_exact_vs_usb(fast, pre, post):
    """Ch-036, Ch-037: an 8-bit frame (up to 48 656 bytes) over Wi-Fi = kind 5 (16 + ≤ 1 412) + kinds 0 (≤ 1 428), bit for bit as over USB;
    a block does not cross into the next frame; description "transport":"wifi"; the SERIES_READ answer — 1 428 / 1 460; USB is not needed for it."""
    mode = 4 if pre == 0 else 1
    if mode == 4:
        pre = 16
    fast.request(ARM, arm_req(3, pre, post, mode=mode))
    assert run(fast) == 0
    ref = usb_frames(fast)
    fast.request(0x0021)                                      # STREAM_CLOSE (the USB stream ended)
    fast.ctl(87, 0)                                           # the USB cable is pulled: Wi-Fi does not need it
    o = fast.request(READ, R.read_request(2, transport=1))
    assert struct.unpack_from('<III', o, 4)[0::2] == (WIFI_PAY, 32 + WIFI_PAY) and o[0] == 2
    blocks = wifi_blocks(fast.wifi_read())
    kinds = [h[5] for h, _ in blocks]
    L_ = len(ref[0])
    per = 1 + max(0, -(-(L_ - WIFI_PAY) // WIFI_PAY))
    assert kinds == [1] + ([5] + [0] * (per - 1)) * 3 + [2]
    assert [struct.unpack_from('<I', h, 8)[0] for h, _ in blocks] == list(range(len(blocks)))
    desc = json.loads(blocks[0][1])
    assert desc['transport'] == 'wifi' and desc['block_payload'] == WIFI_PAY
    fr = assemble(blocks)
    assert [bytes(f['data']) for f in fr] == ref
    if L_ == 48656:
        assert per == 35 and len(blocks[-2][1]) == 48656 - 34 * WIFI_PAY


def test_wifi_lost_frames_resent_and_gap_block(fast):
    """ESP module frames lost over the air → STREAM_RESEND by block numbers → the frames are assembled bit for bit; an FPGA design number gap — a kind-3 block
    (reason 6) before kind 5 over Wi-Fi too (Ch-036)."""
    fast.request(ARM, arm_req(12, 1520, 1519))
    run(fast, steps=1)
    fast.ctl(81, 1, *struct.pack('<I', 2))                   # gap: 2 frames lost by the FPGA design numbers
    run(fast)
    ref = usb_frames(fast)
    fast.request(0x0021)
    fast.request(READ, R.read_request(3, transport=1))
    got = {struct.unpack_from('<I', h, 8)[0]: (h, d) for h, d in wifi_blocks(fast.wifi_read(drop=(1, 4, 5)))}
    last = max(got)
    miss = [s for s in range(last + 1) if s not in got]
    assert miss and got[last][0][5] == 2
    req = struct.pack('<BBH', 3, len(miss), 0) + b''.join(struct.pack('<II', s, 1) for s in miss)
    fast.request(RESEND, req)
    for h, d in wifi_blocks(fast.wifi_read()):
        got[struct.unpack_from('<I', h, 8)[0]] = (h, d)
    blocks = [got[s] for s in range(last + 1)]
    kinds = [h[5] for h, _ in blocks]
    i3 = kinds.index(3)
    w = struct.unpack_from('<4I', blocks[i3][1])
    assert w[0] == 6 and w[1] == 2 and kinds[i3 + 1] == 5
    assert [bytes(f['data']) for f in assemble(blocks)] == ref


# ---------------- GET_CAPS: command descriptions (addition to Z1) ----------------
def test_get_caps_full_and_described_commands_work_through_caps(fast):
    """GET_CAPS in full (JSON closed, parsed by caps.py); TB_SET/TB_GET, SERIES_*, TRIG_SET/TRIG_GET — with params/reply; requests
    built by the PC ONLY from the description (pack_params) are accepted by the device, and the length of the described answer = the real one (the layout did not diverge)."""
    from host.dpos2.mcp2 import caps as C
    raw = fast.request(0x0010)
    assert raw[-1:] == b'}' and len(raw) < 65536
    caps = C.parse_caps(raw)
    size = {'u8': 1, 'u16': 2, 'u32': 4, 'u64': 8, 'i32': 4}
    names = ('TB_SET', 'TB_GET', 'SERIES_ARM', 'SERIES_STAT', 'SERIES_STOP', 'SERIES_READ', 'SERIES_TABLE', 'TRIG_SET', 'TRIG_GET')
    d = {n: C.command(caps, n) for n in names}
    assert all('params' in d[n] and d[n].get('reply') for n in names)
    rlen = {n: sum(size[f['type']] for f in d[n]['reply']) for n in names}

    def call(name, **v):
        return fast.request(d[name]['cmd'], C.pack_params(d[name], v))
    assert len(call('TB_SET', rate_ksps=950000)) == rlen['TB_SET'] == 38
    assert len(call('TB_GET')) == rlen['TB_GET'] == 38
    o = call('TRIG_SET', unit='codes_q8', a_level=129 * 256, a_hyst=2 * 256, a_slope='rise')
    assert len(o) == rlen['TRIG_SET'] == 128 and C.unpack_reply(d['TRIG_SET'], o)['level_code'] == 129
    assert len(call('TRIG_GET')) == rlen['TRIG_GET'] == 128
    o = call('SERIES_ARM', n=3, pre=64, post=100)
    assert len(o) == rlen['SERIES_ARM'] == 44 and C.unpack_reply(d['SERIES_ARM'], o)['n'] == 3
    assert run(fast) == 0
    st = C.unpack_reply(d['SERIES_STAT'], call('SERIES_STAT'))
    assert rlen['SERIES_STAT'] == rlen['SERIES_STOP'] == 176 and st['state'] == 'ready' and st['ready'] == 3 and '_short' not in st
    t = C.unpack_reply(d['SERIES_TABLE'], call('SERIES_TABLE', first=0, count=0))
    assert t['n'] == 3 and t['record_len'] == 16 and len(bytes.fromhex(t['_tail_hex'])) == 48
    o = call('SERIES_READ', stream=1, transport=2)
    assert len(o) == rlen['SERIES_READ'] == 20
    fast.ctl(85, *struct.pack('<I', 64 << 20))
    fast.request(0x0021)
    assert len(call('SERIES_STOP', free=1)) == 176


def test_saved_getcaps_matches_build(fast):
    """`app/tests/data/getcaps_p10.json` — the full GET_CAPS answer of this build on FAST (model, after FPGA_ARM and TB_SET 950 000), the PC takes
    the command layouts from it: the commands section and the protocol version in the file = what the app gives (otherwise the file is outdated)."""
    import os
    p = os.path.join(M.ROOT, 'mcpscope', 'tools', 'c1', 'app', 'tests', 'data', 'getcaps_p10.json')
    saved, now = json.load(open(p, encoding='utf-8')), json.loads(fast.request(0x0010))
    assert saved['proto'] == now['proto'] and saved['commands'] == now['commands']


# ---------------- P-10 Z1 review (Z-1…Z-3) ----------------
def _cal_model(c_rows=True):
    exe = M.build(family_build=FAST_UC)
    m = M.ModelLink(exe=exe, build_no=FAST_UC, caps=M.CAPS_FAST)
    m.request(0x0F50, struct.pack('<I', FAST_UC))
    return m


def test_gen_safe_path_no_trigger_resync(cal):
    """Z-1: the safe exit path (fpga_gen_safe: reset, battery 1/10) after TRIG_SET in µV — as many writes as without TRIG_SET
    (only the CH1 relays to 0; no level or threshold recomputation). The level stays, the recomputation — at the next TRIG_GET."""
    m, c = cal
    other = _cal_model()
    try:
        for x in (m, other):
            ch_set(x, 0, F_VDIV | F_DUTY, vdiv=4, duty=PWM)
        m.request(TRIG_SET, trig_req(unit=1, level=1000000, hyst=0))
        lvl = S.r16(m, 0x0414, 1)[0]
        n = []
        for x in (m, other):
            w0 = x.counters()['writes']
            x.ctl(84)
            n.append(x.counters()['writes'] - w0)
        assert n[0] == n[1] > 0
        assert S.r16(m, 0x0300, 1)[0] == 0 and S.r16(m, 0x0414, 1)[0] == lvl
        m.request(TRIG_GET)
        assert S.r16(m, 0x0414, 1)[0] == pc_code(c, 1.0, 0, PWM, 1) != lvl
    finally:
        other.close()


def test_series_arm_battery_refusal_writes_nothing(cal):
    """Z-2: SERIES_ARM refuses at battery 10 % (E_STATE) without a single FPGA design write, even when a µV level recomputation is pending (the channel was changed
    by the fpga_gen_safe path); the recomputation — only at an ARM that arms."""
    m, c = cal
    ch_set(m, 0, F_VDIV | F_DUTY, vdiv=4, duty=PWM)
    m.request(TRIG_SET, trig_req(unit=1, level=1000000, hyst=0))
    m.ctl(84)                                                     # relays to 0, recomputation deferred
    m.ctl(83, 2)
    w0 = m.counters()['writes']
    assert code(lambda: m.request(ARM, arm_req(3, 64, 100)))[0] == E_STATE
    assert m.counters()['writes'] == w0


def test_resend_wrapping_range_gives_nothing(fast):
    """Z-3: STREAM_RESEND with first + count across 2³² and with first past the end of the plan — nothing is resent (0 blocks), the stream is intact."""
    fast.request(ARM, arm_req(2, 64, 100))
    assert run(fast) == 0
    fast.request(READ, R.read_request(4, transport=1))
    n = len(wifi_blocks(fast.wifi_read()))
    req = struct.pack('<BBH', 4, 3, 0) + struct.pack('<II', 0xFFFF0000, 0xFFFFFFFF) + struct.pack('<II', n, 5) + \
        struct.pack('<II', 0xFFFFFFFF, 2)
    o = fast.request(RESEND, req)
    assert struct.unpack_from('<I', o)[0] == 0 and fast.wifi_read() == b''
    o = fast.request(RESEND, struct.pack('<BBH', 4, 1, 0) + struct.pack('<II', n - 2, 0xFFFFFFFF))
    assert struct.unpack_from('<I', o)[0] == 2 and [h[5] for h, _ in wifi_blocks(fast.wifi_read())] == [5, 2]


# ---------------- Ch-037: channel inputs at arming; channels during a series ----------------
def test_series_input_snapshot_and_channels_locked(fast):
    """Ch-037: SERIES_ARM captures the CH1 input (100 mV/div, probe 10, PWM 1500); during the series all 0x03xx write paths — E_BUSY without writes
    (CH_SET, FPGA_REGW16 0x0300, auto-zero, TB_SET), CH_GET/SETTINGS_GET — the snapshot; after the series the CH1 relays go coarse (the fpga_gen_safe path, like
    a client change), while the series description and the SERIES_STAT tail — still 100 mV/div (the file is self-contained, app protocol spec)."""
    ch_set(fast, 0, F_VDIV | F_PROBE | F_DUTY, vdiv=7, probe=10, duty=1500)
    seq = struct.unpack_from('<I', fast.request(0x0101, b'\0'), 16)[0]
    fast.request(ARM, arm_req(4, 64, 100))
    w0 = fast.counters()['writes']
    for cmd, p in ((0x0100, struct.pack('<BBBBBBBBiIi', 0, F_VDIV, 0, 3, 0, 0, 0, 0, 0, 0, 0)), (0x0F59, struct.pack('<HB', 0x0300, 3)),
                   (0x0102, b''), (0x0110, struct.pack('<IBBBBI', 950000, 255, 0, 0, 0, 0))):
        assert code(lambda: fast.request(cmd, p))[0] == E_BUSY, hex(cmd)
    assert fast.counters()['writes'] == w0
    g = fast.request(0x0101, b'\0')
    assert g[2] == 7 and g[3] == 10 and struct.unpack_from('<I', g, 8)[0] == 1500
    assert json.loads(fast.request(0x0105))['channels'][0]['vdiv_mV'] == 100
    assert run(fast) == 0
    fast.ctl(84)                                                  # CH1 relays → 0 (20 V/div), as on a client change
    st = fast.request(STAT)
    assert len(st) == 176 and tuple(st[160:164]) == (7, 10, 0, 0) and struct.unpack_from('<HHIB', st, 164) == (100, 1500, seq, 1)
    fast.request(READ, R.read_request(1))
    blocks, bad = R.ep1_to_blocks(fast.ctl(85, *struct.pack('<I', 64 << 20)))
    d = json.loads(blocks[0][32:32 + struct.unpack_from('<I', blocks[0], 24)[0]])
    assert bad == 0 and d['series']['input'] == {'ch1': dict(vdiv_idx=7, vdiv_mV=100, probe=10, coupling='dc', bw_MHz=350, duty=1500,
                                                              settings_seq=seq)}


# ---------------- Ch-037: the pause between frames 0x0A30 ----------------
@pytest.mark.parametrize('tail,want', [(b'', 32), (struct.pack('<I', 32), 32), (struct.pack('<I', 6250), 6250),
                                       (struct.pack('<I', 65535), 65535)])
def test_series_arm_writes_frame_pause(fast, tail, want, tmp_path):
    """SERIES_ARM writes 0x0A30 itself: without the field — 32 (S1-O4, F4), with the field — its value; answer +40 — the accepted one; series description — regs
    "0A30" and frame_pause_sclk (the previous pause 6 250 after loading is overwritten, no raw write from the PC is needed)."""
    S.w16(fast, 0x0A30, struct.pack('<H', 6250 if want != 6250 else 100))
    o = fast.request(ARM, arm_req(3, 64, 100) + tail)
    assert len(o) == 44 and struct.unpack_from('<I', o, 40)[0] == want
    assert run(fast) == 0 and struct.unpack('<H', S.r16(fast, 0x0A30, 2))[0] == want
    fast.request(READ, R.read_request(1))
    blocks, _ = R.ep1_to_blocks(fast.ctl(85, *struct.pack('<I', 64 << 20)))
    d = json.loads(blocks[0][32:32 + struct.unpack_from('<I', blocks[0], 24)[0]])['series']
    assert d['frame_pause_sclk'] == want and d['regs']['0A30'] == struct.pack('<H', want).hex()


@pytest.mark.parametrize('tail', [struct.pack('<I', 31), struct.pack('<I', 0), struct.pack('<I', 65536), b'\0\0', b'\0' * 8])
def test_series_arm_frame_pause_refusals(fast, tail):
    """A pause outside 32…65 535 — E_BAD_ARG; a length other than 32/36 — E_BAD_LEN; no FPGA design writes, no series."""
    w0 = fast.counters()['writes']
    want = E_BAD_LEN if len(tail) != 4 else E_BAD_ARG
    assert code(lambda: fast.request(ARM, arm_req(3, 64, 100) + tail))[0] == want
    assert fast.counters()['writes'] == w0 and struct.unpack_from('<I', fast.request(STAT))[0] == 0
