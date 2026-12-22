"""Queue 1 acceptance norms — the ONE place for mcp2_accept, bench_q1, q1_acceptance (T-036).
Rule of 2026-11-15 for item 1.1: the ACHIEVED values are recorded; the former goal of ≥ 45 MB/s is deferred, no limit is written,
45 is not pursued for now; a drop below the achieved value is a regression. MB/s here is always 10^6 bytes/s."""
NORM_REF = 'queue 1 acceptance norms, 2026-11-15'
ACHIEVED_USB_STREAM_MBPS = 44.4                    # 1.1 USB stream (pattern / csi), receive in C (r3–r6, 11 packets per microframe)
ACHIEVED_P2_UPLOAD_MBPS = 45.3                     # 1.1 P2 upload over USB from the capture buffer (r4–r6)


def not_below(value, achieved):
    """Not below achieved: the achieved value is recorded with one decimal, so the comparison uses the value rounded to 0.1."""
    return value is not None and round(value, 1) >= achieved


def text(achieved):
    return 'not below the achieved %.1f MB/s (%s; goal ≥ 45 deferred)' % (achieved, NORM_REF)
