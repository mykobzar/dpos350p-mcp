"""F2-U2: FAST gate by distance (f2h_paths --fast) — builds that failed on the device are caught by their own path, working ones pass the boundary."""
import gzip
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), '..'))
import f2h_paths as F  # noqa: E402

R = os.path.join(os.path.dirname(__file__), '..', '..', '..', 'ref', 'f2')
rd = lambda p: gzip.open(os.path.join(R, p, 's.tr.gz'), 'rt', errors='ignore').read()


def test_fast_boundary_catches_device_failures_on_their_paths_and_passes_working():
    rc, bad, _ = F.fast_check(rd('r2/build_r2_p0r1m1'), margin=False)                                   # 0xF2E9 at 1000: failure
    assert rc == 1 and any('rs[5].b_0' in b[4] for b in bad)
    rc, bad, _ = F.fast_check(rd('u/vC/build'), margin=False, extra={'m3s': 0.316, 'pclk': 0.421})      # 0xF2F4 at 950: failure
    assert rc == 1 and any('il_y2' in b[4] and 'rs[7]' in b[5] for b in bad)
    for p in ('r3/build_r3_p1r1m1', 'u/vA/build', 'u/vB/build', 'n2/build_n_p3r1m2'):                 # working at 1000
        assert F.fast_check(rd(p), margin=False)[0] == 0, p
    assert F.fast_check(rd('u/vA/build'), margin=True)[0] == 1                                          # 0xF2F0: no 5 % margin


def test_fast_fails_closed_on_unreadable_report():
    assert F.fast_check('no report')[0] == 2
