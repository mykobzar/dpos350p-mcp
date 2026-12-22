"""P-8-fix (fixes after the F3 device run and the merge review): the "FPGA design required" refusal code of CH2, the calibration file from the loader
is visible in all four places, the shift in gen_len with byte 0x003A ≥ 32, DESIGN_GET on the stock FPGA design clears the bus admission."""
import json
import struct
import zlib

import pytest

from mcpscope.tools.c1.scen import model as M
from mcpscope.tools.l1 import link as L
from test_f14e import SID, cal_file, sec
from test_p8_chan import CH_SET, F_VDIV, ch_set

FAST_UC = 0xF2FA
ARM, DESIGN_GET, DESIGN_LIST = 0x0F50, 0x0040, 0x0041
E_UNSUPPORTED = 5


@pytest.fixture(scope='module')
def exe():
    return M.build(family_build=FAST_UC)


@pytest.fixture
def m(exe):
    x = M.ModelLink(exe=exe, build_no=FAST_UC, caps=M.CAPS_FAST)
    x.request(ARM, struct.pack('<I', FAST_UC))
    yield x
    x.close()


def test_ch2_without_bit5_gives_need_design_number(m):
    """Ch-034: E_UNSUPPORTED, detail 0x0200 + kind (kind unknown → 0x0200), the text names the required FPGA design."""
    with pytest.raises(L.DeviceError) as e:
        ch_set(m, 1, F_VDIV, vdiv=5)
    assert e.value.status == E_UNSUPPORTED and e.value.detail == 0x0200 and 'need one with CH2' in e.value.text


def _file():
    return cal_file([sec(7, 1, b'{"note":"x"}')], sid=SID, uc=FAST_UC)


def test_boot_calibration_is_seen_in_all_four_places(m):
    """File from the loader → c1_cal_boot_load at start: GET_CAL, DESIGN_GET, DESIGN_LIST and byte 56 of GET_STATUS (= cal_state()) ≠ 0 and equal to
    the loaded one. Before loading — zeros (the previous behaviour: "no calibration"). 🟡 byte 56 and GET_CAL — on the model by calling the same cal_state()/cal_get
    as in esp_link.c (esp_link.c is not part of the model)."""
    f = _file()
    crc = struct.unpack_from('<I', f, 60)[0]
    assert m.get_cal()[0] == 0 and m.request(DESIGN_GET)[28] == 0
    m._x(2, bytes([29]) + f)                                         # file in the loader memory
    m._x(2, bytes([28, 1]) + struct.pack('<4I', *SID))               # SID known
    assert m.cal_boot_load() == 1                                    # byte 56 of GET_STATUS = cal_state() = CAL_OK
    gc = m.get_cal()
    assert gc[0] == 1 and struct.unpack_from('<I', gc, 4)[0] == crc and struct.unpack_from('<I', gc, 8)[0] == len(f) and gc[20:] == f
    g = m.request(DESIGN_GET)
    assert g[28] == 1 and struct.unpack_from('<I', g, 32)[0] == crc          # the "FPGA design file" record in DESIGN_GET: state, number
    lst = m.request(DESIGN_LIST)
    assert lst[5] & 0x20 and struct.unpack_from('<I', lst, 4 + 28)[0] == crc


def test_boot_calibration_wrong_sid_stays_zero_state_not_ok(m):
    m._x(2, bytes([29]) + _file())
    m._x(2, bytes([28, 1]) + struct.pack('<4I', 1, 2, 3, 4))
    assert m.cal_boot_load() == 4                                    # CAL_SID_MISMATCH: invalid, no number
    assert m.request(DESIGN_GET)[28] == 4 and m.request(DESIGN_LIST)[5] & 0x20 == 0


def test_gen_len_shift_byte_over_31(exe):
    """0x003A ≥ 32: the shift 1u << c[10] is undefined (on x86 — 1 << (c & 31)); now gen_len = 0."""
    caps = bytes(M.CAPS_FAST[:10]) + bytes([40]) + bytes(M.CAPS_FAST[11:])
    x = M.ModelLink(exe=exe, build_no=FAST_UC, caps=caps)
    try:
        x.request(ARM, struct.pack('<I', FAST_UC))
        assert json.loads(x.request(0x0010))['design']['caps']['gen_len'] == 0
    finally:
        x.close()


def test_design_env_frequency_units_ksps_vs_hz(m):
    """Review N-2: rate_ksps — kS/s, the file rate_hz — Hz (factor 1000): section 8 at 950 MS/s — valid at clock 950000 (DESIGN_GET field 36, bit 8),
    the exact frequency in GET_CAPS sample_rates.calibrated.rx_delay.exact = [950000]. The model now executes the real design_env.c."""
    rx = struct.pack('<I8sB3x', 950000000, bytes([9] * 8), 0x0F)
    m.set_charge(1)
    m.request(0x0110, struct.pack('<IBBBBI', 950000, 0xFF, 0, 0, 0, 0))
    m._x(2, bytes([29]) + cal_file([sec(8, 1, rx)], sid=SID, uc=FAST_UC))
    m._x(2, bytes([28, 1]) + struct.pack('<4I', *SID))
    assert m.cal_boot_load() == 1
    have = struct.unpack_from('<I', m.request(DESIGN_GET), 36)[0]
    assert have & (1 << 8), hex(have)
    cal = json.loads(m.request(0x0010))['sample_rates']['calibrated']['rx_delay']
    assert cal['exact'] == [950000], cal


def test_design_get_on_stock_design_disarms_bus(m):
    """Review N-1: the stock FPGA design on the bus — DESIGN_GET clears the admission (as the next need_armed does); no writes."""
    m._x(2, bytes([M.CTL_DESIGN, M.D_STOCK]) + struct.pack('<HB', FAST_UC, 0x10) + bytes(M.CAPS_FAST[:15]) + b'\0' + bytes([0]))
    assert m.request(DESIGN_GET)[0] == 1
    c = m.counters()                                                  # an FPGA design change resets the counters: no writes after it
    assert c['admitted'] == 0 and c['writes'] == 0 and c['stock_writes'] == 0 and c['family_bad_writes'] == 0
