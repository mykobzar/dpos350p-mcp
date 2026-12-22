"""Check of the tool itself: the build report of an existing FPGA design — 0 discrepancies; copies
with a deliberate discrepancy of each kind — refusal with a code; snapshots of the stock design — against the stock list; snapshots with a flipped bit."""
import os
import re
import shutil

import numpy as np
import pytest

from mcpscope.tools.c1.pins import pincheck as PC
from mcpscope.tools.c1.pins import pinlist as PL
from mcpscope.tools.c1.pins import snapshot as S

REF = os.path.join(PL.ROOT, 'mcpscope/ref/c1/c/scope9_c300')
# sha256 of the design file of this build (impl/pnr/s.bin of an earlier remote build; not copied into the repository — a trial build, not fit for the device)
DESIGN_SHA = 'be4b8207b7ef808b8ade576d8110d346ca5a207e94a4566726d439c5d9a922f4'
PROBE = os.path.join(PL.ROOT, 'dpos350p/ref/probe')
STOCK_NPZ = os.path.join(PROBE, 'pins_20261106-221057.npz')


def run(d, sha=DESIGN_SHA):
    out = []
    code, res = PC.run_build(d, design_sha=sha, out=out.append)
    return code, res, '\n'.join(out)


@pytest.fixture
def copy(tmp_path):
    d = tmp_path / 'b'
    shutil.copytree(REF, d)
    return d


def edit(path, old, new, count=1):
    t = path.read_text()
    assert t.count(old) >= count, (path, old)
    path.write_text(t.replace(old, new, count))


def row_edit(path, pattern, col, value):
    """Report rows matching pattern (both tables): column col (by the header of its own table) := value."""
    lines = path.read_text().split('\n')
    hdr, n = None, 0
    for i, ln in enumerate(lines):
        if '|' not in ln:
            continue
        cells = ln.split('|')
        if cells[0].strip() in ('Port Name', 'Loc./Bank'):
            hdr = [c.strip() for c in cells]
            continue
        if hdr and re.search(pattern, ln):
            j = hdr.index(col)
            w = len(cells[j])
            cells[j] = (' ' + value).ljust(w)
            lines[i] = '|'.join(cells)
            n += 1
    assert n, pattern
    path.write_text('\n'.join(lines))
    return n


# ---------------------------------------------------------------- reference report
def test_reference_zero():
    code, res, out = run(REF)
    assert code == 0, out
    assert res['discrepancies'] == 0 and 'discrepancies: 0' in out
    assert DESIGN_SHA in out and res['cst_sha256'] == PL.CST_SHA256


def test_design_sum_required(copy):
    code, res, out = run(copy, sha=None)
    assert code == 2 and 'design file' in out


# ---------------------------------------------------------------- kinds of deliberate discrepancies
def test_input_became_output(copy):
    # adc[0] (pin 56) — "input only"; both tables show an output
    assert row_edit(copy / 's.rpt.txt', r'^adc\[0\] |^56/2 ', 'Dir.', 'out') == 2
    code, res, out = run(copy)
    assert code == 1 and 'discrepancies: 0' not in out
    assert any('adc[0]' in b and 'direction "out"' in b for b in res['items'])


def test_undescribed_return_clock_became_output(copy):
    assert row_edit(copy / 's.rpt.txt', r'^47/2 ', 'Dir.', 'out') == 1
    code, res, out = run(copy)
    assert code == 1 and any('pin 47' in b and 'input only' in b for b in res['items'])


def test_pin8_described(copy):
    # pin 8 was described in the pin file and the design: a cst line and rows of both tables
    edit(copy / 'scope9_eq176.cst', 'IO_LOC "pin171" 171;', 'IO_LOC "pin171" 171;\nIO_LOC "sda" 8;')
    row_edit(copy / 's.rpt.txt', r'^8/3 ', 'Signal', 'sda')
    rpt = (copy / 's.rpt.txt').read_text().split('\n')
    i = next(k for k, ln in enumerate(rpt) if ln.startswith('clk_ref '))
    rpt.insert(i, rpt[i].replace('clk_ref', 'sda    ').replace('4/3  ', '8/3  ').replace('IOL2[B]', 'IOL4[B]'))
    (copy / 's.rpt.txt').write_text('\n'.join(rpt))
    code, res, out = run(copy)
    assert code == 1
    assert any('sda' in b and 'extra pin 8' in b for b in res['items'])
    assert any('pin 8' in b and 'not described' in b for b in res['items'])
    assert any('not in the allowed list' in b and 'IO_LOC "sda" 8' in b for b in res['items'])


def test_other_pull(copy):
    row_edit(copy / 's.rpt.txt', r'^pin42 |^42/3 ', 'Pull Mode', 'UP')
    code, res, out = run(copy)
    assert code == 1 and any('pin42' in b and 'pull UP, list says DOWN' in b for b in res['items'])


def test_pe1_pull_down_is_discrepancy(copy):
    # R-43 "1": the pin file is not changed — a pull-down on 168 would be a discrepancy
    row_edit(copy / 's.rpt.txt', r'^pe1 |^168/3 ', 'Pull Mode', 'DOWN')
    code, res, out = run(copy)
    assert code == 1 and any('pe1' in b and 'pull DOWN' in b for b in res['items'])


def test_other_drive(copy):
    row_edit(copy / 's.rpt.txt', r'^pe_d\[0\] |^165/3 ', 'Drive', '8')
    code, res, out = run(copy)
    assert code == 1 and any('pe_d[0]' in b and 'drive 8, list says 16' in b for b in res['items'])


def test_cst_changed(copy):
    edit(copy / 'scope9_eq176.cst', 'IO_PORT "pe0" IO_TYPE=LVCMOS33 DRIVE=16;', 'IO_PORT "pe0" IO_TYPE=LVCMOS33 DRIVE=8;')
    code, res, out = run(copy)
    assert code == 1 and 'does NOT match' in out
    assert any('removed or changed line' in b for b in res['items'])


def test_cst_group_lines_refused(copy):
    # K1-V (gate review): a GROUP/GRP_LOC tail without INS_LOC — refusal (formerly allowed for build_std.sh GRP)
    with open(copy / 'scope9_eq176.cst', 'a') as f:
        f.write('GROUP gff = {"u/stm/ff/*"};\nGRP_LOC gff R[2:8]C[4:30];\n')
    code, res, out = run(copy)
    assert code == 1 and any('not in the allowed list' in b for b in res['items'])


def test_build_param_added_tcl(copy):
    edit(copy / 'r.tcl', 'set_option -use_done_as_gpio 1\n', 'set_option -use_done_as_gpio 1\nset_option -use_jtag_as_gpio 1\n')
    code, res, out = run(copy)
    assert code == 1 and any('use_jtag_as_gpio' in b for b in res['items'])


def test_build_param_reconfig(copy):
    edit(copy / 'r.tcl', 'set_option -use_done_as_gpio 1\n', 'set_option -use_done_as_gpio 1\nset_option -use_reconfign_as_gpio 1\n')
    edit(copy / 'device.cfg', 'set RECONFIG_N regular_io = false', 'set RECONFIG_N regular_io = true')
    code, res, out = run(copy)
    assert code == 1
    assert any('use_reconfign_as_gpio' in b for b in res['items']) and any('RECONFIG_N regular_io = true' in b for b in res['items'])


def test_build_param_added_cfg_only(copy):
    edit(copy / 'device.cfg', 'set JTAG regular_io = false', 'set JTAG regular_io = true')
    code, res, out = run(copy)
    assert code == 1 and any('JTAG regular_io = true' in b for b in res['items'])


def test_build_param_unknown_tcl(copy):
    edit(copy / 'r.tcl', 'run all', 'set_option -use_cpu_as_gpio 1\nrun all')
    code, res, out = run(copy)
    assert code == 1 and any('use_cpu_as_gpio' in b for b in res['items'])


def test_jtag_pin_as_user_signal(copy):
    row_edit(copy / 's.rpt.txt', r'^16/3 ', 'CFG', '-')
    code, res, out = run(copy)
    assert code == 1 and any('pin 16' in b and 'service function' in b for b in res['items'])


def test_report_section_missing(copy):
    edit(copy / 's.rpt.txt', '8. All Package Pins', '8. Something Else')
    code, res, out = run(copy)
    assert code != 0 and 'All Package Pins' in out


def test_cli_exit_code(copy):
    assert PC.main(['build', str(REF), '--design-sha256', DESIGN_SHA]) == 0
    row_edit(copy / 's.rpt.txt', r'^adc\[1\] |^55/2 ', 'Dir.', 'out')
    assert PC.main(['build', str(copy), '--design-sha256', DESIGN_SHA]) == 1


# ---------------------------------------------------------------- JTAG snapshots
def _stock():
    z = np.load(STOCK_NPZ)
    return {k: z[k] for k in z.files}


def test_stock_snapshots():
    """Stock design snapshots against the stock list: 0 discrepancies (Ch-018: the stock design drives D with PE1 = 0, PE2 = 0 and any PE3).
    Snapshot ch1_vdiv1[5] (PE3 = 1, PE2 = 0, D — FPGA output) — the one on which the former list refused."""
    code, res = PC.run_snap(STOCK_NPZ, which='stock', out=lambda s: None)
    assert res['snapshots'] == 352 and code == 0 and res['items'] == []   # transitional snapshots (8 of 35 264) — in other files


def test_stock_snapshots_zero_elsewhere():
    z = _stock()
    n = 0
    for k, a in z.items():
        for i, row in enumerate(a):
            assert S.compare(list(row), 'stock') == [], (k, i)
            n += 1
    assert n == 352
    code, res = PC.run_snap(os.path.join(PROBE, 'pinsgen_20261106-221650.npz'), which='stock', out=lambda s: None)
    assert code == 0 and res['snapshots'] == 176


def test_new_list_stays_strict_on_pe3():
    """Our design is stricter: on a stock design snapshot with PE3 = 1, PE2 = 0 and D as outputs, the new list refuses on all D."""
    row = list(map(int, _stock()['ch1_vdiv1'][5]))
    P = PL.PINS
    assert (row[P[PL.PE1].dat], row[P[PL.PE2].dat], row[P[PL.PE3].dat]) == (0, 0, 1)
    assert S.compare(row, 'stock') == []
    bad = S.compare(row, 'new')
    assert sorted(b['pin'] for b in bad if 'PE1=0 PE2=0 PE3=1' in b['why']) == sorted(PL.PE_D)


def _base():
    return [int(x) for x in _stock()['base0'][0]]


def test_flip_ordinary_pin():
    bits = _base()
    assert S.compare(bits, 'stock') == []
    bits[PL.PINS[35].ctl] ^= 1                      # ch1_div (output) became an input
    bad = S.compare(bits, 'stock')
    assert [b['pin'] for b in bad] == [35]
    bits = _base()
    bits[PL.PINS[56].ctl] ^= 1                      # ADC data (input) became an output
    assert [b['pin'] for b in S.compare(bits, 'stock')] == [56]


def test_flip_undescribed_pin():
    for n in (47, 172, 21):                         # clock return; MODE1 (grounded); RECONFIG_N
        bits = _base()
        bits[PL.PINS[n].ctl] ^= 1
        assert [(b['pin'], b['got']) for b in S.compare(bits, 'stock')] == [(n, 'out')]
        assert [(b['pin'], b['got']) for b in S.compare(bits, 'new')] != []


def test_flip_port_e_where_input_required():
    z = _stock()
    rows = [list(map(int, r)) for a in z.values() for r in a]
    P = PL.PINS
    # PE1 = 0: PE0, PE2, PE3 must be inputs
    bits = next(r for r in rows if r[P[PL.PE1].dat] == 0 and S.compare(r, 'stock') == [])
    bits[P[169].ctl] = 0
    bad = S.compare(bits, 'stock')
    assert [b['pin'] for b in bad] == [169] and 'PE1=0' in bad[0]['why']
    # PE1 = 0 and PE2 = 1 (write): D must be inputs
    bits = next(r for r in rows if r[P[PL.PE1].dat] == 0 and r[P[PL.PE2].dat] == 1 and S.compare(r, 'stock') == [])
    bits[P[165].ctl] = 0
    bad = S.compare(bits, 'stock')
    assert [b['pin'] for b in bad] == [165] and 'PE2=1' in bad[0]['why']
    # PE1 is always an input
    bits = _base()
    bits[P[168].ctl] = 0
    assert [b['pin'] for b in S.compare(bits, 'stock')] == [168]


def test_new_list_idle_and_hex():
    from mcpscope.tools.c1.firstload.tests.fakes import make_bits, to_hex
    b = make_bits('new', (0, 0, 0))
    assert S.compare(b, 'new') == []
    assert S.from_hex(to_hex(b)) == b
    # at rest (step 3 of the first load): 169, 167, 166, 168 — inputs, 165…158 — outputs
    P = PL.PINS
    assert [b[P[n].ctl] for n in (169, 167, 166, 168)] == [1, 1, 1, 1]
    assert [b[P[n].ctl] for n in PL.PE_D] == [0] * 8
    b[P[10].ctl] = 0                                 # our design: SCL of the protection chip — output → discrepancy
    assert [x['pin'] for x in S.compare(b, 'new')] == [10]
    out = []
    code, _ = PC.run_snap(hexs=to_hex(b), which='new', out=out.append)
    assert code == 1 and 'discrepancies: 1' in out[-1]


# ---- stock snapshots refused by the strict list (decision 2026-11-28) ----
# In some snapshots the stock design drives D with PE1 = 0, PE2 = 0 and PE3 = 1 — the real behaviour of the stock design (since Ch-018 the
# stock list allows it). Below, by name (file → key → indices), the snapshots on which the strict `new` list (our design) refuses.
# Stock design snapshots — all `dpos350p/ref/probe/pins*.npz`, except snapshots of other designs: `pinsscope8*` (design scope8)
# and `pinsload3` (our design first.bin: outputs only 6 and 41). The list was obtained by running the tool
# during the C1-S integration; it may change only with a new decision.
STOCK_NOT_STOCK = ('pinsscope8_20261107.npz', 'pinsscope8b_20261107.npz', 'pinsscope8c_20261107.npz', 'pinsload3_20261107.npz')
STOCK_149 = {
    'pins_20261106-221057.npz': {'ch1_vdiv1': [5]},  # 1 of 352
    'pinsadc_20261106-221539.npz': {'c0_102': [5], 'c0_122': [0], 'c0_270': [0], 'c0_374': [0], 'c0_458': [5], 'c0_462': [0], 'c1_022': [0], 'c1_066': [0], 'c1_182': [0], 'c1_214': [0], 'c1_226': [0], 'c1_278': [0], 'c1_366': [0], 'c1_410': [0], 'c1_462': [5]},  # 15 of 1476
    'pinscharge_20261107.npz': {'x': [389, 411, 510, 736, 1190, 1262, 1276, 1495, 1514]},  # 9 of 1550
    'pinsclk_20261107.npz': {'x': [230, 548, 856, 1085, 1163, 1408, 1628, 1631, 2144, 2212, 2419, 2522, 2884, 2993, 3005, 3072, 3356, 3451, 3593, 4382, 4406, 4736, 4752, 4933, 4938, 5082, 5166, 5337, 5736, 5944, 6752, 6883, 6982, 7044, 7322, 7362, 7446, 7570, 7605, 7716, 7920, 7966]},  # 42 of 8000
    'pinsdac_20261106-221822.npz': {'tri': [242, 264], 'tri_small': [312]},  # 3 of 656
    'pinsdly_20261107.npz': {'base': [278], 'plus': [173, 303, 435], 'minus': [108, 168], 'back': [415]},  # 7 of 2800
    'pinsgen_20261106-221650.npz': {},  # 0 of 176
    'pinsload1_20261107.npz': {'base': [11]},  # 1 of 80
    'pinsmore_20261106-221304.npz': {'solo_ch2_bw1': [2], 'pos1_490': [0]},  # 2 of 472
    'pinsoff2_20261107.npz': {'v2': [223, 238, 381, 405, 459, 491, 699], 'v5': [221, 502], 'v6': [318], 'v9': [171, 558], 'v11': [205, 361, 690]},  # 15 of 3500
    'pinsoff_20261107.npz': {'x': [89]},  # 1 of 114
    'pinsphase2_20261107.npz': {'tb20': [224, 361, 652, 754, 921, 1115], 'tb24': [368, 430, 467, 879, 1154, 1180]},  # 12 of 2400
    'pinsphase_20261106.npz': {'tb12': [138, 158, 225], 'tb24': [119, 168, 216], 'tb26': [20, 35, 78, 162]},  # 10 of 1300
    'pinspower_20261107.npz': {'x': [185, 1100]},  # 2 of 2788
    'pinsser2_20261107.npz': {'g-1000': [117, 369, 646, 692], 'g+0000': [81, 165, 193, 422, 489, 523, 546, 613, 638, 651], 'g+1000': [84, 109, 166, 227, 231, 234, 326, 678], 't100': [105], 't250': [390, 483, 581, 677], 't400': [103, 411, 426, 429, 682]},  # 32 of 4200
    'pinsser_20261107.npz': {'c1_p020': [743], 'c1_p250': [682], 'c1_p480': [158, 161, 615], 'c0_p020': [180, 253, 275, 480, 483, 647, 693, 730, 834], 'c0_p250': [708], 'c0_p480': [103, 189, 229, 323, 360, 430, 554, 725]},  # 23 of 5400
}
STOCK_149_TOTAL = (175, 35264)          # (snapshots refused by the strict list, total stock design snapshots)


def _snap_keys(z):
    return [k for k in z.files if z[k].ndim == 2 and z[k].shape[1] == PL.BSR_LEN]


def test_stock_files_list_is_complete():
    import glob
    files = sorted(os.path.basename(f) for f in glob.glob(os.path.join(PROBE, 'pins*.npz')))
    assert sorted(set(files) - set(STOCK_NOT_STOCK)) == sorted(STOCK_149)


STOCK_TRANSIT = {        # 8 snapshots of 35 264: port E lines and D were read at different moments (PE2 or PE3 is just changing), D — on both sides
    ('pinsadc_20261106-221539.npz', 'c0_270', 0), ('pinsadc_20261106-221539.npz', 'c0_374', 0),
    ('pinsadc_20261106-221539.npz', 'c0_394', 0), ('pinsclk_20261107.npz', 'x', 1085), ('pinsclk_20261107.npz', 'x', 3710),
    ('pinsclk_20261107.npz', 'x', 6841), ('pinsdly_20261107.npz', 'back', 647), ('pinsser2_20261107.npz', 'g+1000', 234)}


def test_stock_snapshots_all_files_149():
    """All stock design snapshots (Ch-018): stock — no discrepancies, except 8 transitional snapshots (PE2/PE3 change at the moment of the snapshot;
    "4 + 4"), and only on D; new (our design, stricter) — refusal on D exactly on the snapshots listed above."""
    n_all = n_149 = 0
    transit = set()
    for f, exp in STOCK_149.items():
        path = os.path.join(PROBE, f)
        z = np.load(path)
        for k in _snap_keys(z):
            code, res = PC.run_snap(path, which='stock', key=k, out=lambda s: None)
            n_all += res['snapshots']
            for it in res['items']:
                transit.add((f, k, it['index']))
                assert it['pin'] in PL.PE_D, (f, k, it)
            got = {i for i in range(len(z[k])) if any(b['pin'] in PL.PE_D and 'PE2=' in b['why'] for b in S.compare(list(map(int, z[k][i])), 'new'))}
            assert got == set(exp.get(k, [])), (f, k)
            n_149 += len(got)
        assert set(exp) <= set(_snap_keys(z)), f
    assert (n_149, n_all) == STOCK_149_TOTAL
    assert {t[:2] + (t[2],) for t in transit} == {(f, k, i) for f, k, i in STOCK_TRANSIT}


def test_other_designs_not_stock():
    """Snapshots of other designs do not pass the stock design list (the tool tells designs apart): first.bin and scope8."""
    for f in STOCK_NOT_STOCK:
        path = os.path.join(PROBE, f)
        z = np.load(path)
        for k in _snap_keys(z):
            code, res = PC.run_snap(path, which='stock', key=k, out=lambda s: None)
            assert code == 1 and len({it['index'] for it in res['items']}) == res['snapshots'], (f, k)


def test_user_code_printed_once_prefixed_f1():
    """F1-S (F1-A N-10): Gowin writes "0x0x0000F101" into device.cfg; the tool prints "0x0000F101" and names the raw value."""
    from mcpscope.tools.c1.pins import pincheck as PC
    assert PC.norm_user_code('0x0x0000F101') == '0x0000F101'
    assert PC.norm_user_code('0x0000C300') == '0x0000C300' and PC.norm_user_code(None) is None


# ---------------------------------------------------------------- K1-V: placement of the PE0 clock cells (loc.cst at the end of the pin file)
LOC_OK = ('INS_LOC "u/out/ff/pa_s0" R2C8[2][A];\nINS_LOC "u/out/ff/pb_s0" R2C8[0][A];\n'
          'INS_LOC "u/out/ff/ck_Z_s" R2C8[0][B];\nINS_LOC "u/out/ff/v1_s0" R2C8[2][B];\n')


def _add_loc(copy, tail):
    with open(copy / 'scope9_eq176.cst', 'a') as f:
        f.write(tail)
    (copy / 'loc.cst').write_text(tail)


def test_loc_pass_and_sum(copy):
    _add_loc(copy, LOC_OK)
    code, res, out = run(copy)
    assert code == 0, out
    assert len(res['loc_lines']) == 4 and res['loc_sha256'] == PL.hashlib.sha256(LOC_OK.encode()).hexdigest()


@pytest.mark.parametrize('bad_line', ['IO_LOC "pe0" 170;', 'INS_LOC "u/out/ff/ne_s_s0" R2C8[1][A];'])
def test_loc_foreign_line_refused(copy, bad_line):
    _add_loc(copy, LOC_OK + bad_line + '\n')
    code, res, out = run(copy)
    assert code == 1 and any('not in the allowed list' in b for b in res['items'])


# F2-N: bus 6 clock half-select cells (OSER4) — allowed; the same cell of another bus or a cell in a pin row — refusal
LOC_O4 = ('INS_LOC "u/rx/ck[6].o4.sl[3].u" R13C46[3][A];\nINS_LOC "u/rx/ck[6].o4.a4_3_s0" R13C45[2][A];\n'
          'INS_LOC "u/rx/ck[6].o4.rp_s0" R13C45[0][A];\n')


def test_loc_o4_pass(copy):
    _add_loc(copy, LOC_OK + LOC_O4)
    code, res, out = run(copy)
    assert code == 0, out
    assert len(res['loc_lines']) == 7


def test_loc_o4_file_pass_and_mismatch(copy):
    # F2-N: build_f2.sh — loc.cst + loc_o4.cst at the end of the pin file; both files in the build folder; tail ≠ their concatenation — refusal
    _add_loc(copy, LOC_OK + LOC_O4)
    (copy / 'loc.cst').write_text(LOC_OK)
    (copy / 'loc_o4.cst').write_text(LOC_O4)
    code, res, out = run(copy)
    assert code == 0, out
    (copy / 'loc_o4.cst').write_text(LOC_O4.replace('R13C45[0][A]', 'R13C44[0][A]'))
    code, res, out = run(copy)
    assert code == 1 and any('loc.cst of the build folder is not equal to the tail' in b for b in res['items'])


@pytest.mark.parametrize('bad_line', ['INS_LOC "u/rx/ck[5].o4.rp_s0" R13C45[0][A];', 'INS_LOC "u/rx/ck[6].o4.rp_s0" R13C47[0][A];',
                                      'INS_LOC "u/rx/ck[6].o4.q4_s0" R13C45[0][A];'])
def test_loc_o4_foreign_refused(copy, bad_line):
    _add_loc(copy, LOC_OK + bad_line + '\n')
    code, res, out = run(copy)
    assert code != 0


def test_loc_with_changed_pins_refused(copy):
    edit(copy / 'scope9_eq176.cst', 'IO_PORT "pe0" IO_TYPE=LVCMOS33 DRIVE=16;', 'IO_PORT "pe0" IO_TYPE=LVCMOS33 DRIVE=8;')
    _add_loc(copy, LOC_OK)
    code, res, out = run(copy)
    assert code == 1 and any('removed or changed line' in b for b in res['items'])


def test_loc_pin_row_refused(copy):
    _add_loc(copy, LOC_OK.replace('R2C8[2][A]', 'R1C8[2][A]'))
    code, res, out = run(copy)
    assert code == 1 and any('outside logic' in b for b in res['items'])


# ---------------------------------------------------------------- P-5 Z1: 12 mA pin file on the eight ADC clocks
CLK_RE = r'^adc_clk\[[0-7]\] |^(48|68|70|92|94|114|117|140)/\d '


@pytest.fixture
def copy12(copy):
    """The reference turned into a 12 mA build: adc_clk[0…7] lines of the pin file with DRIVE=12, drive 12 in both report tables, number F2F9."""
    for i in range(8):
        edit(copy / 'scope9_eq176.cst', 'IO_PORT "adc_clk[%d]" IO_TYPE=LVCMOS33;' % i, 'IO_PORT "adc_clk[%d]" IO_TYPE=LVCMOS33 DRIVE=12;' % i)
    assert row_edit(copy / 's.rpt.txt', CLK_RE, 'Drive', '12') == 16
    edit(copy / 'r.tcl', 'user_code 0x0000C300', 'user_code 0x0000F2F9')
    edit(copy / 'device.cfg', 'user_code = 0x0x0000C300', 'user_code = 0x0x0000F2F9')
    return copy


def test_drive12_pass(copy12):
    code, res, out = run(copy12)
    assert code == 0, out
    assert res['cst_drive12'] and res['cst_sha256'] == PL.CST_D12_SHA256


def test_drive12_with_loc_pass(copy12):
    _add_loc(copy12, LOC_OK)
    code, res, out = run(copy12)
    assert code == 0, out
    assert res['cst_drive12'] and len(res['loc_lines']) == 4


def test_drive12_only_listed_user_code(copy12):
    edit(copy12 / 'r.tcl', 'user_code 0x0000F2F9', 'user_code 0x0000F2EE')
    edit(copy12 / 'device.cfg', 'user_code = 0x0x0000F2F9', 'user_code = 0x0x0000F2EE')
    code, res, out = run(copy12)
    assert code == 1 and any('allowed only for 0x0000F2F9' in b for b in res['items'])


def test_drive12_report_must_match(copy12):
    # a clock with 8 mA in the report with a 12 mA file; another pin with 12 mA — discrepancies
    row_edit(copy12 / 's.rpt.txt', r'^adc_clk\[3\] |^92/\d ', 'Drive', '8')
    row_edit(copy12 / 's.rpt.txt', r'^dac_clk |^157/\d ', 'Drive', '12')
    code, res, out = run(copy12)
    assert code == 1
    assert any('adc_clk[3]' in b and 'drive 8, list says 12' in b for b in res['items'])
    assert any('dac_clk' in b and 'drive 12, list says 8' in b for b in res['items'])


@pytest.mark.parametrize('old,new', [
    ('IO_PORT "adc_clk[7]" IO_TYPE=LVCMOS33 DRIVE=12;', 'IO_PORT "adc_clk[7]" IO_TYPE=LVCMOS33;'),            # 7 lines of 8
    ('IO_PORT "adc_clk[0]" IO_TYPE=LVCMOS33 DRIVE=12;', 'IO_PORT "adc_clk[0]" IO_TYPE=LVCMOS33 DRIVE=16;'),   # 16 mA — forbidden
    ('IO_PORT "dac_clk" IO_TYPE=LVCMOS33;', 'IO_PORT "dac_clk" IO_TYPE=LVCMOS33 DRIVE=12;'),                  # 12 mA not on an ADC clock
])
def test_drive12_other_cst_refused(copy12, old, new):
    edit(copy12 / 'scope9_eq176.cst', old, new)
    code, res, out = run(copy12)
    assert code == 1 and not res['cst_drive12']
    assert any('removed or changed line' in b for b in res['items'])


def test_drive12_report_without_cst(copy):
    # repository pin file (8 mA), but 12 mA on the clocks in the report — discrepancy
    row_edit(copy / 's.rpt.txt', CLK_RE, 'Drive', '12')
    code, res, out = run(copy)
    assert code == 1 and sum('drive 12, list says 8' in b for b in res['items']) == 16


# ---------------------------------------------------------------- P-6 Z2: 24 mA pin file on the eight ADC clocks (only number F2FA)
def _mk(copy, ma, uc):
    for i in range(8):
        edit(copy / 'scope9_eq176.cst', 'IO_PORT "adc_clk[%d]" IO_TYPE=LVCMOS33;' % i, 'IO_PORT "adc_clk[%d]" IO_TYPE=LVCMOS33 DRIVE=%d;' % (i, ma))
    assert row_edit(copy / 's.rpt.txt', CLK_RE, 'Drive', str(ma)) == 16
    edit(copy / 'r.tcl', 'user_code 0x0000C300', 'user_code 0x0000%s' % uc)
    edit(copy / 'device.cfg', 'user_code = 0x0x0000C300', 'user_code = 0x0x0000%s' % uc)
    return copy


def test_drive24_pass(copy):
    code, res, out = run(_mk(copy, 24, 'F2FA'))
    assert code == 0, out
    assert res['cst_drive24'] and not res['cst_drive12'] and res['cst_drive'] == 24 and res['cst_sha256'] == PL.CST_D24_SHA256


@pytest.mark.parametrize('ma,uc,want', [(24, 'F2F9', 'allowed only for 0x0000F2FA'), (12, 'F2FA', 'allowed only for 0x0000F2F9')])
def test_drive_number_bound(copy, ma, uc, want):
    # drive only for its own number: 24 mA on the 12 mA number and vice versa — refusal
    code, res, out = run(_mk(copy, ma, uc))
    assert code == 1 and any(want in b for b in res['items'])


def test_drive24_mixed_or_report_refused(copy):
    # one line 12 instead of 24 — the file is not "repository + DRIVE=24": refusal; drive 12 in the report on a clock with a 24 file — refusal
    c = _mk(copy, 24, 'F2FA')
    edit(c / 'scope9_eq176.cst', 'IO_PORT "adc_clk[5]" IO_TYPE=LVCMOS33 DRIVE=24;', 'IO_PORT "adc_clk[5]" IO_TYPE=LVCMOS33 DRIVE=12;')
    code, res, out = run(c)
    assert code == 1 and not res['cst_drive24'] and not res['cst_drive12']
    edit(c / 'scope9_eq176.cst', 'IO_PORT "adc_clk[5]" IO_TYPE=LVCMOS33 DRIVE=12;', 'IO_PORT "adc_clk[5]" IO_TYPE=LVCMOS33 DRIVE=24;')
    row_edit(c / 's.rpt.txt', r'^adc_clk\[2\] |^70/\d ', 'Drive', '12')
    code, res, out = run(c)
    assert code == 1 and res['cst_drive24'] and any('adc_clk[2]' in b and 'drive 12, list says 24' in b for b in res['items'])
