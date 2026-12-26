#!/usr/bin/env python3
"""C1 scenarios on the model, over Wi-Fi (default) or over USB (only explicitly).

    python3 -m mcpscope.tools.c1.scen.run [--port wifi[:HOST[:PORT]]] [--scenarios ident,caps,…] [--wait 30]   (Wi-Fi — default)
    python3 -m mcpscope.tools.c1.scen.run --port wifi --scenarios soak --duration 3600
    python3 -m mcpscope.tools.c1.scen.run --port model [--design family|stock|none] [--scenarios ident,caps,…]
    python3 -m mcpscope.tools.c1.scen.run --port usb  [--scenarios ident,caps,power,loader] [--json FILE]     (fallback path, explicit)

V1 (2026-11-29): Wi-Fi is the default; the ESP module address — `HOST` in `--port wifi:HOST`, otherwise `DPOS_ESP_HOST`, otherwise the name `dpos-esp` (none — an error
with a hint); before the first access — waiting for the ESP module link up to `--wait` seconds (`tools/wifi/connect.py`; `--wait 0` — do not wait).

Link to the device — through the L1 and L4 stage tools without changing them: USB — `mcpscope/tools/l1/link.DposLink`, Wi-Fi —
`mcpscope/tools/l4/wifi_link.open_link` (TCP 5350, `DPOSAUTH`); the ESP module password — only from the `DPOS_WIFI_PASS` environment variable, it is not
on the command line, in the log or in the output. On the device the scenarios do not write FPGA registers and do not capture
(scenarios.py, rules at the beginning): `--writes` is allowed only with the model. Exit: 0 — no scenario "failed".

F1 (task F1-B): `--f1-step N` (2…5) — the scenarios of step N of the F1 plan (`scenarios.F1_STEPS`). On the device they write FPGA design registers,
so the device needs together `--f1-step`, `--build 0xNNNN` (BASE build number from the gate record) and `--yes-f1`; run them only
after the first load by the `firstload` scenario (snapshot matched) and by the agreed list. Step 4 "lane order
after five loads" — `--lanes-file FILE` (the series accumulates in a file on the PC). F1.3-A: `--lane-sign` — step sign of an ADC lane line from the sine (separate scenario); `--f1-step N --only NAMES` — part of the step scenarios.
Step 5 on the device — questions to the person at the screen.
USB of the test app — transport `usb2` (interface 0, finding No. 156)."""
import argparse
import json
import os
import sys
import time

_ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..', '..'))
if _ROOT not in sys.path:
    sys.path.insert(0, _ROOT)
from mcpscope.tools.c1.scen import scenarios as S  # noqa: E402
from mcpscope.tools.c1.scen import calrx as CX  # noqa: E402
from mcpscope.tools.c1.scen import callane as CL  # noqa: E402  (F2-T: lanecal, f2_buscor)
from mcpscope.tools.c1.scen import f2frame  # noqa: E402,F401  (F2: scenarios f2_depth, f2_prepost, f2_modes, f2_place in S.ALL)


def open_port(port, design, env, wait_s=30.0):
    if port == 'model':
        from mcpscope.tools.c1.scen import model as M
        d = {'family': M.D_FAMILY, 'stock': M.D_STOCK, 'none': M.D_NONE}[design]
        return M.ModelLink(design=d), M.MODEL_BUILD if d == M.D_FAMILY else 0
    if port == 'usb':
        from mcpscope.tools.l1 import link as L
        return L.DposLink('usb2'), 0                  # No. 156: C1TEST has one interface 0 (transport usb2)
    if port.startswith('wifi'):
        from mcpscope.tools.l4 import wifi_link as W
        from mcpscope.tools.wifi import connect as C
        from mcpscope.tools.m0 import modhttp as H
        pw = H.env_password(env)                      # '' — set and empty: the module is set up without a password
        if pw is None:
            raise SystemExit(H.NO_PASS_HINT)
        try:
            cfg = C.make_cfg(env, ':'.join(port.split(':')[1:]) or None, wait_s=wait_s)
            C.wait_ready(cfg, print)
        except C.ConfigError as e:
            raise SystemExit(str(e))
        except (C.NotReady, C.ModuleAuth) as e:
            raise SystemExit('ESP MODULE NOT READY: %s. Nothing sent to the device.' % e)
        host, wport = cfg.host, cfg.tcp_port
        # WifiLink without WifiPolicy: the WifiPolicy policy is a loader rule (per the loader spec: no USB_MODE and ESP_* over Wi-Fi); the
        # app has no such ban, and its USB is switched on only by the USB_MODE command (per the app protocol spec)
        return W.WifiLink(host, wport, bytearray(pw.encode('utf-8'))), 0
    raise SystemExit('port: model | usb | wifi[:HOST[:PORT]]')


def main(argv=None, env=None):
    env = os.environ if env is None else env
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--port', default='wifi', help='wifi[:HOST[:PORT]] (default) | model | usb (fallback path, only explicitly)')
    ap.add_argument('--wait', type=float, default=30.0, help='Wi-Fi: how long to wait for the ESP module link after power-on, s (0 — do not wait)')
    ap.add_argument('--design', default='family', choices=('family', 'stock', 'none'), help='model only')
    ap.add_argument('--scenarios', default=','.join(S.ORDER))
    ap.add_argument('--writes', action='store_true', help='register writes and capture — model only')
    ap.add_argument('--build', type=lambda s: int(s, 0), help='family build number for FPGA_ARM')
    ap.add_argument('--duration', type=float, default=3600.0, help='soak: seconds')
    ap.add_argument('--period', type=float, default=5.0, help='soak: exchange period, s')
    ap.add_argument('--json', help='result to a JSON file')
    ap.add_argument('--f1-step', type=int, choices=sorted(S.F1_STEPS), help='F1: step scenarios (2…5)')
    ap.add_argument('--yes-f1', action='store_true', help='F1 on the device: FPGA design writes by the agreed list')
    ap.add_argument('--updown', action='store_true', help='F1.2-V: "up-down-up" at 850/950/1000 (PE0 and lane 0x0103), '
                    'Wi-Fi only (or the model), requires --build, --yes-f1 and --out-dir')
    ap.add_argument('--lane-sign', action='store_true', help='F1.3-A: step sign of an ADC lane line from the sine (0x0103, position 0x0110+L); '
                    'separate from the general order; requires --out-dir and (on the device) --build, --yes-f1; the clock is already set (--f1-step 2)')
    ap.add_argument('--ls-n', type=int, default=64, help='--lane-sign: line steps in one direction (64·30 ps = 1.92 samples at 1 GS/s; 8…120)')
    ap.add_argument('--ls-reps', type=int, default=3, help='--lane-sign: repeats of the δ capture at each position (2…10)')
    ap.add_argument('--lane-window', action='store_true', help='F1.3-G: lane data line window — number of glitched samples by position '
                    'of the counter 0x0110+L, down/up/down passes with step --lw-step; separate; requires --out-dir and (on the device) --build, --yes-f1')
    ap.add_argument('--lw-lane', type=int, help='--lane-window: one lane 0…7 (default all)')
    ap.add_argument('--lw-step', type=int, default=8, help='--lane-window: position step, 2…32 (default 8)')
    ap.add_argument('--lw-reps', type=int, default=2, help='--lane-window: frames per position, 1…6 (default 2)')
    ap.add_argument('--lw-rate', type=int, choices=(800000, 850000, 950000, 1000000),
                    help='--lane-window: ADC clock, kS/s (set by TB_SET, as in C-18); without the parameter the clock is not changed and must already be set (--f1-step 2); the previous clock is not restored after the scenario')
    ap.add_argument('--lw-edge', type=lambda x: int(x, 0), help='--lane-window: receive edge per lane, 0x00…0xFF, register 0x0100 (lane bit: 0 — Q0, 1 — Q1); '
                    'the previous value is read before the measurement and restored after; without the parameter 0x0100 is not touched')
    ap.add_argument('--lw-verified', help='--lane-window: file with builds whose line sign is verified (verified_signs.json format) — added to the default list; '
                    'without a matching build the result is a refusal "line sign not verified (No. 252)", no proposals')
    ap.add_argument('--rxcal', action='store_true', help='F1.4-K: app RXCAL calibration (0x0012), default parameters, waiting with polling, '
                    'answer parsing; separate; requires --out-dir, --rx-write OR --rx-cal-absent and (on the device) --build, --yes-f1')
    ap.add_argument('--rx-write', action='store_true', help='--rxcal: a calibration file write is expected (folder /apps/C1TEST/CAL/ exists)')
    ap.add_argument('--rx-cal-absent', action='store_true', help='--rxcal without --rx-write: no CAL/ folder (checked by --cal-dir check); the protocol cannot '
                    '"not write" — if the folder exists, the file will be written')
    ap.add_argument('--rx-max-wait', type=float, default=CX.MAX_WAIT_S, help='--rxcal: longer than this (s) — stop with op 2 (default 900)')
    ap.add_argument('--rx-poll', type=float, default=CX.POLL_S, help='--rxcal: state polling period, s (at least 1)')
    ap.add_argument('--rx-step', type=int, choices=(1, 2, 4, 8), help='--rxcal: sweep step (without the parameter — the app default, 4)')
    ap.add_argument('--rx-reps', type=int, choices=(1, 2, 3, 4), help='--rxcal: frames per position (app default, 2)')
    ap.add_argument('--rx-duty', choices=('4/4', '3/5'), help='--rxcal: ADC clock duty during capture (F2-U5; written to calibration section 1); '
                    'without the parameter — the FPGA design reset value (3/5)')
    ap.add_argument('--lanecal', action='store_true', help='F2-T: LANECAL lane offset and gain calibration (0x0013) on the FAST FPGA design, waiting with '
                    'polling, parsing; separate; requires --out-dir and (on the device) --build, --yes-f1; RXCAL at 850/950/1000 — before it')
    ap.add_argument('--lc-frames', type=int, choices=range(1, 9), help='--lanecal: frames per lane (app default, 4)')
    ap.add_argument('--rx-pairs', type=int, choices=range(1, 33), metavar='1..32', help='--rxcal: K3 frame pairs per lane per round (app default, 16)')
    ap.add_argument('--cal-dir', choices=('check', 'create'), help='F1.4-K: folder /apps/C1TEST/CAL/ via the loader (not the app!) over Wi-Fi: '
                    'check — read only; create — MKDIR of an empty folder (requires --yes and DPOS_ROLLOUT_OK=1); requires --out-dir')
    ap.add_argument('--yes', action='store_true', help='--cal-dir create: execute (without it — the list only)')
    ap.add_argument('--f2', action='store_true', help='F2-E: FAST FPGA design scenarios on an admitted FPGA design — ident (FPGA_ARM), f2_depth (C-3), '
                    'f2_prepost (C-4), f2_modes (C-12), f2_place (C-10), f2_req (V-2), f2_series (mode 6), f2_hold (mode 7), f2_lanes (mask 0x0130 by word w128), f2_buscor (lane correction: requires LANECAL); the clock is already set '
                    '(--f1-step 2); on the device requires --build 0xNNNN (FAST from the gate record) and --yes-f1; a part — --only')
    ap.add_argument('--f2-duty', help='F2-U4: ADC clock duties, comma-separated (0 = 4/4, 1 = 5/3, 2 = 3/5), e.g. 2,0,1,2 — '
                    'SINAD and ±8 per lane on a sine (scenario f2_duty; 0x0101 at the end — the previous one); the clock is already set; on the device --build, --yes-f1')
    ap.add_argument('--f2-duty-n', type=int, default=4, help='--f2-duty: frames per duty (1…16)')
    ap.add_argument('--f2-duty-rate', type=int, help='--f2-duty: clock kS/s (800000/850000/950000/1000000) — TB_SET before the sweep')
    ap.add_argument('--f2-shift', help='F2-U6 (E1/E2): clock shifts of all lanes, in taps, comma-separated, e.g. 0,-60,-30,30,0 (scenario '
                    'f2_clkshift; data — the opposite way; everything restored at the end); clock — --f2-shift-rate; on the device --build, --yes-f1')
    ap.add_argument('--f2-shift-combos', default='2:0,0:0,2:1', help='--f2-shift: pairs 0x0101:0x0102 (2 = 3/5, 0 = 4/4), default 2:0,0:0,2:1')
    ap.add_argument('--f2-shift-n', type=int, default=8, help='--f2-shift: frames per point (1…16)')
    ap.add_argument('--f2-shift-rate', type=int, help='--f2-shift: clock kS/s (800000/850000/950000/1000000) — TB_SET before the experiment')
    ap.add_argument('--f2-place-n', type=int, default=1000, help='--f2: C-10 frames (default 1000)')
    ap.add_argument('--only', help='F1: keep only these of the step scenarios (comma-separated), e.g. ident,lanes — for loads 2…5 '
                    'of step (4) without a repeated window; writes still only with --yes-f1')
    ap.add_argument('--out-dir', help='run folder: tables and raw bytes are written here before evaluation (for the device — default '
                    'mcpscope/runs/F1.2/<time>)')
    ap.add_argument('--lanes-reps', type=int, default=1, help='lanes: stream frames per lane (1…12; default 1 — as before); δ per frame '
                    'and jumps by 8 (F1.3 analysis G1) — in the output')
    ap.add_argument('--lanes-file', help='F1 step 4: file of the load series (on the PC)')
    a = ap.parse_args(argv)
    if not 1 <= a.lanes_reps <= 12:
        raise SystemExit('--lanes-reps 1…12')
    if a.f1_step:
        a.scenarios = ','.join(('ident',) + tuple(n for n in S.F1_STEPS[a.f1_step] if n != 'ident'))   # admission — first
        if a.port != 'model':
            if not (a.yes_f1 and a.build):
                raise SystemExit('F1 on the device: requires --build 0xNNNN (BASE from the gate record) and --yes-f1 (consent list)')
            a.writes = True
    if a.f2:
        if a.f1_step:
            raise SystemExit('--f2 runs separately from --f1-step')
        # F2-T4: f2_buscor — in the full --f2 (last: requires LANECAL at this clock; without it the scenario fails — that is what is checked)
        a.scenarios = ','.join(('ident',) + f2frame.F2_ORDER + ('f2_lanes', 'f2_buscor'))
        if a.port != 'model':
            if not (a.yes_f1 and a.build):
                raise SystemExit('--f2 on the device: requires --build 0xNNNN (FAST from the gate record) and --yes-f1 (consent list)')
            a.writes = True
    if a.f2_shift:
        if a.f1_step or a.f2 or a.f2_duty:
            raise SystemExit('--f2-shift runs separately (without --f1-step, --f2, --f2-duty)')
        a.scenarios = 'ident,f2_clkshift'
        if a.port != 'model':
            if not (a.yes_f1 and a.build):
                raise SystemExit('--f2-shift on the device: requires --build 0xNNNN (FAST) and --yes-f1 (consent list)')
            a.writes = True
    if a.f2_duty:
        if a.f1_step or a.f2:
            raise SystemExit('--f2-duty runs separately (without --f1-step and --f2)')
        if not 1 <= a.f2_duty_n <= 16:
            raise SystemExit('--f2-duty-n: 1…16')
        a.scenarios = 'ident,f2_duty'
        if a.port != 'model':
            if not (a.yes_f1 and a.build):
                raise SystemExit('--f2-duty on the device: requires --build 0xNNNN (FAST) and --yes-f1 (consent list)')
            a.writes = True
    if a.updown:
        if not (a.port == 'model' or a.port.startswith('wifi')):
            raise SystemExit('"up-down-up": Wi-Fi only (USB — not here)')
        if a.port == 'model' and not a.out_dir:
            raise SystemExit('"up-down-up": requires --out-dir (data are written to a file before evaluation)')
        if a.port != 'model':
            if not (a.yes_f1 and a.build and a.out_dir):
                raise SystemExit('"up-down-up" on the device: requires --build 0xNNNN, --yes-f1 (consent list) and --out-dir')
            a.writes = True
        a.scenarios = ','.join(S.F12_STEPS['updown'])
    if a.lane_sign:
        if a.updown or a.f1_step:
            raise SystemExit('--lane-sign runs separately: without --updown and --f1-step')
        if not (a.port == 'model' or a.port.startswith('wifi')):
            raise SystemExit('--lane-sign: Wi-Fi only (USB — not here)')
        if not (8 <= a.ls_n <= 120 and 2 <= a.ls_reps <= 10):
            raise SystemExit('--lane-sign: --ls-n 8…120, --ls-reps 2…10')
        if not a.out_dir:
            raise SystemExit('--lane-sign: requires --out-dir (frames are written to a file before evaluation)')
        if a.port != 'model':
            if not (a.yes_f1 and a.build):
                raise SystemExit('--lane-sign on the device: requires --build 0xNNNN and --yes-f1 (consent list)')
            a.writes = True
        a.scenarios = ','.join(S.F13_STEPS['lane_sign'])
    if a.lane_window:
        if a.updown or a.f1_step or a.lane_sign:
            raise SystemExit('--lane-window runs separately: without --updown, --f1-step and --lane-sign')
        if not (a.port == 'model' or a.port.startswith('wifi')):
            raise SystemExit('--lane-window: Wi-Fi only (USB — not here)')
        if not (2 <= a.lw_step <= 32 and 1 <= a.lw_reps <= 6 and (a.lw_lane is None or 0 <= a.lw_lane <= 7)):
            raise SystemExit('--lane-window: --lw-step 2…32, --lw-reps 1…6, --lw-lane 0…7')
        if a.lw_edge is not None and not 0 <= a.lw_edge <= 0xFF:
            raise SystemExit('--lw-edge: 0x00…0xFF')
        if not a.out_dir:
            raise SystemExit('--lane-window: requires --out-dir (frames are written to a file before evaluation)')
        if a.port != 'model':
            if not (a.yes_f1 and a.build):
                raise SystemExit('--lane-window on the device: requires --build 0xNNNN and --yes-f1 (consent list)')
            a.writes = True
        a.scenarios = ','.join(S.F13_STEPS['lane_window'])
    if a.cal_dir:
        if a.rxcal or a.lane_window or a.lane_sign or a.updown or a.f1_step:
            raise SystemExit('--cal-dir runs separately (loader, not the app)')
        if not (a.port == 'model' or a.port.startswith('wifi')):
            raise SystemExit('--cal-dir: Wi-Fi only (USB — not here)')
        if not a.out_dir:
            raise SystemExit('--cal-dir: requires --out-dir (log)')
        link, _ = open_port(a.port, a.design, env, a.wait)
        try:
            return CX.cal_dir(link, a.cal_dir, a.out_dir, yes=a.yes, env=env)
        finally:
            if hasattr(link, 'wipe'):
                link.wipe()
            link.close()
    if a.rxcal:
        if a.updown or a.f1_step or a.lane_sign or a.lane_window:
            raise SystemExit('--rxcal runs separately')
        if not (a.port == 'model' or a.port.startswith('wifi')):
            raise SystemExit('--rxcal: Wi-Fi only (USB — not here)')
        if not a.out_dir:
            raise SystemExit('--rxcal: requires --out-dir (raw bytes and log)')
        if a.rx_write == a.rx_cal_absent:
            raise SystemExit('--rxcal: exactly one of --rx-write (CAL/ exists, the file will be written) and --rx-cal-absent (no CAL/, no write expected)')
        if a.rx_poll < 1 or a.rx_max_wait < 10:
            raise SystemExit('--rxcal: --rx-poll ≥ 1 s, --rx-max-wait ≥ 10 s')
        if a.port != 'model':
            if not (a.yes_f1 and a.build):
                raise SystemExit('--rxcal on the device: requires --build 0xNNNN and --yes-f1 (consent list)')
            a.writes = True
        a.scenarios = ','.join(CX.RX_STEPS['rxcal'])
    if a.lanecal:
        if a.updown or a.f1_step or a.lane_sign or a.lane_window or a.rxcal or a.f2:
            raise SystemExit('--lanecal runs separately')
        if not (a.port == 'model' or a.port.startswith('wifi')):
            raise SystemExit('--lanecal: Wi-Fi only (USB — not here)')
        if not a.out_dir:
            raise SystemExit('--lanecal: requires --out-dir (log)')
        if a.port != 'model':
            if not (a.yes_f1 and a.build):
                raise SystemExit('--lanecal on the device: requires --build 0xNNNN and --yes-f1 (consent list)')
            a.writes = True
        a.scenarios = ','.join(CL.LC_STEPS['lanecal'])
    names = [n for n in a.scenarios.split(',') if n]
    if a.only:
        keep = ['ident'] + [n for n in a.only.split(',') if n and n != 'ident']   # admission (FPGA_ARM) — always first
        if not (a.f1_step or a.f2) or [n for n in keep if n not in names]:
            raise SystemExit('--only: only with --f1-step or --f2 and only from their scenarios: %s' % ', '.join(names))
        names = [n for n in names if n in keep]
    bad = [n for n in names if n not in S.ALL]
    if bad:
        raise SystemExit('no such scenarios: %s; available: %s' % (bad, ', '.join(S.ALL)))
    if a.writes and a.port != 'model' and not ((a.f1_step or a.f2 or a.f2_duty or a.f2_shift or a.updown or a.lane_sign or a.lane_window or a.rxcal or a.lanecal) and a.yes_f1):
        raise SystemExit('FPGA register writes on the device are not done in C1 (scenarios.py): --writes only with --port model')
    out_dir = a.out_dir
    if out_dir is None and a.port != 'model' and (a.f1_step or a.f2 or a.f2_duty or a.f2_shift or a.updown or a.lane_sign or a.lane_window or a.rxcal):
        out_dir = os.path.join(_ROOT, 'mcpscope', 'runs', 'F1.2', time.strftime('%Y%m%d-%H%M%S'))
    link, mbuild = open_port(a.port, a.design, env, a.wait)
    ctx = S.Ctx(writes=a.writes or a.port == 'model', build=a.build if a.build is not None else mbuild, device=a.port != 'model',
                lanes_file=a.lanes_file, lanes_reps=a.lanes_reps, out_dir=out_dir, ask=(lambda q: input(q + ' ')) if a.port != 'model' else None)
    try:
        res = S.run(link, ctx, names, soak=dict(duration_s=a.duration, period_s=a.period), f2_place=dict(n=a.f2_place_n),
                    f2_duty=dict(duties=tuple(int(x) for x in a.f2_duty.split(',')) if a.f2_duty else (2,), n=a.f2_duty_n, rate=a.f2_duty_rate),
                    f2_clkshift=dict(shifts=tuple(int(x) for x in a.f2_shift.split(',')) if a.f2_shift else (0,), n=a.f2_shift_n, rate=a.f2_shift_rate,
                                     combos=tuple(tuple(int(y) for y in x.split(':')) for x in a.f2_shift_combos.split(','))),
                    lane_sign=dict(n=a.ls_n, reps=a.ls_reps),
                    lanecal=dict(frames=a.lc_frames),
                    rxcal=dict(write=a.rx_write, cal_absent=a.rx_cal_absent, step=a.rx_step, reps=a.rx_reps, pairs=a.rx_pairs, duty=a.rx_duty, max_wait=a.rx_max_wait, poll_s=a.rx_poll),
                    lane_window=dict(step=a.lw_step, reps=a.lw_reps, rate=a.lw_rate, edge=a.lw_edge, verified=a.lw_verified, lanes=(a.lw_lane,) if a.lw_lane is not None else tuple(range(8))))
    finally:
        if hasattr(link, 'wipe'):
            link.wipe()
        link.close()
    if a.json:
        with open(a.json, 'w') as f:
            json.dump([dict(name=r.name, ok=r.ok, steps=r.steps, data=r.data) for r in res], f, ensure_ascii=False, indent=1,
                      default=str)
    print('RESULT:', ', '.join(repr(r) for r in res))
    return 1 if any(r.ok is False for r in res) else 0


if __name__ == '__main__':
    sys.exit(main())
