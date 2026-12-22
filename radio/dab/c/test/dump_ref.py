"""R4-a: export of the model (dab/model) reference data for the C host tests. Recording is only read; output goes to the scratch dir.
Usage: python3 -I dump_ref.py [OUT_DIR]"""
import os
import sys, json
import numpy as np
sys.path.insert(0, os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../model')))
import dab_std as S, dab_ofdm as O, dab_fic as F, dab_plus as P

OUT = sys.argv[1] if len(sys.argv) > 1 else '/tmp/radio-scratch/dabc'
SID = 0xD864
rng = np.random.default_rng(1)

# --- 0. tables (PRS, frequency interleaving, PRBS) and FFT
prs = O.PRS_K
np.savetxt(f'{OUT}/prs.txt', np.c_[np.round(np.angle(prs) / (np.pi / 2)).astype(int) % 4], fmt='%d')
np.savetxt(f'{OUT}/fmap.txt', O.FMAP, fmt='%d')
x = (rng.standard_normal(2048) + 1j * rng.standard_normal(2048)).astype(np.complex64)
np.c_[x.real, x.imag].astype(np.float32).tofile(f'{OUT}/fft_in.f32')
X = np.fft.fft(x.astype(np.complex128))
np.c_[X.real, X.imag].astype(np.float32).tofile(f'{OUT}/fft_out.f32')

# --- 1. Viterbi: random bits -> encoder -> noise -> int8
vt = []
for n, snr in ((768, 100), (2112, 3.0), (2112, 1.5)):
    b = rng.integers(0, 2, n).astype(np.uint8)
    c = 1 - 2 * S.conv_encode(b).astype(np.float32)
    y = np.clip(np.round(32 * (c + rng.standard_normal(c.size) / np.sqrt(10 ** (snr / 10)))), -127, 127)
    mask = S.FIC_MASK if n == 768 else S.punct_mask(S.eep_profile(0, 2, 66)[0])
    y[~mask] = 0
    d = S.viterbi(y[None, :])[0]
    vt.append(dict(n=n, soft=y.astype(int).tolist(), dec=d.tolist(), errs=int(np.sum(d != b))))
with open(f'{OUT}/viterbi.txt', 'w') as fo:                 # n, len(soft), soft..., dec...
    for v in vt:
        fo.write(f"{v['n']} {len(v['soft'])}\n" + ' '.join(map(str, v['soft'])) + '\n' + ' '.join(map(str, v['dec'])) + '\n')

# --- 2. RS: systematic code, roots a^0..a^9, errors 0..6
def gmul(a, b):
    return 0 if a == 0 or b == 0 else int(S.EXP[S.LOG[a] + S.LOG[b]])
g = [1]
for i in range(10):
    ng = [0] * (len(g) + 1)
    for j, gj in enumerate(g):
        ng[j] ^= gj; ng[j + 1] ^= gmul(gj, int(S.EXP[i]))
    g = ng
rs = []
for ne in (0, 1, 3, 5, 6, 8):
    msg = [int(v) for v in rng.integers(0, 256, 110)]
    rem = msg + [0] * 10
    for i in range(110):
        f = rem[i]
        if f:
            for j in range(1, 11):
                rem[i + j] ^= gmul(g[j], f)
    cw = msg + rem[110:]
    bad = list(cw)
    for p in rng.choice(120, ne, replace=False):
        bad[p] ^= int(rng.integers(1, 256))
    fix = list(bad); r = S.rs_decode(fix)
    rs.append(dict(ne=ne, good=cw, bad=bad, fixed=fix, ret=r))
with open(f'{OUT}/rs.txt', 'w') as fo:                      # ne ret / good / bad / fixed
    for r in rs:
        fo.write(f"{r['ne']} {r['ret']}\n" + '\n'.join(' '.join(map(str, r[k])) for k in ('good', 'bad', 'fixed')) + '\n')

# --- 3. synchronisation
xx = O.load()
acq = O.acquire(xx)
json.dump(dict(starts=acq['starts'].tolist(), tpos=acq['tpos'].tolist(), cfo_hz=acq['cfo_hz'], sco_ppm=acq['sco_ppm'],
               t0=acq['t0'], slope=acq['slope'], depth_db=acq['depth_db'],
               cfo_frac_hz=acq['cfo_frac_hz'].tolist()), open(f'{OUT}/sync.json', 'w'))
with open(f'{OUT}/sync.txt', 'w') as fo:                    # cfo sco t0 slope depth n / starts tpos (per frame)
    fo.write(f"{acq['cfo_hz']:.6f} {acq['sco_ppm']:.6f} {acq['t0']:.6f} {acq['slope']:.12f} {acq['depth_db']:.4f} {len(acq['starts'])}\n")
    for s_, t_ in zip(acq['starts'], acq['tpos']):
        fo.write(f"{s_} {t_:.6f}\n")

# --- 4. OFDM: soft bits of all symbols of frames 0..2 (float32) — for sign comparison
soft3, _, _ = O.demod_frames(xx, dict(acq, frame_no=acq['frame_no'][:3]))
np.array([[sf[l] for l in range(2, 77)] for sf in soft3], np.float32).tofile(f'{OUT}/soft3.f32')

# --- 5. FIC and MSC of the selected programme via selective demodulation (as dab_run)
import dab_run as R
softf, _, _ = O.demod_frames(xx, acq, syms=list(S.FIC_SYMS))
fic = np.array([np.concatenate([sf[l] for l in S.FIC_SYMS]) for sf in softf], np.float32)
fic.tofile(f'{OUT}/fic_soft.f32')
fibs = []
E = F.Ensemble()
for f in fic:
    for fib, ok in F.fic_decode(f)[0]:
        fibs.append(fib + bytes([int(ok)]))
        if ok:
            E.parse_fib(fib)
open(f'{OUT}/fibs.bin', 'wb').write(b''.join(fibs))
sc = E.subch[E.services[SID][0]['subch']]
syms = P.needed_symbols(sc['start'], sc['size'])
soft, _, _ = O.demod_frames(xx, acq, syms=syms)
cifs = np.concatenate([P.cif_subch_bits(sf, sc['start'], sc['size']) for sf in soft])
cifs.astype(np.float32).tofile(f'{OUT}/cif_soft.f32')
lf = P.time_deinterleave(cifs)
bits, ber = P.msc_decode(lf, S.eep_profile(sc['opt'], sc['level'], sc['size'])[0])
open(f'{OUT}/lf.bin', 'wb').write(b''.join(S.bits2bytes(b) for b in bits))
aus, pad = [], P.PadDecoder()
m, hdr = R.decode_service(soft, sc, None, pad, aus)
with open(f'{OUT}/aus.bin', 'wb') as fo:
    for a in aus:
        fo.write(len(a).to_bytes(2, 'little') + bytes(a))
if pad.images:
    open(f'{OUT}/slide.bin', 'wb').write(pad.images[0][4])
json.dump(dict(sid=SID, subch=sc, syms=syms, n_au=len(aus), msc=m, hdr=hdr, dls=pad.dls, dlplus=pad.dlplus,
               pad=pad.stats, images=[(i[0], i[1], i[2], i[3]) for i in pad.images], n_lf=len(bits),
               eid=E.eid, label=E.label, labels={hex(k): v for k, v in E.labels.items()},
               services={hex(k): v for k, v in E.services.items()}, time=str(E.time), ecc=E.ecc, lto=E.lto,
               pty={hex(k): v for k, v in E.pty.items()}),
          open(f'{OUT}/ref.json', 'w'), default=lambda o: o.item() if hasattr(o, 'item') else str(o), indent=1)
print('ok', OUT, 'AU', len(aus), 'DLS', pad.dls, 'images', [(i[1], i[3]) for i in pad.images])
# --- 6. ensemble as plain text for C: header, then by SId (ascending)
with open(f'{OUT}/ens.txt', 'w') as fo:
    t = E.time
    fo.write(f"{E.eid:04X} {E.ecc:02X} {E.lto:+.1f} {t:%Y-%m-%d %H:%M:%S}.{t.microsecond // 1000:03d} {E.label[1].rstrip()}\n")
    for sid in sorted(E.services):
        c = E.services[sid][0]
        sc = E.subch.get(c['subch'], {}) if c['tmid'] != 3 else {}
        fo.write(f"{sid:X} {c['tmid']} {c['ty']} {c['subch'] if c['tmid'] != 3 else -1} {sc.get('start', -1)} {sc.get('size', -1)} "
                 f"{sc.get('rate', -1)} {E.pty.get(sid, -1)} {(E.labels.get(sid) or '').rstrip()}\n")
