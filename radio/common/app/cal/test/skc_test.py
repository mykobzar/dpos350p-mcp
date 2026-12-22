"""R4-d. PC check of the C lane delay calibration (cal/skew_cal.c) against the R1-Z model (common/model/skew/skewcal.py).

C is built as a shared library (test/run_host.sh) and called via ctypes exactly as the app will call it:
poll → snapshot (6 128 bytes of a type-5 frame, samples of the rfsig ADC model) → feed → … → 0x0104 bytes → the "device" makes the steps
(each line has its own real step of 29 ps ±10 %) → applied(positions 0x0118+n) → … → result.
For every round the same estimate is also computed by the model (skewcal.estimate on the same blocks, with carriers from C) — C ↔ Python check;
and against the true model delays — C ↔ truth check. The model is only read (import).

Run: sh common/app/cal/test/run_host.sh [--fast]   (≈ 3–6 min; deterministic)
"""
import ctypes as C
import json
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
MODEL = os.path.abspath(os.path.join(HERE, "../../../model"))
sys.path.insert(0, MODEL)
sys.path.insert(0, os.path.join(MODEL, "skew"))
_argv, sys.argv = sys.argv, sys.argv[:1]        # skewcal reads --fast from argv on import
import numpy as np  # noqa: E402
import rfsig  # noqa: E402
import skewcal as sk  # noqa: E402
sys.argv = _argv
FAST = "--fast" in sys.argv

NB = 2048
STEP = 29e-12


class SKC(C.Structure):
    _fields_ = [("fs_ch_hz", C.c_uint32), ("bus", C.c_uint8 * 4), ("pos", C.c_uint8 * 4), ("invert", C.c_uint8),
                ("action", C.c_uint8), ("status", C.c_uint8), ("why", C.c_uint8), ("round", C.c_uint8),
                ("snaps", C.c_uint16), ("snaps_need", C.c_uint16), ("snaps_total", C.c_uint16),
                ("snaps_rejected", C.c_uint16), ("steps", C.c_int8 * 4), ("steps_total", C.c_int16 * 4),
                ("ncarr", C.c_uint8), ("carr_khz", C.c_uint32 * 4), ("carr_dbfs10", C.c_int16),
                ("est_ps10", C.c_int16 * 4), ("first_ps10", C.c_int16 * 4), ("resid_ps10", C.c_int16 * 4),
                ("resid_rms_ps10", C.c_int16), ("gain_ppm", C.c_int16 * 4), ("img_before_db10", C.c_int16),
                ("img_after_db10", C.c_int16), ("img190_after_db10", C.c_int16), ("carr_bin", C.c_uint16 * 4)]


lib = C.CDLL(os.path.join(HERE, "build", "libskc.so"))
assert lib.skc_sizeof() == C.sizeof(SKC), "skew_cal_t layout in ctypes ≠ C"
lib.skew_cal_word.restype = C.c_char_p
lib.skew_cal_why.restype = C.c_char_p
NEED_SNAP, NEED_WRITE, DONE = 1, 2, 3
U8x4 = C.c_uint8 * 4


def run_device(i, lvl=0.0, only=None, fs_ch=436.8e6, step_err=0.1, gain_max=0.015, flip=False, band_cache={}):
    key = (lvl, only, fs_ch)
    if key not in band_cache:
        sk.FS_IN = fs_ch
        band_cache[key] = sk.make_band(lvl, only=only)
    band = band_cache[key]
    sk.FS_IN = fs_ch
    r = np.random.default_rng(1000 + i)
    lanes = rfsig.Lanes.make(seed=100 + i, gain_max=gain_max)
    lanes0 = rfsig.Lanes(lanes.off.copy(), lanes.gain.copy(), lanes.skew.copy())
    step_true = STEP * (1 + r.uniform(-step_err, step_err, 4))
    bus = [int(b) for b in r.permutation([4, 5, 6, 7])]       # place p → line (0x010C + p); checks the layout
    pos = {b: int(r.integers(40, 90)) for b in range(8)}      # line positions 0x0118+n
    pos0 = dict(pos)
    c = SKC()
    lib.skew_cal_start(C.byref(c), C.c_uint32(int(fs_ch)), U8x4(*bus), U8x4(*[pos[b] for b in bus]))
    rounds, feed_us, x, used = [], [], None, set()
    blocks, rnd_no = [], 0
    while True:
        a = lib.skew_cal_poll(C.byref(c))
        if a == NEED_SNAP:
            if c.round != rnd_no:                                  # new round: new on-air recording with the current lanes
                rnd_no = c.round
                x = band.sample(lanes, seed=int(r.integers(1 << 30)))
                used, blocks = set(), []
                skew_before = sk.rel(lanes.skew).copy()
            while True:                                            # snapshot: 766 consecutive words, start a multiple of 8 (word w128)
                s0 = int(r.integers(0, (len(x) - 6128) // 8)) * 8
                if all(abs(s0 - u) >= 6128 for u in used):
                    break
            used.add(s0)
            snap = (x[s0:s0 + 6128] + 128).astype(np.uint8)
            buf = (C.c_uint8 * 6128).from_buffer_copy(snap.tobytes())
            t0 = time.perf_counter()
            rej = lib.skew_cal_feed(C.byref(c), buf, 6128)
            feed_us.append((time.perf_counter() - t0) * 1e6)
            if not rej:
                for st in (0, 2040, 4080):
                    blocks.append(x[s0 + st:s0 + st + NB].astype(float))
            if lib.skew_cal_poll(C.byref(c)) != NEED_SNAP or c.round != rnd_no:
                rounds.append(round_check(c, blocks, fs_ch, skew_before))
        elif a == NEED_WRITE:
            out = (C.c_uint8 * 256)()
            n = lib.skew_cal_bytes(C.byref(c), out, 256)
            device_steps(out[:n], pos, bus, lanes, step_true, flip)
            lib.skew_cal_applied(C.byref(c), U8x4(*[pos[b] for b in bus]))
        else:
            break
    reverted = None
    if c.status == 3:                                              # FAILED: rollback to the initial positions
        out = (C.c_uint8 * 512)()
        n = lib.skew_cal_revert_bytes(C.byref(c), out, 512)
        device_steps(out[:n], pos, bus, lanes, step_true, flip)
        reverted = bool(pos == pos0 and np.allclose(lanes.skew, lanes0.skew, atol=1e-15))
    return dict(dev=i, status=lib.skew_cal_word(C.byref(c)).decode(), why=lib.skew_cal_why(C.byref(c)).decode(),
                rounds=rounds, n_rounds=int(c.round), snaps=int(c.snaps_total),
                carr_khz=list(c.carr_khz)[:c.ncarr], carr_dbfs=c.carr_dbfs10 / 10,
                steps_total=list(c.steps_total), bus=bus,
                resid_true_ps=float(np.std(sk.rel(lanes.skew)) * 1e12), resid_est_ps=c.resid_rms_ps10 / 10,
                img100_true=float(sk.image_dbc(lanes, 100e6)), img190_true=float(sk.image_dbc(lanes, 190e6)),
                img100_est=c.img_after_db10 / 10, img190_est=c.img190_after_db10 / 10,
                img100_before_true=float(sk.image_dbc(lanes0, 100e6)), img100_before_est=c.img_before_db10 / 10,
                skew0_ps=(sk.rel(lanes0.skew) * 1e12).round(1).tolist(),
                gain_true_ppm=((lanes0.gain - lanes0.gain.mean()) * 1e6).round().tolist(),
                gain_est_ppm=list(c.gain_ppm), reverted=reverted, feed_us=float(np.median(feed_us)) if feed_us else 0.0)


def device_steps(bts, pos, bus, lanes, step_true, flip):
    """The "device": every 0x0104 byte is a step of line b & 7 (bit 7 = 1 → position +1, delay +step; flip — delay reversed)."""
    for b in bts:
        assert b & 0x78 == 0
        line, d = b & 7, (1 if b & 0x80 else -1)
        if not (0 <= pos[line] + d <= 127):
            continue                                               # no step is made at the edge
        pos[line] += d
        p = bus.index(line)
        lanes.skew[p] += (-d if flip else d) * step_true[p]


def estimate_ivw(blocks, Nb, fs, carriers, hw=3):
    """skewcal.estimate with one C difference: LSQ row weight w = Σ|X_car|² / Σ|X_img|² (inverse variance) instead of Σ|X_car|²."""
    w = sk.bh4(Nb)
    q = Nb // 4
    acc = {}
    for b in blocks:
        X = np.fft.fft(w * (b - b.mean()))
        for m0 in carriers:
            m = np.arange(m0 - hw, m0 + hw + 1)
            for k in (1, 2, 3):
                for sgn in (1, -1):
                    mm = (sgn * m) % Nb
                    a = acc.setdefault((m0, k, sgn), [0j, 0.0, 0.0])
                    a[0] += np.sum(X[(mm + k * q) % Nb] * np.conj(X[mm]))
                    a[1] += np.sum(abs(X[mm]) ** 2)
                    a[2] += np.sum(abs(X[(mm + k * q) % Nb]) ** 2)
    D, G = {}, {}
    for k in (1, 2, 3):
        rows, rhs, ww = [], [], []
        for m0 in carriers:
            f = m0 * fs / Nb
            for sgn in (1, -1):
                num, den, pim = acc[(m0, k, sgn)]
                rows.append([1, sgn * 2j * np.pi * f])
                rhs.append(num / den)
                ww.append(den / pim)
        Am, bm, Wm = np.array(rows), np.array(rhs), np.sqrt(np.array(ww))
        G[k], D[k] = np.linalg.lstsq(Am * Wm[:, None], bm * Wm, rcond=None)[0]
    D1 = (D[1] + np.conj(D[3])) / 2
    G1 = (G[1] + np.conj(G[3])) / 2
    l = np.arange(4)
    dl = 2 * np.real(D1 * np.exp(2j * np.pi * l / 4)) + np.real(D[2]) * np.cos(np.pi * l)
    gl = 2 * np.real(G1 * np.exp(2j * np.pi * l / 4)) + np.real(G[2]) * np.cos(np.pi * l)
    return dl, gl


def round_check(c, blocks, fs_ch, skew_before):
    """Round closed: C estimate (est_ps10) against the model (skewcal.estimate on the same blocks and carriers) and against the truth."""
    est_c = np.array(c.est_ps10, float) / 10
    if not c.ncarr or not blocks or c.action == DONE and c.status == 2:
        return dict(skip=True)
    carr = [int(b) for b in c.carr_bin[:c.ncarr]]
    est_py = estimate_ivw(blocks, NB, fs_ch, carr)[0] * 1e12
    est_model = sk.estimate(blocks, NB, fs_ch, carr)[0] * 1e12      # model as is (weight Σ|X_car|²) — for comparison
    py_carr = sk.find_carriers(blocks, NB, fs_ch)
    return dict(round=int(c.round), est_c_ps=est_c.tolist(), est_py_ps=est_py.round(2).tolist(),
                d_c_py_ps=float(np.max(np.abs(est_c - est_py))),
                err_model_vs_true_ps=float(np.sqrt(np.mean((est_model - skew_before * 1e12) ** 2))), true_ps=(skew_before * 1e12).round(1).tolist(),
                err_true_ps=float(np.sqrt(np.mean((est_c - skew_before * 1e12) ** 2))),
                steps=list(c.steps), carr_c=carr, carr_py=[int(m) for m in py_carr])


def summary(name, res):
    ok = [d for d in res if d["status"] == "OK"]
    st = {}
    for d in res:
        st[d["status"] + (f" ({d['why']})" if d["why"] else "")] = st.get(d["status"] + (f" ({d['why']})" if d["why"] else ""), 0) + 1
    rr = [r for d in res for r in d["rounds"] if not r.get("skip")]
    row = dict(case=name, n=len(res), status=st)
    if rr:
        row["max_|C−Py|_ps"] = round(max(r["d_c_py_ps"] for r in rr), 3)
        r1_ = [r for r in rr if r["round"] == 1]
        row["round1_carriers_same_as_py"] = f"{sum(r['carr_c'] == r['carr_py'] for r in r1_)}/{len(r1_)}"
        r1 = [r["err_true_ps"] for r in rr if r["round"] == 1]
        row["round1_err_vs_true_ps_med/95"] = [round(float(np.median(r1)), 1), round(float(np.percentile(r1, 95)), 1)]
        r1m = [r["err_model_vs_true_ps"] for r in rr if r["round"] == 1]
        row["round1_err_model_weight_ps_med/95"] = [round(float(np.median(r1m)), 1), round(float(np.percentile(r1m, 95)), 1)]
    if ok:
        a = lambda k: np.array([d[k] for d in ok])
        row["resid_true_ps_med/95"] = [round(float(np.median(a("resid_true_ps"))), 1),
                                       round(float(np.percentile(a("resid_true_ps"), 95)), 1)]
        row["resid_est_ps_med"] = round(float(np.median(a("resid_est_ps"))), 1)
        row["img100_true_med/95"] = [round(float(np.median(a("img100_true"))), 1), round(float(np.percentile(a("img100_true"), 95)), 1)]
        row["img190_true_med/95"] = [round(float(np.median(a("img190_true"))), 1), round(float(np.percentile(a("img190_true"), 95)), 1)]
        row["img100_est_med"] = round(float(np.median(a("img100_est"))), 1)
        row["img100_before_true/est_med"] = [round(float(np.median(a("img100_before_true"))), 1),
                                             round(float(np.median(a("img100_before_est"))), 1)]
        row["rounds_mean"] = round(float(np.mean(a("n_rounds"))), 2)
        row["snaps_mean"] = round(float(np.mean(a("snaps"))), 1)
        row["feed_us_host_med"] = round(float(np.median(a("feed_us"))), 0)
    return row


def main():
    n = 10 if FAST else 30
    cases = [("on-air R1-A, fs 873.6", dict(), n),
             ("on-air −15 dB (strongest FM −40 dBFS)", dict(lvl=-15), max(10, n // 3)),
             ("single FM 98.3 −25 dBFS", dict(only="fm1"), max(10, n // 3)),
             ("fs 950 (channel 475)", dict(fs_ch=475e6), max(10, n // 3)),
             ("fs 800 (channel 400)", dict(fs_ch=400e6), max(10, n // 3)),
             ("IODELAY step ±25 %", dict(step_err=0.25), max(10, n // 3)),
             ("0x0104 sign inverted on the device — expect FAILED and rollback", dict(flip=True), 5),
             ("on-air −35 dB (−60 dBFS) — expect WEAK", dict(lvl=-35), 5)]
    out, rows = {}, []
    t0 = time.time()
    for name, kw, cnt in cases:
        res = [run_device(i, **kw) for i in range(cnt)]
        out[name] = res
        row = summary(name, res)
        rows.append(row)
        print(json.dumps(row, ensure_ascii=False), flush=True)
    # example (device 7, on-air R1-A) — in detail
    d = out[cases[0][0]][7 % n]
    print("\nexample: device", d["dev"], "place lines", d["bus"], "carriers kHz", d["carr_khz"], "level", d["carr_dbfs"], "dBFS")
    for r in d["rounds"]:
        if not r.get("skip"):
            print(f"  round {r['round']}: truth {r['true_ps']} ps, C {r['est_c_ps']}, Python {r['est_py_ps']}, steps {r['steps']}")
    print(f"  residual σ truth {d['resid_true_ps']:.1f} ps (C estimate {d['resid_est_ps']}); image 100 MHz "
          f"{d['img100_before_true']:.1f} → {d['img100_true']:.1f} dBc (C estimate {d['img100_before_est']} → {d['img100_est']}); "
          f"190: {d['img190_true']:.1f}; gains ppm truth {d['gain_true_ppm']} estimate {d['gain_est_ppm']}")
    # gates
    main_ = rows[0]
    fails = []
    allr = [r for res in out.values() for dd in res for r in dd["rounds"] if not r.get("skip")]
    if max(r["d_c_py_ps"] for r in allr) > 0.5:
        fails.append("C ≠ Python by more than 0.5 ps")
    if main_["status"].get("OK", 0) != n:
        fails.append("R1-A: not all OK")
    if main_["resid_true_ps_med/95"][0] > 12 or main_["resid_true_ps_med/95"][1] > 20:
        fails.append("R1-A: residual σ worse than 12 / 20 ps")
    if main_["img100_true_med/95"][0] > -40:
        fails.append("R1-A: image 100 MHz (median) worse than −40 dBc")
    if main_["round1_err_vs_true_ps_med/95"][1] > 30:
        fails.append("R1-A: round 1 estimate error (95 %) > 30 ps")
    if rows[-1]["status"].get("WEAK SIGNAL (no carrier)", 0) != 5:
        fails.append("−60 dBFS: not WEAK")
    fl = out[cases[-2][0]]
    if not all(d["status"] == "FAILED" and d["why"] == "not converged" and d["reverted"] for d in fl):
        fails.append("inverted sign: not FAILED/not rolled back")
    for row in rows[1:-2]:
        if sum(v for k, v in row["status"].items() if k == "OK") != row["n"]:
            fails.append(f"{row['case']}: not all OK")
    print(f"\ntime {time.time() - t0:.0f} s; gates: {'PASS' if not fails else 'FAIL: ' + '; '.join(fails)}")
    with open(os.path.join(HERE, "results_cal.json"), "w") as fh:
        json.dump(dict(summary=rows, devices=out, gates_fail=fails), fh, ensure_ascii=False, indent=1)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
