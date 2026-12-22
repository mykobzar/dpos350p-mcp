"""Lane state after loading the FPGA design (T-060): one load = one measurement — on a signal
(sine from the device's generator: δ6, k, per-clock lane shifts, glitches) and separately on a flat line (generator off: which lane
produces glitches); optionally — a frequency change there and back (TB_SET, the stock command) and k again. Nothing is written to the
FPGA registers except the stock generator on/off (SineSource: GEN_OFF/GEN_CLK1/waveform). The operator reloads the design;
load records accumulate in the series folder, the summary table and conclusions are printed over all loads of the series.

The device — through `Backend` (the real `DeviceBackend` below; in tests a fake one with a given k)."""
import glob
import json
import os
import time

import numpy as np

from . import calproc as C
from . import lanephase as LP

RATE = 950_000_000
TB_ALT_KSPS = 1_000_000
TB_HOME_KSPS = 950_000


class Backend:
    """What the measurement needs from the device."""

    def battery(self):                 # → level 0..10; BatteryLow at ≤ 2 (item 19)
        raise NotImplementedError

    def gen_off(self):                 # switch the generator output off (always safe to call)
        raise NotImplementedError

    def gen_on(self, freq_hz):         # sine on CH1; → dict description
        raise NotImplementedError

    def frames(self, n):               # P1 series → (n, 8, 6140) u8; capture stopped after it
        raise NotImplementedError

    def tb_set(self, ksps):
        raise NotImplementedError


class DeviceBackend(Backend):
    def __init__(self, bare, run, src, ch=0, vdiv=7, log=print):
        self.b, self.run, self.src, self.ch, self.vdiv, self.log = bare, run, src, ch, vdiv, log

    def prepare(self):
        C.single_channel(self.run, self.ch)
        self.run.step('vdiv', 'V/div %d (probe 1X)' % self.vdiv, self.run.relay, self.b.ch_set, self.ch, vdiv=self.vdiv)

    def battery(self):
        return self.run.check_battery(force=True)['battery_level']

    def gen_off(self):
        self.b.req(C.GEN_OFF)

    def gen_on(self, freq_hz):
        return self.src.set(self.run, freq_hz, 6 * C.vdiv_volts(self.vdiv))

    def frames(self, n):
        self.run.tick()
        return C.p1_frames(self.b.d, n)

    def tb_set(self, ksps):
        self.run.relay(self.b.tb_set, ksps, 0xFF)
        time.sleep(C.RATE_SETTLE_S)


def _phase_of_frames(L, rate):
    res = C.lanes_from_frames(L, rate)
    return res, dict(res['phase'], freq_hz=res['stats'].get('freq_hz'), frames=int(L.shape[0]))


def measure_load(be, tag, freq=1.1e6, n_flat=16, n_sig=32, tb=True, log=print, usercode=None):
    """One load → (record dict, frames dict name → array). The generator is always switched off at the end (also on error); after a
    frequency change the rate is returned to 950 000."""
    rec = dict(tag=tag, time=time.strftime('%Y-%m-%d %H:%M:%S'), usercode=usercode, freq_hz=freq, battery=[], steps=[])
    fr = {}
    tb_touched = False
    try:
        rec['battery'].append(be.battery())
        log('battery %d/10' % rec['battery'][-1])
        be.gen_off()
        log('1. flat line (generator off): %d frames' % n_flat)
        Lf = be.frames(n_flat)
        fr['flat'] = Lf
        sh = LP.glitch_share(Lf)
        sk = LP.sick_lane(sh)
        sk['quiet'] = LP.flat_quiet(Lf)
        rec['flat'] = sk
        log('   glitches per lane, %%: %s; sick lane: %s; input %s' % (
            ' '.join('%.1f' % (100 * v) for v in sh), sk['lane'] if sk['lane'] is not None else 'none', 'quiet' if sk['quiet'] else 'NOT quiet (signal present?)'))
        rec['battery'].append(be.battery())
        log('2. sine %.6g Hz: %d frames' % (freq, n_sig))
        rec['gen'] = be.gen_on(freq)
        Ls = be.frames(n_sig)
        fr['signal'] = Ls
        res, ph = _phase_of_frames(Ls, RATE)
        rec['signal'] = ph
        log('   ' + _phase_text(ph))
        if tb:
            rec['battery'].append(be.battery())
            log('3. frequency change there and back: %d → %d kSa/s' % (TB_HOME_KSPS, TB_ALT_KSPS))
            tb_touched = True
            be.tb_set(TB_ALT_KSPS)
            La = be.frames(n_sig)
            fr['tb_alt'] = La
            _, pa = _phase_of_frames(La, TB_ALT_KSPS * 1000)
            be.tb_set(TB_HOME_KSPS)
            tb_touched = False
            Lb = be.frames(n_sig)
            fr['tb_back'] = Lb
            _, pb = _phase_of_frames(Lb, RATE)
            ch = None
            if ph.get('ok') and pb.get('ok') and ph['k'] is not None and pb['k'] is not None:
                ch = ph['k'] != pb['k']
            rec['tb'] = dict(k_before=ph.get('k'), k_alt=pa.get('k'), k_back=pb.get('k'), d6_alt=pa.get('d6'), d6_back=pb.get('d6'),
                             changed=bool(ch) if ch is not None else None, same=phases_same_or_none(ph, pb))
            log('   k before %s, at %d: %s, back %s → %s' % (ph.get('k'), TB_ALT_KSPS, pa.get('k'), pb.get('k'),
                'CHANGED' if ch else ('same' if ch is False else 'undetermined')))
        rec['ok'] = True
    except BaseException as e:      # noqa: BLE001 — both a disconnect and Ctrl-C: first return the device to its initial state
        rec['ok'] = False
        rec['error'] = '%s: %s' % (type(e).__name__, e)
        raise
    finally:
        rec['restore'] = {}
        for name, fn in (('gen_off', be.gen_off),
                         ('tb_home', (lambda: be.tb_set(TB_HOME_KSPS)) if tb_touched else None)):
            if fn is None:
                continue
            try:
                fn()
                rec['restore'][name] = 'ok'
            except Exception as e2:  # noqa: BLE001
                rec['restore'][name] = 'FAILED: %s' % e2
                log('WARNING: %s: %s' % (name, e2))
        be_src = getattr(be, 'src', None)
        if be_src is not None:
            be_src.on = False
    return rec, fr


def phases_same_or_none(a, b):
    return LP.phases_same(a, b) if a.get('ok') and b.get('ok') else None


def _phase_text(p):
    if not p.get('ok'):
        return 'state: undetermined (no lane positions: a signal is needed)'
    return 'state k %s (δ6 %+.2f, to centre %.2f); per-clock lane shifts %s; unstable %s; glitches per lane %s' % (
        '?' if p['k'] is None else p['k'], p['d6'], p['k_dist'], p['shift8'], p['unstable'] or 'none', p['glitches'])


def save_load(outdir, rec, fr):
    os.makedirs(outdir, exist_ok=True)
    npz = os.path.join(outdir, rec['tag'] + '_frames.npz')
    if fr:
        np.savez_compressed(npz, **{k: np.asarray(v, np.uint8) for k, v in fr.items()})
        rec['frames_file'] = os.path.basename(npz)
    p = os.path.join(outdir, rec['tag'] + '.json')
    json.dump(C.to_jsonable(rec), open(p, 'w'), ensure_ascii=False, indent=1)
    return p


def load_series(outdir):
    out = []
    for p in sorted(glob.glob(os.path.join(outdir, '*.json')), key=os.path.getmtime):
        try:
            r = json.load(open(p))
        except ValueError:
            continue
        if isinstance(r, dict) and 'signal' in r and 'tag' in r:
            out.append(r)
    return out


def next_tag(outdir):
    return 'load%d' % (len(load_series(outdir)) + 1)


def report(loads, log=print):
    """Table over loads and conclusions; → list of conclusions."""
    log('--- summary over %d loads ---' % len(loads))
    for ln in LP.table(loads):
        log(ln)
    v = LP.verdicts(loads)
    for name, verdict, why in v:
        log('%-14s %s — %s' % (verdict.upper(), name, why))
    return v
