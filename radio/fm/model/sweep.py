"""Sweep over C/N: RDS / mono / stereo thresholds, accuracy of the C/N estimates. Writes results/sweep.json and sweep.png.
Run: python -I sweep.py [fs]   (~2–4 min on 12 cores)
"""
import json
import os
import sys
from multiprocessing import Pool

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import gen   # noqa: E402
import meas  # noqa: E402
import rds   # noqa: E402
import rx    # noqa: E402

CNS = list(range(0, 42, 2))
TRUTH = gen.default_groups()


def run_rds(args):
    cn, fs, seed = args
    dur = 14.0
    iq, _ = gen.make_iq(fs=fs, dur=dur, cn_db=cn, seed=seed, L='noise', R='noise')
    r = rx.FmRx(fs=fs)
    r.rdsd.log = []
    r.process(iq)
    st = r.status()
    exp_blocks = (dur - 0.5) * rx.RDS_RATE / 26
    out = dict(cn=cn, cn_m2m4=st['cn_m2m4_db'], cn_mpx=st['cn_mpx_db'], rds_snr=st['rds_snr_db'],
               stereo=st['stereo'], blend=st['blend'], pilot_pct=st['pilot_pct'])
    for mb in (0, 2, 5):
        d = rds.RdsDecoder(max_burst=mb)
        d.push_bits(r.rdsd.log)
        good = d.n_blocks - d.n_uncorr
        out['bler_eff_%d' % mb] = float(np.clip(1 - good / exp_blocks, 0, 1))
        if mb == 2:
            out['bler_raw'] = d.bler[0]
            out['ps_ok'] = d.ps == TRUTH['ps']
            out['rt_ok'] = d.rt == TRUTH['rt']
            out['ct_ok'] = d.ct is not None and d.ct['local'].hour == 15 and d.ct['local'].minute == 37
            out['rtp_ok'] = d.rtplus.get('ITEM.TITLE') == 'Das Model'
            out['pi_ok'] = d.pi == TRUTH['pi']
    return out


def run_audio(args):
    cn, fs, seed = args
    iq, _ = gen.make_iq(fs=fs, dur=2.5, cn_db=cn, seed=seed, stereo=False, L='tone')
    a, r = rx.receive(iq, fs)
    mono = meas.sinad(a, 48e3, 1000)
    iq, _ = gen.make_iq(fs=fs, dur=2.5, cn_db=cn, seed=seed, L='tone', R='silence')
    a, r = rx.receive(iq, fs, out='stereo', stereo_mode='force')
    L, R = a
    st = r.status()
    sep = 20 * np.log10(meas.tone_amp(L, 48e3, 1000) / max(meas.tone_amp(R, 48e3, 1000), 1e-9))
    return dict(cn=cn, sinad_mono=mono, sinad_stereo=meas.sinad(L, 48e3, 1000), sep=sep,
                snr_mono_est=st['snr_mono_est_db'], snr_stereo_est=st['snr_stereo_est_db'])


def threshold(x, y, level, above=True):
    """Lowest C/N from which y >= level (above) or y <= level, by linear interpolation."""
    x, y = np.asarray(x, float), np.asarray(y, float)
    ok = y >= level if above else y <= level
    for i in range(len(x) - 1, -1, -1):
        if not ok[i]:
            if i == len(x) - 1:
                return None
            return float(x[i] + (x[i + 1] - x[i]) * (level - y[i]) / (y[i + 1] - y[i]))
    return float(x[0])


def main(fs=300e3):
    with Pool(min(12, os.cpu_count())) as p:
        R = p.map(run_rds, [(c, fs, 7) for c in CNS])
        A = p.map(run_audio, [(c, fs, 3) for c in CNS])
    cn = [r['cn'] for r in R]
    th = {
        'rds_bler_eff_lt5pct_mb2': threshold(cn, [r['bler_eff_2'] for r in R], 0.05, above=False),
        'rds_bler_eff_lt5pct_mb0': threshold(cn, [r['bler_eff_0'] for r in R], 0.05, above=False),
        'rds_bler_eff_lt5pct_mb5': threshold(cn, [r['bler_eff_5'] for r in R], 0.05, above=False),
        'mono_sinad_ge30': threshold(cn, [a['sinad_mono'] for a in A], 30),
        'stereo_sinad_ge30': threshold(cn, [a['sinad_stereo'] for a in A], 30),
        'stereo_sinad_ge40': threshold(cn, [a['sinad_stereo'] for a in A], 40),
    }
    th['all_rds_fields_ok_from'] = next((r['cn'] for i, r in enumerate(R)
                                         if all(q['ps_ok'] and q['rt_ok'] and q['ct_ok'] and q['rtp_ok']
                                                for q in R[i:])), None)
    res = dict(fs=fs, rds=R, audio=A, thresholds=th)
    os.makedirs(os.path.join(HERE, 'results'), exist_ok=True)
    tag = '' if fs == 300e3 else '_%dk' % (fs / 1e3)
    with open(os.path.join(HERE, 'results', 'sweep%s.json' % tag), 'w') as f:
        json.dump(res, f, indent=1, default=float)
    for k, v in th.items():
        print('%-28s %s' % (k, v))
    print(' C/N | BLERraw BLEReff0/2/5     | rds_snr | C/N_m2m4 C/N_mpx | SINADmono SINADst sep | est mono/st | PS RT CT RT+')
    for r, a in zip(R, A):
        print('%4d | %5.3f  %5.3f %5.3f %5.3f | %6.1f | %6.1f %6.1f | %6.1f %6.1f %5.1f | %5.1f %5.1f | %d %d %d %d'
              % (r['cn'], r['bler_raw'], r['bler_eff_0'], r['bler_eff_2'], r['bler_eff_5'], r['rds_snr'],
                 r['cn_m2m4'], r['cn_mpx'], a['sinad_mono'], a['sinad_stereo'], a['sep'],
                 a['snr_mono_est'], a['snr_stereo_est'], r['ps_ok'], r['rt_ok'], r['ct_ok'], r['rtp_ok']))
    try:
        import matplotlib
        matplotlib.use('Agg')
        import matplotlib.pyplot as plt
        fig, ax = plt.subplots(1, 2, figsize=(10, 3.6))
        ax[0].semilogy(cn, [max(r['bler_eff_2'], 1e-3) for r in R], 'o-', label='BLER (corr. ≤2 bits)')
        ax[0].semilogy(cn, [max(r['bler_eff_0'], 1e-3) for r in R], 's--', label='BLER (no corr.)')
        ax[0].axhline(0.05, color='gray', lw=0.8)
        ax[0].set_xlabel('C/N in 200 kHz, dB'); ax[0].set_title('RDS'); ax[0].legend(); ax[0].grid(alpha=.3)
        ax[1].plot(cn, [a['sinad_mono'] for a in A], 'o-', label='mono SINAD')
        ax[1].plot(cn, [a['sinad_stereo'] for a in A], 's-', label='stereo SINAD (L)')
        ax[1].plot(cn, [r['cn_m2m4'] for r in R], ':', label='C/N estimate M2M4')
        ax[1].plot(cn, [r['cn_mpx'] for r in R], '--', label='C/N estimate from MPX')
        ax[1].plot(cn, cn, color='gray', lw=0.8)
        ax[1].axhline(30, color='gray', lw=0.8)
        ax[1].set_xlabel('C/N in 200 kHz, dB'); ax[1].set_ylabel('dB'); ax[1].legend(fontsize=8); ax[1].grid(alpha=.3)
        fig.tight_layout()
        fig.savefig(os.path.join(HERE, 'results', 'sweep%s.png' % tag), dpi=80)
    except Exception as e:  # noqa: BLE001
        print('plot:', e)
    return res


if __name__ == '__main__':
    main(float(sys.argv[1]) if len(sys.argv) > 1 else 300e3)
