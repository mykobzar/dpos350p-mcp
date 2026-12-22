"""P-9 C14 (P1): EP1 job queue ↔ USB interrupt (line 103). The real `core/usb_musb.c` on x86 (`tests/usb_irq/`):
the handler preempts the main loop at random points (a signal from a second thread), the controller model — the built-in DMA
reads packets from memory while the PC takes them; the producer — as series_stream.c and stream.c (head 512 + body without a
copy; blocks with the header in place over the tail of the previous block; short marks; ZLP at the end; tail wait via
usb_data_left), every 10 ms of model time it is busy for 1.5 ms (an ESP exchange — the cause of C-14, finding G1). The memory
of a job is overwritten right at its ticket: a DMA read after "done" shows as a wrong sum on the PC side.
Cases: irq, poll (no line — the driver as before the change), reset (bus reset in the middle of a job), unplug (USB gone in
the middle of a job: suspend, the PC does not read, the stream check drops the queue), csi (the CSI ring opens/closes the CPU
IRQ under USB), storm (EP0 flags all the time), stall (the PC stopped reading: dropped after 2 s)."""
import json
import os
import shutil
import subprocess
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
CORE = os.path.join(HERE, '..', 'core')
H = os.path.join(HERE, 'usb_irq')
JOBS = int(os.environ.get('USB_IRQ_JOBS', '40000'))
CASES = [('irq', 1), ('irq', 2), ('poll', 1), ('reset', 1), ('reset', 2), ('unplug', 1), ('unplug', 2), ('csi', 3),
         ('storm', 4), ('stall', 5)]


@pytest.fixture(scope='module')
def binary(tmp_path_factory):
    if not shutil.which('gcc'):
        pytest.skip('no gcc')
    t = tmp_path_factory.mktemp('usbirq')
    x = subprocess.run([sys.executable, os.path.join(H, 'regxform.py'), os.path.join(CORE, 'usb_musb.c'), str(t / 'usb_musb.c')],
                       capture_output=True, text=True)
    assert x.returncode == 0, x.stderr
    for f in (os.path.join(CORE, 'usb_musb.h'), os.path.join(H, 'hw.h'), os.path.join(H, 'harness.c')):
        shutil.copy(f, t)
    b = subprocess.run(['gcc', '-O2', '-no-pie', '-fno-pie', '-Wall', '-Wextra', '-Werror', '-Wno-pointer-to-int-cast',
                        '-Wno-int-to-pointer-cast', '-Wno-unused-function', '-pthread', '-I' + str(t), str(t / 'harness.c'),
                        '-o', str(t / 'h')], capture_output=True, text=True)
    assert b.returncode == 0, b.stderr[-3000:]
    return str(t / 'h')


_cache = {}


@pytest.fixture
def res(binary):
    """case → result (one run per process: with -n the cases are spread over processes together with the tests)."""
    def get(case):
        if case not in _cache:
            c, seed = case
            r = subprocess.run([binary, c, str(JOBS), str(seed)], capture_output=True, text=True, timeout=900)
            if r.returncode == 2:
                pytest.skip('no memory at the capture buffer address (mmap)')
            assert r.returncode == 0, (c, r.returncode, r.stdout, r.stderr)
            _cache[case] = json.loads(r.stdout.strip().splitlines()[-1])
        return _cache[case]
    return get


def clean(d):
    """The bytes on the PC are exactly the queued jobs (sums), not a single read of foreign or freed memory, not a single job
    without the EP1 DMA mode, no interrupt storm; at the end the queue is empty, the line is off, USB does not hold the CPU IRQ."""
    assert d['mismatch'] == 0 and d['m_dma_mode_bad'] == 0 and d['m_dma_bad_addr'] == 0 and d['storms'] == 0, d
    assert d['queued'] == d['done'] and d['starts_while_going'] == 0, d
    assert d['line_after_idle'] == 0 and not d['users_after_idle'] & 2, d          # 2 = IRQ_USER_USB
    assert d['cpu_open_after_idle'] == (d['users_after_idle'] != 0), d             # open only if the CSI ring is running
    assert d['parked_left'] == 0, d


@pytest.mark.parametrize('case', CASES, ids=['%s-%d' % c for c in CASES])
def test_clean(res, case):
    clean(res(case))


def test_irq_carries_the_queue(res):
    """With the line, jobs are started by the handler (not the loop): the DMA hardly idles while the loop is busy; without the
    line — idle ≈ 15 % (the model reproduces G1: 1.5 ms out of 10), [37] (late) with the line — about zero."""
    for s in (1, 2):
        d = res(('irq', s))
        assert d['irq_jobs'] >= 0.9 * d['jobs'] and d['irq_parks'] == 0, d
        assert d['wait_frac'] < 0.005 and d['late_us'] * 1000 < d['idle_us'] * 1000 + 24000 * 10, d
    p = res(('poll', 1))
    assert p['irq_n'] == 0 and p['wait_frac'] > 0.10, p


@pytest.mark.parametrize('c', ['reset', 'unplug'])
def test_bus_going_mid_job(res, c):
    """Bus reset / USB gone in the middle of a job: the handler does not start a new job until the event is taken by the loop;
    the queue is dropped (tickets passed, DMA stopped); before the event the PC got exactly a prefix of the queue; after
    reconnection the stream is exact again."""
    for s in (1, 2):
        d = res((c, s))
        assert d['segs'] >= 10 and d['seg_ok'] == d['segs'] and d['bad_after_drop'] == 0, d
        assert (d['resets'] if c == 'reset' else d['drops']) >= 10, d


def test_csi_and_storm(res):
    """The CSI ring closes the CPU IRQ for everyone (csi_irq_detach) — USB opens it again at usb_poll; EP0 flags all the time —
    one entry per cause (the line is off until usb_poll), not a storm."""
    d = res(('csi', 3))
    assert d['csi_toggles'] > 100 and d['irq_jobs'] >= 0.5 * d['jobs'], d
    d = res(('storm', 4))
    assert d['irq_parks'] > 100 and d['irq_parks'] <= d['polls'] and d['irq_jobs'] >= 0.5 * d['jobs'], d


def test_stall_unstick(res):
    d = res(('stall', 5))
    assert d['stall_drops'] == 1 and d['bad_after_drop'] == 0, d
