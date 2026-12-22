"""Reference VHF FM receiver (fnirsi-fm, R1-B): int16 IQ from the FPGA DDC -> audio + RDS + measurements.

Built from blocks, as the C code will be (one DMA frame = FRAME samples, each block has its own state):
  B1 AFC mixer (NCO, fine tuning)                B2 channel FIR (+ optional CIC droop compensation)
  B3 AGC / envelope statistics (M2M4)           B4 frequency detector: arg(x[n]·x*[n-1]), atan by polynomial
  B5 AFC: DC component of MPX                   B6 19 kHz pilot PLL (block-wise: NCO per sample, loop once per 64)
  B7 stereo: (L-R) = MPX·2sin2φ                 B8 de-emphasis 50 µs (at fs, 1 pole) for M and S
  B9 resampling fs -> fs_audio (polyphase FIR)   B10 matrix, stereo blend by C/N, DC filter
  R1 RDS: shift by 57 kHz (3φ of the pilot or own NCO), FIR + decimation to ~19 kHz
  R2 RDS: matched filter of the biphase symbol, clock sync (early-late), phase (Costas),
     decision, differential decoding -> rds.RdsDecoder (syndromes, correction, group parsing)
  M  measurements: meas.py
The model is float64, but the algorithms are chosen for 16/32-bit integers and NEON (see cost_table()).
"""
import os
import sys
import numpy as np
from scipy import signal

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rds   # noqa: E402
import meas  # noqa: E402

FP = 19000.0
RDS_RATE = 1187.5
DEV = 75e3


# ---------------- B4: atan2 by polynomial ----------------
# atan(z), 0<=z<=1: Abramowitz–Stegun 4.4.47 (|error| <= 1e-5 rad)
_ATAN_C = (0.9998660, -0.3302995, 0.1801410, -0.0851330, 0.0208351)


def atan2_poly(y, x):
    ax, ay = np.abs(x), np.abs(y)
    mx = np.maximum(ax, ay)
    z = np.minimum(ax, ay) / np.where(mx == 0, 1, mx)
    z2 = z * z
    a = z * (_ATAN_C[0] + z2 * (_ATAN_C[1] + z2 * (_ATAN_C[2] + z2 * (_ATAN_C[3] + z2 * _ATAN_C[4]))))
    a = np.where(ay > ax, np.pi / 2 - a, a)
    a = np.where(x < 0, np.pi - a, a)
    return np.where(y < 0, -a, a)


def channel_taps(fs, ntaps=31, fc=None, cic_comp=0):
    """B2: channel FIR. fc — band edge (default min(110 kHz, 0.40 fs)); cic_comp — CIC order for
    compensation of the |sinc(f/fs)|^N droop inside the band (0 = none)."""
    fc = fc or min(110e3, 0.40 * fs)
    f = np.linspace(0, fs / 2, 257)
    g = np.where(f <= fc, 1.0, 0.0)
    if cic_comp:
        g = g / np.maximum(np.sinc(f / fs) ** cic_comp, 0.05)
    edge = f > fc
    g[edge] = 0
    h = signal.firwin2(ntaps, f, g, fs=fs, window=('kaiser', 5.0))
    return h / (np.sum(h) if not cic_comp else 1.0)


class PolyResampler:
    """B9: resampling fs_in -> fs_out for several channels (one time grid).
    LPF prototype at fs_in·P, nearest of P phases is chosen. For 300k->48k (step 25/4) the phases are exact."""

    def __init__(self, fs_in, fs_out, fpass=15e3, fstop=18.5e3, atten=60.0, P=128, nch=2):
        self.step = fs_in / fs_out
        self.P = P
        n, beta = signal.kaiserord(atten, (fstop - fpass) / (fs_in * P / 2))
        L = int(np.ceil(n / P))
        h = signal.firwin(L * P, (fpass + fstop) / 2, fs=fs_in * P, window=('kaiser', beta)) * P
        self.L = L
        # phase p, tap j: h[p + j*P]; stored in reverse order for the window x[n-L+1..n]
        hp = np.pad(h, (0, P))
        self.H = np.stack([hp[p::P][:L][::-1] for p in range(P + 1)])   # phase P = phase 0 shifted by 1
        self.buf = np.zeros((nch, L + 1))
        self.t = float(L)
        self.delay = L / 2                        # delay, input samples

    def process(self, x):                         # x: (nch, n)
        buf = np.concatenate([self.buf, x], axis=1)
        last = buf.shape[1] - 2
        k = np.arange(int(np.floor((last - self.t) / self.step)) + 1) if last >= self.t else np.arange(0)
        tk = self.t + k * self.step
        n = np.floor(tk).astype(int)
        p = np.round((tk - n) * self.P).astype(int)
        win = np.lib.stride_tricks.sliding_window_view(buf, self.L, axis=1)   # (nch, len-L+1, L)
        y = np.einsum('ckl,kl->ck', win[:, n - self.L + 1, :], self.H[p]) if len(k) else np.zeros((len(x), 0))
        tnext = self.t + len(k) * self.step
        keep = self.L + 1
        drop = buf.shape[1] - keep
        self.buf = buf[:, drop:]
        self.t = tnext - drop
        return y


class PilotPLL:
    """B6: block-wise PLL. NCO θ on every sample (in C: 32-bit phase accumulator + sin/cos table),
    phase detector and loop filter — once per nb samples: z = Σ mpx·e^{-jθ}, e = arg z.
    When locked θ = φ - π/2, where pilot = 0.09·sin φ."""

    def __init__(self, fs, nb=64, fn=10.0, zeta=0.707, lock_on=0.02, lock_off=0.012):
        self.fs, self.nb = fs, nb
        T = nb / fs
        wn = 2 * np.pi * fn
        self.kp, self.ki = 2 * zeta * wn * T, (wn * T) ** 2
        self.W0 = 2 * np.pi * FP / fs * nb
        self.W = self.W0
        self.th = 0.0
        self.c_lp = 0j
        self.a_lp = 0.0
        self.alpha = T / 0.05
        self.locked = False
        self.lock_on, self.lock_off = lock_on, lock_off
        self.n = np.arange(nb)
        self.wmax = 2 * np.pi * 30.0 * T          # loop frequency limit ±30 Hz

    def process(self, mpx):                       # length is a multiple of nb
        nblk = len(mpx) // self.nb
        th_out = np.empty(len(mpx))
        for b in range(nblk):
            th = self.th + self.W / self.nb * self.n
            seg = mpx[b * self.nb:(b + 1) * self.nb]
            z = np.dot(seg, np.exp(-1j * th)) * (2 / self.nb)    # complex pilot amplitude (MPX units)
            th_out[b * self.nb:(b + 1) * self.nb] = th
            self.c_lp += self.alpha * (z - self.c_lp)
            self.a_lp += self.alpha * (abs(z) - self.a_lp)
            # linear PD Im(z)/|z|mean: unlike arg(z) it gives no constant error from the L-R sidebands (37/39 kHz)
            e = float(np.clip(z.imag / max(self.a_lp, 0.005), -1.5, 1.5))
            self.th = (self.th + self.W + self.kp * e) % (2 * np.pi)
            self.W = np.clip(self.W + self.ki * e, self.W0 - self.wmax, self.W0 + self.wmax)
        lvl = abs(self.c_lp)
        coh = lvl / max(self.a_lp, 1e-12)
        if not self.locked and lvl > self.lock_on and coh > 0.8 and abs(np.angle(self.c_lp)) < 0.3:
            self.locked = True
        elif self.locked and (lvl < self.lock_off or coh < 0.5):
            self.locked = False
        return th_out

    @property
    def level(self):           # pilot peak value, MPX units (×75 kHz = deviation)
        return abs(self.c_lp)

    @property
    def freq_hz(self):
        return self.W / self.nb * self.fs / (2 * np.pi)


class RdsDemod:
    """R2: matched filter -> clock (early-late on |y|²) -> phase (Costas on decisions) -> bits."""

    def __init__(self, fs_r, decoder, kt=0.08, kc=(0.05, 0.002)):
        import gen
        self.fs_r = fs_r
        self.sps = fs_r / RDS_RATE
        self.mf = gen.rds_biphase_pulse(fs_r, span_bits=3.0)[::-1].copy()
        self.mf /= np.sum(self.mf ** 2)
        self.zi = np.zeros(len(self.mf) - 1, complex)
        self.buf = np.zeros(0, complex)
        self.t = float(len(self.mf))             # time of the next symbol (index in buf)
        self.kt, self.kc = kt, kc
        self.ph, self.fr = 0.0, 0.0
        self.p_lp = None
        self.prev_bit = 0
        self.dec = decoder
        self.nsym = 0
        self.acq = []
        self.re_lp = self.im_lp = 1e-30
        self.log = None                            # list of bits for re-parsing (PC only)

    def _interp(self, t):
        i = np.floor(t).astype(int)
        f = t - i
        return self.buf[i] * (1 - f) + self.buf[i + 1] * f

    def process(self, z):
        y, self.zi = signal.lfilter(self.mf, 1, z, zi=self.zi)
        self.buf = np.concatenate([self.buf, y])
        d = self.sps / 4
        bits = []
        while self.t + d + 2 < len(self.buf):
            yk = self._interp(self.t)
            e_, l_ = self._interp(self.t + d), self._interp(self.t - d)
            p = abs(yk) ** 2
            self.p_lp = p if self.p_lp is None else self.p_lp + 0.02 * (p - self.p_lp)
            et = (abs(e_) ** 2 - abs(l_) ** 2) / max(self.p_lp, 1e-30)
            self.t += self.sps + self.kt * self.sps * et / 4
            # phase
            if self.nsym < 24:                     # initial estimate from the square (BPSK)
                self.acq.append(yk * yk)
                self.ph = 0.5 * np.angle(np.sum(self.acq))
            r = yk * np.exp(-1j * self.ph)
            s = 1.0 if r.real >= 0 else -1.0
            ec = r.imag * s / np.sqrt(max(self.p_lp, 1e-30))
            if self.nsym >= 24:
                self.fr += self.kc[1] * ec
                self.ph += self.kc[0] * ec + self.fr
            self.re_lp += 0.01 * (r.real ** 2 - self.re_lp)
            self.im_lp += 0.01 * (r.imag ** 2 - self.im_lp)
            b = 1 if s > 0 else 0
            bits.append(b ^ self.prev_bit)          # differential decoding
            self.prev_bit = b
            self.nsym += 1
        cut = int(self.t - self.sps) - 2       # tail for t-d interpolation
        if cut > 0:
            self.buf = self.buf[cut:]
            self.t -= cut
        self.dec.push_bits(bits)
        if self.log is not None:
            self.log.extend(bits)
        return len(bits)


class FmRx:
    """Receiver. process(iq) takes int16 (N,2) or a complex array in int16 scale."""

    FRAME = 2048

    def __init__(self, fs=300e3, fs_audio=48e3, out='mono', f_tune=98.3e6, f_if=0.0, chan_taps=31,
                 cic_comp=0, blend=(15.0, 25.0), deemph_tau=50e-6, pll_fn=10.0, rds_max_burst=2,
                 afc=True, stereo_mode='auto'):
        assert 200e3 <= fs <= 500e3
        self.fs, self.fs_audio, self.out, self.f_tune = fs, fs_audio, out, f_tune
        self.pend = np.zeros(0, complex)
        # B1 AFC
        self.f_corr = f_if
        self.afc = afc
        self.k_afc = 0.003 if afc == True else float(afc)   # noqa: E712
        self.mix_ph = 0.0
        self.dc_acc, self.dc_n = 0.0, 0
        # B2
        self.h_ch = channel_taps(fs, chan_taps, cic_comp=cic_comp)
        self.zi_ch = np.zeros(len(self.h_ch) - 1, complex)
        # B4
        self.x_prev = 1 + 0j
        self.kd = fs / (2 * np.pi * DEV)               # rad/sample -> MPX units
        # detector on the phase difference over 1 sample = frequency averaged over 1/fs -> sinc(f/fs) droop;
        # for L-R (38 kHz) this is -2.6 % at 300k -> separation ~33 dB; compensated with a constant gain
        self.g_s = 1 / np.sinc(38e3 / fs)
        # B6
        self.pll = PilotPLL(fs, fn=pll_fn)
        self.th_free = 0.0
        # B8
        a = 1 - np.exp(-1 / (fs * deemph_tau))
        self.de_b, self.de_a = [a], [1, a - 1]
        self.zi_de = np.zeros((2, 1))
        # B9
        self.rs = PolyResampler(fs, fs_audio, nch=2)
        # B10
        self.blend_lohi = blend
        self.stereo_mode = stereo_mode
        self.b = 0.0
        self.dc = np.zeros(2)
        self.dc_y = np.zeros(2)
        # R1
        self.D = max(1, int(fs // 19000))
        self.fs_r = fs / self.D
        self.h_r = signal.firwin(int(fs / 1000) | 1, 3000, fs=fs, window=('kaiser', 7.0))
        self.zi_r = np.zeros(len(self.h_r) - 1, complex)
        self.r_phase = 0
        self.rds = rds.RdsDecoder(max_burst=rds_max_burst)
        self.rdsd = RdsDemod(self.fs_r, self.rds)
        self.rds_ref_locked = None
        # M
        self.m = meas.RxMeas(fs, self.h_ch, deemph_tau)
        self.n_in = 0

    # ------------------------------------------------------------
    def process(self, iq):
        iq = np.asarray(iq)
        if iq.ndim == 2:
            iq = iq[:, 0].astype(float) + 1j * iq[:, 1].astype(float)
        self.pend = np.concatenate([self.pend, iq.astype(complex)])
        nf = len(self.pend) // self.FRAME
        outs = []
        for k in range(nf):
            outs.append(self._frame(self.pend[k * self.FRAME:(k + 1) * self.FRAME]))
        self.pend = self.pend[nf * self.FRAME:]
        if not outs:
            return np.zeros((2, 0)) if self.out == 'stereo' else np.zeros(0)
        y = np.concatenate(outs, axis=1)
        return y if self.out == 'stereo' else y[0]

    def _frame(self, x):
        fs, n = self.fs, len(x)
        self.n_in += n
        self.m.rf(x)
        # B1: AFC mixer
        ph = self.mix_ph + 2 * np.pi * self.f_corr / fs * np.arange(n)
        x = x * np.exp(-1j * ph)
        self.mix_ph = (ph[-1] + 2 * np.pi * self.f_corr / fs) % (2 * np.pi)
        # B2: channel
        x, self.zi_ch = signal.lfilter(self.h_ch, 1, x, zi=self.zi_ch)
        # B3: envelope (AGC, M2M4, multipath)
        self.m.envelope(x)
        # B4: detector
        xp = np.concatenate([[self.x_prev], x[:-1]])
        self.x_prev = x[-1]
        d = x * np.conj(xp)
        mpx = atan2_poly(d.imag, d.real) * self.kd
        # B5: AFC
        dc = np.mean(mpx)
        self.m.offset(self.f_corr, dc * DEV, self.f_tune)
        if self.afc and self.m.nfr > 3 and self.m.cn_m2m4_db > 6:   # without a carrier AFC is left alone
            # a frame (7 ms) is shorter than the audio LF period -> a single frame is off by ±1 kHz; therefore
            # acquisition on the smoothed mean (~0.05 s), then a slow loop (~2 s)
            self.dc_acc += dc
            self.dc_n += 1
            if self.dc_n == 8:                               # mean over 8 frames (~55 ms)
                m8 = self.dc_acc / 8 * DEV
                self.dc_acc, self.dc_n = 0.0, 0
                if abs(m8) > 1000:                           # acquisition: NCO jumps by the whole estimate
                    self.f_corr += m8
                    self.m.resid = None
            self.f_corr += self.k_afc * dc * DEV             # tracking: slow loop
        self.m.mpx(mpx)
        # B6: pilot
        th = self.pll.process(mpx)
        phi = th + np.pi / 2                        # pilot phase (pilot = sin φ)
        # R1: RDS
        if self.pll.locked:
            psi = 3 * phi
        else:
            psi = self.th_free + 2 * np.pi * 3 * FP / fs * np.arange(n)
        self.th_free = (self.th_free + 2 * np.pi * 3 * FP / fs * n) % (2 * np.pi)
        if self.rds_ref_locked is not None and self.rds_ref_locked != self.pll.locked:
            self.rdsd.nsym = 0; self.rdsd.acq = []    # the reference phase changed -> new phase estimate
        self.rds_ref_locked = self.pll.locked
        r = mpx * np.exp(-1j * psi)
        r, self.zi_r = signal.lfilter(self.h_r, 1, r, zi=self.zi_r)
        sel = r[(self.D - self.r_phase) % self.D::self.D]
        self.r_phase = (self.r_phase + n) % self.D
        self.rdsd.process(sel)
        # B7: stereo (L-R)
        s = mpx * (2 * self.g_s) * np.sin(2 * phi)
        # B8: de-emphasis
        ms = np.stack([mpx, s])
        ms, self.zi_de = signal.lfilter(self.de_b, self.de_a, ms, axis=1, zi=self.zi_de)
        # B9
        ya = self.rs.process(ms)
        # B10: blend by C/N and matrix
        cn = self.m.cn_mpx_db
        lo, hi = self.blend_lohi
        if self.stereo_mode == 'mono':
            bt = 0.0
        elif self.stereo_mode == 'force':
            bt = 1.0
        else:
            bt = float(np.clip((cn - lo) / (hi - lo), 0, 1)) if self.pll.locked else 0.0
        self.b += 0.1 * (bt - self.b) if bt > self.b else (bt - self.b)    # down fast, up smoothly
        M, S = ya[0], ya[1] * self.b
        if self.out == 'mono':
            y = np.stack([M, M])
        elif self.out == 'L':
            y = np.stack([M + S, M + S])
        elif self.out == 'R':
            y = np.stack([M - S, M - S])
        else:
            y = np.stack([M + S, M - S])
        # audio DC filter (1 pole, ~8 Hz)
        out = np.empty_like(y)
        for c in range(2):
            v, (self.dc[c], self.dc_y[c]) = _dcblock(y[c], self.dc[c], self.dc_y[c])
            out[c] = v
        self.m.pilot(self.pll)
        return out

    # ------------------------------------------------------------
    def status(self):
        st = self.m.report()
        raw, unc = self.rds.bler
        st.update(carrier=bool(self.m.cn_m2m4_db > 6), stereo=self.pll.locked, blend=round(self.b, 2), pilot_hz=round(self.pll.freq_hz, 2),
                  rds_sync=self.rds.synced, rds_bler_raw=raw, rds_bler=unc,
                  pi=None if self.rds.pi is None else '%04X' % self.rds.pi, ps=self.rds.ps, pty=self.rds.pty,
                  tp=self.rds.tp, ta=self.rds.ta, rt=self.rds.rt, ct=self.rds.ct, af=sorted(self.rds.af),
                  rtplus=dict(self.rds.rtplus), groups=dict(self.rds.groups_seen),
                  # 57 kHz phase relative to the 3rd pilot harmonic (sin 3φ = 0°), modulo 180° (BPSK)
                  rds_phase_deg=round((float(np.rad2deg(self.rdsd.ph)) + 90) % 180, 1),
                  rds_snr_db=round(10 * np.log10(self.rdsd.re_lp / self.rdsd.im_lp), 1))
        return st


def _dcblock(x, x1, y1, a=0.999):
    y, _ = signal.lfilter([1, -1], [1, -a], x, zi=[-x1 + a * y1])
    return y, (x[-1], y[-1])


def receive(iq, fs, chunk=65536, **kw):
    """Convenience wrapper: whole array -> (audio, receiver)."""
    rx = FmRx(fs=fs, **kw)
    ys = [rx.process(iq[i:i + chunk]) for i in range(0, len(iq), chunk)]
    return np.concatenate(ys, axis=-1), rx


# ---------------- CPU load estimate ----------------
def cost_table(fs=300e3, fs_audio=48e3, stereo=False, rx=None):
    """Operations/s per block (MAC = 1 op). Returns a list (block, op/s, type, note)."""
    rx = rx or FmRx(fs=fs, fs_audio=fs_audio)
    nch = len(rx.h_ch)
    nr = len(rx.h_r)
    nmf = len(rx.rdsd.mf)
    L = rx.rs.L
    fsr = rx.fs_r
    k = 2 if stereo else 1
    rows = [
        ('B1 AFC mixer (NCO + complex multiply)', 6 * fs, 'int16 NEON', 'sin/cos table 1–4 KB'),
        ('B2 channel FIR %d taps (symmetric, complex)' % nch, (nch + 1) * fs, 'int16 NEON', 'pre-addition of symmetric taps'),
        ('B3 AGC/M2M4/envelope', 6 * fs, 'int32 NEON', '|x|², |x|⁴, sum per frame'),
        ('B4 detector arg(x·x*[n-1]), atan polynomial', 25 * fs, 'int32/NEON', 'division: reciprocal VRECPE + 1 Newton step'),
        ('B5 AFC + MPX power/peak (FIR 15)', 18 * fs, 'int16 NEON', ''),
        ('M  MPX noise 65–85 kHz (band-pass FIR 63, every 8th)', 63 / 8 * fs, 'int16', 'for C/N and blending'),
        ('B6 pilot PLL (NCO + 2 MAC/sample)', 6 * fs + 40 * fs / 64, 'int32', 'atan once per 64 samples'),
        ('B7 stereo demodulator', 3 * fs * (k > 1), 'int16', 'only for stereo/measurements'),
        ('B8 de-emphasis 50 µs', 2 * k * fs, 'int32', '1 pole'),
        ('B9 resampling ->%g kHz, %d taps/output' % (fs_audio / 1e3, L), L * fs_audio * k, 'int16 NEON', 'option: half-band ÷2 + a smaller FIR'),
        ('B10 matrix, blend, DC, volume', 8 * fs_audio, 'int32', ''),
        ('R1 RDS shift by 57 kHz', 4 * fs, 'int16 NEON', ''),
        ('R1 RDS FIR %d taps ÷%d (only needed outputs)' % (nr, rx.D), 2 * nr * fsr, 'int16 NEON', ''),
        ('R2 RDS matched filter %d taps + clock/phase/bits' % nmf, 2 * nmf * fsr + 300 * RDS_RATE, 'int32', ''),
        ('R3 syndromes/groups', 60 * RDS_RATE, 'int', 'table of 51–367 entries'),
    ]
    return rows


if __name__ == '__main__':
    import gen
    iq, info = gen.make_iq(dur=4.0, cn_db=25, f_off=3000)
    a, rx = receive(iq, 300e3)
    for k_, v in rx.status().items():
        print(k_, v)
