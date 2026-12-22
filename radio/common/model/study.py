"""Study R1-A: comparison of DDC variants. Writes results.json and figures to this folder, tables — to stdout (markdown).
Run: python3 -I radio/common/model/study.py [--fast]
"""
import json
import os
import sys

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
os.environ.setdefault("OMP_NUM_THREADS", "4")
import numpy as np  # noqa: E402
import matplotlib  # noqa: E402
matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402
import ddc  # noqa: E402
import rfsig  # noqa: E402
import analysis as an  # noqa: E402

FAST = "--fast" in sys.argv
N = 786432                      # channel samples in the recording period (3*2^18): divisible by 8*48 and 8*8
RES = {}


def md(rows, head):
    print("| " + " | ".join(head) + " |")
    print("|" + "---|" * len(head))
    for r in rows:
        print("| " + " | ".join(str(x) for x in r) + " |")
    print()


# ------------------------------------------------------------------ 1. rejection analysis
def part_alias():
    print("## 1. Alias rejection in a narrow channel (analysis, worst over the band and sources)\n")
    rows = []
    for fs in (800, 873.6, 1000):
        fs_in = fs / 2 * 1e6
        F = fs_in / 8
        for mode, B, R2 in (("FM", 100e3, 48), ("DAB", 768e3, 8), ("DAB", 768e3, 12)):
            for N1 in (2, 3):
                for N2 in (3, 4):
                    r, src = an.alias_rej(an.chain_R(fs_in, 8, N1, R2, N2), fs_in, F / R2, B)
                    r1, _ = an.alias_rej(lambda f: an.hcic(f, fs_in, 8, N1), fs_in, F, B)
                    rows.append([fs, mode, R2, f"{F / R2 / 1e6:.3f}", N1, N2, f"{r1:.0f}", f"{r:.1f}", f"{src / 1e6:+.3f}"])
    md(rows, ["fs", "mode", "R2", "Fo, MS/s", "N1", "N2", "stage 1, dB", "whole chain, dB", "source, MHz from target"])
    RES["alias_R"] = rows
    fs_in = 436.8e6
    F = fs_in / 8
    hb = an.hb_cascade(0.30)
    rowsA = []
    for name, N1, H1 in (("CIC3", 3, None), ("CIC4", 4, None), ("CIC5", 5, None), ("HB×3 (window 0.30F)", 0, an.hb_response(hb, F))):
        dfm = an.dmax_A(fs_in, 8, N1, 48, 4, 100e3, 60, H1)
        ddab = an.dmax_A(fs_in, 8, N1, 8, 4, 768e3, 50, H1)
        rowsA.append([name, f"±{dfm:.3f}", f"{2 * dfm * 100:.0f} %", f"±{ddab:.3f}", f"{2 * ddab * 100:.0f} %"])
    print("Variant A (coarse shift m·F): allowed target offset from the centre |d|/F\n")
    md(rowsA, ["stage /8", "FM ≥60 dB: |d|/F", "share of frequencies", "DAB ≥50 dB: |d|/F", "share of frequencies"])
    RES["alias_A"] = rowsA
    RES["hb"] = [dict(rate=s["rate"], taps=s["taps"], nonzero=s["nonzero"], adders=s["adders"]) for s in hb]
    print("half-band cascade (instead of CIC1 in A, window 0.30F, 70 dB, coeff. 16 bits, CSD):",
          [(f"at {s['rate']}F", s["taps"], "taps", s["adders"], "adders/output") for s in hb], "\n")
    # figure
    xs = np.arange(0, 0.5, 0.01)
    plt.figure(figsize=(7, 4))
    for name, N1, H1 in (("A: CIC4", 4, None), ("A: CIC5", 5, None), ("A: HB×3", 0, an.hb_response(hb, F))):
        y = [-an.alias_rej(an.chain_A(fs_in, 8, N1, 48, 4, x * F, H1), fs_in, F / 48, 100e3, d=x * F)[0] for x in xs]
        plt.plot(xs, y, label=name)
    yr = -an.alias_rej(an.chain_R(fs_in, 8, 2, 48, 4), fs_in, F / 48, 100e3)[0]
    plt.axhline(yr, color="k", ls="--", label=f"R: NCO on every sample, CIC1 N=2 + CIC2 N=4 ({yr:.0f} dB, any d)")
    plt.axhline(60, color="r", lw=0.8)
    plt.xlabel("target offset from the coarse shift centre |d|/F")
    plt.ylabel("worst alias rejection in ±100 kHz, dB")
    plt.ylim(0, 130)
    plt.grid(alpha=0.3)
    plt.legend(fontsize=8)
    plt.title("FM, fs = 873.6 MS/s (channel 436.8), R2 = 48")
    plt.tight_layout()
    plt.savefig(os.path.join(HERE, "fig_alias_vs_d.png"), dpi=90)
    plt.close()


# ------------------------------------------------------------------ 2. frequency coverage
def part_cover():
    print("## 2. Frequency coverage (CH2, 4 lanes, fs 800–1000 step 0.5; interferers — freqplan.STRONG)\n")
    fsl = np.arange(800, 1000.01, 0.5 if not FAST else 2.0)
    da4 = an.dmax_A(436.8e6, 8, 4, 48, 4, 100e3, 60)
    da5 = an.dmax_A(436.8e6, 8, 5, 48, 4, 100e3, 60)
    dd4 = an.dmax_A(436.8e6, 8, 4, 8, 4, 768e3, 50)
    dd5 = an.dmax_A(436.8e6, 8, 5, 8, 4, 768e3, 50)
    out = {}
    fm_grid = np.round(np.arange(87.5, 108.01, 0.1), 1)
    for name, targets, hbw, (d4, d5) in (("FM", {f"{f:.1f}": f for f in fm_grid}, 0.1, (da4, da5)),
                                         ("DAB", an.DAB_ALL, 0.77, (dd4, dd5))):
        nR, nA4, nA5, per = [], [], [], {}
        for k, fc in targets.items():
            ok = an.clean_fs(fc, hbw, fsl)
            dd = np.abs(an.d_over_F(fc, ok)) if len(ok) else np.zeros(0)
            nR.append(len(ok))
            nA4.append(int(np.sum(dd <= d4)))
            nA5.append(int(np.sum(dd <= d5)))
            per[k] = dict(R=len(ok), A4=nA4[-1], A5=nA5[-1], fs_R=[float(x) for x in ok[:400]])
        out[name] = per
        z = lambda a: sum(1 for x in a if x == 0)
        print(f"{name}: targets {len(targets)}; without a single clean fs — R: {z(nR)}, A/CIC4: {z(nA4)}, A/CIC5: {z(nA5)}; "
              f"median of clean fs — R: {np.median(nR):.0f}, A/CIC4: {np.median(nA4):.0f}, A/CIC5: {np.median(nA5):.0f} "
              f"(of {len(fsl)})")
        if name == "DAB":
            md([[k, v["R"], v["A4"], v["A5"]] for k, v in per.items()], ["block", "R", "A CIC4", "A CIC5"])
    # one fs for the whole FM band
    cnt = {}
    for fc in fm_grid:
        for x in out["FM"][f"{fc:.1f}"]["fs_R"]:
            cnt[x] = cnt.get(x, 0) + 1
    best = sorted(cnt.items(), key=lambda t: -t[1])[:8]
    print("\nFM: fs clean for the largest number of frequencies of the 0.1 MHz grid (R):", [(f, c) for f, c in best], "of", len(fm_grid))
    loc = [f for f in fsl if all(f in out["FM"][f"{s:.1f}"]["fs_R"] for s in freqplan_fm())]
    print("FM: fs clean for all 7 local stations at once (R):", f"{len(loc)} values", loc[:20], "\n")
    RES["cover"] = {n: {k: {kk: vv for kk, vv in v.items() if kk != "fs_R"} for k, v in d.items()} for n, d in out.items()}
    RES["cover_fm_best_fs"] = best
    RES["cover_fm_all_local"] = [float(x) for x in loc]
    return out


def freqplan_fm():
    return an.freqplan.FM


# ------------------------------------------------------------------ 3. bit-exact model
def band(fs_in, extra=()):
    b = rfsig.Band(fs_in, N, seed=11)
    for f, lv in zip(an.freqplan.FM, (-30, -33, -25, -30, -33, -25, -30)):
        b.fm(f * 1e6, lv, name=f"FM {f}")
    for k, f in an.freqplan.DAB.items():
        b.block(f * 1e6, 1.536e6, -30, name=f"DAB {k}")
    for f in an.freqplan.DVBT:
        b.block(f * 1e6, 7.61e6, -15, name=f"DVB-T {f}")
    for e in extra:
        e(b)
    return b


def snr_band(y, ref, Fo, B):
    """SNR in the band ±B (the output is periodic): ref — reference; the complex gain is fitted by least squares."""
    Y, R = np.fft.fft(y), np.fft.fft(ref)
    m = np.abs(np.fft.fftfreq(len(y), 1 / Fo)) <= B
    g = np.vdot(Y[m], R[m]) / np.vdot(Y[m], Y[m])
    e = g * Y[m] - R[m]
    return 10 * np.log10(np.sum(np.abs(R[m]) ** 2) / np.sum(np.abs(e) ** 2))


def steady(fn, x, c, nper):
    """Run over two recording periods, the second period is the steady state (CIC from zero state)."""
    y = fn(np.concatenate([x, x]).reshape(-1, c.P), c)
    return y[nper:]


def part_sim():
    print("## 3. Bit-exact model on a synthetic on-air signal\n")
    lanes = rfsig.Lanes.make()
    print("CH2 lane errors (model): offset", lanes.off, "codes; gain", np.round((lanes.gain - 1) * 100, 2),
          "%; delay", np.round(lanes.skew * 1e12), "ps\n")
    RES["lanes"] = dict(off=lanes.off.tolist(), gain=lanes.gain.tolist(), skew_ps=(lanes.skew * 1e12).tolist())
    rows, extra_rows = [], []
    scen = [("FM", 873.6, None, 100e3, 48, -50.0), ("DAB", 848.0, 190.640, 768e3, 8, -30.0)]
    for mode, fs, fc_mhz, B, R2, lvl in scen:
        fs_in = fs / 2 * 1e6
        df = fs_in / N
        if fc_mhz is None:                                  # FM: the first clean target from the list
            cands = [f for f in np.round(np.arange(87.6, 107.95, 0.1), 1)
                     if min(abs(f - s) for s in an.freqplan.FM) > 0.45 and len(an.clean_fs(f, 0.1, [fs]))]
            fc_mhz = min(cands, key=lambda f: abs(f - 100.0))
            print(f"FM: clean targets at fs = {fs}: {len(cands)} of the 0.1 MHz grid; taking {fc_mhz}")
        fc = round(fc_mhz * 1e6 / df / 3) * 3 * df          # bin is a multiple of 3 -> ftw exactly on the grid
        F = fs_in / 8
        Fo = F / R2
        if mode == "FM":                                    # target — the same FM (seed 4242) in the full on-air signal and separately
            bfull = band(fs_in, extra=[lambda b: b.fm(fc + 1.1e6, -20, name="FM +1.1 MHz (CIC2 alias)")])
            bfull.fm(fc, lvl, name="TARGET", seed=4242)
            btgt = rfsig.Band(fs_in, N)
            btgt.fm(fc, lvl, name="TARGET", seed=4242)
        else:                                               # target — block 7B from the same on-air signal
            bfull = band(fs_in)
            btgt = band_only_target(fs_in, "DAB 7B")
        x_full = bfull.sample(lanes)
        x_nolane = bfull.sample(rfsig.Lanes.ideal())
        x_noise = btgt.sample(lanes)                        # only target + noise + lane errors
        x_ref = btgt.sample(rfsig.Lanes.ideal(), quantize=False)
        clip = np.mean((x_full == -128) | (x_full == 127))
        print(f"### {mode}: fs = {fs} MS/s (channel {fs_in / 1e6} MHz, F = {F / 1e6:.3f}, Fo = {Fo / 1e6:.4f} MS/s), "
              f"target {fc / 1e6:.4f} MHz, {lvl} dBFS; rms input {np.std(x_full):.1f} codes, overload {clip * 100:.3f} %\n")
        nper = N // (8 * R2)
        d = (fc - round(fc / F) * F)
        m = int(round(fc / F)) % 8
        variants = []
        S_fm = 20 if mode == "FM" else 9
        for name, mk in (
            ("R: N1=2, LO 9 bits (MULT9)", lambda: ddc.CfgR(ftw=ddc.ftw_of(fc, fs_in), N1=2, R2=R2, S=S_fm)),
            ("R: N1=3, LO 9 bits", lambda: ddc.CfgR(ftw=ddc.ftw_of(fc, fs_in), N1=3, D2=11, R2=R2, S=S_fm)),
            ("R: N1=2, D1=4 floor + BIAS1", lambda: ddc.CfgR(ftw=ddc.ftw_of(fc, fs_in), D1=4, D2=4, R2=R2, S=S_fm)),
            ("R: N1=2, LO 12 bits (MULT18)", lambda: ddc.CfgR(ftw=ddc.ftw_of(fc, fs_in), N1=2, amp=2047, D2=11, R2=R2, S=S_fm)),
            ("R: N1=2, no phase rounding", lambda: ddc.CfgR(ftw=ddc.ftw_of(fc, fs_in), N1=2, R2=R2, S=S_fm, phi0=0)),
        ):
            c = mk()
            variants.append((name, c, ddc.run_R, ddc.run_R_float, c.gain()))
        for N1 in (4, 5):
            c = ddc.CfgA(m=m, ftw2=int(round(d / F * 2 ** 32)) % 2 ** 32, N1=N1, D2=11 + 3 * (N1 - 4), R2=R2,
                         S=22 if mode == "FM" else 11)
            variants.append((f"A: m={m}, d/F={d / F:+.3f}, CIC{N1}", c, ddc.run_A, ddc.run_A_float, ddc.gain_A(c)))
        for name, c, fx, fl, G in variants:
            y = steady(fx, x_full, c, nper)
            yfl = steady(fl, x_full.astype(float), c, nper)
            ref = steady(fl, x_ref, c, nper)
            s_tot = snr_band(y, ref, Fo, B)
            s_impl = snr_band(y, yfl, Fo, B)
            s_nl = snr_band(steady(fx, x_nolane, c, nper), ref, Fo, B)
            s_floor = snr_band(steady(fx, x_noise, c, nper), ref, Fo, B)
            rmsn = np.std(steady(fx, x_noise, c, nper) - G * ref)
            rows.append([mode, name, f"{s_tot:.1f}", f"{s_nl:.1f}", f"{s_floor:.1f}", f"{s_impl:.1f}",
                         f"{rmsn:.1f}", int(np.max(np.abs(np.r_[y.real, y.imag])))])
            if name.startswith("R: N1=2, LO 9") and mode == "FM":
                spec_plot(y, Fo, fc, mode)
    md(rows, ["mode", "variant", "in-channel SNR, dB", "without lane errors", "target+noise only", "implementation (fixed vs float)",
              "output noise, LSB (rms)", "max |output|"])
    RES["sim"] = rows


def band_only_target(fs_in, name):
    """DAB target of exactly the same realisation as in band(): repeat band() and keep only the needed block."""
    b = band(fs_in)
    i = [n[0] for n in b.names].index(name)
    t = rfsig.Band(fs_in, N)
    t.f, t.a, t.names = [b.f[i]], [b.a[i]], [b.names[i]]
    return t


def spec_plot(y, Fo, fc, mode):
    w = np.hanning(len(y))
    S = np.fft.fftshift(20 * np.log10(np.abs(np.fft.fft(y * w)) / np.sum(w) + 1e-9))
    f = np.fft.fftshift(np.fft.fftfreq(len(y), 1 / Fo)) / 1e3
    plt.figure(figsize=(7, 3.5))
    plt.plot(f, S, lw=0.6)
    plt.xlabel("kHz from target")
    plt.ylabel("dB (output units)")
    plt.title(f"{mode}: output R (bit-exact), target {fc / 1e6:.3f} MHz")
    plt.grid(alpha=0.3)
    plt.tight_layout()
    plt.savefig(os.path.join(HERE, f"fig_out_{mode.lower()}.png"), dpi=90)
    plt.close()


# ------------------------------------------------------------------ 4. output ENOB and check of the analysis with a tone
def part_enob():
    print("## 4. In-channel dynamic range (R, N1=2): tone −1 dBFS at the target + noise 1.2 codes, lane errors\n")
    rows = []
    for mode, fs, fcm, B, R2, S in (("FM", 873.6, 100.0, 100e3, 48, 20), ("DAB", 848.0, 190.64, 768e3, 8, 9)):
        fs_in = fs / 2 * 1e6
        df = fs_in / N
        fc = round(fcm * 1e6 / df / 3) * 3 * df
        Fo = fs_in / 8 / R2
        b = rfsig.Band(fs_in, N)
        b.tone(fc + 20e3, -1)
        c = ddc.CfgR(ftw=ddc.ftw_of(fc, fs_in), R2=R2, S=S)
        nper = N // (8 * R2)
        y = steady(ddc.run_R, b.sample(rfsig.Lanes.make(), order=0), c, nper)
        ref = steady(ddc.run_R_float, b.sample(rfsig.Lanes.ideal(), order=0, quantize=False), c, nper)
        s = snr_band(y, ref, Fo, B)
        rows.append([mode, f"±{B / 1e3:.0f} kHz", f"{s:.1f}", f"{(s - 1.76) / 6.02:.1f}", int(np.max(np.abs(y.real)))])
    md(rows, ["mode", "band", "SNR, dB", "in-channel ENOB", "max |I| (of 32767)"])
    RES["enob"] = rows
    print("Check of the analysis with a tone at the worst alias source (no noise, ideal lanes)\n")
    rows = []
    fs_in = 436.8e6
    df = fs_in / N
    fc = round(100.0e6 / df / 3) * 3 * df
    F = fs_in / 8
    for R2, B, N2 in ((48, 100e3, 4), (8, 768e3, 4)):
        r, src = an.alias_rej(an.chain_R(fs_in, 8, 2, R2, N2), fs_in, F / R2, B)
        Fo = F / R2
        b = rfsig.Band(fs_in, N)
        b.tone(fc + src, -1)
        c = ddc.CfgR(ftw=ddc.ftw_of(fc, fs_in), R2=R2, S=20 if R2 == 48 else 9)
        nper = N // (8 * R2)
        y = steady(ddc.run_R_float, b.sample(rfsig.Lanes.ideal(), order=0, quantize=False), c, nper)
        b2 = rfsig.Band(fs_in, N)
        b2.tone(fc + ((src + Fo / 2) % Fo - Fo / 2), -1)
        y2 = steady(ddc.run_R_float, b2.sample(rfsig.Lanes.ideal(), order=0, quantize=False), c, nper)
        meas = 20 * np.log10(np.max(np.abs(np.fft.fft(y))) / np.max(np.abs(np.fft.fft(y2))))
        rows.append([R2, f"{src / 1e6:+.4f}", f"{r:.1f}", f"{meas:.1f}"])
    for N1 in (4, 5):                                   # variant A, target at d/F = -0.271 (as in the FM scenario)
        d = -0.271 * F
        H = an.chain_A(fs_in, 8, N1, 48, 4, d)
        r, src = an.alias_rej(H, fs_in, F / 48, 100e3, d=d)
        m = int(round(fc / F)) % 8
        fcA = m * F + d
        cA = ddc.CfgA(m=m, ftw2=int(round(d / F * 2 ** 32)) % 2 ** 32, N1=N1, R2=48)
        yA = []
        for fx in (fcA + src, fcA + ((src + F / 96) % (F / 48) - F / 96)):
            b = rfsig.Band(fs_in, N)
            b.tone(fx, -1)
            yA.append(steady(ddc.run_A_float, b.sample(rfsig.Lanes.ideal(), order=0, quantize=False), cA, N // 384))
        meas = 20 * np.log10(np.max(np.abs(np.fft.fft(yA[0]))) / np.max(np.abs(np.fft.fft(yA[1]))))
        rows.append([f"A CIC{N1}, d/F=-0.271", f"{src / 1e6:+.4f}", f"{r:.1f}", f"{meas:.1f}"])
    md(rows, ["R2 / variant", "source, MHz from target", "analysis, dB", "model (float), dB"])
    RES["alias_check"] = rows
    print("Lane interleaving images (ADC model: 4 CH2 lanes, errors as in §3; tone -6 dBFS, no noise, no LPF)\n")
    rows = []
    lanes = rfsig.Lanes.make()
    for fs, f0 in ((873.6, 100.0), (873.6, 190.0), (848.0, 190.64)):
        fs_in = fs / 2 * 1e6
        b = rfsig.Band(fs_in, N)
        b.tone(f0 * 1e6, -6)
        for nm, ln in (("offset+gain+delay", lanes), ("delay only", rfsig.Lanes(np.zeros(4), np.ones(4), lanes.skew)),
                       ("offset+gain only", rfsig.Lanes(lanes.off, lanes.gain, np.zeros(4)))):
            x = b.sample(ln, order=0, quantize=False)
            X = np.abs(np.fft.rfft(x)) / (N / 2)
            fr = np.fft.rfftfreq(N, 1 / fs_in)
            k0 = np.argmax(X)
            imgs = []
            for k in (1, 2, 3):
                for sg in (1, -1):
                    fi = (k * fs_in / 4 + sg * f0 * 1e6) % fs_in
                    fi = fs_in - fi if fi > fs_in / 2 else fi
                    imgs.append(20 * np.log10(X[np.argmin(np.abs(fr - fi))] / X[k0] + 1e-12))
            rows.append([fs, f0, nm, f"{max(imgs):.1f}"])
    md(rows, ["fs", "tone, MHz", "errors", "strongest image k·fs_ch/4 ± f, dBc"])
    RES["lane_images"] = rows


# ------------------------------------------------------------------ 5. resources
def part_res():
    print("## 5. Resource estimate\n")
    out = {}
    for name, rows in (("R P=8 N1=2 N2=4", an.res_R(8, 2)), ("R P=8 N1=3 N2=4", an.res_R(8, 3)),
                       ("R P=16 N1=2 N2=4", an.res_R(16, 2)), ("A P=8 CIC4 N2=4", an.res_A(8, 4)),
                       ("A P=8 CIC5 N2=4", an.res_A(8, 5))):
        s = an.res_sum(rows)
        out[name] = dict(rows=[list(r) for r in rows], total=[int(v) for v in s])
        if name.startswith("R P=8 N1=2") or name.startswith("A P=8 CIC4"):
            md([[r[0], r[1], r[2], r[3], r[4]] for r in rows] + [["**total**", *[int(v) for v in s]]],
               [name, "LUT/ALU", "FF", "BSRAM", "MULT9 (A: MULT9-equiv.)"])
    hb = an.hb_cascade(0.30)
    hb_alu = 2 * sum((8 // s["rate"]) * s["adders"] * 20 for s in hb)
    print("Summary: ", {k: v["total"] for k, v in out.items()}, f"; HB×3 instead of CIC1 in A: ≈{hb_alu} ALU filter only\n")
    out["HB_alu"] = hb_alu
    RES["res"] = out


if __name__ == "__main__":
    part_alias()
    part_cover()
    part_sim()
    part_enob()
    part_res()
    with open(os.path.join(HERE, "results.json"), "w") as f:
        json.dump(RES, f, ensure_ascii=False, indent=1, default=str)
