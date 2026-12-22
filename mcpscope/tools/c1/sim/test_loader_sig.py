"""Test "signature against the new loader code" (R-40; C1-A, item 3).

The real identification and button-lock functions of the loader run (`mcpscope/loader/src/fpga_id.c`, bus —
`pe_bus.c`), built for the PC (ldr_host.c), against the model of the S1 design's service part (svcmodel.py) at the level of the
CPU port E registers. Checked: identification result, bytes on the bus (two address bytes, port, signature retry), lock and
power-off writes, strobe timings, output contention and false writes (port E rules), bus handover to the stock
firmware after each session (P-E4).
"""
import os
import re
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import ldrharness as H  # noqa: E402
import svcmodel as M  # noqa: E402

sys.path.insert(0, os.path.join(HERE, '..', 'ref'))
import s1ref as S  # noqa: E402

BAD = {'CONTENTION_D', 'CONTENTION_CTL', 'FALSE_WRITE', 'X_STROBE', 'STROBE_SHORT', 'HOLD', 'BLANK_DROP', 'ADDR1',
       'FORBIDDEN_A1', 'OTHER_REG'}


@pytest.fixture(scope='module')
def so(tmp_path_factory):
    return H.build(str(tmp_path_factory.mktemp('ldr')))


def run(so, svc=None, bench=None, state='idle'):
    b = bench or M.Bench(svc or M.Svc())
    M.cpu_after_stock(b, state)
    return H.Loader(so, b), b


def bad(b):
    return [e for e in b.events if e[1] in BAD]


def exchanges(b):
    """Bus exchanges: [(address, kind, [bytes])] — split by address bytes."""
    out = []
    for t, k, a, v in b.ops:
        if k == 'A':
            if out and out[-1][1] == 'A':
                out[-1] = (a, 'A', [])
            else:
                out.append((a, 'A', []))
        else:
            ad, kind, bs = out[-1]
            out[-1] = (ad, k, bs + [v])
    return out


def test_constants_match_source():
    """ldrharness constants = enum of fpga_id.c (fpga_id.c:18-20)."""
    src = open(os.path.join(H.LDR_SRC, 'fpga_id.c'), encoding='utf-8').read()
    m = re.search(r'enum \{ FID_UNKNOWN = 0, FID_STOCK = 1, FID_S8 = 2, FID_S9 = 3 \}', src)
    assert m
    assert 'FID_WHY_OK = 0, FID_WHY_BUS = 1, FID_WHY_ID = 2, FID_WHY_SUM = 3, FID_WHY_LETTERS = 4, FID_WHY_MAP = 5' in src


@pytest.mark.parametrize('msps', [850, 950, 1000, None])
def test_identify_s9(so, msps):
    """Identification of S9 by 0x0001 and the 0x006C signature — with and without the ADC clock."""
    L, b = run(so, M.Svc(build=0xC301, msps=msps, charge=True))
    r = L.identify()
    assert r['kind'] == H.FID_S9 and r['why'] == 0 and r['build'] == 0xC301 and r['map'] == S.MAP_VERSION
    assert r['id'] == bytes(S.ID_CYCLE * 2)
    assert r['sig'] == S.signature(0xC301, b.svc.st())                 # byte for byte the reference
    assert bad(b) == [] and L.multi == 0
    ex = exchanges(b)
    assert [(a, k, len(v)) for a, k, v in ex] == [(0x0001, 'R', 8), (0x006C, 'R', 8)]
    # every exchange — with two address bytes: in ops, two A bytes before each exchange
    assert [o[1] for o in b.ops].count('A') == 4
    assert L.handovers() == 2 and L.stock_var() == 0 and b.regs[M.PE_CFG1] == 0     # P-E4: stock firmware memory = lines


@pytest.mark.parametrize('state', ['idle', 'write', 'read'])
def test_acquire_from_stock_states(so, state):
    """Port E rule P-E5: from any state in which the stock firmware leaves the port — no output contention and
    no false writes; the first exchange uses two address bytes."""
    L, b = run(so, M.Svc(), state=state)
    assert L.identify()['kind'] == H.FID_S9
    assert bad(b) == []


def test_dangling_address_byte(so):
    """The previous exchange broke off on an address byte — the loader's two bytes still give the correct address."""
    b = M.Bench(M.Svc())
    M.cpu_after_stock(b)
    b.bus.addr, b.bus.last_addr_byte = 0x0B, True
    L = H.Loader(so, b)
    assert L.identify()['kind'] == H.FID_S9


def test_stock_design_not_touched(so):
    """Stock design (not S1): identified as stock, the 0x6C signature is not sent to it, no writes (fpga_id.c:66-73)."""
    L, b = run(so, bench=M.stock_bench())
    r = L.identify()
    assert r['kind'] == H.FID_STOCK
    assert all(a != 0x6C for t, k, a, v in b.ops) and not b.svc.writes
    assert L.kind_now() == H.FID_STOCK
    n = len(b.ops)
    assert L.lock_set(0) == -1 and not b.svc.writes                  # the lock is not written to the stock design
    assert L.lock_clear() == 1 and not b.svc.writes
    assert all(a != 0x6C for t, k, a, v in b.ops[n:])


def test_letters_s8_and_garbage(so):
    L, b = run(so, M.OddSvc(letters=b'S8'))
    r = L.identify()
    assert r['kind'] == H.FID_S8 and r['why'] == H.WHY['LETTERS']
    L, b = run(so, M.OddSvc(letters=b'XY'))
    assert L.identify()['why'] == H.WHY['LETTERS']
    L, b = run(so, M.OddSvc(id_bytes=[0, 0, 0, 0]))
    r = L.identify()
    assert r['kind'] == H.FID_UNKNOWN and r['why'] == H.WHY['ID'] and all(a != 0x6C for t, k, a, v in b.ops)
    assert L.kind_now() == H.FID_UNKNOWN


def test_map_version_not_supported(so):
    """0x0000 (signature byte 2) not in the list — "design not supported"."""
    L, b = run(so, M.Svc(map_ver=0x11))
    r = L.identify()
    assert r['kind'] == H.FID_UNKNOWN and r['why'] == H.WHY['MAP']


def test_build_check(so):
    L, b = run(so, M.Svc(build=0x1234))
    rc, r = L.check_design(0x1234)
    assert rc == 0
    rc, r = L.check_design(0x1235)
    assert rc == -1 and r['why'] == H.WHY['BUILD']


def _sig_read_times(so, svc_kw):
    L, b = run(so, M.Svc(**svc_kw))
    L.identify()
    return [t for t, k, a, v in b.ops if k == 'R' and a == 0x006C]


def test_button_between_byte6_and_7_retry(so):
    """Byte 7 is computed from the button at the moment of the read; the button changed between 6 and 7 — the signature is read again
    from the address bytes, and identification passes."""
    ts = _sig_read_times(so, {})
    L, b = run(so, M.Svc())
    b.at((ts[6] + ts[7]) / 2, lambda: b.button(True))     # same time course: the run is deterministic
    r = L.identify()
    assert r['kind'] == H.FID_S9
    sig_reads = [o for o in b.ops if o[1] == 'R' and o[2] == 0x6C]
    assert len(sig_reads) == 16                            # the first signature did not match, the second did
    first = bytes(o[3] for o in sig_reads[:8])
    assert S.xor(first) != 0 and S.xor(bytes(o[3] for o in sig_reads[8:])) == 0
    assert r['sig'][6] & 1                                # button pressed — bit 0 of byte 6


def test_three_bad_sums(so):
    """Three mismatches in a row — "design not identified"; exactly three signature reads."""
    L, b = run(so, M.OddSvc(bad_sum=True))
    r = L.identify()
    assert r['kind'] == H.FID_UNKNOWN and r['why'] == H.WHY['SUM']
    assert sum(1 for o in b.ops if o[1] == 'R' and o[2] == 0x6C) == 24


@pytest.mark.parametrize('msps', [950, None])
def test_lock_set_clear(so, msps):
    """Pwr-4: lock — writing bit 0 = 1 to 0x006C in a separate exchange with two address bytes; removed — re-read
    bit 2 of signature byte 6 (without the ADC clock — too)."""
    L, b = run(so, M.Svc(build=0x4321, msps=msps))
    assert L.lock_set(0x4321) == 0 and b.svc.lock
    w = [x for x in b.svc.writes]
    assert w and all(a == 0x006C and v == 1 for t, a, v in w)
    ex = exchanges(b)
    assert (0x006C, 'W', [1]) in ex
    assert L.identify()['sig'][6] & 4
    assert L.lock_clear() == 0 and not b.svc.lock
    assert b.svc.writes[-1][1:] == (0x006C, 0)
    assert bad(b) == []


def test_lock_set_wrong_build_no_write(so):
    L, b = run(so, M.Svc(build=0x4321))
    assert L.lock_set(0x1111) == -1 and not b.svc.writes and not b.svc.lock


def test_lock_blocks_button(so):
    """Pwr-2, Pwr-4 on the model: a lock set by the loader code prevents power off by the button; removed — allows it."""
    L, b = run(so, M.Svc(msps=950))
    b.advance(20e6)                                       # button released > Pwr-3 — armed
    assert b.svc.armed
    assert L.lock_set(0) == 0
    b.button(True)
    b.advance(200e6)
    assert b.hold()                                       # the lock is in effect
    b.button(False)
    assert L.lock_clear() == 0
    b.advance(20e6)
    b.button(True)
    b.advance(100e6)
    assert not b.hold() and b.svc.off_cause == 'button'


def test_charge_flag(so):
    for ch in (False, True):
        L, b = run(so, M.Svc(charge=ch))
        assert L.charge() == int(ch)
        assert exchanges(b) == [(0x0002, 'R', [int(ch)])]


@pytest.mark.parametrize('msps', [950, None])
def test_power_off_0xa5(so, msps):
    """Pwr-5: 0xA5 to 0x0003 in a separate exchange with two address bytes — powers off, including while locked."""
    L, b = run(so, M.Svc(msps=msps))
    assert L.lock_set(0) == 0
    assert L.power_off() == 0
    assert not b.hold() and b.svc.off_cause == '0x0003=0xA5'
    assert exchanges(b)[-1] == (0x0003, 'W', [0xA5])
    assert bad(b) == []


def test_power_off_stock_a16_does_not_turn_off_s9(so):
    """Loader 2.4.0 (L4.1, fpga_id.c fid_power_off_stock_a16): to a design not identified as stock — 0x01 to 0x0003
    with two address bytes. For the S1 design this is not a power off (Pwr-5: only 0xA5 powers off); on the bus — one exchange, without
    violations (F1.1-S)."""
    L, b = run(so, M.Svc(msps=950))
    assert L.power_off_stock_a16() == 0
    assert b.hold() and b.svc.off_cause is None
    assert exchanges(b) == [(0x0003, 'W', [0x01])]
    assert bad(b) == []
    assert L.handovers() == 1 and L.stock_var() == 0


def test_not_ready_then_ready(so):
    """Up to 100 ms after load the design may not respond: identification earlier — "not identified", later — S9.
    (What the loader does about the wait is in the loader spec, not S1; here only the functions' reply.)"""
    L, b = run(so, M.Svc(t_ready_ns=100e6))
    assert L.identify()['kind'] != H.FID_S9
    b.advance(100e6)
    assert L.identify()['kind'] == H.FID_S9


def test_loader_files_unchanged_hash_recorded():
    """Checksums of the loader sources the test passed against (for the report)."""
    h = H.sources_sha()
    assert set(h) == set(H.LDR_FILES) and all(len(v) == 64 for v in h.values())


# ---------------------------------------------------------------- the test catches errors (copies with one edit)
MUTANTS = [
    # (name, file, before, after, what the test must fail with)
    ('addr1', 'pe_bus.c', '\tpe_put(1, (addr >> 8) & 0xffu);\n', '', 'ADDR1'),
    ('fast_strobe', 'pe_bus.c', '\tPE_DELAY_US(1);\n\tpe_bit(0, 0);\n\tPE_DELAY_US(1);', '\tpe_bit(0, 0);', 'STROBE_SHORT'),
    ('d_before_pe2', 'pe_bus.c', '\t\tpe_bit(2, 1);', '\t\tpe_wr(PE_CFG1, 0x11111111u); pe_bit(2, 1);', 'CONTENTION_D'),
    ('letters_s8', 'fpga_id.c', "f->sig[1] != '9'", "f->sig[1] != '8'", 'KIND'),
    ('no_retry', 'fpga_id.c', '#define FID_SIG_TRIES 3u', '#define FID_SIG_TRIES 1u', 'RETRY'),
]


@pytest.mark.parametrize('name,file,old,new,expect', MUTANTS)
def test_mutants_caught(tmp_path, name, file, old, new, expect):
    """Negative check: the same check on a copy of the loader code with an injected error fails (otherwise a green
    test would prove nothing). The copy is in a temporary folder; mcpscope/loader is not changed."""
    so_m = H.mutant(str(tmp_path), file, old, new, name)
    if expect == 'RETRY':
        ts = _sig_read_times(so_m, {})
        L, b = run(so_m, M.Svc())
        b.at((ts[6] + ts[7]) / 2, lambda: b.button(True))
        assert L.identify()['kind'] != H.FID_S9           # without a retry the signature with a button race is not identified
        return
    L, b = run(so_m, M.Svc(msps=None))
    r = L.identify()
    if expect == 'KIND':
        assert r['kind'] != H.FID_S9
    else:
        assert expect in b.tags()
