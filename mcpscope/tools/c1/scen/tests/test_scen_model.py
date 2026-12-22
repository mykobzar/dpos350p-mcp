"""C1 scenarios and the S1 A2.4 / A4 admission on the PC bus model (the real fpga_bus.c, fpga_cmds.c, c1_cmds.c, proto.c of the app)."""
import struct

import pytest

from mcpscope.tools.c1.scen import model as M, scenarios as S
from mcpscope.tools.l1 import link as L


@pytest.fixture
def fam():
    m = M.ModelLink()
    yield m
    m.close()


def run(link, names, build=M.MODEL_BUILD, writes=True):
    ctx = S.Ctx(writes=writes, build=build, log=lambda s: None)
    return {r.name: r for r in S.run(link, ctx, names)}, ctx


def status(e):
    try:
        e()
    except L.DeviceError as x:
        return x.status
    return 0


def test_family_all_scenarios_pass(fam):
    res, ctx = run(fam, S.ORDER + ('reboot_guard',))
    assert all(r.ok is True for r in res.values()), {n: r.steps for n, r in res.items() if r.ok is not True}
    c = fam.counters()
    assert c['family_bad_writes'] == 0 and c['power_off'] == 0 and c['lock'] == 0 and c['reboot'] == 0
    assert ctx.window == dict(lo=40, hi=88, center=64)
    assert not any(a in (0x0003, 0x006C) or 0x0B00 <= a <= 0x0BFF or 0x0300 <= a <= 0x03FF for a, _ in fam.writes())


def test_stock_design_read_only():
    m = M.ModelLink(design=M.D_STOCK)
    res, ctx = run(m, S.ORDER)
    assert [res[n].ok for n in ('identification', 'capability table', 'power')] == [True] * 3
    assert all(r.ok is None for n, r in res.items() if n not in ('identification', 'capability table', 'power'))
    c = m.counters()
    assert c['stock_writes'] == 0 and c['power_off'] == 0 and not ctx.admitted
    assert res['identification'].data['id'] == S.STOCK_ID.hex()
    m.close()


def test_no_design_no_id():
    m = M.ModelLink(design=M.D_NONE)
    res, ctx = run(m, ('ident',))
    assert res['identification'].ok is False and not ctx.admitted and m.counters()['writes'] == 0
    m.close()


@pytest.mark.parametrize('kw, code', [
    (dict(mapv=0x01), S.E_STATE),                     # map scope9 (1), not 0x10 (S1 A4)
    (dict(build_no=0xC402), S.E_BAD_ARG),             # the build is not in the c1_family.h list
    (dict(bad_caps_sum=True), S.E_STATE),             # capability table checksum (A4.2)
])
def test_arm_refusals(kw, code):
    m = M.ModelLink()
    m.set_design(M.D_FAMILY, **kw)
    b = kw.get('build_no', M.MODEL_BUILD)
    assert status(lambda: m.request(S.FPGA_ARM, struct.pack('<I', b))) == code
    assert status(lambda: S.w16(m, 0x0020, [1])) == S.E_STATE
    assert m.counters()['writes'] == 0 and m.counters()['admitted'] == 0
    m.close()


def test_arm_usercode_mismatch(fam):
    assert status(lambda: fam.request(S.FPGA_ARM, struct.pack('<I', 0xC400))) == S.E_BAD_ARG
    assert fam.counters()['admitted'] == 0


def test_arm_jtag_spelling(fam):                      # 0x01C40000 — the hexadecimal JTAG byte spelling of the same build
    o = fam.request(S.FPGA_ARM, struct.pack('<I', 0x01C40000))
    assert struct.unpack_from('<I', o)[0] == 1


def test_design_swap_disarms(fam):
    fam.request(S.FPGA_ARM, struct.pack('<I', M.MODEL_BUILD))
    S.w16(fam, 0x0020, [1])
    fam.swap_design(M.D_STOCK)
    n = fam.counters()['writes']
    assert status(lambda: S.w16(fam, 0x0020, [2])) == S.E_STATE
    assert fam.counters()['writes'] == n and fam.counters()['admitted'] == 0
    fam.swap_design(M.D_FAMILY, 0xC401, 0x10)         # the same build came back — admission only with a new FPGA_ARM
    assert status(lambda: S.w16(fam, 0x0020, [2])) == S.E_STATE


@pytest.mark.parametrize('a, n, ok', [
    (0x0020, 4, True), (0x0100, 3, True), (0x0104, 5, True), (0x0A00, 1, True), (0x0A02, 2, True), (0x0A30, 2, True),
    (0x0000, 1, False), (0x0001, 1, False), (0x0003, 1, False), (0x006C, 1, False), (0x0B00, 1, False), (0x0B03, 1, False),
    # P-8 B1: 0x0300…0x0302 = 0 — allowed (S1 A7), but already 0 after loading: relays are not touched, no write; CH2 0x0304 — no
    # (CAPS_BASE: 0x0034 bit 5 = 0); 0x0309 — no
    (0x0300, 1, True), (0x0301, 1, True), (0x0302, 1, True), (0x0304, 1, False), (0x0309, 1, False), (0x0308, 1, False),
    (0x0900, 1, True), (0x0901, 1, False), (0x0900, 2, False), (0x1000, 2, False), (0x0400, 1, False), (0x0600, 1, False),
    (0x0A20, 1, False), (0x0022, 4, False), (0xFFFF, 2, False), (0x0200, 2, False), (0x0040, 1, False), (0x2000, 1, False),
])
def test_write_map(fam, a, n, ok):
    fam.request(S.FPGA_ARM, struct.pack('<I', M.MODEL_BUILD))
    w0 = fam.counters()['writes']
    st = status(lambda: S.w16(fam, a, bytes(n)))
    assert (st == 0) == ok, st
    assert fam.counters()['writes'] - w0 == (n if ok and not 0x0300 <= a <= 0x0302 else 0)


def test_fast_part_with_fast_design():
    caps = bytes([1, 2, 1, 100, 0x18, 0, 0x10, 0, 0, 1, 0, 1, 1, 0, 0])
    m = M.ModelLink(caps=caps)
    m.request(S.FPGA_ARM, struct.pack('<I', M.MODEL_BUILD))
    assert status(lambda: S.w16(m, 0x0600, [0])) == 0 and status(lambda: S.w16(m, 0x0A20, [0])) == 0
    assert status(lambda: S.w16(m, 0x0300, [12])) == S.E_BAD_ARG         # outside 0…11 (S1 A7; P-8 B1)
    m.close()


@pytest.mark.parametrize('a, n', [(0x0001, 9), (0x0002, 2), (0x0040, 1), (0x0030, 16), (0x006C, 8), (0x0000, 1)])
def test_unadmitted_reads_refused(fam, a, n):
    assert status(lambda: S.r16(fam, a, n)) == S.E_STATE


def test_unadmitted_old_form_reads(fam):            # 0x0F52 (register byte) — the same admission: 0x01 up to 8, 0x02
    assert fam.request(S.FPGA_REGR, bytes([0x01, 8])) == S.OURS_ID
    assert status(lambda: fam.request(S.FPGA_REGR, bytes([0x6C, 8]))) == S.E_STATE


# 0x0100/0x0101/0x0105 — present since P-8 B1 (chan.c); 0x0102…0x0104 (auto-zero, offset table) — E_UNSUPPORTED; 0x0040 — since P-8 B3 DESIGN_GET;
# 0x0240…0x0244 — since P-9 B1a/B1b series (Ch-036); 0x0021…0x0023 — series stream (B1b); STREAM_OPEN 0x0020 — no;
# 0x0120/0x0123 — since P-10 Z1 TRIG_SET/TRIG_GET (Ch-037); TRIG_FORCE 0x0121, TRIG_STAT 0x0122 — no
@pytest.mark.parametrize('cmd', [0x0102, 0x0103, 0x0104, 0x0121, 0x0122, 0x0020, 0x0200, 0x0210, 0x0230, 0x0300, 0x0310,
                                 0x0F40, 0x0F43])
def test_old_modes_unsupported(fam, cmd):
    assert status(lambda: fam.request(cmd, b'')) == S.E_UNSUPPORTED


@pytest.mark.parametrize('cmd, p', [(0x0F5C, bytes(4))])     # BUS_TEST 0x0F58 since F1 — fast write; GEN_OFF 0x0F5B since F1-S return 1
def test_bus_test_and_generator_unsupported(fam, cmd, p):
    fam.request(S.FPGA_ARM, struct.pack('<I', M.MODEL_BUILD))
    assert status(lambda: fam.request(cmd, p)) == S.E_UNSUPPORTED


def test_capture_needs_admission(fam):
    assert status(lambda: S.cap(fam, 0x03, 2)) == S.E_STATE
    assert fam.counters()['frames_emitted'] == 0 and fam.counters()['writes'] == 0


def test_capture_bad_args(fam):
    fam.request(S.FPGA_ARM, struct.pack('<I', M.MODEL_BUILD))
    for mode, lines in ((0x13, 2), (0x03, 0), (0x03, 8192)):
        assert status(lambda: S.cap(fam, mode, lines)) == S.E_BAD_ARG


def test_power_off_order_family(fam):               # S1 A5: family — 0xA5 to 0x0003 as two bytes, then the stock form
    fam.power_off()
    w = fam.writes()
    assert w[0] == (0x0003, 0xA5) and fam.counters()['power_off'] == 1
    assert w[1] == (0x0003, 0x01)                    # stock form: one address byte 0x03 after the data byte = 0x0003


def test_power_off_order_stock():                    # other: first the stock form (0x03 = 0x01), after 0.3 s 0xA5
    m = M.ModelLink(design=M.D_STOCK)
    m.power_off()
    assert m.writes() == [(0x03, 0x01), (0x03, 0xA5)] and m.counters()['power_off'] == 1
    m.close()


def test_two_address_bytes_stock_takes_last():
    m = M.ModelLink(design=M.D_STOCK)
    m.hang_address_byte(0x0B)
    assert S.r16(m, 0x0001, 8) == S.STOCK_ID          # 0x00, 0x01: the stock FPGA design takes the last one (model; on the device — No. 18)
    assert S.r16(m, 0x0002, 1) == b'\x00'
    m.set_charge(1)
    assert S.r16(m, 0x0002, 1) == b'\x01'
    m.close()


def test_hanging_byte_family_reads(fam):
    fam.hang_address_byte(0x0B)
    assert S.r16(fam, 0x0001, 8) == S.OURS_ID         # without the two address bytes it would be 0x0B00/0x0B01 (A2.2)


def test_repeat_request_cached(fam):                 # protocol spec: a repeat with the same number — the previous answer, the command is not repeated
    fam.request(S.FPGA_ARM, struct.pack('<I', M.MODEL_BUILD))
    f = M.frame(S.REGW16, 77, struct.pack('<H', 0x0024) + b'\x09')
    a = fam.raw(f)
    b = fam.raw(f)
    assert a[0]['status'] == 0 and b[0]['flags'] & 4
    assert struct.unpack('<H', S.r16(fam, 0x0025, 2))[0] == 1


def test_get_info_and_caps_layout(fam):
    info = fam.request(S.GET_INFO)
    assert info[0] == 2 and info[16:28] == b'mcpscope-c1t' and struct.unpack_from('<I', info, 12)[0] == 0x00020000
    import json
    caps = json.loads(fam.request(S.GET_CAPS))
    assert set(caps['commands']) >= {'FPGA_ARM', 'FPGA_REGR16', 'FPGA_REGW16', 'CAPTURE', 'GET_STATUS', 'REBOOT'}
    assert 'transports' not in caps                   # protocol spec: no measurement — no field


def test_loader_with_stock_design():                 # REBOOT is allowed only when the stock FPGA design is in the chip (Ch-009)
    m = M.ModelLink(design=M.D_STOCK)
    res, ctx = run(m, ('loader',))
    assert res['return to the loader'].ok is True and m.counters()['reboot'] == 1 and m.stock_now() == 1
    m.close()
