"""Test app (C1, F1-B) without the device and without a rebuild: build contents, source (port store sites), install set,
gate on the saved F1-B builds (mcpscope/ref/f1/b/build — without an FPGA design; build_testrow — with family line 0xC501, for
the gate only). Rebuild from scratch (ARM toolchain on this machine) — test_rebuild_twice_same_sum (with C1_REBUILD=1) and
gate_c1.py."""
import hashlib
import json
import os
import re
import subprocess
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
APP = os.path.abspath(os.path.join(HERE, '..'))
REPO = os.path.abspath(os.path.join(APP, '../../../..'))
REF = os.path.join(REPO, 'mcpscope/ref/f1/b')          # F1-B builds (without the line, testrow) — gate on saved builds
INT = os.path.join(REPO, 'mcpscope/ref/f2/u8/base')     # F2-U8 (merge into main: rxcal.c F2-U7 + lanecal.c F2-T); previously ref/f2/u7/base (F2-U7) and ref/f2/t/base (F2-T)
P3 = os.path.join(REPO, 'mcpscope/ref/p10/pkg')           # P-10 (TRIG_SET FAST, Wi-Fi kind 5, command descriptions, 19105c03, input snapshot and pause 0x0A30 in the series): the reference is this build; earlier references: ref/p9/pkg, ref/p8/pkg2, ref/p8/pkg, ref/p8b1/pkg, ref/p8/b3/pkg, ref/p7/pkg
sys.path.insert(0, REPO)
from mcpscope.tools.l3 import installer as I, appinf as A  # noqa: E402

PIO_RX = re.compile(r'0x0?1[cC]208[0-9a-fA-F]{2}')
APP_SHA = 'e3a623ed916de3ad30521da57bd3c6d2f330b070a20e60bed32f85c84d7740e7'
APP_SHA_TESTROW = 'a0fb3db0e0f945e935816225a2541512d4c1ad8b8516286b19abdc2515f5133e'
# The "flags" line of SOURCES.sha256 as written by the saved reference builds (made before build.py messages were translated;
# escapes keep this source English-only). New builds write '# flags: '.
OLD_FLAGS = '# \u0444\u043b\u0430\u0433\u0438: '


def built_sources():
    skip = {l.strip() for l in open(os.path.join(APP, 'SKIP')) if l.strip()}
    out = []
    for d in ('core', 'apps/c1test', 'ff'):
        for f in sorted(os.listdir(os.path.join(APP, d))):
            p = d + '/' + f
            if f.endswith(('.c', '.h', '.S')) and p not in skip:
                out.append(p)
    return out


def test_sources_manifest_matches_ref_build():
    """SOURCES.sha256 of the saved build = the current files (the build in ref was made from these sources)."""
    want = dict(reversed(l.split()) for l in open(os.path.join(P3, 'build/SOURCES.sha256')) if not l.startswith('#'))
    for p, h in want.items():
        assert hashlib.sha256(open(os.path.join(APP, p), 'rb').read()).hexdigest() == h, p


def test_pio_addresses_only_in_three_files():
    """Pin rules: PIO register addresses in the built source — port E bus (without PE_CFG2/3, PE_PUL1), touch, SPI0 and (F1-B)
    the clock chip ms5351.c — only PE_CFG2 and PE_DAT (PE20/PE21), PE_PUL1 is not written."""
    hits = {}
    for p in built_sources():
        for n, ln in enumerate(open(os.path.join(APP, p), encoding='utf-8'), 1):
            if ln.lstrip().startswith(('/*', '*')):
                continue                                           # comment line (the address is named but not written)
            for m in PIO_RX.findall(ln.split('//')[0]):
                hits.setdefault(p, set()).add(int(m, 16))
    assert set(hits) == {'core/fpga_bus.c', 'core/touch.c', 'core/spi_esp.c', 'core/ms5351.c', 'core/sdmmc.c'}, hits
    assert hits['core/sdmmc.c'] == {0x01C208B4, 0x01C208D0}         # F1.4-Z, Ch-015: PF_CFG0, PF_PULL0 (PF0…PF5 = SDC0, pull-up)
    assert hits['core/fpga_bus.c'] <= {0x01C20890, 0x01C20894, 0x01C208A0, 0x01C208AC, 0x01C20898, 0x01C2089C, 0x01C208B0}
    src = open(os.path.join(APP, 'core/fpga_bus.c'), encoding='utf-8').read()
    code = '\n'.join(l for l in src.splitlines() if not l.lstrip().startswith(('/*', '*', '//')) and '/*' not in l[:2])
    assert 'REG32(PE_CFG2)' not in src and 'REG32(PE_CFG3)' not in src and 'PE_PUL1' not in code
    assert hits['core/touch.c'] == {0x01C208D8, 0x01C208E8}        # PG_CFG0, PG_DAT; PG_PUL0 is not written (pins_s0: PG6 without pull)
    assert hits['core/spi_esp.c'] == {0x01C20848}
    assert hits['core/ms5351.c'] == {0x01C20898, 0x01C208A0}            # PE_CFG2, PE_DAT; PE_PUL1 — only in a comment
    ms = open(os.path.join(APP, 'core/ms5351.c'), encoding='utf-8').read()
    assert 'REG32(PE_PUL1)' not in ms and '7u << 24' not in ms and 'PE_CFG3' not in ms   # PE22 (bits 24…26 of PE_CFG2) is not touched


def test_touch_writes_only_status_reset():
    """Pin rules: only 0 is written to 0x814E of the touch chip."""
    src = open(os.path.join(APP, 'core/touch.c'), encoding='utf-8').read()
    calls = re.findall(r'gt_write\(([^;]*)\);', src)
    assert calls == ['GT_STATUS, &zero, 1'] and re.search(r'#define GT_STATUS 0x814E', src)


def test_skip_list_not_in_sources():
    skipped = [l.strip() for l in open(os.path.join(APP, 'SKIP')) if l.strip()]
    srcs = open(os.path.join(INT, 'build/SOURCES.sha256')).read()
    assert skipped and not any(s in srcs for s in skipped)


def test_modified_core_files_are_the_named_ones():
    """Differences of the core copy from fw/core — only the named files (ORIGIN.sha256 — sums of fw/core at the time of copying)."""
    orig = dict(reversed(l.split()) for l in open(os.path.join(APP, 'ORIGIN.sha256')))
    changed, new = set(), set()
    for f in os.listdir(os.path.join(APP, 'core')):
        p = 'core/' + f
        h = hashlib.sha256(open(os.path.join(APP, p), 'rb').read()).hexdigest()
        if p not in orig:
            new.add(f)
        elif orig[p] != h:
            changed.add(f)
    assert changed == {'fpga_bus.c', 'fpga_bus.h', 'fpga_cmds.c', 'esp_link.c', 'core.c', 'power.c', 'touch.c', 'fpga_csi.c',
                       'ms5351.c', 'lib.c', 'proto.h',
                       'fpga_csi.h', 'owner.c', 'owner.h',
                       'usb_musb.c', 'usb_musb.h', 'irq.c', 'idle.c', 'hw.h'}, changed      # ms5351.c — F1-B: without the PE_PUL1 write; lib.c — F1.4-Z: strchr for FatFs; proto.h — P-8 B3: PROTO_MINOR 2; P-9 C14: USB jobs by interrupt (line 103)
    assert new == {'c1_cmds.c', 'c1_cmds.h', 'c1_family.h', 'c1_stubs.c', 'c1_sine.h',   # c1_sine.h — F1-S return 1 (Ch-010)
                   'rxcal.c', 'rxcal.h', 'rxcal_calc.c', 'rxcal_dev.c',               # F1.4-E: receive delay calibration
                   'lanecal.c', 'lanecal.h', 'lanecal_calc.c',                       # F2-T: lane offsets and gains (Ch-019)
                   'sdmmc.c', 'sdmmc.h', 'caldisk.c', 'caldisk.h', 'ffconf.h',        # F1.4-Z: calibration write (Ch-015)
                   'chan.c', 'chan.h',                                               # P-8 B1: channel input per the FPGA register map
                   'design.c', 'design.h', 'design_env.c',                           # P-8 B3: DESIGN_*, GET_CAPS by FPGA design
                   'fmeas.c', 'fmeas.h',                                             # P-9 B3: FAST frame measurements
                   'series.c', 'series.h', 'series_acct.c', 'series_acct.h',         # P-9 B1a: series of FAST frames (Ch-036); fpga_csi.h, owner.c/.h — series mode, OW_SERIES
                   'series_stream.c', 'series_mem.c', 'series_mem.h',               # P-9 B1b: series stream (cut-down stream.c), second memory chunk
                   'trig_fast.c', 'trig_fast.h', 'cmd_desc.c', 'cmd_desc.h'}, new    # P-10 Z1: TRIG_SET/TRIG_GET FAST, GET_CAPS command descriptions (Ch-037)
    assert {p for p in orig if not os.path.exists(os.path.join(APP, p))} == set()


def test_install_folder_accepted_by_l3_installer_check():
    """Install set = what tools/l3/installer.py install accepts (load_source: APP.INF, sums, firmware header)."""
    src = I.load_source(os.path.join(INT, 'build/C1TEST'), 'C1TEST')
    assert src.inf.designs == {'BASE': 'FPGA/0000F101.FPG'} and src.inf.firmware == 'APP.BIN'
    assert set(src.files) == {'APP.INF', 'APP.BIN', 'FPGA/0000F101.FPG'}
    want = dict(l.split()[::-1] for l in open(os.path.join(INT, 'FILES_FOR_DEVICE.sha256')))
    assert hashlib.sha256(src.files['APP.BIN']).hexdigest() == want['C1TEST/APP.BIN']
    assert hashlib.sha256(src.files['FPGA/0000F101.FPG']).hexdigest() == want['C1TEST/FPGA/0000F101.FPG']
    inf = A.parse(src.files['APP.INF'])
    assert inf.sums['APP.BIN'][0] == len(src.files['APP.BIN'])


def test_family_list_only_from_build_flag():
    """The BASE family line — only via the C1_BASE_BUILD build flag (build.py: from the FPGA design gate record or
    --test-base-build); a build without the flag — the list is empty, no FPGA design is admitted (as in C1)."""
    h = open(os.path.join(APP, 'core/c1_family.h'), encoding='utf-8').read()
    assert re.search(r'#ifdef C1_BASE_BUILD\n#define C1_FAMILY\(X\)\s+X\(C1_BASE_BUILD\)', h)
    assert re.search(r'#else\n#define C1_FAMILY\(X\)\s+/\*', h)
    assert open(os.path.join(REF, 'build/SOURCES.sha256')).read().strip().endswith(OLD_FLAGS + '—')
    assert OLD_FLAGS + '-DC1_BASE_BUILD=0xF101' in open(os.path.join(INT, 'build/SOURCES.sha256')).read().splitlines()   # followed by the calibration write line (Ch-015)
    assert open(os.path.join(REF, 'build_testrow/SOURCES.sha256')).read().strip().endswith(OLD_FLAGS + '-DC1_BASE_BUILD=0xC501')
    assert 'C1_FAMILY_MODEL' not in open(os.path.join(REF, 'build/app.syms')).read()


@pytest.mark.parametrize('build, manual, stores, sha', [
    ('build', 'pio_manual.txt', 110, APP_SHA), ('build_testrow', 'pio_manual_testrow.txt', 113, APP_SHA_TESTROW)])
def test_gate_on_saved_build(tmp_path, build, manual, stores, sha):
    """Gate steps 2–5 on a saved build (without a rebuild): PIO store sites checked (steps 4 and 4a), unanalysed items — by kind."""
    out = tmp_path / 'g'
    import shutil
    shutil.copytree(os.path.join(REF, build), out)
    r = subprocess.run([sys.executable, os.path.join(APP, 'check/gate_c1.py'), '--no-rebuild', '--folder',
                        os.path.join(REF, build, 'C1TEST'), '--out', str(out), '--manual', os.path.join(REF, manual),
                        '--json', str(tmp_path / 'g.json')], capture_output=True, text=True)
    j = json.load(open(tmp_path / 'g.json'))
    assert r.returncode == 0, r.stdout[-3000:]
    assert j['stores'] == stores and j['stores_piox'] == 3 and j['mismatches_after_manual'] == 0 and j['unknown'] == []
    assert j['pincheck_rc'] == 1 and j['folder']['APP.BIN'] == sha


def _gate_f14z(tmp_path, *flags, strip_mark=False):
    """Gate without a rebuild on the F1.4-Z build (ref/f14z/int) — with calibration write (sdmmc_init writes PF_CFG0, PF_PULL0)."""
    import shutil
    out = tmp_path / 'g'
    shutil.copytree(os.path.join(INT, 'build'), out)
    if strip_mark:
        sys.path.insert(0, APP)
        import build as B
        p = out / 'SOURCES.sha256'
        p.write_text(''.join(l for l in p.read_text(encoding='utf-8').splitlines(True) if l.strip() not in (B.CAL_WRITE_MARK, B.CAL_WRITE_MARK_OLD)),
                     encoding='utf-8')
    r = subprocess.run([sys.executable, os.path.join(APP, 'check/gate_c1.py'), '--no-rebuild', '--folder',
                        os.path.join(INT, 'build/C1TEST'), '--out', str(out), '--manual', os.path.join(INT, 'pio_manual.txt'),
                        '--json', str(tmp_path / 'g.json'), *flags], capture_output=True, text=True)
    return r, json.load(open(tmp_path / 'g.json'))


def test_gate_pf_only_with_cal_write(tmp_path):
    """Ch-015 (review F1.4-Z item 3): PF0…PF5 are allowed only for a build that declared a calibration write, and only with
    --cal-write. Without the flag the same PF stores are a mismatch with S0, the gate is not passed; the flag without the
    declaration in the build — not passed either."""
    r, j = _gate_f14z(tmp_path / 'a', '--cal-write')
    assert r.returncode == 0 and j['ok'] and j['cal_write'] and j['mismatches_after_manual'] == 0, r.stdout[-3000:]
    r, j = _gate_f14z(tmp_path / 'b')
    assert r.returncode == 1 and not j['ok'] and j['mismatches_after_manual'] > 0
    assert 'sdmmc_init' in r.stdout and 'PF0…PF5 — forbidden' in r.stdout
    r, j = _gate_f14z(tmp_path / 'c', '--cal-write', strip_mark=True)
    assert r.returncode == 1 and not j['ok'] and 'NOT VALID' in r.stdout


def test_gate_piox_line_needed(tmp_path):
    """Without piox lines (step 4a) the gpio_init PIO store is not lost: it stays "kind not recognised" — the gate is not passed."""
    out = tmp_path / 'g'
    import shutil
    shutil.copytree(os.path.join(REF, 'build'), out)
    man = tmp_path / 'm.txt'
    man.write_text(''.join(l for l in open(os.path.join(REF, 'pio_manual.txt'), encoding='utf-8') if not l.startswith('piox')),
                   encoding='utf-8')
    r = subprocess.run([sys.executable, os.path.join(APP, 'check/gate_c1.py'), '--no-rebuild', '--folder',
                        os.path.join(REF, 'build/C1TEST'), '--out', str(out), '--manual', str(man), '--json', str(tmp_path / 'g.json')],
                       capture_output=True, text=True)
    j = json.load(open(tmp_path / 'g.json'))
    assert r.returncode == 1 and j['stores_piox'] == 0 and len([u for u in j['unknown'] if 'ms5351_set_clk0' in u]) == 3


def test_gate_piox_wrong_pin_refused(tmp_path):
    """A piox line naming a pin outside S0 (PE22) — a mismatch."""
    out = tmp_path / 'g'
    import shutil
    shutil.copytree(os.path.join(REF, 'build'), out)
    man = tmp_path / 'm.txt'
    man.write_text(open(os.path.join(REF, 'pio_manual.txt'), encoding='utf-8').read().replace(
        '0x01C20898 PE20=1,PE21=1', '0x01C20898 PE20=1,PE21=1,PE22=1'), encoding='utf-8')
    r = subprocess.run([sys.executable, os.path.join(APP, 'check/gate_c1.py'), '--no-rebuild', '--folder',
                        os.path.join(REF, 'build/C1TEST'), '--out', str(out), '--manual', str(man), '--json', str(tmp_path / 'g.json')],
                       capture_output=True, text=True)
    j = json.load(open(tmp_path / 'g.json'))
    assert r.returncode == 1 and j['mismatches_after_manual'] == 1


@pytest.mark.skipif(os.environ.get('C1_REBUILD') != '1', reason='rebuild with the ARM toolchain (slow): C1_REBUILD=1')
def test_rebuild_twice_same_sum(tmp_path):
    sys.path.insert(0, APP)
    import build as B
    s1 = B.build(str(tmp_path / 'a'))
    s2 = B.build(str(tmp_path / 'b'))
    # build without an FPGA design — only reproducibility: there is no saved sum of the current sources without an FPGA design
    # (APP_SHA_NOW of F1.4-Z became outdated with the core changes in F2, as No. 228); the link to the recorded build is the
    # build with an FPGA design below (s3)
    assert s1 == s2
    # F1.1-S: APP_SHA / APP_SHA_TESTROW — saved F1-B builds (ref/f1/b), their sources differ since F1.1-B; from the current
    # sources the INT folder is rebuilt (FPGA design and line 0xF101) — the sums must match INT/FILES_FOR_DEVICE.sha256
    s3 = B.build(str(tmp_path / 'c'), design=os.path.join(INT, '0000F101.bin'),
                 design_gate=os.path.join(INT, 'gate_pins_author.json'), gate_stage='author')
    want = dict(l.split()[::-1] for l in open(os.path.join(INT, 'FILES_FOR_DEVICE.sha256')))
    want = {k: v for k, v in want.items() if k.startswith('C1TEST/')}   # the 0000F101.bin line is the FPGA design itself, not a build output
    assert {k: s3[k] for k in want} == want


def test_design_from_gate(tmp_path):
    """build.py --design: the build number — only from a "pins" gate record with the sum of this file (firstload/gate.py); no record — failure."""
    sys.path.insert(0, APP)
    import build as B
    from mcpscope.tools.c1.firstload import gate as G
    f = tmp_path / 'base.fs'
    f.write_bytes(b'not a design, test only' * 10)
    h = hashlib.sha256(f.read_bytes()).hexdigest()
    rec = dict(gate='pins', entries=[dict(kind='fpga', sha256=h, usercode='0x0000C501', pins_gate='pass', discrepancies=0,
                                          author=dict(discrepancies=0), review=dict(discrepancies=0))])
    g = tmp_path / 'gate.json'
    g.write_text(json.dumps(rec))
    data, b16, uc, rel = B.design_from_gate(str(f), str(g))
    assert (b16, uc, rel) == (0xC501, 0xC501, 'FPGA/0000C501.FPG') and data == f.read_bytes()
    rec['entries'][0]['sha256'] = '0' * 64
    g.write_text(json.dumps(rec))
    with pytest.raises(G.GateError):
        B.design_from_gate(str(f), str(g))
    rec['entries'][0].update(sha256=h, review=dict(discrepancies=1))
    g.write_text(json.dumps(rec))
    with pytest.raises(G.GateError):
        B.design_from_gate(str(f), str(g))


def test_sine_table_within_generator_window(tmp_path):
    """F1-S return 1 (Ch-010): sine table — 2048 points (BASE waveform length), |sample − 0x2000| ≤ 3000 (core window
    FM_GEN_DEV_MAX, safety rule 23 per docs/53a §3), 23 periods; the file matches what gen_sine.py produces. F2-O: waveform K3
    c1_sine3 (GEN_SINE 2) — the same level and M-8 window checks."""
    h = open(os.path.join(APP, 'core/c1_sine.h'), encoding='utf-8').read()
    tabs = re.findall(r'static const unsigned short (c1_sine3?)\[C1_SINE_N\] = \{([^}]*)\}', h)
    assert [t[0] for t in tabs] == ['c1_sine', 'c1_sine3']
    for name, body in tabs:
        vals = [int(x) for x in re.findall(r'\b(\d+)\b', body)]
        peak = max(abs(v - 0x2000) for v in vals)
        assert len(vals) == 2048 and peak <= 3000 and peak >= (2970 if name == 'c1_sine' else 2900), (name, peak)
        # M-8 (return 3): low 6 bits in the window 0x14…0x2B — any extra/lost strobe gives pairs no further than 3,072 from the middle
        assert all(0x14 <= (v & 0x3F) <= 0x2B for v in vals)
        seq = [b for v in vals for b in (v & 0xFF, v >> 8)]
        worst = 0
        for k in range(0, len(seq), 37):                                    # extra strobe: byte k written twice
            s2 = seq[:k + 1] + seq[k:]
            for i in range(k - k % 2, min(len(s2) - 1, k + 258), 2):
                worst = max(worst, abs((s2[i] | (s2[i + 1] & 0x3F) << 8) - 0x2000))
        assert worst <= 3072, worst
    assert '#define C1_SINE3_A1 1000' in h and '#define C1_SINE3_A2 2000' in h      # sum of the K3 waveform amplitudes = 3000
    assert '#define C1_SINE_CLK1_HZ 100000000u' in h and '#define C1_SINE_K 23' in h
    fw = open(os.path.join(REPO, 'fw/core/fpga_map.h'), encoding='utf-8').read()
    assert re.search(r'#define FM_GEN_DEV_MAX\s+3000u', fw)
    import shutil
    shutil.copy(os.path.join(APP, 'gen_sine.py'), tmp_path / 'gen_sine.py')
    (tmp_path / 'core').mkdir()
    subprocess.run([sys.executable, str(tmp_path / 'gen_sine.py')], check=True, capture_output=True)
    assert (tmp_path / 'core/c1_sine.h').read_text(encoding='utf-8') == h
