"""Tests of the reference FM receiver (R1-B). PC only, synthetic data only (except test_real_* — reads Pluto recordings,
skipped if they are absent).
pytest:   python -I -m pytest -q --basetemp=<scratchpad> test_rx.py
without pytest (it is not in the venv): python -I test_rx.py
"""
import datetime as dt
import json
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import gen   # noqa: E402
import meas  # noqa: E402
import rds   # noqa: E402
import rx    # noqa: E402

TRUTH = gen.default_groups()


def _rx(fs=300e3, dur=8.0, rx_kw=None, **kw):
    iq, info = gen.make_iq(fs=fs, dur=dur, **kw)
    a, r = rx.receive(iq, fs, **(rx_kw or {}))
    return a, r, r.status()


def _check_rds(st):
    assert st['pi'] == '%04X' % TRUTH['pi']
    assert st['ps'] == TRUTH['ps']
    assert st['rt'] == TRUTH['rt']
    assert st['pty'] == TRUTH['pty'] and st['tp'] == 1 and st['ta'] == 0
    assert st['af'] == sorted(TRUTH['af'])
    ct = st['ct']
    assert ct['utc'] == dt.datetime(2026, 12, 18, 14, 37, tzinfo=dt.timezone.utc)
    assert ct['local'] == dt.datetime(2026, 12, 18, 15, 37) and ct['offset_h'] == 1.0
    assert st['rtplus'] == {'ITEM.ARTIST': 'Kraftwerk', 'ITEM.TITLE': 'Das Model'}


# ---------------- bit level ----------------
def test_rds_codec_and_burst_correction():
    g = rds.encode_groups(**TRUTH)
    bits = rds.groups_to_bits(g) * 2
    d = rds.RdsDecoder()
    d.push_bits([0, 1, 1] + bits)
    assert d.ps == TRUTH['ps'] and d.rt == TRUTH['rt'] and d.bler == (0.0, 0.0)
    rng = np.random.default_rng(5)
    for mb, L in ((2, 2), (5, 5)):
        b2 = list(bits)
        for start in range(26 * 8 + 3, len(b2) - 26, 26 * 3):      # one burst per 3 blocks
            for k in range(L):
                if k in (0, L - 1) or rng.random() < 0.5:
                    b2[start + k] ^= 1
        d = rds.RdsDecoder(max_burst=mb)
        d.push_bits(b2)
        assert d.n_uncorr == 0 and d.n_raw_err > 50, (mb, d.n_raw_err, d.n_uncorr)
        assert d.ps == TRUTH['ps'] and d.rt == TRUTH['rt']


def test_rt_ab_flag_clears_text():
    d = rds.RdsDecoder()
    t1 = dict(TRUTH, rt='First text', rt_ab=0)
    t2 = dict(TRUTH, rt='Second', rt_ab=1)
    d.push_bits(rds.groups_to_bits(rds.encode_groups(**t1)) + rds.groups_to_bits(rds.encode_groups(**t2)))
    assert d.rt == 'Second' and d.rt_ab == 1


def test_rt_change_without_ab_no_mix():
    """R4 (text/): text changed without the A/B flag — no intermediate mix of old and new; a single foreign character is not accepted."""
    d = rds.RdsDecoder()
    t1 = dict(TRUTH, rt='Old text that is rather long for the test', rt_ab=0)
    t2 = dict(TRUTH, rt='New one', rt_ab=0)
    g1, g2 = rds.encode_groups(**t1), rds.encode_groups(**t2)
    d.push_bits(rds.groups_to_bits(g1))
    assert d.rt == t1['rt']
    seen = set()
    for g in g2 + g2:                                   # new text, two passes
        d.push_bits(rds.groups_to_bits([g]))
        seen.add(d.rt)
    assert seen <= {t1['rt'], t2['rt']}, seen           # only old or new — no mix
    assert d.rt == t2['rt']


def test_mjd_formula():
    for y, m, dd in ((1990, 1, 1), (2000, 2, 29), (2026, 12, 18), (2030, 7, 4), (2050, 3, 1)):
        assert rds.date_from_mjd(rds.mjd_from_date(dt.date(y, m, dd))) == (y, m, dd)


# ---------------- whole chain ----------------
def test_decode_all_fields_cn20():
    _, r, st = _rx(cn_db=20, L='noise', R='noise')
    _check_rds(st)
    assert st['stereo'] and abs(st['pilot_pct'] - 9) < 0.7
    assert abs(st['cn_m2m4_db'] - 20) < 1.5
    assert st['rds_bler'] < 0.02


def test_freq_offset_pm10k():
    for fo in (10e3, -10e3):
        a, r, st = _rx(dur=6, cn_db=30, f_off=fo, stereo=False, L='tone')
        assert st['ps'] == TRUTH['ps'] and st['ct'] is not None
        assert abs(st['f_off_hz'] - fo) < 100, st['f_off_hz']
        assert abs(st['f_off_ppm'] - fo / 98.3) < 1.5
        assert meas.sinad(a, 48e3, 1000, skip=1.0) > 40


def test_input_rates():
    for fs in (250e3, 400e3):
        a, r, st = _rx(fs=fs, dur=6, cn_db=25)
        assert st['ps'] == TRUTH['ps'] and st['rt'] == TRUTH['rt'], fs
        assert abs(len(a) - 6.0 * 48e3) < 0.02 * 6.0 * 48e3      # frame + filter delay


def test_rds_quadrature_and_mono_station():
    _, _, st = _rx(dur=6, cn_db=25, rds_phase_deg=90)
    assert st['ps'] == TRUTH['ps'] and abs(st['rds_phase_deg'] - 90) < 10
    _, _, st = _rx(dur=6, cn_db=25, stereo=False)           # no pilot -> own 57 kHz NCO
    assert not st['stereo'] and st['ps'] == TRUTH['ps'] and st['rt'] == TRUTH['rt']


def test_stereo_separation_and_pilot():
    a, r, st = _rx(dur=3, cn_db=45, L='tone', R='silence', rx_kw=dict(out='stereo', stereo_mode='force'))
    sep = 20 * np.log10(meas.tone_amp(a[0], 48e3, 1000) / meas.tone_amp(a[1], 48e3, 1000))
    assert sep > 40, sep
    assert st['pilot_lock'] and abs(st['pilot_khz'] - 6.75) < 0.3 and abs(st['pilot_hz'] - 19000) < 1


def test_blend_auto():
    _, _, hi = _rx(dur=4, cn_db=45, L='noise', R='noise')
    _, _, lo = _rx(dur=4, cn_db=12, L='noise', R='noise')
    assert hi['blend'] > 0.9 and lo['blend'] == 0.0 and lo['stereo']


def test_thresholds_coarse():
    """Rough threshold check (exact numbers — sweep.py -> results/sweep.json)."""
    def rds_eff(cn):
        dur = 10.0
        _, r, _ = _rx(dur=dur, cn_db=cn, L='noise', R='noise', seed=7)
        return 1 - (r.rds.n_blocks - r.rds.n_uncorr) / ((dur - 0.5) * rx.RDS_RATE / 26)
    assert rds_eff(17) < 0.05
    assert rds_eff(10) > 0.05
    a, _, _ = _rx(dur=2.5, cn_db=10, stereo=False, L='tone')
    assert meas.sinad(a, 48e3, 1000) > 30
    a, _, _ = _rx(dur=2.5, cn_db=20, L='tone', R='silence', rx_kw=dict(out='stereo', stereo_mode='force'))
    assert meas.sinad(a[0], 48e3, 1000) > 30
    p = os.path.join(HERE, 'results', 'sweep.json')
    if os.path.exists(p):
        print('\nthresholds (sweep.json):', json.load(open(p))['thresholds'])


def test_multipath_indicator():
    _, _, clean = _rx(dur=3, cn_db=30, L='noise', R='noise')
    _, _, mp = _rx(dur=3, cn_db=30, L='noise', R='noise', multipath=(5.0, -6.0, 40.0))
    assert clean['multipath_pct'] < 2 and mp['multipath_pct'] > 5, (clean['multipath_pct'], mp['multipath_pct'])


def test_adjacent_channels():
    _, _, st = _rx(dur=6, cn_db=30, adj=[(200e3, 0.0), (-400e3, 20.0)])
    assert st['ps'] == TRUTH['ps'] and st['rt'] == TRUTH['rt']


def test_cic_droop_ddc():
    _, _, st = _rx(dur=6, cn_db=25, ddc='cic', rx_kw=dict(cic_comp=5))
    assert st['ps'] == TRUTH['ps'] and st['rt'] == TRUTH['rt']


def test_adc_model_level():
    _, _, st = _rx(dur=3, adc_dbfs=-35.0, stereo=False, L='silence')  # expected C/N ≈ 32.7 dB
    assert abs(st['cn_m2m4_db'] - 32.7) < 1.5 and abs(st['cn_mpx_db'] - 32.7) < 1.5, st
    assert st['ps'] == TRUTH['ps']


def test_deviation_and_bs412():
    a, r, st = _rx(dur=3, cn_db=50, stereo=False, L='tone', rds_lvl=0)
    A = 0.86 * abs(1 + 2j * np.pi * 1000 * 50e-6) / abs(1 + 1j * 1000 / 25e3)     # tone after pre-emphasis
    assert abs(st['dev_peak_khz'] - A * 75) < 2.0, st['dev_peak_khz']
    exp_dbr = 10 * np.log10((A * 75e3) ** 2 / 2 / (19e3 ** 2 / 2))
    assert abs(st['mpx_power_dbr'] - exp_dbr) < 0.5, (st['mpx_power_dbr'], exp_dbr)


def test_real_recording_bob():
    p = os.path.join(os.environ.get('REC', 'recordings'), 'fm_101300.cs16')
    if not os.path.exists(p):
        return
    import real
    st, _ = real.run('fm_101300', 4)
    assert st['ps'] == 'RADIOBOB' and st['pi'] == 'D46A' and st['stereo']


if __name__ == '__main__':
    import time
    fails = 0
    for name, fn in list(globals().items()):
        if name.startswith('test_') and callable(fn):
            t = time.time()
            try:
                fn()
                print('PASS %-40s %5.1f s' % (name, time.time() - t))
            except AssertionError as e:
                fails += 1
                print('FAIL %-40s %5.1f s  %s' % (name, time.time() - t, e))
    print('total: %d failure(s)' % fails)
    sys.exit(1 if fails else 0)
