"""R4-v: model reference data (fm/model) for the C host tests. Synthetic gen.make_iq → IQ int16 (.cs16) + model output
rx.FmRx: state (.json), MPX (.mpx.f32, units of 75 kHz), audio (.aud.f32; stereo — L,R interleaved); RDS at bit level.
Reads the model and recordings only; output goes to scratchpad. Run: python3 -I dump_ref.py [OUT] [-j N]"""
import datetime as dt
import json
import os
import sys
from multiprocessing import Pool

import numpy as np

sys.path.insert(0, os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../model')))
import gen   # noqa: E402
import meas  # noqa: E402
import rds   # noqa: E402
import rx    # noqa: E402

OUT = '/tmp/radio-scratch/fmc'
TRUTH = gen.default_groups()

# name: (make_iq parameters, FmRx parameters, save MPX)
CASES = {
    's20':      (dict(fs=300e3, dur=8.0, cn_db=20, L='noise', R='noise'), {}, True),
    'sep':      (dict(fs=300e3, dur=3.0, cn_db=45, L='tone', R='silence'), dict(out='stereo', stereo_mode='force'), True),
    'sep_l20':  (dict(fs=300e3, dur=2.5, cn_db=20, L='tone', R='silence'), dict(out='stereo', stereo_mode='force'), False),
    'foffp':    (dict(fs=300e3, dur=6.0, cn_db=30, f_off=10e3, stereo=False, L='tone'), {}, False),
    'foffm':    (dict(fs=300e3, dur=6.0, cn_db=30, f_off=-10e3, stereo=False, L='tone'), {}, False),
    'fs250':    (dict(fs=250e3, dur=6.0, cn_db=25), {}, False),
    'fs400':    (dict(fs=400e3, dur=6.0, cn_db=25), {}, False),
    'quad':     (dict(fs=300e3, dur=6.0, cn_db=25, rds_phase_deg=90), {}, False),
    'mono':     (dict(fs=300e3, dur=6.0, cn_db=25, stereo=False), {}, False),
    'bl_hi':    (dict(fs=300e3, dur=4.0, cn_db=45, L='noise', R='noise'), {}, False),
    'bl_lo':    (dict(fs=300e3, dur=4.0, cn_db=12, L='noise', R='noise'), {}, False),
    'mono_cn10': (dict(fs=300e3, dur=2.5, cn_db=10, stereo=False, L='tone'), {}, False),
    'mp_clean': (dict(fs=300e3, dur=3.0, cn_db=30, L='noise', R='noise'), {}, False),
    'mp':       (dict(fs=300e3, dur=3.0, cn_db=30, L='noise', R='noise', multipath=(5.0, -6.0, 40.0)), {}, False),
    'adj':      (dict(fs=300e3, dur=6.0, cn_db=30, adj=[(200e3, 0.0), (-400e3, 20.0)]), {}, False),
    'cic':      (dict(fs=300e3, dur=6.0, cn_db=25, ddc='cic'), dict(cic_comp=5), False),
    'adc':      (dict(fs=300e3, dur=3.0, adc_dbfs=-35.0, stereo=False, L='silence'), {}, False),
    'dev':      (dict(fs=300e3, dur=3.0, cn_db=50, stereo=False, L='tone', rds_lvl=0), {}, False),
    # input as from the FPGA DDC: 600 kS/s → in C ÷2 by half-band to 300k (the model cannot work at 600k directly: taking 300k of the same on-air signal is not possible)
    'in600':    (dict(fs=600e3, dur=6.0, cn_db=20, L='noise', R='noise'), None, False),
    'in600adj': (dict(fs=600e3, dur=6.0, cn_db=30, adj=[(200e3, 0.0), (-250e3, 10.0)]), None, False),
}
for cn in (10, 12, 13, 14, 15, 17, 20):     # RDS thresholds (as test_thresholds_coarse / sweep: seed 7, 10 s)
    CASES['thr%d' % cn] = (dict(fs=300e3, dur=10.0, cn_db=cn, L='noise', R='noise', seed=7), {}, False)


def status_json(st):
    st = dict(st)
    if st.get('ct'):
        st['ct'] = {k: str(v) for k, v in st['ct'].items()}
    return st


def run_case(name):
    kw, rxkw, want_mpx = CASES[name]
    iq, info = gen.make_iq(**kw)
    iq.astype('<i2').tofile(f'{OUT}/{name}.cs16')
    meta = dict(name=name, gen={k: v for k, v in kw.items()}, rx=rxkw, fs=kw['fs'], n=len(iq))
    if rxkw is not None:
        mp = []
        orig = rx.atan2_poly
        if want_mpx:
            def cap(y, x):
                a = orig(y, x)
                mp.append(a)
                return a
            rx.atan2_poly = cap
        a, r = rx.receive(iq, kw['fs'], **rxkw)
        rx.atan2_poly = orig
        st = status_json(r.status())
        nb = (kw['dur'] - 0.5) * rx.RDS_RATE / 26
        st['rds_eff'] = 1 - (r.rds.n_blocks - r.rds.n_uncorr) / nb
        st['rds_groups'] = r.rds.n_groups
        if rxkw.get('out') == 'stereo':
            st['sep_db'] = float(20 * np.log10(meas.tone_amp(a[0], 48e3, 1000) / meas.tone_amp(a[1], 48e3, 1000)))
            st['sinad_l'] = float(meas.sinad(a[0], 48e3, 1000))
            np.asarray(a.T, np.float32).tofile(f'{OUT}/{name}.aud.f32')
        else:
            if kw.get('L') == 'tone':
                st['sinad'] = float(meas.sinad(a, 48e3, 1000, skip=1.0 if kw.get('f_off') else 0.3))
                st['tone_amp'] = float(meas.tone_amp(a, 48e3, 1000))
            np.asarray(a, np.float32).tofile(f'{OUT}/{name}.aud.f32')
        if want_mpx:
            kd = kw['fs'] / (2 * np.pi * rx.DEV)
            (np.concatenate(mp) * kd).astype(np.float32).tofile(f'{OUT}/{name}.mpx.f32')
        meta['model'] = st
        meta['delay_model_s'] = r.rs.L / 2 / kw['fs']
    meta['info'] = {k: (float(v) if isinstance(v, (int, float, np.floating)) else v) for k, v in info.items()}
    with open(f'{OUT}/{name}.json', 'w') as f:
        json.dump(meta, f, indent=1, default=str, ensure_ascii=False)
    return name


def dump_bits():
    """RDS at bit level: as test_rds_codec_and_burst_correction / test_rt_ab_flag_clears_text."""
    g = rds.encode_groups(**TRUTH)
    bits = rds.groups_to_bits(g) * 2
    out = []
    d = rds.RdsDecoder()
    d.push_bits([0, 1, 1] + bits)
    out.append(('clean', [0, 1, 1] + bits, 2, d))
    rng = np.random.default_rng(5)
    for mb, L in ((2, 2), (5, 5)):
        b2 = list(bits)
        for start in range(26 * 8 + 3, len(b2) - 26, 26 * 3):
            for k in range(L):
                if k in (0, L - 1) or rng.random() < 0.5:
                    b2[start + k] ^= 1
        d = rds.RdsDecoder(max_burst=mb)
        d.push_bits(b2)
        out.append(('burst%d' % mb, b2, mb, d))
    t1 = dict(TRUTH, rt='First text', rt_ab=0)
    t2 = dict(TRUTH, rt='Second', rt_ab=1)
    b3 = rds.groups_to_bits(rds.encode_groups(**t1)) + rds.groups_to_bits(rds.encode_groups(**t2))
    d = rds.RdsDecoder()
    d.push_bits(b3)
    out.append(('rtab', b3, 2, d))
    # V6 (RADIO BOB on the device): a song with RT+ tags → station text. rtpchg: without the A/B flag, the tags are old (the station did not change them) —
    # the tags are not applied to the new text (the old logic gave ARTIST "OB! " and TITLE from the middle of words); rtpab: A/B change and
    # new tags — fields of the new text
    song = dict(TRUTH, rt='Jetzt: Asia - Is This The Life?', rtplus=[(4, 7, 4), (1, 14, 17)], rt_ab=0)
    slog = dict(TRUTH, rt='RADIO BOB! - DEUTSCHLANDS ROCKRADIO', rtplus=[(4, 7, 4), (1, 14, 17)], rt_ab=0)
    b5 = rds.groups_to_bits(rds.encode_groups(**song)) * 2 + rds.groups_to_bits(rds.encode_groups(**slog)) * 3
    d = rds.RdsDecoder()
    d.push_bits(rds.groups_to_bits(rds.encode_groups(**song)) * 2)
    assert d.rtplus == {'ITEM.ARTIST': 'Asia', 'ITEM.TITLE': 'Is This The Life?'}, d.rtplus
    d = rds.RdsDecoder()
    d.push_bits(b5)
    assert d.rt == slog['rt'] and d.rtplus == {}, (d.rt, d.rtplus)
    out.append(('rtpchg', b5, 2, d))
    # R4-r-2 (review R4r-5): each RT+ tag rule — with its own case (a mutant without this rule gives a different result)
    gb = rds.groups_to_bits
    A = dict(TRUTH, rt='Abba - Waterloo', rtplus=[(4, 0, 4), (1, 7, 8)], rt_ab=0)
    ga = rds.encode_groups(**A)
    fill = [g for g in ga if g[1] >> 12 == 0][:3]             # three 0A groups at the end — the last needed group is surely decoded

    def pick(groups, gt, seg=None):
        return next(g for g in groups if g[1] >> 12 == gt and (seg is None or (g[1] & 0xF) == seg))
    #  rtpnoab: text changed without A/B, tags are no longer sent; the old ones would fit the word boundaries ("Blur" / "Song 2 x") —
    #           cleared only by the rule "a confirmed character replacement clears the tags"
    B0 = dict(TRUTH, rt='Blur - Song 2 x!', rtplus=None, rt_ab=0)
    b7 = gb(ga) * 2 + gb(rds.encode_groups(**B0)) * 3
    d = rds.RdsDecoder(); d.push_bits(b7)
    assert d.rt == B0['rt'] and d.rtplus == {}, (d.rt, d.rtplus)
    out.append(('rtpnoab', b7, 2, d))
    #  rtpabst: the same with an A/B change — the rule "an A/B change clears the tags"
    B1 = dict(B0, rt_ab=1)
    b8 = gb(ga) * 2 + gb(rds.encode_groups(**B1)) * 3
    d = rds.RdsDecoder(); d.push_bits(b8)
    assert d.rt == B1['rt'] and d.rtplus == {}, (d.rt, d.rtplus)
    out.append(('rtpabst', b8, 2, d))
    #  rtppend: A/B change, the first chunk of the new text, then tags — the old text is still shown, tags on it would pass the boundaries:
    #           not applied only because of the rule "text is changing (rt_pend)"; the stream ends here
    C1 = dict(TRUTH, rt='Zzzz - Yyyyyyyy', rtplus=[(4, 0, 4), (1, 7, 8)], rt_ab=1)
    gc = rds.encode_groups(**C1)
    b9 = gb(ga) * 2 + gb([pick(gc, 2, 0), pick(gc, 11)] + fill)
    d = rds.RdsDecoder(); d.push_bits(b9)
    assert d.rt == A['rt'] and d.rtplus == {}, (d.rt, d.rtplus)
    out.append(('rtppend', b9, 2, d))
    #  rtpcand: without A/B the first chunk of another text arrived (candidate characters), then NEW tags (fields swapped, on
    #           the old text the boundaries pass) — not applied because of the rule "there is a candidate character": the fields stay old
    C0 = dict(TRUTH, rt='Zzzz - Yyyyyyyy', rtplus=[(4, 7, 8), (1, 0, 4)], rt_ab=0)
    gc0 = rds.encode_groups(**C0)
    b10 = gb(ga) * 2 + gb([pick(gc0, 2, 0), pick(gc0, 11)] + fill)
    d = rds.RdsDecoder(); d.push_bits(b10)
    assert d.rt == A['rt'] and d.rtplus == {'ITEM.ARTIST': 'Abba', 'ITEM.TITLE': 'Waterloo'}, (d.rt, d.rtplus)
    out.append(('rtpcand', b10, 2, d))
    song2 = dict(TRUTH, rt='Queen - Radio Ga Ga', rtplus=[(4, 0, 5), (1, 8, 11)], rt_ab=1)
    b6 = rds.groups_to_bits(rds.encode_groups(**song)) * 2 + rds.groups_to_bits(rds.encode_groups(**song2)) * 2
    d = rds.RdsDecoder()
    d.push_bits(b6)
    assert d.rtplus == {'ITEM.ARTIST': 'Queen', 'ITEM.TITLE': 'Radio Ga Ga'}, d.rtplus
    out.append(('rtpab', b6, 2, d))
    # random errors (BER 1e-2) — C counters checked against the model bit-exact
    b4 = np.array(bits * 2)
    b4 ^= (rng.random(len(b4)) < 0.01).astype(int)
    d = rds.RdsDecoder()
    d.push_bits(b4.tolist())
    out.append(('ber1e2', b4.tolist(), 2, d))
    with open(f'{OUT}/rds_bits.txt', 'w') as f:
        for nm, b, mb, d in out:
            f.write('%s %d %d\n%s\n' % (nm, mb, len(b), ''.join(map(str, b))))
            ct = d.ct
            f.write('pi=%s ps=%s|rt=%s|ab=%s|nb=%d|raw=%d|unc=%d|ng=%d|pty=%s|ct=%s|rtp=%s|af=%s\n' % (
                '%04X' % d.pi if d.pi is not None else '-', d.ps, d.rt, d.rt_ab, d.n_blocks, d.n_raw_err, d.n_uncorr,
                d.n_groups, d.pty, ('%s/%s/%s' % (ct['utc'].strftime('%Y-%m-%d %H:%M'), ct['local'].strftime('%Y-%m-%d %H:%M'),
                                                ct['offset_h'])) if ct else '-',
                ';'.join('%s=%s' % kv for kv in sorted(d.rtplus.items())), ','.join('%.1f' % x for x in sorted(d.af))))
    # MJD: dates from annex G
    with open(f'{OUT}/mjd.txt', 'w') as f:
        for y, m, dd in ((1990, 1, 1), (2000, 2, 29), (2026, 12, 18), (2030, 7, 4), (2050, 3, 1), (2026, 12, 31)):
            f.write('%d %d %d %d\n' % (rds.mjd_from_date(dt.date(y, m, dd)), y, m, dd))


def dump_filters():
    """Model taps for checking the filter computation in C (channel firwin2, MPX noise firwin, RDS matched filter)."""
    from scipy import signal
    with open(f'{OUT}/taps.txt', 'w') as f:
        for fs in (250e3, 300e3, 333333.3333333333, 400e3):
            f.write('ch %r %s\n' % (fs, ' '.join('%.17g' % v for v in rx.channel_taps(fs))))
            f.write('chcic5 %r %s\n' % (fs, ' '.join('%.17g' % v for v in rx.channel_taps(fs, cic_comp=5))))
            m = meas.RxMeas(fs, rx.channel_taps(fs))
            f.write('bp %r %s\n' % (fs, ' '.join('%.17g' % v for v in m.h_bp)))
            f.write('lp %r %s\n' % (fs, ' '.join('%.17g' % v for v in m.h_lp)))
            f.write('K %r %.10g %.10g %.10g %.10g\n' % (fs, m.Kbp, m.Km, m.Ks, m.bn))
        fs_r = 300e3 / 4 / 4
        mf = gen.rds_biphase_pulse(fs_r, span_bits=3.0)[::-1].copy()
        mf /= np.sum(mf ** 2)
        f.write('mf %r %s\n' % (fs_r, ' '.join('%.17g' % v for v in mf)))
        h = signal.firwin(75, 3000, fs=75e3, window=('kaiser', 7.0))
        f.write('r1 75000.0 %s\n' % ' '.join('%.17g' % v for v in h))


if __name__ == '__main__':
    args = [a for a in sys.argv[1:]]
    j = 6
    if '-j' in args:
        i = args.index('-j')
        j = int(args[i + 1])
        del args[i:i + 2]
    if args and not args[0].startswith('-'):
        OUT = args.pop(0)
    only = set(args)
    os.makedirs(OUT, exist_ok=True)
    dump_bits()
    dump_filters()
    names = [n for n in CASES if not only or n in only]
    with Pool(j) as p:
        for nm in p.imap_unordered(run_case, names):
            print('ok', nm, flush=True)
