"""Measurements of the VHF FM receiver (fnirsi-fm, R1-B).

RxMeas — what the app on the device computes (per frame, cheap, everything smoothed):
  RF level dBFS; C/N in two ways (M2M4 on the envelope and from the MPX noise at 65–85 kHz); frequency offset (Hz, ppm);
  peak deviation (1 s) and MPX power per ITU-R BS.412 (60 s window); pilot (level, phase, lock);
  estimate of the mono/stereo audio SNR from C/N; multipath indicator (parasitic AM of the envelope).
Functions sinad()/tone_amp() — only for PC tests (known test tone).

C/N everywhere — carrier to noise in a 200 kHz band.
"""
import numpy as np
from scipy import signal

DEV = 75e3
BREF = 200e3


class RxMeas:
    def __init__(self, fs, h_ch, deemph_tau=50e-6, frame=2048):
        self.fs = fs
        self.af = 0.1                                   # smoothing per frame (~70 ms at 300k/2048)
        # channel noise bandwidth (input noise is white)
        self.bn = fs * np.sum(h_ch ** 2) / np.sum(h_ch) ** 2
        # MPX noise band-pass filter
        f2 = min(85e3, 0.30 * fs)
        f1 = f2 - 20e3
        self.h_bp = signal.firwin(63, [f1, f2], fs=fs, pass_zero=False, window=('kaiser', 6.0))
        self.zi_bp = np.zeros(62)
        self.h_lp = signal.firwin(15, min(70e3, 0.45 * fs), fs=fs)
        self.zi_lp = np.zeros(14)
        # constants for converting MPX noise power -> N0/C
        f = np.linspace(-fs / 2, fs / 2, 8193)
        _, Hc = signal.freqz(h_ch, worN=f, fs=fs)
        _, Hb = signal.freqz(self.h_bp, worN=f, fs=fs)
        g2 = (fs / (2 * np.pi * DEV)) ** 2
        Sphi = g2 * 4 * np.sin(np.pi * f / fs) ** 2 * (np.abs(Hc) ** 2 + np.abs(Hc[::-1]) ** 2) / 4  # ×N0/C
        self.Kbp = np.trapezoid(np.abs(Hb) ** 2 * Sphi, f)
        D2 = lambda ff: 1 / (1 + (2 * np.pi * ff * deemph_tau) ** 2)                               # noqa: E731
        Sy = lambda ff: np.interp(ff, f, Sphi)                                                       # noqa: E731
        fa = np.linspace(-15e3, 15e3, 3001)
        self.Km = np.trapezoid(Sy(fa) * D2(fa), fa)
        self.Ks = np.trapezoid((Sy(fa - 38e3) + Sy(fa + 38e3)) * D2(fa), fa)
        # state
        self.rf_p = None
        self.m2 = self.m4 = None
        self.mp_var = None
        self.f_off = None
        self.resid = None
        self.nfr = 0
        self.bp_p = None
        self.peak_win = []
        self.sec_acc = [0.0, 0]
        self.sec_pow = []
        self.p_mpx = None
        self.pilot_lvl = 0.0
        self.pilot_lock = False
        self.pilot_hz = None
        self.f_tune = None

    def _lp(self, old, new, a=None):
        return new if old is None else old + (a or self.af) * (new - old)

    # --- per frame ---
    def rf(self, x):
        self.rf_p = self._lp(self.rf_p, np.mean(np.abs(x) ** 2))

    def envelope(self, x):
        p2 = np.abs(x) ** 2
        self.m2 = self._lp(self.m2, np.mean(p2))
        self.m4 = self._lp(self.m4, np.mean(p2 * p2))
        e = np.sqrt(p2)
        k = len(e) // 16
        ea = e[:k * 16].reshape(k, 16).mean(axis=1)     # envelope, averaged over 16 (bandwidth ~fs/32)
        self.mp_var = self._lp(self.mp_var, np.var(ea) / np.mean(ea) ** 2)

    def offset(self, f_corr, resid_hz, f_tune):
        self.nfr += 1
        if self.nfr > 8:                                                # skip filter settling
            self.resid = self._lp(self.resid, resid_hz, 0.01)            # ~0.7 s
        self.f_off = f_corr + (self.resid or 0.0)
        self.f_tune = f_tune

    def mpx(self, m):
        y, self.zi_bp = signal.lfilter(self.h_bp, 1, m, zi=self.zi_bp)
        self.bp_p = self._lp(self.bp_p, np.mean(y[::8] ** 2))     # in C: compute only every 8th output
        z, self.zi_lp = signal.lfilter(self.h_lp, 1, m, zi=self.zi_lp)
        self.peak_win.append(np.max(np.abs(z)))
        nwin = int(np.ceil(self.fs / len(m)))                       # ~1 s
        self.peak_win = self.peak_win[-nwin:]
        p = np.mean(z * z)
        self.p_mpx = self._lp(self.p_mpx, p)
        self.sec_acc[0] += p * len(m)
        self.sec_acc[1] += len(m)
        if self.sec_acc[1] >= self.fs:
            self.sec_pow = (self.sec_pow + [self.sec_acc[0] / self.sec_acc[1]])[-60:]
            self.sec_acc = [0.0, 0]

    def pilot(self, pll):
        self.pilot_lvl, self.pilot_lock, self.pilot_hz = pll.level, pll.locked, pll.freq_hz
        self.pilot_phase = float(np.angle(pll.c_lp))

    # --- derived ---
    @property
    def snr_ch(self):
        s = np.sqrt(max(2 * self.m2 ** 2 - self.m4, 0.0))
        return s / max(self.m2 - s, 1e-12 * self.m2)

    @property
    def cn_m2m4_db(self):
        return 10 * np.log10(self.snr_ch * self.bn / BREF)

    @property
    def cn_mpx_db(self):
        if self.bp_p is None:
            return -np.inf
        return 10 * np.log10(self.Kbp / (max(self.bp_p, 1e-30) * BREF))

    def report(self):
        n0c = 10 ** (-self.cn_mpx_db / 10) / BREF                     # N0/C
        snr_m = 0.5 / (n0c * self.Km)                                 # reference tone ±75 kHz
        snr_s = 0.5 / (n0c * (self.Km + self.Ks))
        noise_rel = (1 / self.snr_ch) / 2 * min(1.0, (self.fs / 32) / self.bn)
        mp = np.sqrt(max(self.mp_var - noise_rel, 0.0))
        bs412 = (10 * np.log10(np.mean(self.sec_pow) * DEV ** 2 / (19e3 ** 2 / 2)) if self.sec_pow else
                 10 * np.log10(self.p_mpx * DEV ** 2 / (19e3 ** 2 / 2)))
        return dict(
            rf_dbfs=round(10 * np.log10(self.rf_p / 32768 ** 2), 1),
            cn_m2m4_db=round(self.cn_m2m4_db, 1), cn_mpx_db=round(self.cn_mpx_db, 1),
            f_off_hz=round(self.f_off, 1),
            f_off_ppm=round(self.f_off / self.f_tune * 1e6, 2) if self.f_tune else None,
            dev_peak_khz=round(max(self.peak_win) * DEV / 1e3, 1),
            mpx_power_dbr=round(bs412, 2), mpx_power_s=len(self.sec_pow),
            pilot_khz=round(self.pilot_lvl * DEV / 1e3, 2), pilot_pct=round(self.pilot_lvl * 100, 1),
            pilot_lock=self.pilot_lock,
            snr_mono_est_db=round(10 * np.log10(snr_m), 1), snr_stereo_est_db=round(10 * np.log10(snr_s), 1),
            multipath_pct=round(100 * mp, 1))


# ---------------- for PC tests ----------------
def tone_fit(y, fs, f0):
    t = np.arange(len(y)) / fs
    A = np.stack([np.sin(2 * np.pi * f0 * t), np.cos(2 * np.pi * f0 * t), np.ones_like(t)], axis=1)
    c, *_ = np.linalg.lstsq(A, y, rcond=None)
    return A @ c, np.hypot(c[0], c[1])


def sinad(y, fs, f0, skip=0.3):
    """SINAD, dB: tone f0 against everything else in 20 Hz..15 kHz (after skipping skip s)."""
    y = y[int(skip * fs):]
    fit, amp = tone_fit(y, fs, f0)
    r = y - fit
    b = signal.firwin(255, [20, 15000], fs=fs, pass_zero=False)
    r = signal.filtfilt(b, 1, r)
    return 10 * np.log10((amp ** 2 / 2) / np.mean(r ** 2))


def tone_amp(y, fs, f0, skip=0.3):
    return tone_fit(y[int(skip * fs):], fs, f0)[1]
