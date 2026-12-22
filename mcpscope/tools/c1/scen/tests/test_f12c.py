"""F1.2-V: the bench scenarios do not lose data and do not give a false "window"; the "up-down-up" scenario. The link is a substitute
(FakeLink: delay lines with position counting, the counter and a stream frame by a given "real" delay), no device."""
import json
import os
import struct

import pytest

from mcpscope.tools.c1.ref import s1ref as R
from mcpscope.tools.c1.scen import run as RUN, scenarios as S
from mcpscope.tools.l1 import link as L


class FakeLink(L.Link):
    """Line PE0 (0x0104 bit 3, read 0x0120) and a lane line (0x0103, read 0x0110): position 0…127 with end stops. The error-free window
    — by the real delay real(pos): zone — (lo, hi). mirror — the real delay = 127 − position (reversed sign).
    hyst — {position: errors}, acts only when moving down (disagreement of the passes). bad_header — header corruption."""

    def __init__(self, zone=(30, 100), mirror=False, hyst=None, bad_header=False, jump_zone=None):
        self.pos = {'pe0': 64, 'lane': 64}
        self.zone, self.mirror, self.hyst, self.bad_header, self.jump_zone = zone, mirror, hyst or {}, bad_header, jump_zone
        self.regs = {}
        self.buf = b''
        self.down = False
        self.cmds = []

    def real(self, pos):
        return PCLK127 - pos if self.mirror else pos

    def request(self, cmd, payload=b'', timeout=None):
        self.cmds.append((cmd, payload))
        if cmd == S.REGW16:
            a = struct.unpack_from('<H', payload)[0]
            for v in payload[2:]:
                self.w(a, v)
            return b''
        if cmd == S.REGR16:
            a, n = struct.unpack('<HB', payload)
            return bytes(self.r(a + i) for i in range(n))
        if cmd == S.TB_SET:
            ksps = struct.unpack_from('<I', payload)[0]
            return struct.pack('<II B 2s 2s B H H I', ksps, ksps * 1000 // 10, 0, b'\0\0', b'\0\0', 0, 5, 0, 0)
        if cmd == S.CAPTURE:
            return self.capture(payload[0], struct.unpack_from('<I', payload, 4)[0])
        if cmd == S.MEM_READ:
            a, n = struct.unpack('<II', payload)
            return self.buf[a - S.CAP_BUF_LO:a - S.CAP_BUF_LO + n]
        raise AssertionError('unexpected command 0x%04X' % cmd)

    def w(self, a, v):
        if a in (0x0104, 0x0103):
            key = 'pe0' if a == 0x0104 else 'lane'
            d = 1 if v & 0x80 else -1
            self.down = d < 0
            self.pos[key] = min(PCLK127, max(0, self.pos[key] + d))
        else:
            self.regs[a] = v

    def r(self, a):
        if a == 0x0120:
            return self.pos['pe0']
        if a == 0x0110:
            return self.pos['lane']
        if a == 0x0106:
            return 0
        if a == 0x0030 + 4:
            return 0x19
        if a == 0x0A32:
            return 0
        if 0x0108 <= a <= 0x010F:
            return a - 0x0108
        return self.regs.get(a, 0)

    def capture(self, mode, lines):
        n = lines * S.CSI_LINE
        if mode == 0x03:
            lo, hi = self.zone
            key = 'pe0'
            real = self.real(self.pos[key])
            bad = self.hyst.get(self.pos[key], 0) if self.down else 0
            b = bytearray((i & 0xFF) for i in range(n))
            if not lo <= real <= hi or bad:
                for i in range(7, n, 61):
                    b[i] ^= 0x40
            self.buf = bytes(b)
        else:
            h = R.Header(kind=R.FRAME_STREAM, flags=0, frame_no=0, ts_word=7, src_idx=0, shift=0, event_word=0xFFFF).to_bytes()
            if self.bad_header:
                h = bytes([h[0] & ~0x40]) + h[1:]
            p = self.pos['lane']
            hdr = h if self.regs.get(0x0A07) else b''
            data = bytearray(100 + (i % 7) for i in range(n - len(hdr)))
            if self.jump_zone and not self.jump_zone[0] <= p <= self.jump_zone[1]:
                for i in range(3, len(data), 50):
                    data[i] = 250
            self.buf = hdr + bytes(data)
        return struct.pack('<8II', S.CAP_BUF_LO, n, lines, 0, 0, 0, 0, mode, 1)


PCLK127 = S.PCLK_MAX


def ctx_for(tmp, **kw):
    c = S.Ctx(writes=True, build=1, log=lambda s: None, out_dir=str(tmp) if tmp else None, **kw)
    c.admitted = True
    return c


def read(p):
    return json.load(open(p))


# ---------------------------------------------------------------- 1. the table and raw bytes — to a file before evaluation
def test_sweep_files_written_before_verdict(tmp_path):
    fk = FakeLink()
    ctx = ctx_for(tmp_path, freqs=(850000,))
    r = S.s_window_all(fk, ctx)
    up = read(tmp_path / 'sweep_850000_up.json')
    assert [x['k'] for x in up['rows']] == list(range(0, 128, 4))
    bad = next(x for x in up['rows'] if x['err'])
    assert len(bad['raw']['head']) == 128 and len(bad['raw']['around']) == 128 and bad['raw']['first_err'] is not None
    clean = next(x for x in up['rows'] if not x['err'])
    assert clean['raw']['first_err'] is None
    tsv = (tmp_path / 'sweep_850000_up.tsv').read_text().splitlines()
    assert tsv[0].startswith('k\tpos\terrors') and len(tsv) == 33
    assert (tmp_path / 'sweep_850000_down.json').exists() and (tmp_path / 'sweep_850000_inside.json').exists()
    assert r.ok is True


def test_step_json_written_on_refusal(tmp_path):
    fk = FakeLink(zone=(200, 300))                         # no window
    ctx = ctx_for(tmp_path, freqs=(850000,))
    res = S.run(fk, ctx, ('window_all',))
    assert res[0].ok is False
    j = read(tmp_path / 'step_window_all.json')
    assert j['ok'] is False and j['data']['850000']['up']


def test_step_json_written_on_exception(tmp_path):
    class Boom(FakeLink):
        def capture(self, mode, lines):
            raise RuntimeError('link drop')
    ctx = ctx_for(tmp_path, freqs=(850000,))
    res = S.run(Boom(), ctx, ('window_all',))
    assert res[0].ok is False and 'link drop' in res[0].steps[-1][1]
    assert read(tmp_path / 'step_window_all.json')['ok'] is False


# ---------------------------------------------------------------- 2. the reverse pass
def test_window_both_passes_agree_is_accepted(tmp_path):
    ctx = ctx_for(tmp_path, freqs=(850000,))
    r = S.s_window_all(FakeLink(), ctx)
    assert r.ok is True and ctx.windows[850000] == dict(lo=32, hi=100)
    assert r.data[850000]['diff'] == []


def test_window_passes_differ_is_refusal_not_inside_errors(tmp_path):
    fk = FakeLink(hyst={40: 5, 44: 5, 48: 5})           # errors at these positions going down, none going up
    ctx = ctx_for(tmp_path, freqs=(850000,))
    r = S.s_window_all(fk, ctx)
    txt = ' '.join(t for _, t in r.steps)
    assert r.ok is False and 'at different positions' in txt and 'window NOT accepted' in txt
    assert 'inside the window' not in txt and 850000 not in ctx.windows
    assert r.data[850000]['diff'] == [40, 44, 48]
    assert not (tmp_path / 'sweep_850000_inside.json').exists()      # we do not go inside a window that does not exist
    assert (tmp_path / 'sweep_850000_down.json').exists()            # and what was captured is saved


def test_edge_rare_errors_in_one_pass_accepted_shift_refused():
    """F2-R4: device 0xF2EA, 1000: at 108 — 2 glitches up and 0 down (window edge, rare glitches) — the window 0…104
    is accepted; frequent glitches of one pass at the edge or a disagreement beyond the edge (a table shift) — still a refusal."""
    up = {k: 0 for k in range(0, 108, 4)}; up.update({108: 2, 112: 86, 116: 272, 120: 1799, 124: 21498})
    dn = dict(up); dn.update({108: 0, 112: 78, 116: 298, 120: 1785, 124: 21502})
    best = S.clean_ranges([dict(k=k, err=max(up[k], dn[k])) for k in up])
    assert best == (0, 104) and S.edge_split(up, dn, best, 4, [108]) == ([108], [])
    assert S.edge_split({**up, 108: 40}, dn, best, 4, [108]) == ([], [108])          # 40 and 0 — not a single rate
    up2 = {**up, 100: 3}                                                                   # a glitch of one pass inside
    best2 = S.clean_ranges([dict(k=k, err=max(up2[k], dn[k])) for k in up2])
    assert S.edge_split(up2, dn, best2, 4, [100, 108]) == ([], [100, 108])
    assert S.edge_split({**up, 112: 0}, dn, best, 4, [108, 112]) == ([], [108, 112])  # outside, both do not glitch — not an edge


# ---------------------------------------------------------------- 3. S1Violation → a failed step; lanes do not run after a window failure
def test_lane_frame_violation_is_fault_not_exception():
    fk = FakeLink(bad_header=True)
    fk.regs[0x0A07] = 1
    f = S.lane_frame(fk, 0)
    assert isinstance(f, S.LaneFault) and '06 23' in f.raw.hex(' ')


def test_s_lanes_header_fault_is_failed_step_and_cleans_up(tmp_path):
    fk = FakeLink(bad_header=True)
    fk.request = _gen_ok(fk)
    ctx = ctx_for(tmp_path)
    ctx.log = lambda s: None
    res = S.s_lanes(fk, ctx)
    assert res.ok is False and 'lane frame not accepted' in res.steps[-1][1]
    assert fk.regs[0x0A07] == 0 and fk.regs[0x0A01] == 0
    assert read(tmp_path / 'lanes_fault.json')['lane'] == 0
    assert any(c == S.GEN_OFF for c, _ in fk.cmds)


def _gen_ok(fk):
    inner = fk.request

    def req(cmd, payload=b'', timeout=None):
        if cmd in (S.GEN_SINE, S.GEN_OFF):
            fk.cmds.append((cmd, payload))
        if cmd == S.GEN_SINE:
            return struct.pack('<III', 1, 1000, 3)
        if cmd == S.GEN_OFF:
            return b''
        if cmd == S.FPGA_STATUS:
            return bytes(200)
        if cmd == S.TB_GET:
            return struct.pack('<II', 950000, 95000000) + bytes(40)
        return inner(cmd, payload, timeout)
    return req


def test_lanes_not_started_after_window_refusal(tmp_path):
    fk = FakeLink(zone=(200, 300))
    ctx = ctx_for(tmp_path, freqs=(850000,))
    res = S.run(fk, ctx, ('window_all', 'lanes'))
    assert res[0].ok is False and res[1].ok is None and 'not run' in res[1].steps[0][1]
    assert not any(c in (S.GEN_SINE,) for c, _ in fk.cmds)
    assert read(tmp_path / 'step_lanes.json')['data']['skipped']


def test_lanes_started_after_window_ok(tmp_path):
    fk = FakeLink()
    fk.request = _gen_ok(fk)
    ctx = ctx_for(tmp_path, freqs=(850000,))
    res = S.run(fk, ctx, ('window_all', 'lanes'))
    assert res[0].ok is True
    assert any(c == S.GEN_SINE for c, _ in fk.cmds)


# ---------------------------------------------------------------- 4. parse_header prints the received bytes
def test_parse_header_prints_received_bytes():
    h = R.Header(kind=R.FRAME_STREAM, flags=0, frame_no=0, ts_word=1, src_idx=0, shift=0, event_word=0xFFFF).to_bytes()
    b = bytes([0x06]) + h[1:]
    with pytest.raises(R.S1Violation) as e:
        R.parse_header(b)
    t = str(e.value)
    assert 'received 06 23' in t and 'expected 46 23' in t
    c = bytearray(h)
    c[15] ^= 0x80
    with pytest.raises(R.S1Violation) as e:
        R.parse_header(bytes(c))
    t = str(e.value)
    assert ('received %02X' % c[15]) in t and ('gives %02X' % h[15]) in t and bytes(c).hex(' ') in t
    with pytest.raises(R.S1Violation, match='received 3'):
        R.parse_header(b'\x46\x23\x11')


# ---------------------------------------------------------------- 5. "up-down-up"
def test_updown_needs_out_dir():
    r = S.s_updown(FakeLink(), ctx_for(None))
    assert r.ok is False and 'run folder' in r.steps[0][1]


def test_updown_files_and_equal_passes(tmp_path):
    fk = FakeLink()
    ctx = ctx_for(tmp_path, freqs=(850000, 950000, 1000000))
    r = S.s_updown(fk, ctx, lines=1)
    assert r.ok is True, r.steps
    for f in (850000, 950000, 1000000):
        for t in ('pe0', 'lane'):
            for p in ('up1', 'down', 'up2'):
                d = read(tmp_path / ('updown_%s_%d_%s.json' % (t, f, p)))
                assert len(d['rows']) == 128 and d['rows'][0]['raw']['head']
            c = r.data['%d_%s' % (f, t)]['compare']
            assert all(v['differ'] == 0 for v in c.values())
    txt = ' '.join(t for _, t in r.steps)
    assert 'the same' in txt and 'valid' not in txt
    # only delay steps and captures: no disk, no other registers
    ports = {struct.unpack_from('<H', p)[0] for c, p in fk.cmds if c == S.REGW16}
    assert ports <= {0x0103, 0x0104, 0x0A01, 0x0A07}
    assert {c for c, _ in fk.cmds} <= {S.REGW16, S.REGR16, S.TB_SET, S.CAPTURE, S.MEM_READ}
    assert fk.regs[0x0A01] == 0 and fk.regs[0x0A07] == 0


def test_updown_first_pass_goes_to_zero_and_counts_steps(tmp_path):
    fk = FakeLink()
    r = S.s_updown(fk, ctx_for(tmp_path, freqs=(850000,)), lines=1, targets=('pe0',))
    up1 = read(tmp_path / 'updown_pe0_850000_up1.json')
    assert [x['pos'] for x in up1['rows']] == list(range(128)) and up1['zero']['pos'] == 0
    down = read(tmp_path / 'updown_pe0_850000_down.json')
    assert [x['pos'] for x in down['rows']] == list(range(127, -1, -1))
    assert r.ok is True


def test_updown_mirror_reported_as_data(tmp_path):
    """A device where one of the passes is mirrored: in FakeLink the "later" sign changes between up1 and down/up2 (the read — by
    position, the real delay — 127 − position for the down pass and the second up pass)."""
    class Flip(FakeLink):
        def real(self, pos):
            return PCLK127 - pos if self.flipped else pos

        def capture(self, mode, lines):
            if self.pos['pe0'] == PCLK127 and getattr(self, 'seen_top', False) is False:
                self.seen_top = True
                self.flipped = True
            return super().capture(mode, lines)
    fk = Flip(zone=(0, 40))
    fk.flipped = False
    r = S.s_updown(fk, ctx_for(tmp_path, freqs=(850000,)), lines=1, targets=('pe0',))
    c = r.data['850000_pe0']
    assert c['compare']['down~up2']['differ'] == 0               # the passes after the flip are the same between themselves
    assert c['compare']['up1~down']['differ'] > 0                # but not with the first
    txt = ' '.join(t for _, t in r.steps)
    assert 'different' in txt or 'mirrored' in txt


def test_updown_lane_metric_and_raw(tmp_path):
    fk = FakeLink(jump_zone=(50, 80))
    r = S.s_updown(fk, ctx_for(tmp_path, freqs=(850000,)), lines=1, targets=('lane',))
    d = read(tmp_path / 'updown_lane_850000_up1.json')
    assert any(x['err'] for x in d['rows']) and any(not x['err'] for x in d['rows'])
    bad = next(x for x in d['rows'] if x['err'])
    assert bad['raw']['first_err'] is not None and bad['raw']['around']
    assert r.ok is True


def test_updown_cli_refusals():
    with pytest.raises(SystemExit, match='Wi-Fi only'):
        RUN.main(['--port', 'usb', '--updown'], env={})
    with pytest.raises(SystemExit, match='--yes-f1'):
        RUN.main(['--port', 'wifi', '--updown'], env={'DPOS_WIFI_PASS': 'x'})
    with pytest.raises(SystemExit, match='out-dir'):
        RUN.main(['--port', 'model', '--updown'])


def test_updown_on_model_pe0_only_is_data(tmp_path):
    """Model (the real C1TEST + the FPGA design model): PE0 — a series of three passes is written; the model does not model lane 0x0103."""
    from mcpscope.tools.c1.scen import model as M
    m = M.ModelLink()
    try:
        ctx = S.Ctx(writes=True, build=M.MODEL_BUILD, log=lambda s: None, out_dir=str(tmp_path), freqs=(850000,))
        res = S.run(m, ctx, ('ident', 'updown'), updown=dict(lines=1, targets=('pe0',)))
    finally:
        m.close()
    assert res[1].ok is True, res[1].steps
    assert read(tmp_path / 'updown_pe0_850000_up1.json')['rows'][127]['pos'] == 127
