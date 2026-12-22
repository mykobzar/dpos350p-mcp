"""L4.1 (Ch-011): port E test over the loader paths — check/porte/ldrpaths.c (model pemodel.c, FPGA design kind over time,
stock firmware exchange functions per dpos_named.c). New code (src/): 0 violations on all paths, not a single call of the stock firmware
FPGA exchange functions, not a single output contention on D, in stock mode — not a single port write. Code 2.3.2 (ea5acd7) — the model
must catch it: contention on D, including in the window after the FPGA design is loaded by the ESP module (the flag via a stock firmware function with S9 in
the chip, finding No. 186). Model control: without bus handover — STOCKVAR.
"""
import os
import subprocess
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
LOADER = os.path.abspath(os.path.join(HERE, '..'))
sys.path.insert(0, os.path.join(LOADER, 'check', 'porte'))
import run_paths as R  # noqa: E402

OLD = 'ea5acd7'                                          # main before L4.1: loader 2.3.2 fd888cbb…999e


def _have(rev):
    return subprocess.run(['git', '-C', LOADER, 'cat-file', '-e', rev + '^{commit}'], capture_output=True).returncode == 0


def test_new_code_no_violations_any_path():
    r = R.run(LOADER)
    assert r['rc'] == 0, [ln for ln in r['out'] if ln.startswith('VIOL')][:20]
    assert len(r['scen']) >= 800 and not any(v[0] for v in r['scen'].values())
    assert r['tags'] == {}                                 # and there are no warnings
    assert r['stock_calls'] == 0 and r['meet'] == 0 and r['meet_s9_flag'] == 0
    assert r['factory_writes'] == []


@pytest.mark.skipif(not _have(OLD), reason='no revision ' + OLD)
def test_model_catches_2_3_2():
    r = R.run(LOADER, old=OLD)
    assert r['rc'] == 1
    assert r['tags'].get('VIOL CONTENTION', 0) > 0 and r['meet'] > 0
    assert r['meet_s9_flag'] > 0                           # No. 186: the window after the FPGA design is loaded by the ESP module
    win = [k for k, v in r['scen'].items() if k.startswith('stock window → S9') and v[0]]
    assert win
    assert r['stock_calls'] > 0 and r['factory_writes']


def test_model_catches_missing_handover():
    r = R.run(LOADER, defs=('LP_NO_HANDOVER',))
    assert r['rc'] == 1 and r['tags'].get('VIOL STOCKVAR', 0) > 0


# ---------------------------------------------------------------- return 1 (L4.1 review S-1, S-2, M-2, M-3)
def test_power_off_bytes_stock_exact():
    """S-1: power-off with the stock FPGA design — exactly the bytes of the stock firmware fpga_power_off (one address byte 0x03, data 0x01);
    code 2.3.2 gives the same bytes with the stock firmware functions (rewritten in ldrpaths.c per dpos_named.c); port E — 0 violations."""
    r = R.run(LOADER)
    offs = {ln.split(':')[0]: ln.split(':')[1].split('[')[0].split() for ln in r['offbytes']}
    assert offs['OFFBYTES kind 1'] == ['A03', '01']
    assert offs['OFFBYTES kind 3'] == ['A00', 'A03', 'A5', 'A00', 'A03', '01']
    assert offs['OFFBYTES kind 0'] == ['A00', 'A03', '01', 'A00', 'A03', 'A5']
    assert r['rc'] == 0 and r['tags'] == {}
    if _have(OLD):
        o = R.run(LOADER, old=OLD)
        old1 = [ln for ln in o['offbytes'] if ln.startswith('OFFBYTES kind 1:')][0].split(':')[1].split('[')[0].split()
        assert old1[:2] == ['A03', '01']                    # the stock functions give the same first two bytes


def _mut(tmp_path, f, a, b):
    import shutil
    d = tmp_path / 'ldr'
    shutil.copytree(os.path.join(LOADER, 'src'), d / 'src')
    p = d / 'src' / f
    t = p.read_text(encoding='utf-8')
    assert a in t
    p.write_text(t.replace(a, b), encoding='utf-8')
    return R.run(str(d))


def test_model_catches_two_byte_power_off_for_stock(tmp_path):
    r = _mut(tmp_path, 'fpga_id.c', 'return pe_session_regw_stock(FID_REG_OFF, &v, 1);', 'return pe_session_regw(FID_REG_OFF, &v, 1);')
    assert r['rc'] == 1 and r['tags'].get('VIOL OFFBYTES')


def test_model_catches_d_out_with_pe3_only(tmp_path):
    """Ch-018: D as CPU outputs with PE3 = 1, PE2 = 0 (the stock FPGA design drives D also with PE3 = 1) — output contention and P-E1. Distinguishing mutant: PE3 = 1, pause, D as outputs, then PE2 = 1 (the old model, where the FPGA drives D only with PE3 = 0, did not catch it)."""
    r = _mut(tmp_path, 'pe_bus.c', '\t\tpe_bit(2, 1);                         /* P-E2: first PE2 = 1 — the FPGA design releases D */\n\t\tPE_DELAY_US(1);                       /* pause of at least 1 us */\n\t\tpe_wr(PE_CFG1, 0x11111111u);          /* then D — outputs */\n',
                '\t\tpe_bit(3, 1);\n\t\tPE_DELAY_US(1);\n\t\tpe_wr(PE_CFG1, 0x11111111u);\n\t\tpe_bit(2, 1);\n')
    assert r['rc'] == 1 and (r['tags'].get('VIOL CONTENTION') or r['tags'].get('VIOL PE1'))


def test_model_catches_stale_flag_forever(tmp_path):
    """S-2: without an expiry for the previous value (5 s) — STALE failure."""
    r = _mut(tmp_path, 'ldr_fpga.c', '#define LF_STALE_MS 5000u', '#define LF_STALE_MS 500000u')
    assert r['rc'] == 1 and r['tags'].get('VIOL STALE')


def test_model_catches_missing_second_identify(tmp_path):
    """M-3: without identification after the read, an FPGA design change mid-read gives a garbage flag — FLAG failure."""
    r = _mut(tmp_path, 'ldr_fpga.c', ' && lf_kind() == k) {', ') {')
    assert r['rc'] == 1 and r['tags'].get('VIOL FLAG')


def test_run_paths_rc_on_factory_writes(tmp_path):
    """M-2: port writes in stock mode — a nonzero exit code of run_paths itself (not only of the gates)."""
    r = _mut(tmp_path, 'ldr_fpga.c', '\tif (ldr_mode != LDR_MENU)\n\t\treturn LF_FLAG & 1;\n', '')
    assert r['factory_writes'] and r['rc'] == 1
