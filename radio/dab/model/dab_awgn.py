"""Robustness: add white Gaussian noise to the real recording and find where FIC / audio start failing.
SNR = signal / noise power inside the 1.536 MHz block (used carriers), incl. the noise already present."""
import os
import sys, json
import numpy as np
sys.path.insert(0, os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '.')))
import dab_std as S, dab_ofdm as O, dab_plus as P, dab_run as R

SID = 0xD864                                         # hr4 Rhein-Main, EEP 3-A 88 kbit/s


def inband_powers(x, acq):
    """Per-FFT-bin power of data symbols and null symbols on used carriers (median: robust to TII)."""
    d, n = [], []
    for t in acq['tpos'][::4]:
        a = int(round(t))
        n.append(np.abs(np.fft.fft(x[a - S.TNULL + 600:a - S.TNULL + 600 + S.TU]))[O.BIN] ** 2)
        d.append(np.abs(np.fft.fft(x[a + S.TS_ + S.TG:a + S.TS_ + S.TG + S.TU]))[O.BIN] ** 2)
    nb = np.median(np.mean(n, 0))
    return np.mean(d) - nb, nb


def fic_mer(pts):
    Q = np.array([[p[l] for l in S.FIC_SYMS] for p in pts])
    Q = Q / np.mean(np.abs(Q), axis=(0, 1), keepdims=True)
    return 10 * np.log10(1 / np.mean(np.abs(Q - (np.sign(Q.real) + 1j * np.sign(Q.imag)) / np.sqrt(2)) ** 2))


def main(levels=(30, 20, 15, 12, 10, 9, 8, 7, 6, 5, 4, 3)):
    x0 = O.load()
    acq = O.acquire(x0)
    ps, nb = inband_powers(x0, acq)
    snr0 = 10 * np.log10(ps / nb)
    print(f'original in-band SNR {snr0:.1f} dB')
    rng = np.random.default_rng(7)
    rows = []
    for snr in [None] + list(levels):
        if snr is not None and snr >= snr0:
            continue
        x = x0
        if snr is not None:
            sig2 = (ps / 10 ** (snr / 10) - nb) / S.TU     # E|N_k|^2 = TU * sigma^2 per bin
            x = x0 + (np.sqrt(sig2 / 2) * (rng.standard_normal(len(x0)) +
                                            1j * rng.standard_normal(len(x0)))).astype(np.complex64)
        r = dict(snr_db=round(snr0 if snr is None else snr, 1))
        try:
            acq = O.acquire(x)
            r.update(frames=len(acq['starts']), cfo_hz=round(acq['cfo_hz'], 1), sco_ppm=round(acq['sco_ppm'], 3))
            soft, pts, _ = O.demod_frames(x, acq, syms=S.FIC_SYMS)
            E, fm = R.decode_fic(soft)
            r.update(mer_fic_db=round(float(fic_mer(pts)), 1), fib_ok_pct=round(100 * fm['fib_ok'] / fm['fib_total'], 1),
                     fic_ber=fm['fic_previt_ber'])
            sc = dict(start=552, size=66, opt=0, level=2)          # from FIG 0/1 of the clean run
            soft, _, _ = O.demod_frames(x, acq, syms=P.needed_symbols(552, 66))
            pcm, pad = [], P.PadDecoder()
            m, hdr = R.decode_service(soft, sc, pcm, pad)
            exp_au = 3 * ((m['lf'] - 1) // 5)
            r.update(msc_ber=m['msc_previt_ber'], rs_corr=m['rs_corr_bytes'], rs_fail=f"{m['rs_fail_cw']}/{m['rs_cw']}",
                     sf_ok=f"{m['sf_ok']}/{m['sf_total']}", au_crc_pct=round(100 * m['au_crc_ok'] / max(exp_au, 1), 1),
                     aac_ok_pct=round(100 * m['aac_ok'] / max(exp_au, 1), 1), dls_ok=pad.stats['dls_crc_ok'])
        except Exception as e:                                       # sync lost etc.
            r['error'] = repr(e)[:80]
        print(r, flush=True)
        rows.append(r)
    json.dump(rows, open(f'/tmp/radio-scratch/dab_awgn_{len(rows)}.json', 'w'), indent=1, default=str)


if __name__ == '__main__':
    main(*([float(v) for v in sys.argv[1:]],) if len(sys.argv) > 1 else ())
