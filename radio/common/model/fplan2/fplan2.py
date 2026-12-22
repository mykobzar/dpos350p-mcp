"""R1-I. Level-based frequency plan (replaces the "strict" rule of dab/tools/freqplan.py).

Old rule: an fs is rejected if ANY image/alias of a strong signal falls on the wanted channel.
New: for the wanted channel W and each fs we compute C/(N+I) in its band:
  N  — ADC noise 1.2 codes rms, white over 0…fs_ch/2 (fs_ch = fs/2, two-channel mode, 4 lanes) → −37.5 dB FS over the whole zone;
  I  = Σ_j Σ_(k,±) P_j · R_k(f_j) · ov(image j, W)  + lane offset tones at k·fs_ch/4;
       k = 0 — aliasing (only signals above fs_ch/2), R_0 = 1;
       k = 1..3, ± — interleaving images k·fs_ch/4 ± f, R(f) = delay (after calibration / without) ⊕ gain/offset −48 dBc;
       ov — fraction of the interferer power (width 2·h_j) that falls into the band W (2·h_w);
  margin = C/(N+I) − C/N_required(service). fs is chosen by the largest worst-case margin over 800…950 (RF-11).
Levels P_j — in dBFS AT THE ADC INPUT (after the analog LPF), relative to a full-scale sine. On the device the app measures the table
from the raw DIAG spectrum; here — from a Pluto scan and the 2026-12-18 recordings (scenario A) or the R1-A on-air model (B).
Run:  python3 fplan2.py            — report tables (printed) + results.json
         python3 fplan2.py 88.2 fm     — analysis of one channel (best/worst fs, main interferers)
"""
import json
import math
import os
import sys
from dataclasses import dataclass

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
SCAN = os.environ.get("SCAN", "scan_channels.txt")   # SDR channel scan list (your own)
REC = os.environ.get("REC", "recordings").rstrip("/") + "/"

# ---------------------------------------------------------------- model parameters
FS_MIN, FS_MAX, FS_STEP = 800.0, 950.0, 0.5      # MS/s, RF-11; step as in the old freqplan
LANES, DIV = 4, 2                                # CH2 in two-channel mode: fs_ch = fs/2, 4 lanes
NOISE_DBFS_ZONE = 10 * math.log10(1.2 ** 2 / (128 ** 2 / 2))   # −37.55 dB FS over 0…fs_ch/2 (✅ measured; check: −68 in 200 kHz at 436.8)
GAIN_IMG_DBC = -48.0                             # image from the gain/offset spread
# image from the delays: points (MHz, dBc) — the FULL image (together with gains), medians of method V M16 (lane skew calibration study)
IMG_TABLE = {"cal": ((100.0, -42.0), (190.0, -39.0)),      # after the skew calibration
             "cal95": ((100.0, -39.3), (190.0, -36.3)),    # the same, 95 % of devices
             "uncal": ((100.0, -18.0), (190.0, -12.0))}    # without calibration (σ 0.28 ns) — fallback mode
OFFSET_TONE_DBFS = -40.0                         # lane offset tones at k·fs_ch/4 🟡 (seed 7: −46.6 at fs_ch/4, −39.3 at fs_ch/2)
LPF_FC, LPF_ORDER = 150.0, 2                     # analog LPF, assumption of rfsig.py 🟡
CN_REQ = {"fm_mono": 10.0, "fm_rds": 14.0, "fm_stereo": 25.0, "dab": 8.0}   # fm/model/01_model.md, dab/model/01_model.md
HW = {"fm": 0.100, "dab": 0.768, "dvbt": 3.805, "tone": 0.0}                 # half-width of the band, MHz

DAB_BLOCKS = {  # ETSI EN 300 401, Band III
    "5A": 174.928, "5B": 176.640, "5C": 178.352, "5D": 180.064, "6A": 181.936, "6B": 183.648, "6C": 185.360,
    "6D": 187.072, "7A": 188.928, "7B": 190.640, "7C": 192.352, "7D": 194.064, "8A": 195.936, "8B": 197.648,
    "8C": 199.360, "8D": 201.072, "9A": 202.928, "9B": 204.640, "9C": 206.352, "9D": 208.064, "10A": 209.936,
    "10N": 210.096, "10B": 211.648, "10C": 213.360, "10D": 215.072, "11A": 216.928, "11N": 217.088, "11B": 218.640,
    "11C": 220.352, "11D": 222.064, "12A": 223.936, "12N": 224.096, "12B": 225.648, "12C": 227.360, "12D": 229.072,
    "13A": 230.784, "13B": 232.496, "13C": 234.208, "13D": 235.776, "13E": 237.488, "13F": 239.200}
FM_GRID = [round(87.5 + 0.1 * i, 1) for i in range(206)]                    # 87,5…108,0


@dataclass
class Sig:
    name: str
    f: float          # true frequency, MHz
    hw: float         # half-width, MHz
    lvl: float        # dBFS at the ADC input (after the LPF)
    kind: str         # fm / dab / dvbt / tone


# ---------------------------------------------------------------- core of the rule (what goes into the app)
def alias(f, fs_ch):
    f = f % fs_ch
    return fs_ch - f if f > fs_ch / 2 else f


def img_dbc(f, mode):
    """Rejection of the interleaving image (k ≥ 1) of a signal at f MHz, dBc. Log-linear between points, outside — 20·lg f (delay)
    with the floor GAIN_IMG_DBC (sum of powers)."""
    (f1, a1), (f2, a2) = IMG_TABLE[mode]
    g = 10 ** (GAIN_IMG_DBC / 10)
    s1 = 10 * math.log10(max(10 ** (a1 / 10) - g, 1e-12))   # delay share at the points
    s2 = 10 * math.log10(max(10 ** (a2 / 10) - g, 1e-12))
    if f <= f1:
        s = s1 + 20 * math.log10(f / f1)
    elif f >= f2:
        s = s2 + 20 * math.log10(f / f2)
    else:
        s = s1 + (s2 - s1) * math.log(f / f1) / math.log(f2 / f1)
    return 10 * math.log10(10 ** (s / 10) + g)


def overlap(p, hj, fc, hw):
    """Fraction of interferer power [p−hj, p+hj] in the band [fc−hw, fc+hw]; tone (hj = 0) — 1/0."""
    if hj <= 0:
        return 1.0 if abs(p - fc) <= hw else 0.0
    lo, hi = max(p - hj, fc - hw), min(p + hj, fc + hw)
    return max(0.0, hi - lo) / (2 * hj)


def lpf_db(f):
    """|H|² of the Butterworth LPF, dB (🟡 assumption of rfsig.analog_h)."""
    return -10 * math.log10(1 + (f / LPF_FC) ** (2 * LPF_ORDER))


def evaluate(fc, hw, lvl_w, fs, table, mode="cal", self_name=None, detail=False):
    """C/(N+I) in dB for the wanted channel (fc, hw, level lvl_w dBFS at the ADC) at fs. lvl_w = None → return N+I (dBFS).
    detail → also a list (contribution dBFS, description) in descending order."""
    fs_ch = fs / DIV
    nyq = fs_ch / 2
    a_w = alias(fc, fs_ch)
    contrib = []
    # 1) the wanted signal itself folds onto the zone edge → unusable
    if a_w - hw < 0 or a_w + hw > nyq:
        bad = 99.0 if lvl_w is None else -99.0             # N+I "infinite" / C/(N+I) "minus infinity"
        return (bad, [(0.0, "wanted channel at the Nyquist zone edge")]) if detail else bad
    n_lin = 10 ** (NOISE_DBFS_ZONE / 10) * (2 * hw) / nyq
    i_lin = 0.0
    # 2) lane offset tones at k·fs_ch/4 (k = 0…2 → 0, fs_ch/4, fs_ch/2)
    for k in range(LANES // 2 + 1):
        p = alias(k * fs_ch / LANES, fs_ch)
        if abs(p - a_w) <= hw:
            v = 10 ** (OFFSET_TONE_DBFS / 10)
            i_lin += v
            contrib.append((OFFSET_TONE_DBFS, f"lane offset tone k={k} at {p:.2f}"))
    # 3) aliases and images
    for s in table:
        if self_name is not None and s.name == self_name:
            own = True
        else:
            own = abs(s.f - fc) < 1e-6
        r_img = img_dbc(s.f, mode)
        for k in range(LANES):
            for sg in ((+1,) if k == 0 else (+1, -1)):
                if k == 0 and (s.f <= nyq or own):
                    continue             # the signal itself in the 1st zone: adjacent channels are the DDC's job, not the fs's
                p = alias(k * fs_ch / LANES + sg * s.f, fs_ch)
                ov = overlap(p, s.hw, a_w, hw)
                if ov <= 0:
                    continue
                d = s.lvl + (0.0 if k == 0 else r_img) + 10 * math.log10(ov)
                i_lin += 10 ** (d / 10)
                if detail:
                    contrib.append((d, f"{s.name} {s.f:.3f} {'alias' if k == 0 else f'image k={k}{chr(43) if sg > 0 else chr(8722)}'}"
                                       f" → {p:.2f}, fraction {ov:.2f}"))
    ni = 10 * math.log10(n_lin + i_lin)
    val = ni if lvl_w is None else lvl_w - ni
    if detail:
        contrib.sort(reverse=True)
        return val, [(10 * math.log10(n_lin), "ADC noise")] + contrib
    return val


def fs_grid(fmin=FS_MIN, fmax=FS_MAX, step=FS_STEP):
    return np.round(np.arange(fmin, fmax + 1e-9, step), 3)


def best_fs(wanted, table, mode="cal", grid=None):
    """wanted: [(fc, hw, lvl_w, cn_req, name)]. Returns (fs*, worst-case margin, array of margins over the grid).
    Choice: largest worst-case margin; on a tie (±0.1 dB) — the larger fs (lower noise density)."""
    grid = fs_grid() if grid is None else grid
    m = np.array([min(evaluate(fc, hw, lv, fs, table, mode, nm) - cn for fc, hw, lv, cn, nm in wanted) for fs in grid])
    top = m.max()
    i = max(np.nonzero(m >= top - 0.1)[0])
    return float(grid[i]), float(m[i]), m


# ---------------------------------------------------------------- level tables (PC)
def rec_power(name, bw):
    """Power in the band from a Pluto recording, dB relative to Pluto full scale at gain 0 (P_dBFS − gain)."""
    j = json.load(open(REC + name + ".json"))
    N = 1 << 20
    x = np.fromfile(REC + name + ".cs16", dtype="<i2", count=2 * N * 8).astype(np.float32)
    z = (x[0::2] + 1j * x[1::2]).reshape(8, N)
    w = np.hanning(N)
    S = np.mean(np.abs(np.fft.fft(z * w, axis=1)) ** 2, axis=0) / np.sum(w ** 2) / N
    f = np.fft.fftfreq(N, 1 / j["fs"])
    sel = np.abs(f + j["lo_offset_hz"]) < bw / 2
    return 10 * math.log10(S[sel].sum() / 2048 ** 2) - j["gain_db"]


def parse_scan():
    # scan list format (one channel per line, whitespace-separated):
    #   "== BAND ..."                       — starts a band section (BAND: FM / DAB / UHF)
    #   "noise floor <dB> ..."              — noise floor of the current band
    #   "<name> <freq> MHz <x> <excess_dB>" — a channel; excess over the floor in dB
    out, floor, band = {}, {}, None
    for ln in open(SCAN, encoding="utf-8"):
        t = ln.split()
        if ln.startswith("=="):
            band = t[1]
        elif "noise floor" in ln:
            floor[band] = float(t[2])
        elif len(t) >= 4 and t[2] == "MHz":
            ex = float(t[4])                                        # excess over the floor: subtract the Pluto noise
            out[t[0]] = (band, float(t[1]), floor[band] + 10 * math.log10(10 ** (ex / 10) - 1))
    return out


# FM: pilot above noise, 2026-12-05 (reception notes 2026-12-05); 91.5 — mono, like 88.9 (same
# transmitter) 🟡. Absolute level — from the 2026-12-18 recordings (88.2 and 101.3; 93.1 is almost noise in the recording — taken by the pilot).
FM_PILOT = {88.2: 40, 88.9: 29, 91.5: 29, 93.1: 28, 96.3: 21, 98.3: 35, 101.3: 38}
FM_NAMES = {88.2: "DASDING", 88.9: "hr3", 91.5: "hr-iNFO", 93.1: "Bayern 2", 96.3: "Bayern 3", 98.3: "Bayern 1",
            101.3: "Radio BOB!"}


def table_pluto(total_dbfs=-20.0, cache=os.path.join(HERE, "levels_pluto.json")):
    """Scenario A: relative levels from Pluto → dBFS at the ADC. Conversion 🟡:
    the oscilloscope antenna gives the same relative levels as the Pluto whip; Pluto is flat over frequency; scan = mean
    density in the channel (DVB-T: +10·lg(7.61/1.536)); 2nd-order LPF; overall scale — the total power after the LPF
    = total_dbfs (V/div chosen for a peak < 90 %: −20 dBFS rms ≈ peak −8 dBFS at a crest factor of 12 dB)."""
    if os.path.exists(cache):
        air = json.load(open(cache))
    else:
        p88, p101, p7b = rec_power("fm_088200", 200e3), rec_power("fm_101300", 200e3), rec_power("dab_7B_190640", 1.536e6)
        scan = parse_scan()
        c = p7b - scan["7B"][2]                                  # scan anchored to the 7B recording
        air = {"_note": "dB rel. Pluto full scale at gain 0; scan anchored to 7B", "_rec": [p88, p101, p7b]}
        for f, pil in FM_PILOT.items():
            air[f"FM{f}"] = ["fm", f, p101 if f == 101.3 else p88 + (pil - FM_PILOT[88.2])]
        for name, (band, f, v) in scan.items():
            if band == "DAB":
                air[name] = ["dab", f, v + c]
            elif band == "UHF":
                air[name] = ["dvbt", f, v + c + 10 * math.log10(7.61 / 1.536)]
        json.dump(air, open(cache, "w"), ensure_ascii=False, indent=1)
    sig = [Sig(k, v[1], HW[v[0]], v[2] + lpf_db(v[1]), v[0]) for k, v in air.items() if not k.startswith("_")]
    tot = 10 * math.log10(sum(10 ** (s.lvl / 10) for s in sig))
    for s in sig:
        s.lvl += total_dbfs - tot
    return sig


def table_r1a():
    """Scenario B: on-air model of R1-A: 7 FM −25…−33, 15 DAB −30, 11 DVB-T −15 dBFS before the LPF."""
    fm = [88.2, 88.9, 91.5, 93.1, 96.3, 98.3, 101.3]
    dab = ["5A", "5B", "5C", "5D", "6A", "6B", "6C", "6D", "7A", "7B", "7C", "7D", "8A", "10C", "10D"]
    tv = [474, 482, 490, 514, 594, 602, 650, 666, 674, 682, 690]
    sig = [Sig(f"FM{f}", f, HW["fm"], -25 - 8 * i / 6 + lpf_db(f), "fm") for i, f in enumerate(fm)]
    sig += [Sig(b, DAB_BLOCKS[b], HW["dab"], -30 + lpf_db(DAB_BLOCKS[b]), "dab") for b in dab]
    sig += [Sig(f"K{(f - 306) // 8}", f, HW["dvbt"], -15 + lpf_db(f), "dvbt") for f in tv]
    return sig


def level_of(table, f):
    for s in table:
        if abs(s.f - f) < 1e-6:
            return s.lvl, s.name
    return None, None


# ---------------------------------------------------------------- report
def old_rule_ok(fc, hbw, fs):
    if os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../../dab/tools')) not in sys.path:
        sys.path.insert(0, os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../../dab/tools')))
    import freqplan
    return not freqplan.check(fc, hbw, fs / 2, 4)


def coverage(table, mode, grid):
    """For each frequency: N+I over the fs grid, best fs, rise of the floor above pure noise, margin (if the station exists)."""
    rows = []
    items = [("fm", f, f"{f:.1f}") for f in FM_GRID] + [("dab", f, n) for n, f in DAB_BLOCKS.items()]
    for kind, fc, label in items:
        hw = HW[kind]
        lvl, nm = level_of(table, fc)
        ni = np.array([evaluate(fc, hw, None, fs, table, mode, nm) for fs in grid])
        n0 = np.array([NOISE_DBFS_ZONE + 10 * math.log10(2 * hw / (fs / DIV / 2)) for fs in grid])
        des = ni - n0                                        # "desensitisation" above the ADC noise, dB
        i = max(np.nonzero(ni <= ni.min() + 0.1)[0])
        rows.append(dict(kind=kind, f=fc, label=label, lvl=lvl, fs_best=float(grid[i]), ni_best=float(ni[i]),
                         des_best=float(des[i]), des_med=float(np.median(des)),
                         good3=int(np.sum(des <= 3)), n=len(grid),
                         cn_best=None if lvl is None else float(lvl - ni[i]),
                         cn_worst=None if lvl is None else float(lvl - ni.max())))
    return rows


def main_report():
    grid = fs_grid()
    res = {}
    for scen, tab in (("A", table_pluto()), ("B", table_r1a())):
        res[scen] = {"levels": [[s.name, s.f, round(s.lvl, 1)] for s in tab]}
        for mode in ("cal", "cal95", "uncal"):
            res[scen][mode] = coverage(tab, mode, grid)
    # the old rule on the same grid (CH2 mode, 4 lanes)
    old = {}
    for kind, fc, lab in [("fm", f, f"{f:.1f}") for f in FM_GRID] + [("dab", f, n) for n, f in DAB_BLOCKS.items()]:
        hb = 0.1 if kind == "fm" else 0.77
        old[lab] = sum(old_rule_ok(fc, hb, fs) for fs in grid)
    res["old_rule_good_fs"] = old
    res["grid"] = [float(grid[0]), float(grid[-1]), FS_STEP, len(grid)]
    json.dump(res, open(os.path.join(HERE, "results.json"), "w"), ensure_ascii=False, indent=0)
    return res


def show_one(fc, kind, scen="A", mode="cal", service=None):
    tab = table_pluto() if scen == "A" else table_r1a()
    hw = HW[kind]
    lvl, nm = level_of(tab, fc)
    if lvl is None:
        lvl = NOISE_DBFS_ZONE + 10 * math.log10(2 * hw / 237.5) + 30     # nominal level: C/N 30 dB against the noise
    service = service or ("fm_stereo" if kind == "fm" else "dab")
    fs, m, arr = best_fs([(fc, hw, lvl, CN_REQ[service], nm)], tab, mode)
    grid = fs_grid()
    print(f"{fc} MHz ({nm}), level {lvl:.1f} dBFS, service {service} (C/N ≥ {CN_REQ[service]}), images: {mode}, scenario {scen}")
    print(f"  best fs {fs} → margin {m:+.1f} dB; worst {grid[arr.argmin()]} → {arr.min():+.1f}; fs with margin ≥ 0: "
          f"{int((arr >= 0).sum())}/{len(arr)}; old rule: {sum(old_rule_ok(fc, 0.1 if kind == 'fm' else 0.77, g) for g in grid)}")
    for f0 in (fs, float(grid[arr.argmin()]), 800.0, 873.5, 950.0):
        v, det = evaluate(fc, hw, lvl, f0, tab, mode, nm, detail=True)
        print(f"  fs {f0}: C/(N+I) {v:.1f} dB; " + "; ".join(f"{d:.1f} {t}" for d, t in det[:4]))


if __name__ == "__main__":
    if len(sys.argv) > 1:
        show_one(float(sys.argv[1]), sys.argv[2] if len(sys.argv) > 2 else "fm",
                 sys.argv[3] if len(sys.argv) > 3 else "A", sys.argv[4] if len(sys.argv) > 4 else "cal")
    else:
        main_report()
        print("results.json written")
