"""P-9 B1a: SERIES LEVEL checks on the PC — the real `mcpscope/tools/c1/app/core/fpga_csi.c`
(series mode: slots without a prologue, the "next in order" slot, ring N + 2) and `series_acct.c` (the app's frame accounting) in the bench
world of `fw/tools/csi_ring_host/irq.c` (the interrupt handler preempts the consumer at random points, latency 0…0.9 of a period, the CSI counts
VSYNCs itself). The bench is `fw/tools/csi_ring_host/series.c`; the world writes the FPGA design's frame header into the frame and itself checks what
the app code promises: the CSI does not write into a kept frame (held_bad), the number in the header belongs to that frame (bad_no), the series table = the last / first N
frames lying in the slots (kept_bad). B4 wrote the four tests below as expectations (skipped until the series code existed); the bodies follow their docstrings.
The long case is T065_FRAMES frames (10⁶ by default; PC criterion F4)."""
import json
import os
import shutil
import subprocess

import pytest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
H = os.path.join(ROOT, 'fw/tools/csi_ring_host')
APP = os.path.join(ROOT, 'mcpscope/tools/c1/app/core')
FRAMES = int(os.environ.get('T065_FRAMES', '1000000'))


@pytest.fixture(scope='module')
def res(tmp_path_factory):
    if not shutil.which('gcc'):
        pytest.skip('no gcc')
    t = tmp_path_factory.mktemp('series')
    for f in ('fpga_csi.h', 'fpga_bus.h', 'memmap.h', 'fpga_map.h', 'fpga_csi.c', 'series_acct.h', 'series_acct.c'):
        shutil.copy(os.path.join(APP, f), t)                                   # "hw.h" — the bench one
    b = subprocess.run(['gcc', '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-pointer-to-int-cast', '-Wno-int-to-pointer-cast',
                        '-pthread', '-I' + H, '-I' + str(t), os.path.join(H, 'series.c'), str(t / 'fpga_csi.c'),
                        str(t / 'series_acct.c'), '-o', str(t / 'ser')], capture_output=True, text=True)
    assert b.returncode == 0, b.stderr[-3000:]
    r = subprocess.run([str(t / 'ser')], capture_output=True, text=True, timeout=900, env=dict(os.environ, FRAMES=str(FRAMES)))
    if r.returncode == 2:
        pytest.skip('no memory at the capture buffer address (mmap)')
    assert r.returncode == 0, r.stdout + r.stderr
    return {d['case']: d for d in map(json.loads, r.stdout.splitlines())}


def clean(d):
    """A frame is not handed out while being written nor twice; the CSI did not write into a kept frame; the core did not hang; after the stop — as before the series."""
    assert d['writing'] == d['dup'] == d['held_bad'] == 0 and d['hang'] == 0, d
    assert d['cpu_masked_after'] == 1 and d['line_on_after'] == 0, d


@pytest.mark.parametrize('case', ['ser_ring_long', 'ser_first_long', 'ser_first_full', 'ser_first_one', 'ser_two_chunks',
                                  'ser_two_ring'])
def test_series_no_loss(res, case):
    """PC criterion F4: a series on the new fpga_csi.c (ring of 10⁶ frames; first N = 1000 × repeats up to 10⁶; 640 full frames of
    8 lines — the whole first chunk; N = 1): 0 losses, 0 gaps, 0 double hand-outs, 0 writes into a kept slot, each frame
    carries its own number, table = frames in the slots, the CSI count is reliable, the spare slot is untouched."""
    d = res[case]
    clean(d)
    assert d['lost'] == d['gaps'] == d['mism'] == d['bad_no'] == d['kept_bad'] == d['reused'] == 0, d
    assert d['completed_discard'] == 0 and d['unreliable_series'] == 0 and d['irq_flags'] == 1, d
    assert d['total'] == d['got'] == d['valid'] == d['completed'], d
    assert d['kept'] == (d['n'] if d['ring'] else d['n'] * d['reps']), d
    if case in ('ser_ring_long', 'ser_first_long'):
        assert d['completed'] >= FRAMES, d
    # Ts-5 (fields 80/84): the time VSYNC → "frame accepted" by the CSI counter is not less than the frame transfer itself
    # P-9v2: the CSI counter runs at 12 MHz, not 24: frame time ≈ half a period in CPU ticks (24 MHz) — on both sides
    assert d['fd_n'] > 0 and d['period_ticks'] // 2 - 8 <= d['fd_min_ticks'] <= d['fd_max_ticks'], d
    if case in ('ser_ring_long', 'ser_first_long'):     # many frames with a small handler latency: the smallest fd ≈ half a period
        assert d['fd_min_ticks'] <= d['period_ticks'] // 2 + 8, d
    # field "fd minus ITNL at the VSYNC of the same frame" (pure transfer): present, not above fd
    assert d['fp_n'] > 0 and d['fp_min_ticks'] <= d['fd_min_ticks'] and d['fp_max_ticks'] <= d['fd_max_ticks'], d
    # units of the VSYNC → BUFA latency: the "12 MHz ticks" field and µs agree (12 ticks = 1 µs), not off by two (was / 24 from mixed units)
    assert d['lat_max_ticks'] > 0 and abs(d['vs_bufa_max_us'] - d['lat_max_ticks'] // 12) <= 1, d
    assert d['fd_zero'] == d['itnl_zero'] == 0 and d['misc_bad'] == 0, d   # P-9 B: the counter clock is enabled for the series and disabled after


@pytest.mark.parametrize('case', ['ser_ring_lag', 'ser_two_lag'])
def test_ring_keeps_last_n_on_overflow(res, case):
    """The "ring" flag: on overflow the last N frames are kept, in number order, without holes inside the window;
    displaced frames are counted (SERIES_STAT), not silently lost. ser_two_lag — the same across the boundary of two memory chunks (P-9 B1b)."""
    d = res[case]
    clean(d)
    assert d['reused'] > 1000 and d['acct_reused'] == d['reused'], d      # accounting was late: slots taken by new frames — counted
    assert d['kept'] == d['n'] and d['kept_bad'] == 0, d                  # table = the last N frames in the slots, in order
    assert d['total'] == d['completed'] and d['lost'] == d['gaps'] == d['mism'] == d['bad_no'] == 0, d


def test_gap_in_numbers_reports_missing_count(res):
    """A number gap (including across 65 535 → 0) gives a "gap" block with the number of missed frames equal to the number difference − 1.
    App level: the sum of gaps by design numbers (SERIES_STAT field 40) = the losses counted by the CSI ring (field 44)."""
    d = res['ser_wrap_merge']
    clean(d)
    assert d['lost'] > 100 and d['gaps'] == d['lost'] and d['mism'] == 0, d
    assert d['total'] + d['lost'] == d['completed'] and d['bad_no'] == d['kept_bad'] == 0, d


def test_corrupt_header_frame_stays_marked(res):
    """A wrong 46 23 marker, checksum byte 15 or an out-of-order number — the frame stays in the series marked
    "header corrupted", the corrupted counter grows; the number and event position of such a frame are not treated as reliable."""
    d = res['ser_corrupt']
    clean(d)
    assert d['corrupted'] > 0 and d['bad_hdr'] == d['corrupted'] == d['marked_bad'], d
    assert d['kept'] == d['completed'] and d['kept_bad'] == 0, d           # not dropped: in its place in the table
    assert d['gaps'] == d['mism'] == 0, d                                  # a frame without a number gives no false gap


def test_csi_count_mismatch_flags_whole_series(res):
    """A mismatch of the CSI frame count (design A32/A33, core CSI_IRQ_CNTBAD) with the numbers — the "count unreliable" flag for the whole series,
    visible at the end of the series; frames are not dropped. The same if the CSI counter does not count (CSI_IRQ_NOCNT): ring losses are an upper
    estimate, gaps by design numbers are exact."""
    for case, flag in (('ser_cntbad', 16), ('ser_nocnt', 8)):
        d = res[case]
        clean(d)
        assert d['irq_flags'] & flag and d['unreliable_series'] == 1 and d['mism'] > 0, d
        assert d['kept'] == d['n'] and d['kept_bad'] == 0 and d['gaps'] == 0, d


def test_series_chunks_refused_on_framebuffer_app_or_overlap(res):
    """P-9 B1b (second memory chunk): fpga_csi.c refuses a series if a chunk lies on the frame buffer sections 0x41F00000…0x42100000,
    runs into the app image (0x43800000…), the chunks overlap each other or the spare slot, the address is not aligned to 64, or the second chunk does not lie entirely in the R2 record (memmap_in_rec)."""
    assert res['ser_args']['r'] == [2] * 8 and res['ser_args']['ok'] == 0   # 8th: the second chunk is outside the R2 record (P-9 review N1); ok — the same call with the record is accepted


def test_itnl_zero_is_not_measured(res):
    """P-9 B (P-9-CH_ACC N4): VSYNCs are counted, the low 24 bits of CH_ACC = 0 — Ts-5 "not measured": fd_min/fd_max/fd_n = 0, reads
    of zero are counted (fd_zero), flag 32 in the flags field; the series is not marked "count unreliable" and has no losses."""
    d = res['ser_noitnl']
    clean(d)
    assert d['irq_flags'] == 1 | 32 and d['unreliable_series'] == 0 and d['misc_bad'] == 0, d
    assert d['fd_n'] == d['fd_min_ticks'] == d['fd_max_ticks'] == 0 and d['fd_zero'] > 0 and d['itnl_zero'] > 0, d
    assert d['lost'] == d['gaps'] == d['mism'] == d['kept_bad'] == 0, d
