"""Synthetic on-air signal + DPOS350P ADC model (one channel CH2, L interleaved lanes) and packing into w128 words.

Method: the recording is periodic with length N channel samples (grid step df = fs_in/N). Each signal is a set of spectral lines
on the df grid with the TRUE frequency f (above fs_in/2 too). For lane l the sample is taken at time n/fs_in + δ_l:
  x_l = Re( N * ifft( Σ a_i H(f_i) e^{j2π f_i δ_l} in bin f_i/df mod N ) ) — exact sampling with delay and aliasing.
Assumptions (🟡, to be checked on the device): analog 150 MHz LPF — Butterworth of order ORDER (default 2 — pessimistic
for aliasing); noise 1.2 codes rms white (measured with the 150 MHz LPF, input open); lane errors — constant.
"""
from dataclasses import dataclass
import numpy as np
from scipy import signal as ss

FS_CODE = 128.0                     # full-scale sine amplitude, codes


@dataclass
class Lanes:
    off: np.ndarray                 # offset, codes
    gain: np.ndarray                # relative gain (1 + e)
    skew: np.ndarray                # delay, s

    @staticmethod
    def make(L=4, seed=7, off_max=2.0, gain_max=0.015, skew_sigma=0.28e-9):
        r = np.random.default_rng(seed)
        sk = r.normal(0, skew_sigma, L)
        sk = (sk - sk.mean()) / np.std(sk) * skew_sigma      # exactly σ across lanes (the common delay does not matter)
        return Lanes(off=np.round(r.uniform(-off_max, off_max, L), 2), gain=1 + r.uniform(-gain_max, gain_max, L),
                     skew=sk)

    @staticmethod
    def ideal(L=4):
        return Lanes(np.zeros(L), np.ones(L), np.zeros(L))


def analog_h(f, fc=150e6, order=2):
    if order == 0:
        return np.ones_like(f, dtype=complex)
    b, a = ss.butter(order, 2 * np.pi * fc, analog=True)
    return ss.freqs(b, a, 2 * np.pi * np.abs(f))[1]


class Band:
    """Set of lines: true frequencies f (Hz, > 0) and complex amplitudes a (codes)."""

    def __init__(self, fs_in, N, seed=1):
        self.fs_in, self.N, self.df = fs_in, N, fs_in / N
        self.f, self.a, self.r = [], [], np.random.default_rng(seed)
        self.names = []

    def grid(self, f):
        return round(f / self.df) * self.df

    def tone(self, f, dbfs, name="tone"):
        self.f.append(np.array([self.grid(f)]))
        self.a.append(np.array([FS_CODE * 10 ** (dbfs / 20) + 0j]))
        self.names.append((name, self.grid(f), dbfs))

    def fm(self, fc, dbfs, dev=75e3, Nb=6144, name="FM", seed=None):
        """FM: MPX = mono (2 tones) + 19 kHz pilot (9 %) + 57 kHz subcarrier (RDS-like, 4 %); phase by FFT integration."""
        r = np.random.default_rng(seed if seed is not None else self.r.integers(1 << 30))
        fb = Nb * self.df
        t = np.arange(Nb) / fb
        q = lambda f0: round(f0 / self.df) * self.df
        mono = 0.45 * np.cos(2 * np.pi * q(1.0e3) * t + r.uniform(0, 6.3)) + 0.3 * np.cos(2 * np.pi * q(7.3e3) * t + 1)
        mpx = mono + 0.09 * np.cos(2 * np.pi * q(19e3) * t) + 0.04 * np.cos(2 * np.pi * q(57e3) * t) * np.sign(
            np.cos(2 * np.pi * q(1187.5) * t + r.uniform(0, 6.3)))
        mpx -= mpx.mean()
        M = np.fft.fft(mpx)
        fr = np.fft.fftfreq(Nb, 1 / fb)
        M[1:] /= 1j * 2 * np.pi * fr[1:]
        M[0] = 0
        psi = 2 * np.pi * dev * np.real(np.fft.ifft(M)) / np.max(np.abs(mpx))
        B = np.fft.fft(np.exp(1j * psi)) / Nb
        fcg = self.grid(fc)
        self.f.append(fcg + fr)
        self.a.append(FS_CODE * 10 ** (dbfs / 20) * B * np.exp(1j * r.uniform(0, 6.3)))
        self.names.append((name, fcg, dbfs))

    def block(self, fc, bw, dbfs, name="OFDM", seed=None):
        """Noise-like block of width bw (OFDM-like: equal lines, random phase), power dbfs relative to a full-scale sine."""
        r = np.random.default_rng(seed if seed is not None else self.r.integers(1 << 30))
        fcg = self.grid(fc)
        k = np.arange(-int(bw / 2 / self.df), int(bw / 2 / self.df) + 1)
        k = k[k != 0]
        p = FS_CODE ** 2 / 2 * 10 ** (dbfs / 10)
        amp = np.sqrt(2 * p / len(k))
        self.f.append(fcg + k * self.df)
        self.a.append(amp * np.exp(1j * r.uniform(0, 2 * np.pi, len(k))))
        self.names.append((name, fcg, dbfs))

    def sample(self, lanes: Lanes, order=2, noise_rms=1.2, seed=3, quantize=True):
        """Signed channel samples (code - 128), int64 of length N (or float without quantization/noise when quantize=False)."""
        L, N = len(lanes.off), self.N
        f = np.concatenate(self.f) if self.f else np.zeros(0)
        a = np.concatenate(self.a) if self.a else np.zeros(0, complex)
        a = a * analog_h(f, order=order)
        k = np.round(f / self.df).astype(np.int64) % N
        x = np.empty(N)
        for l in range(L):
            X = np.zeros(N, complex)
            np.add.at(X, k, a * np.exp(2j * np.pi * f * lanes.skew[l]))
            xl = np.real(np.fft.ifft(X) * N)
            x[l::L] = lanes.gain[l] * xl[l::L] + lanes.off[l]
        if not quantize:
            return x
        x = x + np.random.default_rng(seed).normal(0, noise_rms, N)
        return np.clip(np.floor(x + 128.5), 0, 255).astype(np.int64) - 128


def pack_w128(ch2, ch1=None, P=8):
    """w128 words (two-channel mode): bytes 0..7 — CH1, 8..15 — CH2, byte 0 — the earliest.
    Returns uint8 [nwords, 16] (byte b = w128[8b+7:8b]); P = 16 — one channel, all 16 bytes — CH2."""
    c2 = (ch2 + 128).astype(np.uint8).reshape(-1, P)
    if P == 16:
        return c2
    c1 = np.full_like(c2, 128) if ch1 is None else (ch1 + 128).astype(np.uint8).reshape(-1, 8)
    return np.concatenate([c1, c2], axis=1)


def unpack_w128(words, P=8):
    w = words.astype(np.int64) - 128
    return w[:, 8:16] if P == 8 else w
