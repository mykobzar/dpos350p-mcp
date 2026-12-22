"""Reference DAB/DAB+ receiver on the PC: sync -> OFDM -> FIC -> one DAB+ service -> faad2 -> PAD.
Usage: python -I dab_run.py [--sid 0xD863] [--wav PATH] [--img DIR] [--measure]"""
import os
import argparse, json, sys, time
import numpy as np
sys.path.insert(0, os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '.')))
import dab_std as S, dab_ofdm as O, dab_fic as F, dab_plus as P

SCR = '/tmp/radio-scratch'


def decode_fic(soft):
    E, ok, tot, perr = F.Ensemble(), 0, 0, 0
    for sf in soft:
        fibs, pe = F.fic_decode(np.concatenate([sf[l] for l in S.FIC_SYMS]))
        perr += pe
        for fib, good in fibs:
            tot += 1; ok += good
            if good:
                E.parse_fib(fib)
    return E, dict(fib_ok=ok, fib_total=tot, fic_previt_ber=perr / (len(soft) * 9216))


def decode_service(soft, sc, aac_out=None, pad=None, au_out=None):
    """Sub-channel sc (dict from FIG 0/1) -> DAB+ superframes -> AUs (-> faad2, PAD)."""
    start, size = sc['start'], sc['size']
    prof, rate = S.eep_profile(sc['opt'], sc['level'], size)
    cifs = np.concatenate([P.cif_subch_bits(sf, start, size) for sf in soft])
    lf = P.time_deinterleave(cifs)
    bits, ber = P.msc_decode(lf, prof)
    by = [S.bits2bytes(b) for b in bits]
    s = rate // 8
    m = dict(lf=len(by), msc_previt_ber=float(ber.mean()), rs_corr_bytes=0, rs_fail_cw=0, rs_cw=0,
             sf_total=0, sf_ok=0, au_total=0, au_crc_ok=0, aac_ok=0, rate=rate)
    off = next((o for o in range(5) if o + 5 <= len(by) and S.firecode_ok(b''.join(by[o:o + 5]))), None)
    if off is None:                                    # try with RS first (noisy case)
        off = next((o for o in range(5) if o + 5 <= len(by) and
                    S.firecode_ok(P.rs_correct(b''.join(by[o:o + 5]), s)[0])), None)
    if off is None:
        return m, None
    dec, hdr0 = None, None
    for i in range(off, len(by) - 4, 5):
        m['sf_total'] += 1
        sf, nc, nf = P.rs_correct(b''.join(by[i:i + 5]), s)
        m['rs_corr_bytes'] += nc; m['rs_fail_cw'] += nf; m['rs_cw'] += s
        if not S.firecode_ok(sf):
            m['au_total'] += 3 if hdr0 is None else hdr0['n']
            continue
        m['sf_ok'] += 1
        hdr, aus = P.parse_superframe(sf, s)
        if hdr0 is None:
            hdr0 = dict(hdr, n=len(aus), asc=P.asc_bytes(hdr).hex())
            if aac_out is not None:
                dec = P.AAC(P.asc_bytes(hdr))
        for au, good in aus:
            m['au_total'] += 1; m['au_crc_ok'] += good
            if not good:
                continue
            if au_out is not None:
                au_out.append(au)
            if pad is not None:
                pad.feed(P.au_pad(au))
            if dec is not None:
                pcm, info = dec.decode(au)
                if pcm is not None:
                    m['aac_ok'] += 1; aac_out.append(pcm); m['aac_info'] = info
                else:
                    m['aac_err'] = info
    return m, hdr0


WIN = np.zeros(S.TU); WIN[O.BIN] = np.hanning(S.K + 2)[1:-1]     # KIDX is ascending


def measure(x, acq, soft_all, pts_all):
    """MER, null-symbol SNR, CIR echoes, TII carriers."""
    Q = np.array([[p[l] for l in range(2, 77)] for p in pts_all])        # (frames, 75, 1536)
    Q = Q / np.mean(np.abs(Q), axis=(0, 1), keepdims=True)                # per-carrier gain |H_k|^2 removed
    err = np.abs(Q - (np.sign(Q.real) + 1j * np.sign(Q.imag)) / np.sqrt(2)) ** 2
    mer = 10 * np.log10(1 / err.mean())
    sym_mer = 10 * np.log10(1 / err.mean(axis=(0, 2)))
    car_mer = 10 * np.log10(1 / err.mean(axis=(0, 1)))
    # null symbol and data symbol in-band power (used carriers), TII carriers
    nul_p, dat_p, hs = np.zeros(S.TU), np.zeros(S.TU), []
    for t in acq['tpos']:
        a = int(round(t)) - S.TNULL + 600
        nul_p += np.abs(np.fft.fft(x[a:a + S.TU])) ** 2
        b = int(round(t)) + S.TS_ + S.TG - 24
        dat_p += np.abs(np.fft.fft(x[b:b + S.TU])) ** 2
        Y = np.fft.fft(x[int(round(t)) + S.TG - 24:int(round(t)) + S.TG - 24 + S.TU] *
                       np.exp(-2j * np.pi * acq['cfo_hz'] / S.FS * np.arange(S.TU)))
        hs.append(np.abs(np.fft.ifft(O.cir(Y)[1] * WIN)) ** 2)   # Hann over 1536 carriers
    nb = nul_p[O.BIN]; med = np.median(nb)
    tii = np.where(nb > 10 * med)[0]
    tii_k = O.KIDX[tii]
    noise_in = np.median(nb)                       # robust against TII carriers
    snr_null = 10 * np.log10(np.mean(dat_p[O.BIN]) / noise_in - 1)
    h = np.roll(np.mean(hs, 0), 24)               # sample 24 = window advance -> main path
    hd = 10 * np.log10(h / h.max())
    pk = [i for i in range(1, 600) if h[i] >= h[i - 1] and h[i] >= h[i + 1] and hd[i] > -25]
    pk = sorted(pk, key=lambda i: -h[i])[:6]
    echoes = [(round((i - int(np.argmax(h))) / S.FS * 1e6, 2), round(float(hd[i]), 1)) for i in pk]
    return dict(mer_dqpsk_db=round(float(mer), 2), car_mer_p10_db=round(float(np.percentile(car_mer, 10)), 2), snr_null_db=round(float(snr_null), 2),
                sym_mer_min=round(float(min(sym_mer)), 2), sym_mer_max=round(float(max(sym_mer)), 2),
                sym_mer_worst_l=int(2 + np.argmin(sym_mer)), echoes_us_db=echoes,
                tii_carriers=[int(k) for k in tii_k], null_inband_to_signal_db=round(float(10 * np.log10(noise_in / np.mean(dat_p[O.BIN]))), 2))


def tii_decode(ks):
    """EN §14.8 (Mode I): carrier pairs (k, k+1), k = -768 + 2c + 48b + 384q; pattern of b -> main id
    🟡 (main id = rank of the 4-of-8 pattern in ascending order, table assumed, not checked)."""
    ks = [k for k in ks if k < 0 and (k + 1) in ks or k > 0 and (k + 1) in ks]
    if not ks:
        return None
    rel = np.array([(k + 768) if k < 0 else (k + 767) for k in ks])
    c = sorted(set((rel % 48) // 2))
    b = sorted(set((rel % 384) // 48))
    pats = sorted(v for v in range(256) if bin(v).count('1') == 4)
    pat = sum(1 << (7 - bi) for bi in b)
    return dict(comb_c=c, b=b, main_id=pats.index(pat) if pat in pats else None)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--sid', default='0xD864')
    ap.add_argument('--wav', default=f'{SCR}/dab_audio.wav')
    ap.add_argument('--img', default=SCR)
    ap.add_argument('--json', default=f'{SCR}/dab_run.json')
    a = ap.parse_args()
    T = {}
    t = time.time(); x = O.load(); acq = O.acquire(x); T['sync'] = time.time() - t
    assert np.all(np.diff(acq['frame_no']) == 1)
    print(f"frames {len(acq['starts'])}, null depth {acq['depth_db']:.1f} dB, CFO {acq['cfo_hz']:.1f} Hz "
          f"({acq['cfo_ppm']:+.3f} ppm), SCO {acq['sco_ppm']:+.3f} ppm, timing residual rms {np.std(acq['timing_resid']):.3f} sa")
    t = time.time(); soft_all, pts_all, nfull = O.demod_frames(x, acq); T['demod_full'] = time.time() - t
    E, fm = decode_fic(soft_all)
    print(f"FIC: FIB CRC {fm['fib_ok']}/{fm['fib_total']}, pre-Viterbi BER {fm['fic_previt_ber']:.2e}")
    lt = E.time
    print(f"Ensemble 0x{E.eid:04X} '{E.label[1].strip()}', ECC 0x{E.ecc:02X}, LTO {E.lto:+.1f} h, "
          f"UTC {lt}, FIGs seen {sorted(E.figs)}")
    rows = []
    for sid, comps in sorted(E.services.items(), key=lambda kv: E.labels.get(kv[0], '~')):
        for c in comps:
            sc = E.subch.get(c['subch'], {})
            kind = {0: 'audio', 1: 'stream data', 3: 'packet data'}.get(c['tmid'])
            ty = 'DAB+' if c['tmid'] == 0 and c['ty'] == 63 else ('DAB MP2' if c['tmid'] == 0 and c['ty'] == 0 else kind)
            rows.append(dict(sid=f'0x{sid:X}', label=(E.labels.get(sid) or '').strip(), type=ty,
                             subch=c['subch'] if c['tmid'] != 3 else None, rate=sc.get('rate'), prot=sc.get('prot'),
                             cu=(sc.get('start'), sc.get('size')) if c['tmid'] != 3 else None,
                             pty=F.PTY_NAMES[E.pty[sid]] if sid in E.pty and E.pty[sid] < 30 else None))
            print('  ', rows[-1])
    meas = measure(x, acq, soft_all, pts_all)
    meas['tii'] = tii_decode(meas['tii_carriers'])
    print('measure:', meas)
    sid = int(a.sid, 16)
    sc = E.subch[E.services[sid][0]['subch']]
    syms = P.needed_symbols(sc['start'], sc['size'])
    del soft_all, pts_all
    t = time.time(); soft, _, nsel = O.demod_frames(x, acq, syms=syms); T['demod_sel'] = time.time() - t
    print(f"service {E.labels[sid].strip()}: CU {sc['start']}+{sc['size']}, data symbols {syms}, FFT/frame {nsel} of {nfull}")
    pcm, pad = [], P.PadDecoder()
    t = time.time(); m, hdr = decode_service(soft, sc, pcm, pad); T['msc'] = time.time() - t
    print('superframe header:', hdr)
    print('msc:', m)
    if pcm:
        import scipy.io.wavfile as W
        audio = np.concatenate(pcm)
        sr = m['aac_info'][0]
        W.write(a.wav, sr, audio[:sr * 10])
        print(f"WAV {a.wav}: {min(len(audio), sr * 10) / sr:.1f} s, {sr} Hz, {audio.shape[1]} ch, "
              f"peak {np.abs(audio).max()}, rms {np.sqrt(np.mean(audio.astype(float) ** 2)):.0f}")
    print('DLS:', pad.dls)
    if pad.dlplus and pad.dls:
        names = {1: 'ITEM.TITLE', 4: 'ITEM.ARTIST', 31: 'STATIONNAME.LONG', 32: 'PROGRAMME.NOW'}
        print('DL+:', [(names.get(t, t), pad.dls[-1][st:st + ln + 1]) for t, st, ln in pad.dlplus[-1]])
    print('PAD stats:', pad.stats, 'MOT objects:', {k: (v.get('ctype'), v.get('name'), v.get('bodysize'),
                                                       len(v['body'])) for k, v in pad.mot.items()})
    for tid, name, ctype, ln, body in pad.images[:1]:
        ext = {1: 'jpg', 3: 'png'}.get(ctype[1], 'bin')
        p = f"{a.img}/dab_slide.{ext}"
        open(p, 'wb').write(body)
        print(f"image {p}: {ln} bytes, name {name}, type {ctype}")
    print('times s:', {k: round(v, 2) for k, v in T.items()})
    json.dump(dict(acq={k: acq[k] for k in ('cfo_hz', 'cfo_ppm', 'sco_ppm', 'depth_db')}, fic=fm, services=rows,
                   time=str(lt), measure=meas, msc=m, hdr=hdr, dls=pad.dls, dlplus=pad.dlplus, pad=pad.stats,
                   images=[(i[1], i[2], i[3]) for i in pad.images], fft_per_frame=(nsel, nfull)),
              open(a.json, 'w'), default=lambda o: o.item() if hasattr(o, 'item') else str(o), indent=1)


if __name__ == '__main__':
    main()
