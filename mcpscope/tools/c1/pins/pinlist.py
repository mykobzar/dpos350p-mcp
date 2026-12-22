"""C1-V: OUR OWN list of all 148 I/O pins of the GW1N-LV9EQ176 FPGA — pin-check tool requirement 1.

The list is written here as literals: it is NOT read from the pin file and NOT built from the build report (otherwise the check would be a comparison
with itself). The test `tests/test_pinlist.py` checks it against the pin table, against `cst` and against the package pinout — separately.

Sources (the pin table; paths from the repository root):
  • direction — pin table, column "allowed direction"; `cst` = `patch/fpga/scope/scope_eq176.cst` (sha256 below);
  • port ↔ pin — `cst:1-128` (the pin table refers to the same lines);
  • type — `cst:129-256`, all LVCMOS33;
  • drive — `cst`: DRIVE=16 for pe_d[*], pe0, pe2, pe3 (`cst:201-212`; pin table row "165…158"); for other outputs `cst` sets no drive
    → the tool default of 8 mA (build report of the reference build `mcpscope/ref/c1/c/scope9_c300/s.rpt.txt`, column Drive) 🟡;
    for inputs — "NA";
  • pull — `cst`: pin5 NONE (`cst:232`; pin table "input only, no pull"), pin42/170/171 DOWN (`cst:233-235`; pin table, N-1);
    for the rest `cst` sets none → UP by default: pin table ("an input pin with no pull set in cst is
    also pulled up by default" ✅); confirmed by the reference build report (column Pull Mode) ✅.
    Pin 168 (PE1): R-43 — the pin file is not changed → no pull set in `cst`,
    UP in the build report ✅ (`scope9_c300/s.rpt.txt`, row "168/3 | pe1 | in … UP"). Note: the decision record
    says "no pull": that is about the pin file, while the pin in the design is pulled up by default;
  • the 20 undescribed pins — per the pin table: 8 ADC clock returns, 8 and 10, 16, 17, 19, 20, 9, 21, 23, 172–174 — "do not
    describe in the design", in the build report — no signal ("-"), not outputs. Exception — pin 20 (TDO): it is an output of the FPGA's own JTAG port
    ("JTAG: TDO | FPGA output"), the tool shows it as `out` with the TDO function; it is allowed only this way — without
    a design signal and with the CFG column = TDO (otherwise it would be JTAG given away to an ordinary pin). The wording "not
    outputs" for undescribed pins and the TDO rule contradict each other — noted;
  • SAMPLE chain bits (JTAG snapshot): `dpos350p/ref/agent_work/fpga_research/eq176_bsr.csv` — from the vendor BSDL
    (control bit: 1 = input, 0 = output). JTAG pins 16, 17, 19, 20 are not in the chain,
    so the snapshot sees 144 pins out of 148.
"""
import csv
import hashlib
import os

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..', '..'))
CST_PATH = 'patch/fpga/scope/scope_eq176.cst'
CST_SHA256 = 'e98bebdd6ea6a8bc7b42426461cd8c056e68f431ce54b07b7b090dfb7c52ca08'   # cst in the repository; scope9 — byte for byte the same
# P-5 Z1 (12 mA allowed; 16 mA — not): FAST pin file 12 mA — the repository one, where eight lines
# IO_PORT "adc_clk[0…7]" got " DRIVE=12" and nothing else (cst:193-200). Accepted only for the numbers in EXP_DRIVE12 (build.py).
CST_D12_PATH = 'patch/fpga/scope/scope_eq176_d12.cst'
CST_D12_SHA256 = '1762a62920ec58863c724f8ee59e6a794c63a8f558251881b28323fe9c824497'
EXP_DRIVE12 = ('0x0000F2F9',)   # user_code (as in r.tcl; device.cfg — after norm "0x0x…" → "0x…")
# P-6 Z2 (16 mA — not allowed): FAST pin file 24 mA — the same, " DRIVE=24" on the same
# eight adc_clk lines and nothing else. Accepted only for the numbers in EXP_DRIVE24 (build.py); a number is in at most one list.
CST_D24_PATH = 'patch/fpga/scope/scope_eq176_d24.cst'
CST_D24_SHA256 = '2c6d5024125fb5a73c8616941d20b4d5700ccce74b581796cbfd2df8278a00f1'
EXP_DRIVE24 = ('0x0000F2FA',)
# ADC clock drive → (file, checksum, build numbers); there are no other variants
DRIVE_VARIANTS = {12: (CST_D12_PATH, CST_D12_SHA256, EXP_DRIVE12), 24: (CST_D24_PATH, CST_D24_SHA256, EXP_DRIVE24)}
assert not set(EXP_DRIVE12) & set(EXP_DRIVE24)
BSR_PATH = 'dpos350p/ref/agent_work/fpga_research/eq176_bsr.csv'
BSR_SHA256 = 'b3e71a7e67fac735c3b62fe8a8f58835d2582c52b91fcddadb91c78c62c190ac'   # chain table: checked on read
BSR_LEN = 544                # "Length 544 bits", BSDL

IN, OUT, IO, NODESC = 'in', 'out', 'io', '-'      # NODESC — the pin is not described in the design
TYPE = 'LVCMOS33'

# --- port ↔ pin: cst:1-128 (the pin table refers to these lines) ---
_ADC = {7: 49, 6: 50, 5: 51, 4: 52, 3: 53, 2: 54, 1: 55, 0: 56, 15: 64, 14: 63, 13: 62, 12: 61, 11: 60, 10: 59, 9: 58, 8: 57,
        23: 71, 22: 72, 21: 73, 20: 74, 19: 75, 18: 76, 17: 77, 16: 78, 31: 86, 30: 85, 29: 84, 28: 83, 27: 82, 26: 81, 25: 80,
        24: 79, 39: 96, 38: 97, 37: 98, 36: 99, 35: 100, 34: 101, 33: 102, 32: 103, 47: 112, 46: 111, 45: 109, 44: 108, 43: 107,
        42: 106, 41: 105, 40: 104, 55: 118, 54: 119, 53: 120, 52: 121, 51: 122, 50: 123, 49: 124, 48: 125, 63: 138, 62: 137,
        61: 136, 60: 135, 59: 129, 58: 128, 57: 127, 56: 126}
_ADC_CLK = [48, 68, 70, 92, 94, 114, 117, 140]                       # cst:65-72; pin table "ADC clock inputs (ENC)"
_ADC_CLK_RET = [47, 67, 69, 91, 93, 113, 116, 139]                   # pin table "the same ADC clock nets (returns)" — do not describe
_PE_D = [165, 164, 163, 162, 161, 160, 159, 158]                     # pe_d[0..7], cst:73-80; pin table "165…158 (D0…D7)"
_DAC_D = [141, 142, 143, 144, 145, 146, 147, 148, 149, 150, 151, 152, 153, 156]   # cst:115-128; pin table "141–153, 156"

# (pin, port, direction, pull, drive, source)
_D = []
for i, p in _ADC.items():
    _D.append((p, 'adc[%d]' % i, IN, 'UP', 'NA', 'pin table "ADC data outputs — input only"; cst:1-64'))
for i, p in enumerate(_ADC_CLK):
    _D.append((p, 'adc_clk[%d]' % i, OUT, 'UP', '8', 'pin table "ADC clock inputs (ENC) — output"; cst:65-72'))
for i, p in enumerate(_PE_D):
    _D.append((p, 'pe_d[%d]' % i, IO, 'UP', '16', 'pin table "port E PE8…PE15 — bidirectional"; cst:73-80, 201-208'))
_D += [
    (169, 'pe0', IO, 'UP', '16', 'pin table "PE0, PE2, PE3 — bidirectional"; cst:81, 209'),
    (168, 'pe1', IN, 'UP', 'NA', 'pin table "PE1 — input only"; cst:82, 210 (no pull set, R-43 "1")'),
    (167, 'pe2', IO, 'UP', '16', 'pin table; cst:83, 211'),
    (166, 'pe3', IO, 'UP', '16', 'pin table; cst:84, 212'),
    (14, 'ch1_gain[0]', OUT, 'UP', '8', 'pin table "channel 1 gain code — output"; cst:85'),
    (15, 'ch1_gain[1]', OUT, 'UP', '8', 'pin table; cst:86'),
    (24, 'ch1_gain[2]', OUT, 'UP', '8', 'pin table; cst:87'),
    (37, 'ch2_gain[0]', OUT, 'UP', '8', 'pin table "channel 2 gain code — output"; cst:88'),
    (38, 'ch2_gain[1]', OUT, 'UP', '8', 'pin table; cst:89'),
    (39, 'ch2_gain[2]', OUT, 'UP', '8', 'pin table; cst:90'),
    (35, 'ch1_div', OUT, 'UP', '8', 'pin table "divider, coupling, bandwidth — output"; cst:91'),
    (31, 'ch1_ac', OUT, 'UP', '8', 'pin table; cst:92'),
    (25, 'ch1_bw20', OUT, 'UP', '8', 'pin table; cst:93'),
    (28, 'ch1_bw150', OUT, 'UP', '8', 'pin table; cst:94'),
    (29, 'ch2_div', OUT, 'UP', '8', 'pin table; cst:95'),
    (30, 'ch2_ac', OUT, 'UP', '8', 'pin table; cst:96'),
    (33, 'ch2_bw20', OUT, 'UP', '8', 'pin table; cst:97'),
    (36, 'ch2_bw150', OUT, 'UP', '8', 'pin table; cst:98'),
    (11, 'route_a', OUT, 'UP', '8', 'pin table "channel routing — output"; cst:99'),
    (12, 'route_b', OUT, 'UP', '8', 'pin table; cst:100'),
    (6, 'power_hold', OUT, 'UP', '8', 'pin table "power hold — output; 1 = hold"; cst:101'),
    (7, 'power_btn', IN, 'UP', 'NA', 'pin table "power button — input only"; cst:102'),
    (41, 'hold_b', OUT, 'UP', '8', 'pin table "generator output filter — output"; cst:103'),
    (5, 'pin5', IN, 'NONE', 'NA', 'pin table "charge flag — input only, no pull"; cst:104, 232'),
    (42, 'pin42', IN, 'DOWN', 'NA', 'pin table "input only, with pull-down" (N-1); cst:105, 233'),
    (170, 'pin170', IN, 'DOWN', 'NA', 'pin table (N-1); cst:106, 234'),
    (171, 'pin171', IN, 'DOWN', 'NA', 'pin table (N-1); cst:107, 235'),
    (4, 'clk_ref', IN, 'UP', 'NA', 'pin table "MS5351M CLK0 and CLK1 outputs — input only"; cst:108'),
    (3, 'clk_dac', IN, 'UP', 'NA', 'pin table; cst:109'),
    (157, 'dac_clk', OUT, 'UP', '8', 'pin table "DAC clock — output"; cst:110'),
    (26, 'pwm_ch1', OUT, 'UP', '8', 'pin table "PWM — output"; cst:111'),
    (18, 'pwm_ch2', OUT, 'UP', '8', 'pin table; cst:112'),
    (27, 'pwm_gen_off', OUT, 'UP', '8', 'pin table; cst:113'),
    (32, 'pwm_gen_amp', OUT, 'UP', '8', 'pin table; cst:114'),
]
for i, p in enumerate(_DAC_D):
    _D.append((p, 'dac_d[%d]' % i, OUT, 'UP', '8', 'pin table "DAC data — output"; cst:115-128'))

# undescribed: (pin, service function in the CFG column of the report or '-', whether an output is allowed, source)
_U = [(p, None, 'pin table "ADC clock returns — do not describe in the design"') for p in _ADC_CLK_RET] + [
    (8, None, 'pin table "protection chip SDA — never describe in the design" (N-2; safety rule)'),
    (10, None, 'pin table "protection chip SCL — never describe in the design" (N-2; safety rule)'),
    (16, 'TMS', 'pin table "JTAG — service pins, not used in the design"'),
    (17, 'TCK', 'pin table "JTAG"'),
    (19, 'TDI', 'pin table "JTAG"'),
    (20, 'TDO', 'pin table "JTAG"; "TDO — FPGA output"'),
    (9, 'JTAGSEL_N', 'pin table "JTAGSEL_N — do not describe in the design"'),
    (21, 'RECONFIG_N', 'pin table "RECONFIG_N — do not describe in the design; a low pulse reloads the FPGA"'),
    (23, 'DONE', 'pin table "DONE — do not describe in the design"'),
    (172, 'MODE1', 'pin table "tied to ground via 0 Ohm — do not describe in the design; driving 1 is a short"'),
    (173, 'MODE2', 'pin table (the same)'),
    (174, 'MODE0', 'pin table (the same)'),
]
ADC_CLK_PINS = tuple(_ADC_CLK)


def cst_drive(ref_bytes, ma):
    """Pin file of ma mA (12 or 24 — DRIVE_VARIANTS) from the repository file: on eight lines adc_clk[0…7] (each exactly once)
    " DRIVE=<ma>" before ";". None — if some line is not present exactly once (wrong repository file)."""
    assert ma in DRIVE_VARIANTS
    out = ref_bytes
    for i in range(len(_ADC_CLK)):
        ln = b'IO_PORT "adc_clk[%d]" IO_TYPE=LVCMOS33;\n' % i
        if out.count(ln) != 1:
            return None
        out = out.replace(ln, ln[:-2] + b' DRIVE=%d;\n' % ma)
    return out


def cst_drive12(ref_bytes):
    return cst_drive(ref_bytes, 12)


JTAG_PINS = (16, 17, 19, 20)
TDO_PIN = 20


class Pin:
    __slots__ = ('num', 'port', 'dir', 'pull', 'drive', 'type', 'cfg', 'src', 'ctl', 'dat')

    def __init__(self, num, port, d, pull, drive, cfg, src):
        self.num, self.port, self.dir, self.pull, self.drive, self.type, self.cfg, self.src = num, port, d, pull, drive, TYPE, cfg, src
        self.ctl = self.dat = None

    @property
    def described(self):
        return self.port is not None

    def __repr__(self):
        return 'Pin(%d, %s, %s)' % (self.num, self.port or '-', self.dir)


def _build():
    pins = {}
    for num, port, d, pull, drive, src in _D:
        assert num not in pins, num
        pins[num] = Pin(num, port, d, pull, drive, None, src)
    for num, cfg, src in _U:
        assert num not in pins, num
        # undescribed: no signal in the report, direction in (except TDO), pull — by default (UP), drive NA
        pins[num] = Pin(num, None, NODESC, 'UP', 'NA', cfg, src)
    return pins


PINS = _build()
assert len(PINS) == 148 and sum(p.described for p in PINS.values()) == 128


def file_sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for b in iter(lambda: f.read(1 << 16), b''):
            h.update(b)
    return h.hexdigest()


def load_bsr(path=None):
    """SAMPLE chain bits from the BSDL table: pin → (data bit, control bit). Sets Pin.dat / Pin.ctl."""
    path = path or os.path.join(ROOT, BSR_PATH)
    if file_sha256(path) != BSR_SHA256:
        raise ValueError('chain table %s changed (sha256 is not %s…): the bit list is not trusted' % (path, BSR_SHA256[:12]))
    m = {}
    with open(path, newline='') as f:
        for r in csv.DictReader(f):
            if r['pin']:
                m[int(r['pin'])] = (int(r['bit']), int(r['control_bit']))
    for num, p in PINS.items():
        if num in m:
            p.dat, p.ctl = m[num]
        elif num not in JTAG_PINS:
            raise ValueError('pin %d is not in the chain table %s' % (num, path))
    return m


load_bsr()
PE_C = (169, 167, 166)          # PE0, PE2, PE3 — "pins 169, 167, 166 — output if and only if PE1 = 1"
PE_D = tuple(_PE_D)              # D0…D7 — "output if and only if PE1 = 1 or PE2 = PE3 = 0"
PE1, PE2, PE3 = 168, 167, 166    # levels are taken from the same snapshot
