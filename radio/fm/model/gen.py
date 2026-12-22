"""Synthetic VHF FM on-air signal for checking the receiver (fnirsi-fm, stage R1-B).

MPX: (L+R)/2 + (L-R)/2*sin(2φ) + pilot 9 % sin(φ) + RDS 57 kHz (BPSK, differential coding, biphase symbol),
pre-emphasis 50 µs, FM ±75 kHz, then channel impairments and a simple DDC model -> int16 IQ at fs (250–400 kS/s).
All randomness comes from seed. MPX unit: 1.0 = 75 kHz deviation.

Run for a check: python -I gen.py  (prints levels, writes nothing to disk)
"""
import datetime as dt
import os
import sys
from fractions import Fraction
import numpy as np
from scipy import signal

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rds  # noqa: E402

FP = 19000.0          # pilot, Hz
RDS_RATE = 1187.5     # bit/s = 57 kHz / 48
DEV = 75e3


# ---------- RDS symbol shape (shared with the receiver) ----------
def rds_shape_h(t, td=1 / RDS_RATE):
    """Impulse response H_T(f) = sqrt(cos(pi f td / 4)), 0 <= f <= 2/td (EN 50067 §1.4:
    the overall shape cos(pi f td/4) is split equally between the transmitter and the receiver 🟡). t — seconds."""
    f = np.linspace(0, 2 / td, 801)
    H = np.sqrt(np.clip(np.cos(np.pi * f * td / 4), 0, None))
    t = np.atleast_1d(t)
    return 2 * np.trapezoid(H[None, :] * np.cos(2 * np.pi * f[None, :] * t[:, None]), f, axis=1)


def rds_biphase_pulse(fs, span_bits=4.0, td=1 / RDS_RATE):
    """Biphase symbol g(t) = h(t) - h(t - td/2) on the fs grid; sample n//2 — the middle of the symbol (t = td/4)."""
    n = int(round(span_bits * td * fs)) | 1
    t = (np.arange(n) - n // 2) / fs + td / 4
    g = rds_shape_h(t) - rds_shape_h(t - td / 2)
    return g / np.max(np.abs(g))


def rds_baseband(bits, fs_out, n_out):
    """Bit stream -> differential coding -> biphase symbols at fs_out (length n_out)."""
    e = np.zeros(len(bits), int)
    prev = 0
    for i, b in enumerate(bits):           # e_k = d_k xor e_{k-1}
        prev ^= int(b)
        e[i] = prev
    a = 2.0 * e - 1
    fs0 = RDS_RATE * 16                    # 19 kHz: exactly 16 samples per bit
    imp = np.zeros(len(a) * 16)
    imp[::16] = a
    g = rds_biphase_pulse(fs0)
    x = np.convolve(imp, g)[len(g) // 2:][:len(imp)]
    fr = Fraction(fs_out / fs0).limit_denominator(2000)
    y = signal.resample_poly(x, fr.numerator, fr.denominator)
    if len(y) < n_out:
        y = np.pad(y, (0, n_out - len(y)))
    return y[:n_out]


# ---------- audio ----------
def preemph(x, fs, tau=50e-6, f2=25e3):
    """Pre-emphasis (1+s*tau)/(1+s*tau2); tau2 gives a shelf at ~25 kHz (audio is limited to 15 kHz anyway)."""
    tau2 = 1 / (2 * np.pi * f2)
    b, a = signal.bilinear([tau, 1], [tau2, 1], fs)
    return signal.lfilter(b, a, x)


def audio(kind, n, fs, rng, f0=1000.0):
    t = np.arange(n) / fs
    if kind == 'tone':
        return np.sin(2 * np.pi * f0 * t)
    if kind == 'silence':
        return np.zeros(n)
    if kind == 'noise':                      # "programme": noise 50 Hz..15 kHz with LF boost
        x = rng.standard_normal(n)
        b = signal.firwin(255, [50, 15000], fs=fs, pass_zero=False)
        x = signal.lfilter(b, 1, x)
        x = signal.lfilter([1], [1, -0.95], x) * 0.2 + x
        return x / (4 * np.std(x))
    raise ValueError(kind)


def mpx(n, fs, L='tone', R='silence', fL=1000.0, fR=2500.0, audio_lvl=0.86, pilot=0.09, rds_lvl=0.04,
        rds_phase_deg=0.0, rds_groups=None, stereo=True, seed=1, preemphasis=True):
    """MPX at frequency fs. stereo=False: mono (R = L, no pilot). Returns (mpx, info)."""
    rng = np.random.default_rng(seed)
    l_ = audio(L, n, fs, rng, fL)
    r_ = audio(R, n, fs, rng, fR) if stereo else l_
    # transmitter audio LPF: 15 kHz, ≥ 60 dB from 18.5 kHz (otherwise L-R leaks into the pilot and RDS)
    nlp, beta = signal.kaiserord(65, 3000 / (fs / 2))
    lp = signal.firwin(nlp | 1, 16750, fs=fs, window=('kaiser', beta))
    if preemphasis:
        l_, r_ = preemph(l_, fs), preemph(r_, fs)
    l_ = signal.oaconvolve(l_, lp)[:n]
    r_ = signal.oaconvolve(r_, lp)[:n] if stereo else l_
    ph = 2 * np.pi * FP * np.arange(n) / fs                # φ: pilot = sin φ, subcarrier = sin 2φ
    m = audio_lvl * (l_ + r_) / 2
    if stereo:
        m = m + audio_lvl * (l_ - r_) / 2 * np.sin(2 * ph) + pilot * np.sin(ph)
    info = {}
    if rds_groups is not None and rds_lvl > 0:
        bits = rds.groups_to_bits(rds_groups)
        nb_need = int(n / fs * RDS_RATE) + 8
        bits = (bits * (nb_need // len(bits) + 1))[:nb_need]
        bb = rds_baseband(bits, fs, n)
        m = m + rds_lvl * bb * np.sin(3 * ph + np.deg2rad(rds_phase_deg))   # 57 kHz = 3·pilot
        info['rds_nbits'] = nb_need
    return m, info


def default_groups(ct_time=dt.datetime(2026, 12, 18, 14, 37), ct_off_halfh=2):
    rt = 'Kraftwerk - Das Model | Gruesse vom Oszilloskop, fnirsi-fm Test'
    a, t = rt.index('Kraftwerk'), rt.index('Das Model')
    return dict(pi=0xD3A2, ps='FNIRS FM', rt=rt, pty=10, tp=1, ta=0, af=(88.2, 98.3, 101.3),
                ct=(ct_time, ct_off_halfh), rtplus=[(4, a, 9), (1, t, 9)])


# ---------- channel ----------
def fm_mod(m, fs, dev=DEV, phase0=0.0):
    return np.exp(1j * (phase0 + 2 * np.pi * dev / fs * np.cumsum(m)))


def ddc_model(x, fs_gen, R, kind='fir', cic_order=5):
    """Simple DDC model: LPF + decimation by R. 'fir' — flat up to ~±0.42 fs_out;
    'cic' — plus the |sinc(f/fs_out)|^N droop (CIC at the last stage without compensation)."""
    fs_out = fs_gen / R
    h = signal.firwin(32 * R + 1, 0.5 * fs_out, fs=fs_gen, window=('kaiser', 8.0))
    y = signal.lfilter(h, 1, x)[::R]
    if kind == 'cic':
        nf = 1 << int(np.ceil(np.log2(len(y))))
        f = np.fft.fftfreq(nf, 1 / fs_out)
        y = np.fft.ifft(np.fft.fft(y, nf) * np.sinc(f / fs_out) ** cic_order)[:len(y)]
    return y


def make_iq(fs=300e3, dur=5.0, cn_db=None, f_off=0.0, multipath=None, adj=(), adc_dbfs=None,
            adc_noise_codes=1.2, fs_adc=436.8e6, iq_dbfs=-15.0, ddc='fir', seed=1, **mpx_kw):
    """Synthetic IQ stream, as from the FPGA DDC.
    cn_db — carrier/noise in a 200 kHz band (AWGN); f_off — frequency offset, Hz;
    multipath — (delay µs, rel. level dB, phase deg); adj — [(offset Hz, level dB rel. wanted)];
    adc_dbfs — station sine peak at the 8-bit ADC (ADC noise adc_noise_codes codes rms + quantization);
    iq_dbfs — mean output power in int16 (0 dBFS = |x| = 32768).
    Returns (iq int16 (N,2), info)."""
    R = 4
    fs_gen = fs * R
    n = int(dur * fs_gen)
    rng = np.random.default_rng(seed + 1000)
    if 'rds_groups' not in mpx_kw:
        mpx_kw['rds_groups'] = rds.encode_groups(**default_groups())
    m, info = mpx(n, fs_gen, seed=seed, **mpx_kw)
    x = fm_mod(m, fs_gen, phase0=rng.uniform(0, 2 * np.pi))
    del m
    if multipath is not None:
        tau_us, lvl_db, ph_deg = multipath
        d = int(round(tau_us * 1e-6 * fs_gen))
        x2 = np.concatenate([np.zeros(d, complex), x[:n - d]])
        x = x + 10 ** (lvl_db / 20) * np.exp(1j * np.deg2rad(ph_deg)) * x2
    for k, (fo, lvl) in enumerate(adj):
        ma, _ = mpx(n, fs_gen, L='noise', R='noise', seed=seed + 10 + k)
        x = x + 10 ** (lvl / 20) * fm_mod(ma, fs_gen, phase0=rng.uniform(0, 2 * np.pi)) * \
            np.exp(2j * np.pi * fo / fs_gen * np.arange(n))
    if f_off:
        x = x * np.exp(2j * np.pi * f_off / fs_gen * np.arange(n))
    N0 = 0.0                                                   # two-sided noise PSD per 1 Hz at C = 1
    if cn_db is not None:
        N0 += 10 ** (-cn_db / 10) / 200e3
    if adc_dbfs is not None:
        a = 10 ** (adc_dbfs / 20)                              # sine peak at the ADC, FS = ±1
        lsb = 2 / 256
        v = (adc_noise_codes * lsb) ** 2 + lsb ** 2 / 12       # noise variance of the real 8-bit ADC
        N0 += v / fs_adc / (a * a / 4)                         # transfer to the complex band: C = a²/4
    if N0 > 0:
        s = np.sqrt(N0 * fs_gen / 2)
        x = x + s * (rng.standard_normal(n) + 1j * rng.standard_normal(n))
    y = ddc_model(x, fs_gen, R, ddc)
    y = y * 32768 * 10 ** (iq_dbfs / 20) / np.sqrt(np.mean(np.abs(y) ** 2))
    iq = np.stack([np.clip(np.round(y.real), -32768, 32767),
                   np.clip(np.round(y.imag), -32768, 32767)], axis=1).astype(np.int16)
    info.update(fs=fs, fs_gen=fs_gen, N0=N0, cn_db=cn_db, f_off=f_off,
                cn_total_db=(-10 * np.log10(N0 * 200e3) if N0 > 0 else np.inf))
    return iq, info


if __name__ == '__main__':
    iq, info = make_iq(dur=1.0, cn_db=20)
    x = iq[:, 0] + 1j * iq[:, 1].astype(float)
    print('N', len(iq), 'dBFS %.1f' % (10 * np.log10(np.mean(np.abs(x) ** 2) / 32768 ** 2)),
          'C/N %.1f dB' % info['cn_total_db'])
    for lvl in (-10, -20, -25, -30, -40):
        _, i2 = make_iq(dur=0.02, adc_dbfs=lvl)
        print('station %d dBFS (peak) at the ADC -> C/N(200 kHz) = %.1f dB' % (lvl, i2['cn_total_db']))
