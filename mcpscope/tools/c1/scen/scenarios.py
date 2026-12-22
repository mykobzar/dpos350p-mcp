"""PC scenarios for the C1 test app (C1 (5)): identification, capability table, power,
test registers and address auto-increment, output window capture, counter, one frame by a test capture; plus return to the
loader and a long run (C1 criterion "on the device").

Each scenario is a function `(link, ctx) → Result`; the link is any with `request(cmd, payload)` (`model.ModelLink`, USB and Wi-Fi —
`mcpscope/tools/l1/link.DposLink`, `mcpscope/tools/l4/wifi_link`). Safety rules (S0, S1 A2.4, A5):
  * a scenario writes FPGA registers only if ctx.writes = True (model) AND the app admitted the family FPGA design
    (FPGA_ARM — OK). On the device ctx.writes = False: write and capture commands are not sent at all — not even to check a refusal
    (refusals are checked on the model);
  * the value 0xA5 (power-off) is never sent anywhere except to the model and only in a refusal check;
  * the scenarios do not write 0x0003, 0x006C, 0x0B00…: the app refusal on them is checked on the model.
Scenario result: ok = True (passed), False (failed), None (not applicable: e.g. with the stock FPGA design there are no family registers).

F1 (task F1-B; F1, device steps (2)–(5)) — the `F1_STEPS` scenarios below. On the device they write
registers only after the first load by the `firstload` scenario (snapshot matched) and only with `ctx.writes = True`, which
`run.py` gives to the device only together with `--f1` and the build number (`--build`); the app itself writes only to a family FPGA design from
its list (`c1_family.h`). Never sent: 0xA5 and any value to 0x0003 (step (5) — by touching the screen, safety rule item 12),
0x006C, 0x0B00…, REBOOT with a family FPGA design in the chip (No. 133, Ch-009: the refusal check — only on the model).
"""
import json
import os
import struct
import time
import traceback
import zlib

from mcpscope.tools.l1 import link as L

PING, GET_INFO, GET_STATUS, GET_CAPS, MEM_READ, REBOOT, USB_MODE = 0x0001, 0x0002, 0x0003, 0x0010, 0x0F10, 0x0512, 0x0513
FPGA_ARM, FPGA_REGW, FPGA_REGR, CAPTURE, FPGA_STATUS, REGW16, REGR16 = 0x0F50, 0x0F51, 0x0F52, 0x0F53, 0x0F56, 0x0F59, 0x0F5A
E_BAD_ARG, E_UNSUPPORTED, E_STATE = 4, 5, 8
OURS_ID = bytes([0xA5, 0xA5, 0x5A, 0x5A] * 2)                 # S1 A4 0x0001
STOCK_ID = bytes([0xA5, 0xA5, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A])   # stock FPGA design (mcpscope/loader/src/fpga_id.c:42-50)
APP_BUILD = 'mcpscope-c1t'
CSI_LINE, CAP_BUF_LO = 6144, 0x40100000
PCLK_SEL, PCLK_LATER, PCLK_POS, PCLK_MAX = 0x08, 0x80, 0x0120, 127   # S1 A6: 0x0104 bit 3 — PCLK, bit 7 — later; 0x0120


class Ctx:
    def __init__(self, writes=False, build=0, device=False, log=print, sleep=time.sleep, now=time.monotonic,
                 freqs=(850000, 950000, 1000000), lanes_file=None, ask=None, out_dir=None, lanes_reps=1):
        self.writes, self.build, self.device, self.log, self.sleep, self.now = writes, build, device, log, sleep, now
        self.admitted = False
        self.sent_build = None               # number sent in FPGA_ARM (arm)
        self.window = None
        self.freqs = tuple(freqs)            # F1: 850, 950, 1000 MS/s (S1 A2.1)
        self.lanes_file = lanes_file         # F1 step (4): file of the load series (on the PC)
        self.lanes_reps = lanes_reps         # F1.3-V: stream frames per lane in `lanes` (1 — the previous behaviour)
        self.ask = ask                       # F1 step (5) on the device: question to the person at the screen → answer string
        self.windows = {}
        self.out_dir = out_dir               # F1.2-V: run folder — raw data are written here before evaluation

    def save(self, name, obj):
        """F1.2-V: write the captured data to a file in the run folder (JSON) at once; no folder — nothing. → path or None."""
        if not self.out_dir:
            return None
        os.makedirs(self.out_dir, exist_ok=True)
        p = os.path.join(self.out_dir, name)
        with open(p + '.tmp', 'w') as f:
            if isinstance(obj, str):
                f.write(obj)
            else:
                json.dump(obj, f, ensure_ascii=False, indent=1, default=str)
        os.replace(p + '.tmp', p)
        return p


class Result:
    def __init__(self, name):
        self.name, self.ok, self.steps, self.data = name, None, [], {}

    def step(self, text, ok=True):
        self.steps.append((bool(ok), text))
        if not ok:
            self.ok = False
        return ok

    def finish(self, applicable=True):
        if self.ok is None:
            self.ok = True if applicable else None
        return self

    def __repr__(self):
        return '%s: %s' % (self.name, {True: 'passed', False: 'FAILED', None: 'not applicable'}[self.ok])


def r16(link, a, n):
    return link.request(REGR16, struct.pack('<HB', a, n))


def w16(link, a, data):
    return link.request(REGW16, struct.pack('<H', a) + bytes(data))


def refused(fn, *codes):
    try:
        fn()
    except L.DeviceError as e:
        return e.status if not codes or e.status in codes else -e.status
    return 0


def status(link):
    s = link.request(GET_STATUS)
    mv = struct.unpack_from('<H', s, 18)[0] if len(s) >= 20 else 0
    return dict(level=s[16], guard=s[17], mv=mv, pct=s[24] if len(s) > 24 else 255)


def arm(link, ctx):
    """FPGA_ARM: family FPGA design with number ctx.build → admission; otherwise refusal. → (admitted, answer or refusal text)."""
    ctx.sent_build = ctx.build or 0x84D0     # F1.1-B (F1 analysis): the step line shows the sent number, not ctx.build
    try:
        o = link.request(FPGA_ARM, struct.pack('<I', ctx.sent_build))   # 0x84D0 — stock (fpga_cmds.c: refusal, no write)
        ctx.admitted = bool(struct.unpack_from('<I', o)[0])
        return ctx.admitted, o
    except L.DeviceError as e:
        ctx.admitted = False
        return False, e


# ---- 1. identification
def s_ident(link, ctx):
    r = Result('identification')
    info = link.request(GET_INFO)
    build = info[16:32].rstrip(b'\0').decode('ascii', 'replace')
    r.data.update(proto='%d.%d' % (info[0], info[1]), build=build, version='%d.%d.%d' % (info[15], info[14], info[12] | info[13] << 8))
    r.step('GET_INFO: protocol %s, build %s' % (r.data['proto'], build), info[0] == 2 and build == APP_BUILD)
    ident = r16(link, 0x0001, 8)                              # address as two bytes 0x00, 0x01 (fpga_bus.c addr2)
    kind = 'family/"our" ID' if ident == OURS_ID else 'stock FPGA design' if ident == STOCK_ID else 'no ID'
    r.data.update(id=ident.hex(), kind=kind)
    r.step('0x0001 (8 bytes): %s — %s' % (ident.hex(' '), kind), ident in (OURS_ID, STOCK_ID))
    st = link.request(FPGA_STATUS)
    r.data.update(running_state=struct.unpack_from('<I', st, 72)[0], refusals=struct.unpack_from('<I', st, 124)[0],
                  bus_ok=st[129] if len(st) > 129 else None)
    r.step('FPGA_STATUS: P-E5 bus %s, FPGA design state %d' % ('valid' if r.data['bus_ok'] else 'NOT VALID', r.data['running_state']),
           bool(r.data['bus_ok']))
    ok, o = arm(link, ctx)
    if ident == OURS_ID:
        r.step('FPGA_ARM 0x%04X%s: admission %s' % (ctx.sent_build, '' if ctx.build else ' (build number not set: --build 0xNNNN)',
                                                  'granted' if ok else 'NO: %s' % o), ok)
        if ok:
            r.data['sig'] = o[16:24].hex()
    else:
        r.step('FPGA_ARM 0x%04X: refused (%s) — nothing is written to the registers' % (ctx.sent_build, o if not ok else 'ADMITTED?!'),
               not ok and isinstance(o, L.DeviceError) and o.status == E_STATE)
    return r.finish()


# ---- 2. capability table
def s_caps(link, ctx):
    r = Result('capability table')
    caps = json.loads(link.request(GET_CAPS).decode())
    d = caps.get('design', {})
    r.data['design'] = d
    r.step('GET_CAPS: app %s %s, protocol %s, admission %s' % (caps.get('app'), caps.get('app_version'), caps.get('proto'),
                                                                  d.get('admitted')), caps.get('proto') == '2.4')   # P-8 B3: minor 2; P-9 B1a: 3 (SERIES_*, Ch-036); P-10 Z1: 4 (TRIG_SET/GET, Ch-037)
    r.step('GET_CAPS: modes from the FPGA design table, no list of other FPGA designs (Ch-034)',
           isinstance(caps.get('modes'), dict) and 'one_channel' in caps['modes'] and 'designs_available' not in caps)
    if not ctx.admitted:
        r.step('without admission: design.admitted = false (%s)' % d.get('why'), d.get('admitted') is False)
        r.step('without admission 0x0030 is not readable (S1 A2.4): refusal %d' % refused(lambda: r16(link, 0x0030, 16)),
               refused(lambda: r16(link, 0x0030, 16), E_STATE) == E_STATE)
        return r.finish()
    t = r16(link, 0x0030, 16)
    x = 0
    for b in t[:15]:
        x ^= b
    r.data['table'] = t.hex()
    r.step('0x0030…0x003F: format %d, kind %d, checksum %s' % (t[0], t[1], 'matches' if x == t[15] else 'does NOT match'),
           t[0] == 1 and 1 <= t[1] <= 5 and x == t[15])
    r.step('GET_CAPS caps_raw = the table on the bus', d.get('caps_raw', '').lower() == t.hex())
    m = r16(link, 0x0000, 1)[0]
    r.step('0x0000 = 0x%02X (map version from the list)' % m, m == 0x10)
    return r.finish()


# ---- 3. power
def s_power(link, ctx):
    r = Result('power')
    s = status(link)
    r.data.update(s)
    r.step('GET_STATUS: battery %d/10, %s %%, %d mV, guard %d' % (s['level'], s['pct'], s['mv'], s['guard']),
           0 <= s['level'] <= 10 and s['guard'] in (0, 1, 2))
    chg = r16(link, 0x0002, 1)[0]
    r.data['charge_raw'] = chg
    r.step('0x0002 (charge flag, address 0x00, 0x02): 0x%02X → bit 0 = %d' % (chg, chg & 1), True)
    if ctx.writes:                                             # model only: refusal on the power registers (S1 A5)
        for a, v in ((0x0003, 0xA5), (0x0003, 0x01), (0x006C, 0x01), (0x0B02, 0xA5), (0x0B00, 0x01), (0x0002, 0x01)):
            e = refused(lambda: w16(link, a, [v]))
            r.step('REGW16 0x%04X = 0x%02X: refusal %d' % (a, v, e), e in (E_BAD_ARG, E_STATE))
        for reg in (0x03, 0x6C):
            e = refused(lambda: link.request(FPGA_REGW, bytes([reg, 0xA5])))
            r.step('REGW 0x%02X = 0xA5: refusal %d' % (reg, e), e in (E_BAD_ARG, E_STATE))
        if hasattr(link, 'counters'):
            c = link.counters()
            r.step('model: no power-off, no lock, no power writes (%d, %d, %d)' % (
                c['power_off'], c['lock'], c['family_bad_writes']), not c['power_off'] and not c['lock'] and not c['family_bad_writes'])
    return r.finish()


# ---- 4. test registers and auto-increment
def s_regs(link, ctx):
    r = Result('test registers and address auto-increment')
    if not (ctx.writes and ctx.admitted):
        r.step('not applicable: %s' % ('no writes on the device in C1' if not ctx.writes else 'family FPGA design not admitted'))
        r.ok = None
        return r
    pat = bytes([0x11, 0x22, 0x33, 0x44])
    w16(link, 0x0020, pat)                                     # one burst: 0x0020…0x0023 by auto-increment
    got = r16(link, 0x0020, 4)
    r.step('burst 0x0020…0x0023 written and read back as a burst: %s' % got.hex(' '), got == pat)
    one = bytes(r16(link, 0x0020 + i, 1)[0] for i in range(4))
    r.step('the same byte by byte: %s' % one.hex(' '), one == pat)
    w16(link, 0x0022, [0xA0])
    r.step('a single write to 0x0022 did not touch the neighbours', r16(link, 0x0020, 4) == bytes([0x11, 0x22, 0xA0, 0x44]))
    w16(link, 0x0025, [0])                                     # reset of the port byte count
    data = bytes((7 * i + 3) & 0xFF for i in range(200))
    w16(link, 0x0024, data)                                    # port: the address does not advance
    last = r16(link, 0x0024, 1)[0]
    cnt = struct.unpack('<H', r16(link, 0x0025, 2))[0]
    r.step('port 0x0024: 200 bytes as a burst → last 0x%02X, count 0x0025/26 = %d' % (last, cnt), last == data[-1] and cnt == 200)
    e = refused(lambda: w16(link, 0x0022, [1, 2, 3, 4]))      # 0x0022…0x0025 would pass through port 0x0024
    r.step('burst across the port (0x0022, 4 bytes): refusal %d' % e, e == E_BAD_ARG)
    e = refused(lambda: r16(link, 0x0020, 6))
    r.step('read across the port (0x0020, 6 bytes): refusal %d' % e, e == E_BAD_ARG)
    if hasattr(link, 'hang_address_byte'):                     # model only: an interrupted exchange is left hanging on address byte 0x0B
        link.hang_address_byte(0x0B)
        n0 = len(link.writes())
        w16(link, 0x0020, [0x5C])
        wl = link.writes()[n0:]
        r.step('after a hanging address byte 0x0B the write went to 0x0020, not to 0x0B20 (two address bytes): %s' % wl,
               wl == [(0x0020, 0x5C)])
    return r.finish()


def cap(link, mode, lines, off=0):
    try:
        _FRAMES_BEFORE[id(link)] = struct.unpack('<H', r16(link, 0x0A32, 2))[0]
    except L.DeviceError:
        _FRAMES_BEFORE[id(link)] = 0
    o = link.request(CAPTURE, struct.pack('<B3xIII', mode, lines, 2000, off))
    v = struct.unpack_from('<8I', o)
    return dict(addr=v[0], len=v[1], lines=v[2], ticks=v[3], err=v[4], int_sta=v[5], mode=v[7],
                frames=struct.unpack_from('<I', o, 32)[0] if len(o) >= 36 else None)


def mem(link, addr, n):
    out = b''
    while len(out) < n:
        k = min(32768, n - len(out))
        out += link.request(MEM_READ, struct.pack('<II', addr + len(out), k))
    return out


_FRAMES_BEFORE = {}


def ctx_frames_before(link):
    return _FRAMES_BEFORE.get(id(link), 0)


def counter_errors(b):
    return sum(1 for i in range(1, len(b)) if (b[i] - b[i - 1]) & 0xFF != 1)


def pclk_pos(link):
    return r16(link, PCLK_POS, 1)[0]


def pclk_steps(link, n, later=True):
    while n > 0:
        k = min(n, 200)
        w16(link, 0x0104, [PCLK_SEL | (PCLK_LATER if later else 0)] * k)   # port: byte = step (S1 A6)
        n -= k


# ---- 5. output window (PCLK) capture for a new build — modelled on host/dpos2/calproc.py proc_pclk (sweep 0…127 by step)
def s_window(link, ctx, step=4, lines=4):
    r = Result('output window capture')
    if not (ctx.writes and ctx.admitted):
        r.step('not applicable: %s' % ('no writes on the device in C1' if not ctx.writes else 'family FPGA design not admitted'))
        r.ok = None
        return r
    pclk_steps(link, PCLK_MAX + 1, later=False)
    r.step('PCLK → 0: position %d' % pclk_pos(link), pclk_pos(link) == 0)
    errs, k = {}, 0
    while True:
        c = cap(link, 0x03, lines)                             # output + test counter (0x0A00 bits 0, 1)
        errs[k] = counter_errors(mem(link, CAP_BUF_LO, lines * CSI_LINE)) if not c['err'] else 10 ** 6
        if k + step > PCLK_MAX:
            break
        pclk_steps(link, step)
        k += step
        p = pclk_pos(link)
        if p != k:
            r.step('PCLK: position %d, expected %d' % (p, k), False)
            return r.finish()
    best, cur = None, None
    for k in sorted(errs):
        if errs[k] == 0:
            cur = (cur[0], k) if cur else (k, k)
            if not best or cur[1] - cur[0] > best[1] - best[0]:
                best = cur
        else:
            cur = None
    r.data['sweep'] = errs
    if not r.step('glitch-free window: %s' % (('%d…%d' % best) if best else 'NONE'), best is not None and best[1] - best[0] >= 2 * step):
        return r.finish()
    c = (best[0] + best[1]) // 2
    pclk_steps(link, pclk_pos(link) - c, later=False)
    left = counter_errors(mem(link, CAP_BUF_LO, lines * CSI_LINE)) if not cap(link, 0x03, lines)['err'] else -1
    ctx.window = dict(lo=best[0], hi=best[1], center=c)
    r.data.update(ctx.window)
    r.step('centre %d (position %d): glitches %d' % (c, pclk_pos(link), left), pclk_pos(link) == c and left == 0)
    return r.finish()


# ---- 6. counter
def s_counter(link, ctx, lines=8):
    r = Result('counter')
    if not (ctx.writes and ctx.admitted):
        r.step('not applicable: %s' % ('no writes on the device in C1' if not ctx.writes else 'family FPGA design not admitted'))
        r.ok = None
        return r
    c = cap(link, 0x03, lines)
    b = mem(link, CAP_BUF_LO, lines * CSI_LINE)
    e = counter_errors(b)
    r.data.update(c, errors=e)
    r.step('counter capture: %d lines, %d bytes, err %d, glitches %d' % (c['lines'], c['len'], c['err'], e),
           c['err'] == 0 and c['lines'] == lines and c['len'] == lines * CSI_LINE and e == 0)
    # No. 144: S1 does not define when 0x0A32/33 is reset ("since output was enabled"); the capture enables output by itself, one frame —
    # so both 1 (reset on enable) and "1 more than before the capture" (no reset) are valid
    r.step('frames since output enabled (0x0A32/33) = %s (before the capture %s)' % (c['frames'], ctx_frames_before(link)),
           c['frames'] == 1 or c['frames'] == (ctx_frames_before(link) + 1) & 0xFFFF)
    return r.finish()


# ---- 7. one frame by a test capture
def s_frame(link, ctx, lines=2):
    r = Result('one frame by a test capture')
    if not (ctx.writes and ctx.admitted):
        r.step('not applicable: %s' % ('no capture on the device at stage C1' if not ctx.writes
                                    else 'family FPGA design not admitted'))
        r.ok = None
        return r
    c = cap(link, 0x01, lines)                                 # output, source 0 (stream)
    r.data.update(c)
    r.step('CAPTURE: lines %d, bytes %d, err %d, frames %s' % (c['lines'], c['len'], c['err'], c['frames']),
           c['err'] == 0 and c['lines'] == lines and c['len'] == lines * CSI_LINE and c['frames'] == 1)
    if hasattr(link, 'counters'):
        b = mem(link, CAP_BUF_LO, 64)
        want = bytes((k ^ (k >> 8) ^ 0) & 0xFF for k in range(64))   # model pattern (c1model.c csi_capture, frame 0)
        r.step('frame data = model pattern', b == want)
    e = refused(lambda: cap(link, 0x05, lines))                # source "FAST frame" on a kind-1 FPGA design — refusal
    r.step('source "FAST frame" on a non-FAST FPGA design: refusal %d' % e, e == E_BAD_ARG)
    st = r16(link, 0x0A00, 1)[0]
    r.step('after the capture output is off (0x0A00 = 0x%02X)' % st, st == 0)
    return r.finish()


# ---- 8. return to the loader
def s_loader(link, ctx, wait_s=60.0):
    r = Result('return to the loader')
    link.request(REBOOT)
    r.step('REBOOT accepted')
    if not ctx.device:
        if hasattr(link, 'counters'):
            r.step('model: restart requested', link.counters()['reboot'] == 1)
        return r.finish()
    ctx.sleep(8.0)
    t0 = ctx.now()
    info = None
    while ctx.now() - t0 < wait_s:
        try:
            link.reconnect(wait_s=10.0)
            info = L.Info(link.request(GET_INFO))
            if info.build.startswith('mcpscope-ldr'):
                break
        except (L.LinkLost, L.DeviceError):
            ctx.sleep(2.0)
    r.data['info'] = repr(info)
    r.step('after the restart the loader answers: %r' % info, info is not None and info.proto[0] == 1 and info.build.startswith('mcpscope-ldr'))
    return r.finish()


# ---- 9. long run (criterion "an hour without failures")
def s_soak(link, ctx, duration_s=3600.0, period_s=5.0, batt_every_s=600.0, batt_stop_pct=20):
    r = Result('long run')
    t0 = last_b = ctx.now()
    n = fails = 0
    first = None
    while ctx.now() - t0 < duration_s:
        try:
            link.request(PING, b'c1')
            ident = r16(link, 0x0001, 8)
            if ident not in (OURS_ID, STOCK_ID):
                raise ValueError('ID %s' % ident.hex())
            if ctx.now() - last_b >= batt_every_s or n == 0:
                s = status(link)
                last_b = ctx.now()
                ctx.log('battery %d/10 (%s %%), %d mV' % (s['level'], s['pct'], s['mv']))
                if s['level'] * 10 <= batt_stop_pct:
                    r.step('battery %d %% ≤ %d %%: stop by the charge rule' % (s['level'] * 10, batt_stop_pct), False)
                    break
            n += 1
        except (L.LinkLost, L.DeviceError, ValueError) as e:
            fails += 1
            first = first or '%.0f s: %s' % (ctx.now() - t0, e)
            try:
                link.reconnect(wait_s=10.0)
            except L.LinkLost:
                pass
        ctx.sleep(period_s)
    r.data.update(cycles=n, fails=fails, first_fail=first, seconds=round(ctx.now() - t0))
    r.step('%d cycles in %d s, failures %d%s' % (n, ctx.now() - t0, fails, (' (first: %s)' % first) if first else ''), fails == 0 and n > 0)
    return r.finish()


# ---- USB on command (per the app protocol spec: "enabled only by the USB_MODE command"); over Wi-Fi, right after the app has started
def s_usb_on(link, ctx):
    r = Result('USB on command')
    o = link.request(USB_MODE, b'\x01')
    r.step('USB_MODE 1 → %d' % o[0], o[0] == 1)
    if hasattr(link, 'counters'):
        r.step('model: USB enabled', link.counters()['usb_mode'] == 1)
    return r.finish()


ORDER = ('ident', 'caps', 'power', 'regs', 'window', 'counter', 'frame')
ALL = dict(usb_on=s_usb_on, ident=s_ident, caps=s_caps, power=s_power, regs=s_regs, window=s_window, counter=s_counter, frame=s_frame,
           loader=s_loader, soak=s_soak)


WINDOW_STEPS = ('window', 'window_all')
NEEDS_WINDOW = ('lanes',)             # F1.2-V: the lane order is not run after a window failure


def result_json(res):
    return dict(name=res.name, ok=res.ok, steps=res.steps, data=res.data)


def run(link, ctx, names=ORDER, **kw):
    """Scenarios in order. F1.2-V: the JSON of each step is written to the run folder at once (on failure and on exception too);
    after a window failure the lane order is not run; a scenario exception — a failed step and the run stops."""
    out, window_failed = [], None
    for n in names:
        f = ALL[n]
        if n in NEEDS_WINDOW and window_failed:
            res = Result(n)
            res.step('not run: window/counter failed (%s) — the lane order makes no sense on such an FPGA design' % window_failed, True)
            res.ok = None
            res.data['skipped'] = window_failed
        else:
            try:
                res = f(link, ctx, **kw.get(n, {}))
            except Exception as e:          # noqa: BLE001 — losing data is worse: record the reason and stop
                res = Result(n)
                res.step('exception %s: %s' % (type(e).__name__, e), False)
                res.data['traceback'] = traceback.format_exc()
                out.append(res)
                ctx.log('%r' % res)
                ctx.save('step_%s.json' % n, result_json(res))
                break
        if n in WINDOW_STEPS and res.ok is False:
            window_failed = res.name
        ctx.log('%r' % res)
        for ok, text in res.steps:
            ctx.log('  %s %s' % ('+' if ok else '!', text))
        ctx.save('step_%s.json' % n, result_json(res))
        out.append(res)
    return out


# =============================================================================================== F1 (task F1-B)
TB_SET, TB_GET, BUS_TEST = 0x0110, 0x0111, 0x0F58
TB_NAMES = {0: 'start done', 1: 'bits set, 0x0041 did not change', 2: 'start not done within 100 ms', 3: 'FPGA design lost',
            4: 'MS5351M without ACK — 95 MHz', 5: 'clock unknown', 6: 'started but did not settle within 100 ms'}
A11_READ = (                                       # S1 A11: what is read (address, length, expectation, text)
    (0x0A00, 1, b'\x00', 'output off'), (0x0A02, 2, b'\x00\x00', 'lines per frame 0'), (0x0A07, 1, b'\x00', '0x0A07 = 0'),
    (0x0A30, 2, struct.pack('<H', 6250), 'pause between frames 6 250 SCLK clocks'),
    (0x0300, 7, bytes(7), 'channel inputs: coarse range, full bandwidth, DC'), (0x0308, 1, b'\x01', '0x0308 = 1: one channel'),
    (0x0309, 1, b'\x01', '0x0309 = 1 (pin 41)'),
    (0x0310, 8, struct.pack('<4H', 1400, 1400, 2600, 3600), 'PWM 1400, 1400, 2600, 3600'),
    (0x0130, 1, b'\x00', '0x0130 = 0'), (0x0101, 1, b'\x02', 'duty 3/5 (0x0101 = 2)'),
)


def need_family(r, ctx, writes=True):
    if (writes and not ctx.writes) or not ctx.admitted:
        r.step('not applicable: %s' % ('family FPGA design not admitted (FPGA_ARM)' if not ctx.admitted else
                                    'writes disabled (on the device — only with --f1 after the first load)'))
        r.ok = None
        return False
    return True


def table(link):
    t = r16(link, 0x0030, 16)
    return dict(kind=t[1], adc_max=t[3], common=t[4], gen=bool(t[4] & 1), header=bool(t[4] & 8), counter=bool(t[4] & 16), raw=t)


def tb_set(link, ksps):
    """TB_SET (c1_cmds.c → c1_tb_set). → answer dict; a refusal with an answer — DeviceError (detail = C1_TB_* result, text with fields)."""
    o = link.request(TB_SET, struct.pack('<IBBBBI', ksps, 0xFF, 0, 0, 0, 0))
    v = dict(ksps=struct.unpack_from('<I', o)[0], clk0=struct.unpack_from('<I', o, 4)[0], verdict=o[8], st0=o[9:11], st=o[11:13],
             back=o[13], ms=struct.unpack_from('<H', o, 14)[0], nacks=struct.unpack_from('<I', o, 16)[0])
    if len(o) >= 38:                         # F1.1-B: result of waiting for stability and identification
        v.update(first_ms=struct.unpack_from('<H', o, 24)[0], launches=o[26], drops=o[27], tries=o[28], rd_err=o[29],
                 last_id=o[30:38].hex())
    return v


def tb_get(link):
    """TB_GET (c1_tb_get) → dict; F1.1-B fields (bytes 16…37) — result of waiting for the last TB_SET and `last_id` (No. 178)."""
    o = link.request(TB_GET)
    v = dict(ksps=struct.unpack_from('<I', o)[0], clk0=struct.unpack_from('<I', o, 4)[0], verdict=o[8], st_now=o[9:11].hex(),
             clk0_failed=o[11], nacks=struct.unpack_from('<I', o, 12)[0])
    if len(o) >= 38:
        v.update(ms=struct.unpack_from('<H', o, 16)[0], first_ms=struct.unpack_from('<H', o, 18)[0], st0=o[20:22].hex(),
                 st=o[22:24].hex(), launches=o[24], drops=o[25], tries=o[26], rd_err=o[27], back=o[28], back_settled=o[29],
                 last_id=o[30:38].hex())
    return v


def tb_fail_text(link, e):
    """TB_SET refusal → string with the result (error frame detail), the device text and the TB_GET fields — data for analysis."""
    s = 'refusal %d, result %s, "%s"' % (e.status, TB_NAMES.get(e.detail, e.detail), e.text)
    try:
        g = tb_get(link)
    except (L.DeviceError, L.LinkLost) as x:
        return s + '; TB_GET not read: %s' % x
    if 'ms' in g:
        s += ('; TB_GET: CLK0 %d Hz, until stable %s ms, first start %s ms, starts %d, bit drops %d, 0x0040/41 %s → %s, '
              'identifications %d, read errors %d, rollback %d (after rollback: %s), last_id %s, nacks %d' % (
                  g['clk0'], 'none' if g['ms'] == 0xFFFF else g['ms'], 'none' if g['first_ms'] == 0xFFFF else g['first_ms'],
                  g['launches'], g['drops'], g['st0'], g['st'], g['tries'], g['rd_err'], g['back'],
                  {0: 'not waited', 1: 'did not settle', 2: 'settled'}.get(g['back_settled'], g['back_settled']), g['last_id'],
                  g['nacks']))
    return s


def tb_try(link, r, f):
    """TB_SET with a step record; → True if the clock start is done."""
    try:
        v = tb_set(link, f)
    except L.DeviceError as e:
        return r.step('clock %d: %s' % (f, tb_fail_text(link, e)), False)
    return r.step('clock %d: %s in %d ms' % (f, TB_NAMES.get(v['verdict'], v['verdict']), v['ms']), v['verdict'] == 0)


def fast_w(link, a, data):
    return link.request(BUS_TEST, struct.pack('<H', a) + bytes(data))


# ---- F1 (2a): values after loading (S1 A11) — read only
def s_after_load(link, ctx):
    r = Result('values after loading (A11)')
    if not need_family(r, ctx, writes=False):
        return r
    st = r16(link, 0x0040, 2)
    r.step('0x0040 = 0x%02X: output %s, button lock %s; 0x0041 = %d' % (st[0], 'on' if st[0] & 4 else 'off',
                                                                          'set' if st[0] & 0x20 else 'cleared', st[1] & 15),
           not st[0] & 4 and not st[0] & 0x20)
    t = table(link)
    for a, n, want, text in A11_READ + (((0x0900, 1, b'\x00', 'generator off'),) if t['gen'] else ()):
        got = r16(link, a, n)
        r.step('0x%04X: %s — %s' % (a, got.hex(' '), text), got == want)
    lanes = r16(link, 0x0108, 8)
    r.data['lanes'] = lanes.hex()
    r.step('lane order 0x0108…0x010F: %s (set by the build, A6)' % lanes.hex(' '), sorted(lanes) == list(range(8)))
    return r.finish()


# ---- F1 (2b): ADC clock 85, 95, 100 MHz and the "clock start done" bit (S1 A6, A10, A4.3)
def s_clock(link, ctx):
    r = Result('ADC clock and clock start')
    if not need_family(r, ctx):
        return r
    t = table(link)
    for f in ctx.freqs:
        if f // 1000 > t['adc_max'] * 10:
            r.step('%d kS/s above 0x0033 = %d MHz — not set' % (f, t['adc_max']), False)
            continue
        try:
            v = tb_set(link, f)
        except L.DeviceError as e:
            r.data[f] = dict(status=e.status, detail=e.detail, text=e.text)
            r.step('TB_SET %d: %s' % (f, tb_fail_text(link, e)), False)
            continue
        r.data[f] = v
        r.step('TB_SET %d: CLK0 %d Hz, %s in %s ms; 0x0040 %02X → %02X, 0x0041 %d → %d%s' % (
            f, v['clk0'], TB_NAMES.get(v['verdict'], v['verdict']), v['ms'], v['st0'][0], v['st'][0], v['st0'][1] & 15,
            v['st'][1] & 15, '; starts %d, drops %d, identifications %d' % (v['launches'], v['drops'], v['tries']) if 'tries' in v else ''),
            v['verdict'] == 0 and v['st'][0] & 3 == 3 and v['ms'] <= 100)
    return r.finish()


def _regs_at(link, r, f, fast):
    """Test registers 0x0020…0x0026 at the current clock (S1 A4, A2.2): burst, auto-increment, port, byte count."""
    w = (lambda a, d: fast_w(link, a, d)) if fast else (lambda a, d: w16(link, a, d))
    tag = '%d %s' % (f, 'fast' if fast else 'slow')
    pat = bytes([(0x11 * (i + 1) + f // 1000) & 0xFF for i in range(4)])
    w(0x0020, pat)
    ok = r.step('%s: burst 0x0020…0x0023 = %s, read %s' % (tag, pat.hex(' '), r16(link, 0x0020, 4).hex(' ')),
                r16(link, 0x0020, 4) == pat)
    one = bytes(r16(link, 0x0020 + i, 1)[0] for i in range(4))
    ok &= r.step('%s: byte by byte (read auto-increment) %s' % (tag, one.hex(' ')), one == pat)
    w(0x0022, [0xA0 ^ (f // 1000 & 0xFF)])
    ok &= r.step('%s: a single write to 0x0022 did not touch the neighbours' % tag,
                 r16(link, 0x0020, 4) == pat[:2] + bytes([0xA0 ^ (f // 1000 & 0xFF)]) + pat[3:])
    w(0x0025, [0])
    data = bytes((7 * i + 3 + f) & 0xFF for i in range(200))
    w(0x0024, data)
    last = r16(link, 0x0024, 1)[0]
    lo, hi = r16(link, 0x0025, 1)[0], r16(link, 0x0026, 1)[0]       # 0x0026 — high byte latched by reading 0x0025 (A2.2)
    cnt2 = struct.unpack('<H', r16(link, 0x0025, 2))[0]
    ok &= r.step('%s: port 0x0024 — 200 bytes as a burst: last 0x%02X, count 0x0025 = %d, 0x0026 = %d, together %d' % (
        tag, last, lo, hi, cnt2), last == data[-1] and lo | hi << 8 == 200 and cnt2 == 200)
    return ok


# ---- F1 (3): 0x0020…0x0026 at 850, 950, 1000 with slow and fast writes (S1-O12)
def s_regs_f1(link, ctx):
    r = Result('test registers at frequencies')
    if not need_family(r, ctx):
        return r
    for f in ctx.freqs:
        if not tb_try(link, r, f):
            continue
        for fast in (False, True):
            _regs_at(link, r, f, fast)
    e = refused(lambda: fast_w(link, 0x0030, [1]))
    r.step('fast write outside 0x0020…0x0025: refusal %d' % e, e == E_BAD_ARG)
    e = refused(lambda: fast_w(link, 0x0022, [1, 2, 3, 4]))
    r.step('fast burst across port 0x0024: refusal %d' % e, e == E_BAD_ARG)
    return r.finish()


RAW_HEAD, RAW_AROUND = 64, 64


def first_counter_error(b):
    """Index of the first byte not equal to the previous + 1 (None — none)."""
    for i in range(1, len(b)):
        if (b[i] - b[i - 1]) & 0xFF != 1:
            return i
    return None


def raw_pick(b, first_err):
    """F1.2-V: the first 64 bytes and 64 around the first error (hex; empty — no error)."""
    around = ''
    if first_err is not None:
        lo = max(0, first_err - RAW_AROUND // 2)
        around = bytes(b[lo:lo + RAW_AROUND]).hex()
        return dict(head=bytes(b[:RAW_HEAD]).hex(), first_err=first_err, around_from=lo, around=around)
    return dict(head=bytes(b[:RAW_HEAD]).hex(), first_err=None, around_from=None, around=around)


def counter_probe(link, lines, mode=0x03):
    """Capture with the test counter → (number of errors, raw bytes, capture answer). A capture refusal — 10**6 errors."""
    c = cap(link, mode, lines)
    if c['err']:
        return 10 ** 6, dict(head='', first_err=None, around_from=None, around='', cap_err=c['err']), c
    b = mem(link, CAP_BUF_LO, lines * CSI_LINE)
    return counter_errors(b), raw_pick(b, first_counter_error(b)), c


def pclk_goto(link, target):
    """To position target in steps (from the current one per 0x0120); → position. The end stop — by reading."""
    p = pclk_pos(link)
    if p != target:
        pclk_steps(link, abs(p - target), later=target > p)
    return pclk_pos(link)


def table_text(rows):
    """Table "position → number of errors" as text (TSV)."""
    return 'k\tpos\terrors\tfirst_err\n' + ''.join('%d\t%s\t%d\t%s\n' % (
        r['k'], r['pos'], r['err'], r['raw']['first_err']) for r in rows)


def sweep_pass(link, ctx, tag, ks, step, lines):
    """One sweep pass over positions ks (target positions): at each — a capture with the counter, errors and raw bytes.
    The pass file is written at once, before evaluation. → (rows, whether the pass broke: wrong position)."""
    rows, broke = [], False
    for k in ks:
        pos = pclk_goto(link, k)
        e, raw, c = counter_probe(link, lines)
        rows.append(dict(k=k, pos=pos, err=e, raw=raw))
        if pos != k:
            broke = True                     # end stop or lost step: positions are wrong — abort the pass, the data are already saved
            break
    ctx.save('sweep_%s.json' % tag, dict(tag=tag, step=step, lines=lines, rows=rows))
    ctx.save('sweep_%s.tsv' % tag, table_text(rows))
    return rows, broke


def clean_ranges(rows):
    """The longest continuous run of positions k with 0 errors → (lo, hi) or None; by the row step."""
    best, cur = None, None
    for r in sorted(rows, key=lambda r: r['k']):
        if r['err'] == 0:
            cur = (cur[0], r['k']) if cur else (r['k'], r['k'])
            if not best or cur[1] - cur[0] > best[1] - best[0]:
                best = cur
        else:
            cur = None
    return best


EDGE_P = 0.001     # F2-R4: threshold of the exact test "one glitch rate for both passes" for a position at the window edge


def edge_split(eu, ed, best, step, diff):
    """F2-R4: positions where only one pass has glitches (diff) → (window edge — allowed, the rest — a disagreement).
    The window edge is the transition from 0 to frequent glitches; glitches there are rare and random: with 2…6 glitches per capture a pass with 0 happens (device,
    0xF2EA, 1000: position 108 — 2 and 0 in one run, 4 and 6 in another; likewise 0xF2E9 and F2-Z). Position k is allowed if
    (1) it is adjacent to the window (best.hi + step or best.lo − step), (2) the next outward position glitches in both passes, and
    (3) the glitch counts agree with a single rate: all n glitches in one pass — probability 2·0.5ⁿ ≥ EDGE_P (n ≤ 10).
    A table shift (a lost step, direction dependence) is not hidden by this: it gives disagreements beyond the edge or with frequent
    glitches. The window in any case excludes this position (best — by the glitches of either pass)."""
    edge, bad = [], []
    for k in diff:
        n = eu.get(k, 0) + ed.get(k, 0)
        out = k + step if best and k == best[1] + step else k - step if best and k == best[0] - step else None
        if out is not None and eu.get(out, 0) > 0 and ed.get(out, 0) > 0 and 2 * 0.5 ** n >= EDGE_P:
            edge.append(k)
        else:
            bad.append(k)
    return edge, bad


def window_sweep(link, ctx, tag, step=4, lines=4):
    """F1.2-V: sweep up 0…127 with step and a reverse pass down over the same positions; then, if the passes agree,
    — every position inside the window. Everything captured goes to run-folder files before evaluation. →
    dict(best, up, down, diff, inside, broke)."""
    pclk_goto(link, 0)                       # by reading the position (not 128 blind steps: the model write log holds 4 096)
    ks = list(range(0, PCLK_MAX + 1, step))
    up, broke = sweep_pass(link, ctx, tag + '_up', ks, step, lines)
    res = dict(up=up, down=[], diff=[], inside=[], best=None, broke=broke)
    if broke:
        return res
    down, broke = sweep_pass(link, ctx, tag + '_down', ks[::-1], step, lines)
    res.update(down=down, broke=broke)
    if broke:
        return res
    eu, ed = {r['k']: r['err'] for r in up}, {r['k']: r['err'] for r in down}
    # No. 265: SETS of glitching positions (err > 0) are compared, not the glitch counts: on the device at 950 and 1000 the glitching positions
    # of the passes are the same, the counts differ by a few (108/106) — that is counting noise, not a disagreement of the tables.
    diff = [k for k in sorted(set(eu) | set(ed)) if (eu.get(k, 0) > 0) != (ed.get(k, 0) > 0)]
    res['count_diff'] = [k for k in sorted(eu) if eu[k] != ed.get(k)]          # for reference: positions where the glitch counts differ
    # the window is the largest continuous run without glitches in BOTH passes
    res['best'] = clean_ranges([dict(k=k, err=max(eu.get(k, 0), ed.get(k, 0))) for k in sorted(set(eu) | set(ed))])
    res['edge'], res['diff'] = edge_split(eu, ed, res['best'], step, diff)
    if res['best'] and not res['diff']:
        lo, hi = res['best']
        ins, broke = sweep_pass(link, ctx, tag + '_inside', range(lo, hi + 1), 1, lines)
        res.update(inside=ins, broke=broke)
    return res


# ---- F1 (4a): C-18 — counter with 0 errors at all window delays, at 850, 950, 1000
PCK_DLY_WORK = 60       # working PCK_DLY position of the FPGA design (finding No. 230: "PCK_DLY = 60"; F1.2-A)


def window_accepts(best, step, work=PCK_DLY_WORK):
    """The window (lo, hi) is valid if it is not narrower than 2·step (the previous scenario condition) and the working position work lies inside with a margin of 2·step
    on both sides (the margin is the same 2·step as in the previous width condition; the specification gives no separate figure)."""
    return best is not None and best[1] - best[0] >= 2 * step and best[0] <= work - 2 * step and best[1] >= work + 2 * step


def s_window_all(link, ctx, step=4, lines=4):
    """F1.2-V: the window is accepted only if the up pass and the reverse down pass gave the same table; a disagreement is a window failure
    (not "errors inside the window"). Tables and raw bytes — in the files `sweep_<clock>_{up,down,inside}.{json,tsv}` before evaluation."""
    r = Result('counter at all window delays (C-18)')
    if not need_family(r, ctx):
        return r
    if not table(link)['counter']:
        r.step('no test counter (0x0034 bit 4) — S1 A8.3: "mandatory in every FPGA design"', False)
        return r.finish()
    for f in ctx.freqs:
        if not tb_try(link, r, f):
            continue
        w = window_sweep(link, ctx, str(f), step, lines)
        r.data[f] = dict(up={x['k']: x['err'] for x in w['up']}, down={x['k']: x['err'] for x in w['down']}, diff=w['diff'],
                         inside={x['k']: x['err'] for x in w['inside']}, raw={x['k']: x['raw'] for x in w['up']})
        if w['broke']:
            last = (w['inside'] or w['down'] or w['up'])[-1]
            r.step('%d: pass broken — position %s instead of %s (end stop or lost step): window NOT accepted' % (f, last['pos'], last['k']), False)
            continue
        if w['diff']:
            r.step('%d: the up and down passes glitch at different positions (%d: %s…) — window NOT accepted (tables in sweep_%d_*.json)' % (
                f, len(w['diff']), w['diff'][:8], f), False)
            continue
        best = w['best']
        if w.get('edge'):
            r.step('%d: window edge — at position %s only one pass glitches (up %s, down %s): rare edge glitches, a single rate '
                   '(exact test, p ≥ %g); the window excludes it' % (f, w['edge'], [r_['err'] for r_ in w['up'] if r_['k'] in w['edge']],
                                                         [r_['err'] for r_ in w['down'] if r_['k'] in w['edge']], EDGE_P), True)
        if not r.step('%d: window %s (sweep with step %d: the up and down passes glitch at the same positions%s; PCK_DLY %d with margin %d)' % (
                f, '%d…%d' % best if best else 'NONE', step,
                ', glitch counts differ at %d positions' % len(w['count_diff']) if w['count_diff'] else '', PCK_DLY_WORK, 2 * step),
                      window_accepts(best, step)):
            continue
        bad = {x['k']: x['err'] for x in w['inside'] if x['err']}
        ctx.windows[f] = dict(lo=best[0], hi=best[1])
        r.data[f].update(lo=best[0], hi=best[1])
        r.step('%d: inside the window %d positions, all with 0 errors: %s' % (f, len(w['inside']), 'yes' if not bad else 'NO %s' % bad),
               not bad and len(w['inside']) == best[1] - best[0] + 1)
        pclk_goto(link, (best[0] + best[1]) // 2)
    return r.finish()


# ---- F1 (4b): the lane order is the same after five loads in a row — generator sine on CH1 (Ch-010, No. 187);
# the series is in a file on the PC. The person puts the CH1 probe on the generator output before step (4) and removes it after (list). The generator is
# off at the end (safety rule item 23). Computation — lanes_sine.py (r8 method).
GEN_OFF, GEN_SINE = 0x0F5B, 0x0F5D


# CH1 range for the sine (F1-S return 2, Ch-010, No. 193): the C1TEST list — 0 (20 V/div) and 5…10 (500…10 mV/div). Start —
# 7 (100 mV/div): a sine of ±3 000 codes at PWM 3600 gives ≈ 105 codes peak to peak there with a 1X probe (±5000 → 87.3 codes
# of peak at 100 mV/div; × 3000/5000 = 52.4); with 10X — ≈ 10 codes → a finer step; hitting 0/255 → a coarser step. Relays — per safety rule
# item 11 (the app itself waits and keeps the hold time); no more than three changes; after the step CH1 returns to 0 (the coarsest).
CH1_START, CH1_LIST = 7, (5, 6, 7, 8, 9, 10)
SINE_PP_MIN, SINE_PP_MAX = 40, 200


class LaneFault:
    """Lane frame not accepted: the header did not match A8.4 (F1.2-V). why — text with the received bytes, raw — the first bytes of the frame."""

    def __init__(self, lane, why, raw):
        self.lane, self.why, self.raw = lane, why, raw

    def __repr__(self):
        return 'lane %d: %s; frame %s' % (self.lane, self.why, self.raw.hex(' '))


def lane_frame(link, ln, lines=1):
    from mcpscope.tools.c1.ref import s1ref as R
    w16(link, 0x0A01, [ln])
    c = cap(link, 0x01, lines)
    if c['err']:
        return None
    b = mem(link, CAP_BUF_LO, lines * CSI_LINE)
    try:
        return R.parse_header(b[:16]).ts_word, list(b[16:])
    except R.S1Violation as e:          # F1.2-V: a step failure, not an exception; the received bytes go to the analysis
        return LaneFault(ln, str(e), bytes(b[:RAW_HEAD]))


def sine_frames(link, lines=1, log=None, faults=None, reps=1, all_frames=None):
    """Sine from the C1TEST table, CH1 range by level, a stream frame of each lane with the header. CH1 at the end — 0, generator
    off. → (GEN_SINE answer, {lane: (ts, data)}, [CH1 indices in order]). reps > 1 — reps frames per lane; all frames —
    in all_frames {lane: [(ts, data), …]} (the first of them — in {lane: …})."""
    frames, ranges = {}, []
    g = link.request(GEN_SINE, bytes([1]))
    try:
        w16(link, 0x0A07, [1])
        idx = CH1_START
        for _ in range(4):
            w16(link, 0x0300, [idx])
            ranges.append(idx)
            f = lane_frame(link, 0, lines)
            if isinstance(f, LaneFault):
                if faults is not None:
                    faults.append(f)
                return g, frames, ranges            # finally below: 0x0A07, 0x0A01 = 0, generator off, CH1 = 0
            if f is None:
                break
            d = f[1]
            pp, clip = max(d) - min(d), min(d) <= 1 or max(d) >= 254
            nxt = idx - 1 if (clip or pp > SINE_PP_MAX) else idx + 1 if pp < SINE_PP_MIN else idx
            if log:
                log('CH1 index %d: span %d codes%s' % (idx, pp, ', clipped' if clip else ''))
            if nxt == idx or nxt not in CH1_LIST:
                break
            idx = nxt
        for ln in range(8):
            for k in range(max(1, reps)):
                f = lane_frame(link, ln, lines)
                if isinstance(f, LaneFault):
                    if faults is not None:
                        faults.append(f)
                    return g, frames, ranges
                if f is None:
                    break
                if k == 0:
                    frames[ln] = f
                if all_frames is not None:
                    all_frames.setdefault(ln, []).append(f)
    finally:
        try:
            w16(link, 0x0A07, [0])
            w16(link, 0x0A01, [0])
        finally:
            try:
                link.request(GEN_OFF)
            finally:
                w16(link, 0x0300, [0])                      # CH1 — the coarsest again (Ch-010)
                ranges.append(0)
    return g, frames, ranges


def s_lanes(link, ctx, need=5):
    import json as J
    import os
    from mcpscope.tools.c1.scen import lanes_sine as LS
    r = Result('lane order after loads')
    if not need_family(r, ctx):
        return r
    t = table(link)
    if not t['gen']:
        r.step('no generator in the table (0x0034 bit 0)', False)
        return r.finish()
    tb = tb_get(link)
    if not tb['ksps'] or not tb['clk0']:
        r.step('clock not set — first --f1-step 2 (TB_GET: %s kS/s); the scenario does not change the clock' % tb['ksps'], False)
        return r.finish()
    order = list(r16(link, 0x0108, 8))
    steps = []
    faults = []
    reps = max(1, int(getattr(ctx, 'lanes_reps', 1)))
    allf = {}
    g, frames, ranges = sine_frames(link, log=steps.append, faults=faults, reps=reps, all_frames=allf)
    ch1 = r16(link, 0x0300, 1)[0]
    r.step('CH1: %s; indices %s; after the step 0x0300 = %d (the coarsest)' % ('; '.join(steps), ranges, ch1), ch1 == 0)
    if faults:
        r.data['fault'] = dict(lane=faults[0].lane, why=faults[0].why, raw=faults[0].raw.hex())
        ctx.save('lanes_fault.json', r.data['fault'])
        r.step('lane frame not accepted: %r' % faults[0], False)
        return r.finish()
    clk1, k = struct.unpack_from('<I', g, 1)[0], struct.unpack_from('<I', g, 5)[0]
    fs = tb_get(link)['clk0'] * 10.0      # S1 A6: sample rate = ADC clock × 10
    f = clk1 * k / 2048.0
    off = link.request(FPGA_STATUS)[130]
    r.step('sine: CLK1 %d Hz, %d periods per 2048 points → %.0f Hz; fs %.0f; generator after — %s' % (
        clk1, k, f, fs, 'ON' if off else 'off'), not off)
    raw = {str(x): [dict(ts=ts, data=bytes(d).hex()) for ts, d in fr] for x, fr in allf.items()}
    ctx.save('lanes_raw_%s.json' % time.strftime('%Y%m%d-%H%M%S'), dict(order=bytes(order).hex(), f=f, fs=fs, reps=reps, frames=raw))
    a = LS.analyse(frames, order, f / fs)
    fst = LS.frame_stats(allf, order, f / fs) if reps > 1 and all(len(allf.get(x, ())) == reps for x in range(8)) else None
    rec = dict(lanes=bytes(order).hex(), starts=r16(link, 0x0041, 1)[0] & 15, sig=link.request(FPGA_STATUS)[76:84].hex(),
               sine=dict(f=f, fs=fs, ok=a['ok'], why=a['why'], state=a['state'], ch1=ranges,
                         fit={str(x): v for x, v in a['lanes'].items()}),
               windows={str(x): v for x, v in ctx.windows.items()}, t=time.strftime('%Y-%m-%d %H:%M:%S'), raw=raw)
    if fst:
        rec['frames'] = {str(x): v for x, v in fst['lanes'].items()}
        rec['ref_jumps'] = fst['ref_jumps']
    hist = []
    if ctx.lanes_file and os.path.exists(ctx.lanes_file):
        hist = J.load(open(ctx.lanes_file))
    hist.append(rec)
    if ctx.lanes_file:
        J.dump(hist, open(ctx.lanes_file, 'w'), ensure_ascii=False, indent=1)
    r.data.update(n=len(hist), records=hist)
    if a['ok'] is None:
        r.step('load %d: lane phases undetermined — %s' % (len(hist), a['why']), False)
        return r.finish()
    states = [LS.rec_state(h['sine']) for h in hist if h.get('sine', {}).get('ok')]
    per = fs / f
    eq, worst = LS.same(states, period=per) if len(states) == len(hist) and None not in states else (False, None)
    if len(states) == len(hist) and None not in states and len(hist) > 1:
        for i, d in enumerate(LS.diffs(states, per)[1:], 2):
            r.step('load %d against 1: δ difference per lane %s' % (i, {ln: round(v, 2) for ln, v in d.items()}))
    r.step('load %d: lane δ (samples, from the lane at place 0) %s; order 0x0108 %s; over %d loads — %s (largest difference %s)' % (
        len(hist), a['state'], rec['lanes'], len(hist), 'the same' if eq else 'DIFFERENT', worst), eq)
    if reps > 1 and not fst:
        r.step('fewer than %d frames per lane (per lane %s) — δ per frame not computed' % (reps, {x: len(allf.get(x, ())) for x in range(8)}), False)
    if fst:                                           # analysis G1: δ per frame (an analysis technique; the result above has no wrap by 8)
        for x, v in sorted(fst['lanes'].items()):
            r.step('lane %d, %d frames: δ difference from the reference (by P) %s; modulo 8 %s; frames with a jump by 8 against the first: %d' % (
                x, reps, v['diff'], v['fold8'], v['jumps']))
        r.step('reference lane %d: frames with a jump by 8 against its own first: %d (δ per frame %s)' % (
            fst['ref'], fst['ref_jumps'], fst['ref_delta']))
        r.data['frame_stats'] = fst
    orders = sorted({h.get('lanes') for h in hist})
    if len(orders) > 1:                               # F1.3-A: the lane order 0x0108 must be the same in all records of the series
        r.step('order 0x0108 differs between the records of the series: %s' % orders, False)
    if eq and len(hist) < need:
        r.step('%d loads in a row are needed — %d more (battery ≥ 50 %% before loading; power off with the button, power on, start '
               'the app, repeat)' % (need, need - len(hist)))
        return r
    return r.finish()


# ---- F1 (4c): the frame header (S1 A8.4) is received and checked against the reference (tools/c1/ref/s1ref.py)
def s_header(link, ctx, lines=1):
    from mcpscope.tools.c1.ref import s1ref as R
    r = Result('frame header')
    if not need_family(r, ctx):
        return r
    if not table(link)['header']:
        r.step('no header in the table (0x0034 bit 3)', False)
        return r.finish()
    w16(link, 0x0A07, [1])
    hs = []
    try:
        for _ in range(2):
            c = cap(link, 0x01, lines)
            b = mem(link, CAP_BUF_LO, 16)
            try:
                h = R.parse_header(b)
            except R.S1Violation as e:
                r.step('header %s: %s' % (b.hex(' '), e), False)
                return r.finish()
            hs.append(h)
            r.step('frame: err %d; header %s → kind %d, number %d, mark %d, place 0x%04X, flags 0x%02X' % (
                c['err'], b.hex(' '), h.kind, h.frame_no, h.ts_word, h.event_word, h.flags),
                c['err'] == 0 and h.kind == R.FRAME_STREAM and h.to_bytes() == bytes(b))
    finally:
        w16(link, 0x0A07, [0])
    r.step('the time mark grows (%d → %d)' % (hs[0].ts_word, hs[1].ts_word), hs[1].ts_word > hs[0].ts_word)
    r.step('0x0A07 is 0 again', r16(link, 0x0A07, 1) == b'\x00')
    return r.finish()


# ---- F1 (5a): the generator is switched on and off by a register (S1 A9: 0x0900 bit 0, 0x0901 bits 0, 1). F1-S return 1 (F1 review
# B-1): without a loaded waveform the FPGA design keeps mid-scale on the DAC even with 0x0900 = 1; the waveform in C1TEST is only the sine from the table
# (GEN_SINE, Ch-010, ±3 000 codes — safety rule item 23). Step (5) comes after step (4) in the same run — the waveform may be loaded.
def s_gen(link, ctx):
    r = Result('generator by register')
    if not need_family(r, ctx):
        return r
    if not table(link)['gen']:
        r.step('no generator in the table (0x0034 bit 0); F1 plan: BASE "with the generator"', False)
        return r.finish()
    st0 = r16(link, 0x0901, 1)[0]
    r.step('before: 0x0901 = 0x%02X (output off; waveform %s)' % (st0, 'sine from the C1TEST table' if st0 & 2 else
                                                              'not loaded — mid-scale on the DAC, B-1'), st0 & 1 == 0)
    try:
        w16(link, 0x0900, [1])
        on = r16(link, 0x0901, 1)[0]
        r.step('0x0900 = 1 → 0x0901 = 0x%02X (output on; %s)' % (on, 'playing the sine from the table' if on & 2 else
                                                                   'no waveform — the FPGA design keeps mid-scale'), on & 1 == 1)
    finally:
        w16(link, 0x0900, [0])
    off = r16(link, 0x0901, 1)[0]
    r.step('0x0900 = 0 → 0x0901 = 0x%02X (off — safety rule item 23 "switch off at the end")' % off, off & 1 == 0)
    e = refused(lambda: w16(link, 0x0900, [3]))
    r.step('0x0900 = 3 (waveform address reset): refusal %d — the waveform is not written from the PC' % e, e == E_BAD_ARG)
    e = refused(lambda: w16(link, 0x1000, [0, 0]))
    r.step('waveform 0x1000 from the PC: refusal %d (only the sine from the table, GEN_SINE)' % e, e == E_BAD_ARG)
    e = refused(lambda: w16(link, 0x0314, [0, 0]))
    r.step('generator levels 0x0314: refusal %d' % e, e == E_BAD_ARG)
    return r.finish()


# ---- F1 (5b): power-off 0xA5, while 0x01 does not power off — by touching the screen (safety rule item 12: 0x0003 is not written from the PC)
def s_power_f1(link, ctx):
    r = Result('power-off 0xA5, 0x01 does not power off')
    if not ctx.admitted:
        r.step('not applicable: family FPGA design not admitted')
        r.ok = None
        return r
    e = refused(lambda: w16(link, 0x0003, [0x01]))
    r.step('REGW16 0x0003 = 0x01 from the PC: refusal %d (safety rule item 12)' % e, e in (E_BAD_ARG, E_STATE))
    st = link.request(FPGA_STATUS)
    n0 = struct.unpack_from('<I', st, 132)[0]
    if hasattr(link, 'tap_probe01'):                       # model: touch "0x01 test"
        k, why = link.tap_probe01()
    elif ctx.ask:
        ctx.ask('On the device screen: touch "0x01 test" twice. Wait for the line "0x01 test: …". Press Enter.')
        k = None
    else:
        r.step('on the device — the question to the person at the screen (ctx.ask) is not set: step not done', False)
        return r.finish()
    st = link.request(FPGA_STATUS)
    n1, res = struct.unpack_from('<I', st, 132)[0], st[131]
    r.step('"0x01 test": touches %d → %d, result %d (1 — the device and the FPGA design are in place after 0x01 → 0x0003)' % (n0, n1, res),
           n1 == n0 + 1 and res == 1)
    ident = r16(link, 0x0001, 8)
    r.step('after 0x01 the device answers, 0x0001 = %s' % ident.hex(' '), ident == OURS_ID)
    if hasattr(link, 'counters'):
        c = link.counters()
        r.step('model: 0x01 to 0x0003 — %d times, no power-off' % c['w0003_01'], c['w0003_01'] == 1 and not c['power_off'])
        n0 = len(link.writes())
        link.power_off()                                   # model: touch "Power off" (power.c → fpga_bus_power_off)
        wl = [v for a, v in link.writes()[n0:] if a == 0x0003]
        r.step('model: "Power off" — writes to 0x0003 %s: 0xA5 first, the device is off' % ['0x%02X' % v for v in wl],
               link.counters()['power_off'] == 1 and wl[:1] == [0xA5])
    elif ctx.ask:
        a = ctx.ask('Now touch "Power off" twice. Did the device go dark at once, without the red line "0xA5 … did NOT power off"? '
                    '(yes/no)')
        r.step('"Power off": the person answered — %s' % a, str(a).strip().lower() in ('yes', 'y'))
    return r.finish()


# ---- F1: REBOOT and "Loader" with a non-stock FPGA design — refusal (No. 133, Ch-009). Model only: not sent on the device
def s_reboot_guard(link, ctx):
    r = Result('REBOOT with a family FPGA design — refusal')
    if ctx.device:
        r.step('not applicable on the device: REBOOT is not sent with a family FPGA design in the chip (No. 133, Ch-009)')
        r.ok = None
        return r
    e = refused(lambda: link.request(REBOOT))
    r.step('REBOOT with a family FPGA design: refusal %d ("power off instead")' % e, e == E_STATE)
    if hasattr(link, 'counters'):
        r.step('model: restart not requested', link.counters()['reboot'] == 0)
        r.step('model: "Loader" (c1_stock_now) — %d (0 — refusal)' % link.stock_now(), link.stock_now() == 0)
    return r.finish()


F1_STEPS = {
    2: ('ident', 'caps', 'after_load', 'clock'),
    3: ('regs_f1',),
    4: ('window_all', 'counter', 'header', 'lanes'),
    5: ('gen', 'power_f1'),
}
F1_ORDER = sum(F1_STEPS.values(), ())
ALL.update(after_load=s_after_load, clock=s_clock, regs_f1=s_regs_f1, window_all=s_window_all, lanes=s_lanes, header=s_header,
           gen=s_gen, power_f1=s_power_f1, reboot_guard=s_reboot_guard)


# =============================================================================================== F1.2-V: "up-down-up"
# F1.1 analysis, "check on the device" (problems 1–2): the delay line position — to zero; one step at a time up 0…127; one at a time
# down 127…0; up again. At each position — the number of errors and raw bytes (the first 64 and 64 around the first error) to a file
# BEFORE evaluation. Only delay steps (ports 0x0103/0x0104, output registers 0x0A01/0x0A07) and captures to RAM; nothing to the device disk.
# The result is a comparison of the passes ("the same by position" / "mirrored"), without the word "valid".
PASSES = (('up1', True), ('down', False), ('up2', True))
LANE_JUMP = 48                          # codes: a jump between neighbouring lane samples that a generator sine never has


def lane_jumps(b):
    """Number of neighbouring lane samples with a difference > LANE_JUMP (a substitute for the "number of errors" of an ADC lane: there is no test counter on the ADC
    lanes; the metric makes sense with a slow signal — the generator on CH1; raw bytes are always written). Not from the specification."""
    return sum(1 for i in range(1, len(b)) if abs(b[i] - b[i - 1]) > LANE_JUMP)


def first_jump(b):
    for i in range(1, len(b)):
        if abs(b[i] - b[i - 1]) > LANE_JUMP:
            return i
    return None


def lane_probe(link, lines):
    """Lane frame without the header (0x0A07 = 0; lane selected by 0x0A01) → (jumps, raw bytes, capture answer)."""
    c = cap(link, 0x01, lines)
    if c['err']:
        return 10 ** 6, dict(head='', first_err=None, around_from=None, around='', cap_err=c['err']), c
    b = mem(link, CAP_BUF_LO, lines * CSI_LINE)
    return lane_jumps(b), raw_pick(b, first_jump(b)), c


def delay_step(link, port, byte):
    """One line step: a byte to port 0x0103/0x0104; then waiting for an empty queue (0x0106 bit 0, like fm_delay_step)."""
    w16(link, port, [byte])
    for _ in range(1000):
        if not r16(link, 0x0106, 1)[0] & 1:
            return True
    return False


def updown_target(name, lane=0):
    """→ (port, "later" byte, "earlier" byte, position register, probe)."""
    if name == 'pe0':
        return 0x0104, PCLK_SEL | PCLK_LATER, PCLK_SEL, PCLK_POS, 'counter'
    return 0x0103, PCLK_LATER | (lane & 7), lane & 7, 0x0110 + (lane & 7), 'lane'


def updown_passes(link, ctx, tag, target, lane, lines):
    """One set of runs for line target at the current clock. Each pass is written to a file right after capture. → list of rows
    per pass: {pass: [rows]}."""
    port, later, earlier, preg, kind = updown_target(target, lane)
    for _ in range(PCLK_MAX + 8):                        # to zero — with a margin, the end stop is confirmed by reading
        delay_step(link, port, earlier)
    out = {}
    pos = r16(link, preg, 1)[0] & 0x7F
    zero = dict(pos=pos)
    for name, up in PASSES:
        rows = []
        for i in range(PCLK_MAX + 1):
            if i:
                delay_step(link, port, later if up else earlier)
            pos = r16(link, preg, 1)[0] & 0x7F
            e, raw, c = (counter_probe(link, lines) if kind == 'counter' else lane_probe(link, lines))[:3]
            rows.append(dict(i=i, expect=(i if up else PCLK_MAX - i), pos=pos, err=e, raw=raw))
        out[name] = rows
        ctx.save('updown_%s_%s_%s.json' % (target, tag, name), dict(target=target, tag=tag, lane=lane, pass_=name, zero=zero,
                                                                  lines=lines, rows=rows))
        ctx.save('updown_%s_%s_%s.tsv' % (target, tag, name), 'i\texpect\tpos\terrors\tfirst_err\n' + ''.join(
            '%d\t%d\t%d\t%d\t%s\n' % (r['i'], r['expect'], r['pos'], r['err'], r['raw']['first_err']) for r in rows))
    return out


def compare_passes(out):
    """Comparison of passes by the tables "position (read) → errors". No "valid" verdict: number of disagreements and mirroring.
    same[a,b] — number of positions where the errors of passes a and b differ; mirror[a,b] — the same comparing p with 127−p."""
    tab = {n: {r['pos']: r['err'] for r in rows} for n, rows in out.items()}
    names = list(out)
    cmp = {}
    for i, a in enumerate(names):
        for b in names[i + 1:]:
            ks = sorted(set(tab[a]) & set(tab[b]))
            km = [p for p in sorted(tab[a]) if PCLK_MAX - p in tab[b]]
            cmp['%s~%s' % (a, b)] = dict(
                common=len(ks), differ=sum(1 for p in ks if tab[a][p] != tab[b][p]),
                mirror_common=len(km), mirror_differ=sum(1 for p in km if tab[a][p] != tab[b][PCLK_MAX - p]))
    zones = {n: clean_ranges([dict(k=p, err=e) for p, e in t.items()]) for n, t in tab.items()}
    return dict(compare=cmp, clean=zones)


def verdict_text(c):
    parts = []
    for k, v in c['compare'].items():
        kind = 'the same' if v['differ'] == 0 else ('mirrored' if v['mirror_differ'] == 0 and v['mirror_common'] else 'different')
        parts.append('%s: %s (disagreements %d of %d; mirrored %d of %d)' % (k, kind, v['differ'], v['common'], v['mirror_differ'],
                                                                             v['mirror_common']))
    return '; '.join(parts) + '; clean runs by position: %s' % c['clean']


def s_updown(link, ctx, lines=4, targets=('pe0', 'lane'), lane=0):
    """F1.2-V: "up-down-up" at 850/950/1000 for PE0 (0x0104 bit 3, read 0x0120) and for one ADC lane (0x0103, read
    0x0110+lane). The run folder is mandatory (data go to a file before evaluation). Running on the device — only over Wi-Fi and by the list."""
    r = Result('up-down-up')
    if not need_family(r, ctx):
        return r
    if not ctx.out_dir:
        r.step('no run folder (--out-dir): nowhere to write raw data before evaluation — scenario not started', False)
        return r.finish()
    if not table(link)['counter']:
        r.step('no test counter (0x0034 bit 4) — S1 A8.3', False)
        return r.finish()
    try:
        for f in ctx.freqs:
            if not tb_try(link, r, f):
                continue
            for t in targets:
                if t == 'lane':
                    w16(link, 0x0A01, [lane])
                    w16(link, 0x0A07, [0])
                out = updown_passes(link, ctx, str(f), t, lane, lines)
                cmp = compare_passes(out)
                r.data['%d_%s' % (f, t)] = cmp
                mism = sum(1 for rows in out.values() for x in rows if x['pos'] != x['expect'])
                r.step('%d %s: passes %s; position disagreements (read against the step count) %d; %s' % (
                    f, t, '/'.join(out), mism, verdict_text(cmp)))
                ctx.save('updown_%s_%d_summary.json' % (t, f), cmp)
    finally:
        w16(link, 0x0A01, [0])
        w16(link, 0x0A07, [0])
    return r.finish()


F12_STEPS = {'updown': ('ident', 'updown')}
ALL.update(updown=s_updown)


# =============================================================================================== F1.3-A: step sign of an ADC lane line
# !!! No. 240 / analysis 2: THE MEASURE OF THIS SCENARIO IS WRONG. The data delay line (0x0103) moves the latch moment of
# the finished code, not the ADC sampling moment, so the sine phase does not depend on it; the expectation of 1.92 samples (EXPECT_SIGN) is wrong. The scenario
# is not removed (its F1.3 data have been analysed), but its "sign matches/opposite" conclusions cannot be trusted. The correct measure is `lane_window`.
# Step sign of a lane data delay line (port 0x0103, byte {bit 7 = 1 — "later", bits 2…0 — lane}, position — 0x0110+lane, S1 A6)
# from the phase of the generator sine on CH1 (CH1 is always on the generator output). The previous measure "jumps > 48 codes" (No. 237) does not tell the sign.
# For each lane L: initial position p0 → δ(L) repeats → N steps in the direction with room before the end stop → repeats → N steps
# back → repeats; the position after — p0 (checked by reading), otherwise a failure. δ — by `lanes_sine.fit_lane` (fit at the known
# frequency); the sine phase is not tied to the lane from frame to frame, so the difference Δ = δ(L) − δ(reference lane, not stepped) is taken from
# the frames of one repeat (two frames in a row with the generator on). Only: 0x0103 steps, 0x0A01/0x0A07, captures to RAM,
# the sine generator (GEN_SINE/GEN_OFF) and the CH1 relay 0x0300 — the same as in `sine_frames`; the clock is not changed (an already set one is required).
LANE_LATER = PCLK_LATER                  # "later" byte = LANE_LATER | lane; "earlier" = lane (S1 A6)
IODELAY_STEP_PS = 30.0                   # UG289; the expected step — not measured
EXPECT_SIGN = -1                         # per UG289/A6: "later" → larger data delay → the signal sampling point is EARLIER → δ smaller
LANE_SIGN_N = 64                         # steps: 64·30 ps·1 GHz = 1.92 samples (≈ 40 σ of the fit); from p0 there are 64 before the end stop 127 or 0
LANE_SIGN_REPS = 3
SD_FLOOR = 0.05                          # samples: lower bound of the fit spread (estimate: σ_code·√(2/n)/(A·w) at σ 1 code, n 6 thousand)
K_SIG = 5.0                              # shift ≥ K·σ — otherwise "undetermined"
RATIO_OK = (0.5, 2.0)                    # measured shift / expected — outside these bounds the sign is not accepted
RAW_KEEP = 6128 + 16


def _wrapd(x, period):
    return (x + period / 2.0) % period - period / 2.0


def _circ_mean(xs, period):
    return xs[0] + sum(_wrapd(x - xs[0], period) for x in xs) / len(xs)


def _sd(xs, period):
    if len(xs) < 2:
        return 0.0
    m = _circ_mean(xs, period)
    return (sum(_wrapd(x - m, period) ** 2 for x in xs) / (len(xs) - 1)) ** 0.5


def lane_steps(link, lane, later, n):
    """n steps of a lane line → True if the queue emptied after each."""
    for _ in range(n):
        if not delay_step(link, 0x0103, (LANE_LATER if later else 0) | (lane & 7)):
            return False
    return True


def lane_pos(link, lane):
    return r16(link, 0x0110 + (lane & 7), 1)[0] & 0x7F


def _sine_begin(link, lines, log, faults, ranges):
    """GEN_SINE, 0x0A07 = 1, CH1 range selection (like `sine_frames`). → (GEN_SINE answer, CH1 indices, whether the frame was accepted)."""
    g = link.request(GEN_SINE, bytes([1]))
    w16(link, 0x0A07, [1])
    idx = CH1_START
    for _ in range(4):
        w16(link, 0x0300, [idx])
        ranges.append(idx)
        f = lane_frame(link, 0, lines)
        if isinstance(f, LaneFault):
            faults.append(f)
            return g, ranges, False
        if f is None:
            return g, ranges, False
        d = f[1]
        pp, clip = max(d) - min(d), min(d) <= 1 or max(d) >= 254
        nxt = idx - 1 if (clip or pp > SINE_PP_MAX) else idx + 1 if pp < SINE_PP_MIN else idx
        log('CH1 index %d: span %d codes%s' % (idx, pp, ', clipped' if clip else ''))
        if nxt == idx or nxt not in CH1_LIST:
            break
        idx = nxt
    return g, ranges, True


def _sine_end(link, ranges):
    try:
        w16(link, 0x0A07, [0])
        w16(link, 0x0A01, [0])
    finally:
        try:
            link.request(GEN_OFF)
        finally:
            w16(link, 0x0300, [0])
            ranges.append(0)


def s_lane_sign(link, ctx, lines=2, reps=LANE_SIGN_REPS, n=LANE_SIGN_N, lanes=tuple(range(8))):
    """F1.3-A: step sign of an ADC lane line from the sine phase. Run separately (`--lane-sign`), not in the general order. The run folder
    is mandatory: raw frames and tables are written to files before evaluation. The result per lane — "matches" / "opposite" / "undetermined"
    (with a reason) relative to EXPECT_SIGN; no "valid" word."""
    from mcpscope.tools.c1.scen import lanes_sine as LS
    r = Result('ADC lane line step sign')
    if not need_family(r, ctx):
        return r
    if not ctx.out_dir:
        r.step('no run folder (--out-dir): nowhere to write raw frames before evaluation — scenario not started', False)
        return r.finish()
    if not table(link)['gen'] or not table(link)['header']:
        r.step('the generator (0x0034 bit 0) and the frame header (bit 3) are required', False)
        return r.finish()
    r.step('WARNING: the measure of this scenario is wrong (No. 240, analysis 2): the data line moves the latch, not the sine phase; the correct measure is '
           '--lane-window')
    tb = tb_get(link)
    if not tb['ksps'] or not tb['clk0']:
        r.step('ADC clock not set (TB_GET: %s kS/s) — first step 2 (--f1-step 2); the scenario does not change the clock' % tb['ksps'], False)
        return r.finish()
    order = list(r16(link, 0x0108, 8))
    slot = {ln: i for i, ln in enumerate(order)}
    fs = tb['clk0'] * 10.0
    p0 = {ln: lane_pos(link, ln) for ln in lanes}
    r.step('initial line positions 0x0110…: %s; clock %d kS/s, fs %.0f Hz; N = %d steps, repeats %d' % (
        p0, tb['ksps'], fs, n, reps))
    plan = {}
    for ln in lanes:
        if p0[ln] + n <= PCLK_MAX:
            plan[ln] = +1
        elif p0[ln] - n >= 0:
            plan[ln] = -1
        else:
            r.step('lane %d: position %d — neither %d steps up nor down fit into 0…127; lane skipped' % (ln, p0[ln], n), False)
    raw = {}                                   # lane → list of records {cond, rep, lane/ref: {ts, data-hex}}
    steps_log = []
    faults = []
    stray = []                                 # lanes whose position did not return
    f = fe = None
    ranges = []
    restore_fail = []                          # reasons why the position return was stopped
    try:
        g, _, ok = _sine_begin(link, lines, steps_log.append, faults, ranges)
        clk1, k = struct.unpack_from('<I', g, 1)[0], struct.unpack_from('<I', g, 5)[0]
        f = clk1 * k / 2048.0
        fe = f / fs
        period = 1.0 / fe
        if faults or not ok:
            r.data['fault'] = [repr(x) for x in faults]
            ctx.save('lane_sign_fault.json', r.data['fault'])
            r.step('lane frame not accepted during CH1 range selection: %s' % (faults or 'capture refused'), False)
            return r.finish()
        r.step('sine: CLK1 %d Hz, %d periods per 2048 → %.0f Hz; CH1: %s' % (clk1, k, f, '; '.join(steps_log)))

        def grab(ln, ref, cond, rep, store):
            """Two frames in a row (reference, lane): → (reference fit, lane fit) or None on a frame refusal."""
            fr = {}
            for x in (ref, ln):
                got = lane_frame(link, x, lines)
                if got is None or isinstance(got, LaneFault):
                    faults.append(got if got else LaneFault(x, 'capture refused', b''))
                    return None
                fr[x] = got
            store.append(dict(cond=cond, rep=rep, ref=ref, lane=ln, ts_ref=fr[ref][0], ts_lane=fr[ln][0],
                              data_ref=bytes(fr[ref][1]).hex(), data_lane=bytes(fr[ln][1]).hex()))
            return fr

        def fits(store_rows):
            out = []
            for row in store_rows:
                a = LS.fit_lane(list(bytes.fromhex(row['data_ref'])), row['ts_ref'], slot[row['ref']], fe)
                b = LS.fit_lane(list(bytes.fromhex(row['data_lane'])), row['ts_lane'], slot[row['lane']], fe)
                out.append((a, b))
            return out

        for ln in lanes:
            if ln not in plan:
                continue
            if restore_fail:                    # the step queue does not work — do not touch other lanes
                break
            ref = 0 if ln != 0 else 1
            store = raw.setdefault(ln, [])
            d = plan[ln]
            try:
                for cond, move in (('init', 0), ('shift', d), ('back', -d)):
                    if move:
                        if not lane_steps(link, ln, move > 0, n):
                            r.step('lane %d: the step queue did not empty (0x0106 bit 0) after %d steps' % (ln, n), False)
                            raise _Stop()
                        want = p0[ln] + (d * n if cond == 'shift' else 0)
                        got = lane_pos(link, ln)
                        if got != want:
                            r.step('lane %d, %s: position %d, expected %d (end stop or steps have no effect) — lane stopped' % (
                                ln, cond, got, want), False)
                            stray.append(ln)
                            raise _Stop()
                    for rep in range(reps):
                        if grab(ln, ref, cond, rep, store) is None:
                            r.step('lane %d, %s: frame not accepted: %r' % (ln, cond, faults[-1]), False)
                            raise _Stop()
                    ctx.save('lane_sign_L%d_raw.json' % ln, dict(lane=ln, ref=ref, p0=p0[ln], dir=d, n=n, fs=fs, f=f, lines=lines,
                                                                  order=order, rows=store))
                    if cond == 'init':
                        a, b = fits(store)[0]
                        weak = [(x, v) for x, v in (('reference', a), ('lane', b)) if v['amp'] < LS.AMP_MIN or (v['resid'] or 9) > LS.RESID_MAX]
                        if weak:
                            r.step('lane %d: no signal or not a sine (%s) — no steps were made, the other lanes were not checked' % (
                                ln, '; '.join('%s: amplitude %s, residual %s' % (x, v['amp'], v['resid']) for x, v in weak)), False)
                            r.data['no_signal'] = ln
                            raise _Stop(all_lanes=True)
            except _Stop as s:
                if s.all_lanes:
                    break
            finally:
                # return to the initial position on any outcome; the number of steps is limited
                try:
                    cur = lane_pos(link, ln)
                    guard = 2 * n + 8
                    while cur != p0[ln] and guard:
                        if not lane_steps(link, ln, cur < p0[ln], 1):
                            restore_fail.append('lane %d: during the return the step queue did not empty (0x0106 bit 0) — the return stopped at position %d '
                                                '(initial %d); no further steps are sent' % (ln, cur, p0[ln]))
                            break
                        cur = lane_pos(link, ln)
                        guard -= 1
                finally:
                    end = lane_pos(link, ln)
                    if end != p0[ln] and ln not in stray:
                        stray.append(ln)
    finally:
        _sine_end(link, ranges)                # first switch the generator off and restore CH1 — then report the return
    for why in restore_fail:
        r.step(why, False)
    off = link.request(FPGA_STATUS)[130]
    ch1 = r16(link, 0x0300, 1)[0]
    r.step('generator after: %s; 0x0300 = %d (the coarsest)' % ('ON' if off else 'off', ch1), not off and ch1 == 0)
    end = {ln: lane_pos(link, ln) for ln in lanes}
    r.step('positions after the scenario: %s; initial: %s' % (end, p0), end == p0)
    r.data.update(p0=p0, end=end, plan=plan, fs=fs, f=f)
    # ---- tables — to a file before evaluation
    tsv = ['lane\tcond\trep\tref\tts_ref\tts_lane\tdelta_ref\tdelta_lane\tdiff\tamp_ref\tamp_lane\tresid_ref\tresid_lane\n']
    per = {}
    for ln, rows in raw.items():
        for row, (a, b) in zip(rows, fits(rows)):
            dif = _wrapd(b['delta'] - a['delta'], period) if fe else float('nan')
            per.setdefault(ln, {}).setdefault(row['cond'], []).append(dict(diff=dif, ref=a, lane=b))
            tsv.append('%d\t%s\t%d\t%d\t%d\t%d\t%.3f\t%.3f\t%.3f\t%s\t%s\t%s\t%s\n' % (
                ln, row['cond'], row['rep'], row['ref'], row['ts_ref'], row['ts_lane'], a['delta'], b['delta'], dif, a['amp'],
                b['amp'], a['resid'], b['resid']))
    ctx.save('lane_sign_table.tsv', ''.join(tsv))
    if r.data.get('no_signal') is not None:
        return r.finish()
    # ---- evaluation
    verdicts = {}
    for ln in lanes:
        v = dict(lane=ln, p0=p0[ln])
        verdicts[ln] = v
        if ln not in plan:
            v.update(verdict='undetermined', why='position %d: neither %d steps up nor down fit into 0…127' % (p0[ln], n))
            continue
        c = per.get(ln, {})
        if not all(len(c.get(x, [])) == reps for x in ('init', 'shift', 'back')):
            v.update(verdict='undetermined', why='not all repeats captured (lane stopped, see the failed steps)')
            continue
        xs = {x: [q['diff'] for q in c[x]] for x in c}
        m = {x: _circ_mean(xs[x], period) for x in xs}
        sds = [max(_sd(xs[x], period), SD_FLOOR) for x in xs]
        sd = (sum(s * s for s in sds) / len(sds)) ** 0.5
        sig = sd * (2.0 / reps) ** 0.5
        shift = _wrapd(m['shift'] - m['init'], period)
        back = _wrapd(m['back'] - m['init'], period)
        exp = EXPECT_SIGN * plan[ln] * n * IODELAY_STEP_PS * 1e-12 * fs
        ratio = shift / exp if exp else float('nan')
        v.update(dir=plan[ln], init=round(m['init'], 3), shift_meas=round(shift, 3), expected=round(exp, 3), ratio=round(ratio, 3),
                 residual=round(shift - exp, 3), mag_residual=round(abs(shift) - abs(exp), 3), back_resid=round(back, 3), sd=round(sd, 3), sigma_shift=round(sig, 3))
        if ln in stray:
            v.update(verdict='undetermined', why='the line position did not return to the initial one')
        elif abs(shift) < K_SIG * sig:
            v.update(verdict='undetermined', why='shift %.3f sample is less than %g·σ (σ = %.3f)' % (shift, K_SIG, sig))
        elif not RATIO_OK[0] <= abs(ratio) <= RATIO_OK[1]:
            v.update(verdict='undetermined', why='the shift magnitude %.3f against the expected %.3f differs by more than 2 times' % (shift, exp))
        elif abs(back) > abs(shift) / 2.0:
            v.update(verdict='undetermined', why='after the return δ remained at %.3f sample (shift %.3f)' % (back, shift))
        else:
            v.update(verdict='matches' if shift * exp > 0 else 'opposite', why='')
    r.data['lanes'] = {str(x): v for x, v in verdicts.items()}
    ctx.save('lane_sign_summary.json', dict(expect_sign=EXPECT_SIGN, step_ps=IODELAY_STEP_PS, n=n, reps=reps, fs=fs, f=f,
                                             lanes=r.data['lanes']))
    for ln, v in verdicts.items():
        if v['verdict'] == 'undetermined':
            r.step('lane %d: undetermined — %s' % (ln, v['why']), False)
        else:
            r.step('lane %d: sign %s (step direction %s, N %d); δ shift %.3f sample against the expected %.3f (ratio %.2f), residual %.3f (by magnitude %.3f); '
                   'after the return %.3f; σ of the shift %.3f' % (
                       ln, v['verdict'], 'later' if v['dir'] > 0 else 'earlier', n, v['shift_meas'], v['expected'], v['ratio'],
                       v['residual'], v['mag_residual'], v['back_resid'], v['sigma_shift']))
    kinds = sorted({v['verdict'] for v in verdicts.values()})
    r.data['summary'] = kinds
    r.step('result per lane: %s (expectation per UG289/A6: "later" — δ smaller; EXPECT_SIGN = %+d)' % (
        ', '.join('%s — %s' % (k, [x for x, v in verdicts.items() if v['verdict'] == k]) for k in kinds), EXPECT_SIGN))
    return r.finish()


class _Stop(Exception):
    def __init__(self, all_lanes=False):
        Exception.__init__(self)
        self.all_lanes = all_lanes


ALL.update(lane_sign=s_lane_sign)
F13_STEPS = {'lane_sign': ('ident', 'lane_sign')}


# =============================================================================================== F1.3-G: lane data line window
# Analysis 2: the lane data delay line (port 0x0103) moves the LATCH moment of the finished code; the visible sign is
# the share of glitched samples of a lane sitting on the latch boundary (on the device lane 5: ≈ 1900 of 12 272 by the single rejection of analysis 2, ≈ 1 210 by the `bad_count` method, at delay 0; 10–20 after +64).
# Scenario: the selected lanes (all by default), on each — three passes in steps of S (8) from end stop to end stop: "down" from the initial position
# p0 to 0, "up" 0 → 127, "down" 127 → p0 (return). At each counter position (0x0110+L) — reps lane stream frames, in each
# the number of glitched samples (`lanes_sine.bad_count`: fit of a sine of known frequency discarding deviations > 4 codes, glitched —
# a deviation of more than 4 codes from the final fit), δ (modulo P) and the residual (RMS of non-glitched samples). The result is a "counter → glitches" table per
# pass and a conclusion on which direction of the counter the glitches change in; no "valid" word. Step sign = the counter direction the boundary moves to.
# On the F1.2 FPGA design the line sign is opposite to UG289 (SETN, `mcb_rx.v:93`): at counter 0 the "down" pass hits the end stop (no step is issued at the edge), the
# "up" pass does not move the line (it sits on the lower end stop), and the "down" pass from 127 moves it up: the table shows this rather than hiding it.
# The real line position is not readable (DF is not routed out): after the scenario the counter = p0 (checked by reading), the line on the F1.2 FPGA design — not.
# Device writes — as in lane_sign: port 0x0103 (steps), 0x0A01/0x0A07, 0x0300 (CH1), GEN_SINE/GEN_OFF; the clock is not changed.
LW_STEP, LW_REPS = 8, 2
LW_FLAT_FRAC = 0.2                       # a glitch change below this share of the largest (and below LW_FLAT_MIN) — "flat"
LW_FLAT_MIN = 20.0                       # samples


def lw_positions(p0, step):
    """→ [(pass name, [counter positions])]: "down" p0 → 0, "up" 0 → 127, "down" 127 → p0 (steps of step, the last one — exactly into the end stop)."""
    def run(a, b):
        out, x = [a], a
        while x != b:
            x = max(b, x - step) if b < a else min(b, x + step)
            out.append(x)
        return out
    return [('down', run(p0, 0)), ('up', run(0, PCLK_MAX)), ('down2', run(PCLK_MAX, p0))]


def lw_trend(rows):
    """rows: [(position, mean number of glitches)] of one pass → ('rising' | 'falling' | 'flat' | 'too few points', change):
    mean glitches in the upper third of positions against the lower third (by counter position)."""
    pts = sorted(rows)
    if len(pts) < 3:
        return 'too few points', 0.0
    k = max(1, len(pts) // 3)
    lo = sum(b for _, b in pts[:k]) / k
    hi = sum(b for _, b in pts[-k:]) / k
    mx = max(b for _, b in pts)
    ch = hi - lo
    if abs(ch) < max(LW_FLAT_FRAC * mx, LW_FLAT_MIN):
        return 'flat', ch
    return ('rising' if ch > 0 else 'falling'), ch


def lw_sign_reversed(trends):
    """The "up" pass does not change the glitches while "down2" does — the line is at the end stop, the step sign is reversed (F1.2 FPGA design, No. 248). The same behaviour of the passes
    (both change or both do not) — no sign of it, whatever the direction of the result."""
    ch = ('rising', 'falling')
    return trends.get('up') not in ch and trends.get('down2') in ch


def lw_direction(trends):
    """trends: {pass: trend} → text "glitches change towards N" (over the passes where they change)."""
    ch = {k: v for k, v in trends.items() if v in ('rising', 'falling')}
    if not ch:
        if any(v == 'too few points' for v in trends.values()) and not any(v == 'flat' for v in trends.values()):
            return 'direction undetermined: too few points'
        return 'glitches do not change in any pass: the boundary is not visible in the window or the line did not move'
    # rising with the counter ⇒ glitches go away with "earlier" steps (counter ↓); falling with the counter ⇒ with "later" steps (counter ↑)
    dirs = {('down (counter ↓, "earlier")' if v == 'rising' else 'up (counter ↑, "later")') for v in ch.values()}
    if len(dirs) > 1:
        return 'passes disagree: %s' % '; '.join('%s — glitches %s with the counter' % (k, v) for k, v in ch.items())
    return 'glitches change towards N: they decrease when the counter moves %s' % dirs.pop()


LW_BAND_MIN = 64.0                       # No. 266: a position is in the glitch band if the mean number of glitches is above the lane background (median) …
LW_BAND_FRAC = 0.5                       # … by at least LW_BAND_MIN samples and LW_BAND_FRAC of the background (background 12 → threshold 76; background 82 → 146)
LW_BG_MAX = 120.0                        # lane background (median) above this — no "clean" positions, no proposal. F1.4 data: clean positions —
# ones…tens of glitches (lane 4 — up to 54, lane 7 — median 82…89, the largest clean one 106 at 12 272 samples); the glitch band — from 172
LW_RELAX = 0.5                           # F1.4-D: the confirming threshold of the second pass = LW_RELAX·(LW_BAND_MIN, LW_BAND_FRAC) → background + max(32, 0.25·background).
# F1.4b data, 850 MS/s, lane 4: position 0 — "up" 83, "down2" 56 at background 3 (threshold 67 not reached, a band at the edge: end stop 0 gives an incomplete glitch);
# F1.4 clean positions — up to 54 at background 43 (lane 4) and 106 at background 82…89 (threshold 117 is higher)
LW_AGREE = ('up', 'down2')            # passes that must give the same band (the "down" pass from p0 is often a single point)


def lw_band(pts):
    """pts: [(position, mean number of glitches)] of one pass → dict(bg, thr, band=[positions in the band], runs=[(lo, hi)]).
    Background — the median of the means over the pass; band — positions where glitches exceed the background by max(LW_BAND_MIN, LW_BAND_FRAC·background).
    runs — continuous (by neighbouring points of the pass) groups of band positions."""
    pts = sorted(pts)
    ys = sorted(b for _, b in pts)
    n = len(ys)
    bg = ys[n // 2] if n % 2 else (ys[n // 2 - 1] + ys[n // 2]) / 2.0
    thr = bg + max(LW_BAND_MIN, LW_BAND_FRAC * bg)
    band = [p for p, b in pts if b > thr]
    runs, cur, inb = [], None, set(band)
    for p, _ in pts:
        if p in inb:
            cur = [cur[0], p] if cur else [p, p]
        elif cur:
            runs.append(tuple(cur))
            cur = None
    if cur:
        runs.append(tuple(cur))
    return dict(bg=bg, thr=thr, band=band, runs=runs)


def _lw_merge(runs):
    out = []
    for lo, hi in sorted(runs):
        if out and lo <= out[-1][1] + 1:
            out[-1][1] = max(out[-1][1], hi)
        else:
            out.append([lo, hi])
    return [tuple(x) for x in out]


def _lw_confirm(own, other, pts, inf, step, near):
    """A band of one pass that has no pair in the other is confirmed by positions of the other pass near it (tolerance step)
    where glitches exceed the relaxed threshold (LW_RELAX, see above); the confirming positions join the band of the other pass. Only for an already
    found strict band of the first pass: a relaxed band is never created on its own."""
    thr = inf['bg'] + max(LW_BAND_MIN, LW_BAND_FRAC * inf['bg'] ) * LW_RELAX
    out = list(other)
    for x in own:
        if any(near(x, y) for y in other):
            continue
        hit = [p for p, m in pts if m > thr and x[0] - step <= p <= x[1] + step]
        if hit:
            out.append((min(hit), max(hit)))
    return out


def _lw_same_counters(passes, info):
    """F1.4-D review: the "down" and "up" passes at the same counter positions (the line follows the counter — the same glitches). A disagreement:
    at a position one pass has glitches above the strict threshold, and the other — not above the confirming one. → disagreement text or ''.
    Not visible: a mirror around p0 with p0 ≈ 64 and after the end stop — the passes are the same even with a reversed sign (analysed in F1.4-D)."""
    if 'down' not in info or 'up' not in info:
        return ''
    ref = info['up']
    thr_s = ref['bg'] + max(LW_BAND_MIN, LW_BAND_FRAC * ref['bg'])
    thr_r = ref['bg'] + max(LW_BAND_MIN, LW_BAND_FRAC * ref['bg']) * LW_RELAX
    a, b = dict(passes['down']), dict(passes['up'])
    bad = [p for p in sorted(set(a) & set(b)) if (a[p] > thr_s and b[p] <= thr_r) or (b[p] > thr_s and a[p] <= thr_r)]
    if bad:
        return 'the down and up passes at the same counter positions give different glitches (%s): the line does not follow the counter — reversed step sign?' % (
            ', '.join('%d: %.0f / %.0f' % (p, a[p], b[p]) for p in bad[:6]))
    return ''


def lw_lane_verdict(passes, step):
    """passes: {pass name: [(position, mean glitches)]} of one lane → dict(agree, why, bands, band, clean, suggest).
    The LW_AGREE passes agree if both bands are empty or every band of one pass has an overlapping (with tolerance step)
    band of the other. band — union of the bands of both passes; clean — clean stretches between the bands and the edges 0…127;
    suggest — the middle of the largest clean stretch (the edges 0 and 127 are stretch boundaries too)."""
    info = {k: lw_band(v) for k, v in passes.items() if len(v) >= 3}
    missing = [k for k in LW_AGREE if k not in info]
    if missing:
        return dict(agree=False, why='no pass data: %s' % ', '.join(missing), passes={k: v for k, v in info.items()}, band=[],
                    clean=[], suggest=None)
    hi_bg = {k: info[k]['bg'] for k in LW_AGREE if info[k]['bg'] > LW_BG_MAX}
    if hi_bg:                                  # glitches almost everywhere: no clean stretch, nothing to take the middle of
        return dict(agree=False, why='glitch background above %g samples (%s): no clean positions, no proposal' % (
            LW_BG_MAX, ', '.join('%s %.0f' % kv for kv in hi_bg.items())), passes=info, band=[], clean=[], suggest=None)
    a, b = (info[k]['runs'] for k in LW_AGREE)
    near = lambda x, y: x[0] <= y[1] + step and y[0] <= x[1] + step
    a, b = _lw_confirm(a, b, passes[LW_AGREE[1]], info[LW_AGREE[1]], step, near), _lw_confirm(b, a, passes[LW_AGREE[0]], info[LW_AGREE[0]], step, near)
    # F1.4-D (review): comparison — only in the common position range of both passes ("down2" ends at p0 and does not see a band below it);
    # bands outside the range are not compared, those crossing it are clipped, a clipped edge is not compared. Bands of the same boundary must
    # match by edges (tolerance step): overlap is not enough — with a reversed sign and p0 > 0 the bands overlap near 127, but the edges differ
    lo_c = max(min(p for p, _ in passes[k]) for k in LW_AGREE)
    hi_c = min(max(p for p, _ in passes[k]) for k in LW_AGREE)
    clip = lambda rs: [(max(x[0], lo_c), min(x[1], hi_c)) for x in rs if x[1] >= lo_c and x[0] <= hi_c]
    ac, bc = clip(a), clip(b)
    edges = lambda x, y: all(u == lim or v == lim or abs(u - v) <= step for (u, v), lim in zip(zip(x, y), (lo_c, hi_c)))
    agree = (all(any(near(x, y) and edges(x, y) for y in bc) for x in ac) and all(any(near(x, y) and edges(x, y) for y in ac) for x in bc))
    same = _lw_same_counters(passes, info)
    if same:
        agree = False
    band = _lw_merge(a + b)
    clean, x = [], 0
    for lo, hi in band:
        if lo > x:
            clean.append((x, lo - 1))
        x = hi + 1
    if x <= PCLK_MAX:
        clean.append((x, PCLK_MAX))
    best = max(clean, key=lambda c: c[1] - c[0]) if clean else None
    return dict(agree=agree, why='' if agree else same or 'bands of passes %s and %s do not match (edges differ or no pair): %s against %s' % (
        LW_AGREE[0], LW_AGREE[1], a, b), passes=info, band=band, clean=clean, suggest=(best[0] + best[1]) // 2 if best else None)


BOOTINFO_ADDR = 0x43700000          # bootinfo_abi.h: loader block; +44 flags (bit 0 — the FPGA design was loaded now), +128 image length, +132 its CRC-32
VERIFIED_SIGNS = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'verified_signs.json')


def lw_verified_designs(extra=None):
    """List of builds with a verified line sign: the file `verified_signs.json` and (if given) an additional file of the same format."""
    out = []
    for p in (VERIFIED_SIGNS, extra):
        if p:
            for d in json.load(open(p))['designs']:
                out.append(dict(sha256=d['sha256'], len=int(d['len']), crc32=int(str(d['crc32']), 16), usercode=int(str(d['usercode']), 16) & 0xFFFF))
    return out


def lw_design_ident(link):
    """FPGA design image from the loader block (MEM_READ 512 bytes) → dict(loaded_now, len, crc) or None if the block was not read or is invalid (answer shorter than
    512, contract ≠ 1, size ≠ 512, CRC-32 of bytes 16…511 does not match +12 — as in bootinfo.c). The device does not provide the sha256 sum (the app does not read it;
    the file is on the loader's disk): the pair length + CRC-32 of the image the loader sent to the FPGA is identified. Only if the FPGA design was loaded
    at this app start: otherwise length 0 — "unknown"."""
    try:
        b = mem(link, BOOTINFO_ADDR, 512)
    except (L.DeviceError, L.LinkLost):
        return None
    if len(b) < 512:
        return None
    u = lambda o: struct.unpack_from('<I', b, o)[0]
    if u(4) != 1 or u(8) != 512 or u(12) != zlib.crc32(b[16:512]) & 0xFFFFFFFF:
        return None
    return dict(loaded_now=bool(u(44) & 1), len=u(128), crc=u(132))


def lw_match_design(ident, usercode, designs):
    """→ list records whose length, image CRC-32 and USERCODE (16 bits, any byte order, like uc16 in caps.c) match the ones read."""
    if not ident or not ident['loaded_now']:
        return []
    uc = {usercode & 0xFFFF, (usercode >> 8 & 0xFF) | (usercode & 0xFF) << 8, usercode >> 16 & 0xFFFF}
    return [d for d in designs if (d['len'], d['crc32']) == (ident['len'], ident['crc']) and d['usercode'] in uc]


def _s_lane_window(link, ctx, lines=2, reps=LW_REPS, step=LW_STEP, lanes=tuple(range(8)), rate=None, edge=None, st=None, verified=None):
    """F1.3-G: lane data line window by the number of glitched samples (see the block above). Separately (`--lane-window`); the run folder is mandatory.
    rate — clock, kS/s (850000/950000/1000000), set by TB_SET as in C-18; None — do not change the clock (an already set one is required)."""
    from mcpscope.tools.c1.scen import lanes_sine as LS
    r = Result('ADC lane data line window')
    if not need_family(r, ctx):
        return r
    if not ctx.out_dir:
        r.step('no run folder (--out-dir): nowhere to write raw frames before evaluation — scenario not started', False)
        return r.finish()
    if not table(link)['gen'] or not table(link)['header']:
        r.step('the generator (0x0034 bit 0) and the frame header (bit 3) are required', False)
        return r.finish()
    if rate is not None:
        if rate not in (800000, 850000, 950000, 1000000):
            r.step('clock %s kS/s: allowed 800000, 850000, 950000, 1000000 (800 — the ADC datasheet limit, mode 4/4)' % rate, False)
            return r.finish()
        if not tb_try(link, r, rate):
            return r.finish()
    tb = tb_get(link)
    if not tb['ksps'] or not tb['clk0']:
        r.step('ADC clock not set (TB_GET: %s kS/s) — first step 2 (--f1-step 2) or --lw-rate' % tb['ksps'], False)
        return r.finish()
    if edge is not None:                       # F1.4-D: receive edge per lane; the wrapper restores the previous value (st['old'])
        st['old'] = r16(link, 0x0100, 1)[0]
        w16(link, 0x0100, [edge])
        back = r16(link, 0x0100, 1)[0]
        r.step('--lw-edge: 0x0100 was 0x%02X, written 0x%02X, read 0x%02X (lane bit: 0 — Q0, 1 — Q1)' % (st['old'], edge, back),
               back == edge)
        if back != edge:
            return r.finish()
    regs = lw_regs(link)
    r.data['regs'] = regs
    r.step('FPGA design registers: %s' % ', '.join('%s = %s' % kv for kv in regs.items()))
    ident = lw_design_ident(link)
    known = lw_match_design(ident, int(regs['USERCODE'], 16), lw_verified_designs(verified))
    sign_ok = bool(known)
    r.data['image'] = ident
    r.data['sign_verified'] = sign_ok
    r.step('FPGA design image (loader block): %s; line sign %s' % (
        'not read or invalid (contract, size, block CRC)' if ident is None else 'FPGA design loaded at this start: %s, length %d, CRC-32 %08x' % (
            'yes' if ident['loaded_now'] else 'no', ident['len'], ident['crc']),
        'verified (sum %s…)' % known[0]['sha256'][:12] if sign_ok else 'NOT VERIFIED (No. 252): data are written, there will be no position proposals'))
    order = list(r16(link, 0x0108, 8))
    slot = {ln: i for i, ln in enumerate(order)}
    fs = tb['clk0'] * 10.0
    p0 = {ln: lane_pos(link, ln) for ln in lanes}
    r.step('initial counter positions 0x0110…: %s; clock %d kS/s, fs %.0f Hz; step %d, frames per position %d (the line is not readable: '
           'the real position — from the glitches)' % (p0, tb['ksps'], fs, step, reps))
    raw, stray, faults, steps_log, ranges, restore_fail = {}, [], [], [], [], []
    f = fe = None
    try:
        g, _, ok = _sine_begin(link, lines, steps_log.append, faults, ranges)
        clk1, k = struct.unpack_from('<I', g, 1)[0], struct.unpack_from('<I', g, 5)[0]
        f = clk1 * k / 2048.0
        fe = f / fs
        if faults or not ok:
            r.data['fault'] = [repr(x) for x in faults]
            ctx.save('lane_window_fault.json', r.data['fault'])
            r.step('lane frame not accepted during CH1 range selection: %s' % (faults or 'capture refused'), False)
            return r.finish()
        r.step('sine: CLK1 %d Hz, %d periods per 2048 → %.0f Hz; CH1: %s' % (clk1, k, f, '; '.join(steps_log)))
        for ln in lanes:
            if restore_fail:                   # the step queue does not work — do not touch other lanes
                break
            rows = raw.setdefault(ln, [])
            try:
                cur = p0[ln]
                for pname, poss in lw_positions(p0[ln], step):
                    for pos in poss:
                        if pos != cur:
                            if not lane_steps(link, ln, pos > cur, abs(pos - cur)):
                                r.step('lane %d: the step queue did not empty (0x0106 bit 0) on the way %d → %d' % (ln, cur, pos), False)
                                raise _Stop()
                            cur = lane_pos(link, ln)
                            if cur != pos:
                                r.step('lane %d, pass "%s": position %d, expected %d — steps have no effect or end stop; lane stopped' % (
                                    ln, pname, cur, pos), False)
                                stray.append(ln)
                                raise _Stop()
                        for rep in range(reps):
                            got = lane_frame(link, ln, lines)
                            if got is None or isinstance(got, LaneFault):
                                faults.append(got if got else LaneFault(ln, 'capture refused', b''))
                                r.step('lane %d, %s, position %d: frame not accepted: %r' % (ln, pname, pos, faults[-1]), False)
                                raise _Stop()
                            rows.append(dict(pas=pname, pos=pos, rep=rep, ts=got[0], data=bytes(got[1]).hex()))
                            if not rows[:-1]:
                                a = LS.bad_count(got[1], got[0], slot[ln], fe)
                                if a['amp'] < LS.AMP_MIN:
                                    r.step('lane %d: no signal (amplitude %s codes) — steps stopped, the other lanes were not checked' % (
                                        ln, a['amp']), False)
                                    r.data['no_signal'] = ln
                                    raise _Stop(all_lanes=True)
                    ctx.save('lane_window_L%d_raw.json' % ln, dict(lane=ln, p0=p0[ln], step=step, reps=reps, fs=fs, f=f, lines=lines,
                                                                    order=order, rows=rows))
            except _Stop as s:
                if s.all_lanes:
                    break
            finally:
                try:
                    ctx.save('lane_window_L%d_raw.json' % ln, dict(lane=ln, p0=p0[ln], step=step, reps=reps, fs=fs, f=f, lines=lines,
                                                                    order=order, rows=rows))
                    # return the counter to the initial position on any outcome; the number of steps is limited
                    cur = lane_pos(link, ln)
                    guard = 2 * PCLK_MAX + 8
                    while cur != p0[ln] and guard:
                        if not lane_steps(link, ln, cur < p0[ln], 1):
                            restore_fail.append('lane %d: during the return the step queue did not empty (0x0106 bit 0) — the return stopped at '
                                                'position %d (initial %d); no further steps are sent' % (ln, cur, p0[ln]))
                            break
                        cur = lane_pos(link, ln)
                        guard -= 1
                finally:
                    if lane_pos(link, ln) != p0[ln] and ln not in stray:
                        stray.append(ln)
    finally:
        _sine_end(link, ranges)                # first switch the generator off and restore CH1 — then report the return
    for why in restore_fail:
        r.step(why, False)
    off = link.request(FPGA_STATUS)[130]
    ch1 = r16(link, 0x0300, 1)[0]
    r.step('generator after: %s; 0x0300 = %d (the coarsest)' % ('ON' if off else 'off', ch1), not off and ch1 == 0)
    end = {ln: lane_pos(link, ln) for ln in lanes}
    r.step('counter positions after the scenario: %s; initial: %s (the real line position is not readable; on the F1.2 FPGA design after the '
           '"down" pass from 127 it is not equal to the counter — until the FPGA design is reloaded)' % (end, p0), end == p0)
    r.data.update(p0=p0, end=end, fs=fs, f=f)
    if r.data.get('no_signal') is not None:
        return r.finish()
    tsv = ['lane\tpass\tpos\trep\tts\tbad\tn\tbad_frac\tdelta\tresid\tamp\n']
    per = {}
    for ln, rows in raw.items():
        for row in rows:
            a = LS.bad_count(list(bytes.fromhex(row['data'])), row['ts'], slot[ln], fe)
            row.update(a)
            per.setdefault(ln, {}).setdefault(row['pas'], {}).setdefault(row['pos'], []).append(a)
            tsv.append('%d\t%s\t%d\t%d\t%d\t%d\t%d\t%.4f\t%s\t%s\t%s\n' % (
                ln, row['pas'], row['pos'], row['rep'], row['ts'], a['bad'], a['n'], a['bad'] / a['n'], a['delta'], a['resid'], a['amp']))
    ctx.save('lane_window_table.tsv', ''.join(tsv))
    cells = {}
    for ln, rows in raw.items():                   # F2-Zh: glitches by FIFO cell (frame byte index mod 32) and bit — over all lane frames and positions
        gc = glitch_cells([bytes.fromhex(row['data']) for row in rows])
        cells[str(ln)] = gc
        r.step('lane %d: glitches by |d2| > 32 — %d samples in %d events over %d frames; by frame byte index mod 32: %s; by bit: %s' % (
            ln, gc['exceed'], gc['events'], gc['frames'], {k: v for k, v in enumerate(gc['by_mod']) if v} or 'none',
            {k: v for k, v in enumerate(gc['by_bit']) if v} or 'none'))
    r.data['glitch_cells'] = cells
    ctx.save('lane_window_cells.json', cells)
    summary = {}
    for ln in lanes:
        if ln not in per:
            r.step('lane %d: no data (see the failed steps)' % ln, False)
            continue
        trends, tab = {}, {}
        for pname, byp in per[ln].items():
            pts = [(pos, sum(x['bad'] for x in xs) / len(xs)) for pos, xs in byp.items()]
            trends[pname] = lw_trend(pts)[0]
            tab[pname] = [dict(pos=pos, bad=[x['bad'] for x in byp[pos]], mean=round(m, 1), delta=[x['delta'] for x in byp[pos]],
                               resid=[x['resid'] for x in byp[pos]]) for pos, m in pts]
        direction = lw_direction(trends)
        pas = {pname: [(x['pos'], x['mean']) for x in tabrows] for pname, tabrows in tab.items()}
        vd = lw_lane_verdict(pas, step)
        summary[str(ln)] = dict(p0=p0[ln], trends=trends, direction=direction, table=tab, returned=ln not in stray,
                                agree=vd['agree'], why=vd['why'], bg={k: round(v['bg'], 1) for k, v in vd['passes'].items()},
                                band=vd['band'], clean=vd['clean'], suggest=vd['suggest'])
        for pname, tabrows in tab.items():
            r.step('lane %d, pass "%s" (counter → glitched samples, mean over %d frames; residual, codes): %s' % (
                ln, pname, reps, '; '.join('%d → %.0f (res. %s)' % (x['pos'], x['mean'], x['resid'][0]) for x in tabrows)))
        r.step('lane %d: trends per pass %s; %s' % (ln, trends, direction))
        r.step('lane %d: background (median) %s; glitch band %s; clean stretches %s; proposed position %s%s' % (
            ln, summary[str(ln)]['bg'], ' and '.join('%d…%d' % x for x in vd['band']) or 'none', vd['clean'], vd['suggest'],
            '' if vd['agree'] else '; PASSES DISAGREE: ' + vd['why']), vd['agree'] and ln not in stray)
    moved = [ln for ln in lanes if ln in raw and len(raw[ln]) > 1]
    # F1.4-D: sign of a reversed sign — the "up" and "down2" passes behave asymmetrically (line at the end stop: "up" does not change,
    # "down2" does). The former "the word 'down' in the result" also triggered on the F1.4 FPGA design (a boundary near the upper edge gives "down" with a correct sign)
    reversed_sign = [ln for ln in moved if str(ln) in summary and lw_sign_reversed(summary[str(ln)]['trends'])]
    line_state = 'unknown — reload the FPGA design' if moved else 'unchanged'
    if moved:                                  # No. 252: the real line is not readable; after the scenario it may not be at p0
        r.step('WARNING: the real data line of lanes %s may not be at p0 (counter = p0, the line is not readable%s) — before further '
               'measurements reload the FPGA design' % (moved, '; result "down" — reversed sign, the line after the "down" pass from 127 is above p0'
                                              if reversed_sign else ''), not reversed_sign)
    r.data['lanes'] = summary
    if not sign_ok:                            # No. 252: line sign not verified — the table stays, no position is proposed
        for v in summary.values():
            v['suggest_unverified'], v['suggest'] = v['suggest'], None
        r.step('line sign not verified (No. 252): the FPGA design build is not in the verified list (verified_signs.json) or its image is unknown (the FPGA design was already running '
               'when the app started — load it again, firstload); the result is not "passed", no position proposals', False)
    r.data['suggest'] = {ln: v['suggest'] for ln, v in summary.items()}
    r.step('proposed data line positions (middle of the largest clean stretch; clock %d kS/s): %s' % (
        tb['ksps'], ', '.join('lane %s — %s' % (ln, v['suggest']) for ln, v in summary.items())))
    ctx.save('lane_window_summary.json', dict(step=step, reps=reps, fs=fs, f=f, ksps=tb['ksps'], line_state=line_state, lanes=summary,
                                              suggest=r.data['suggest'], regs=regs, edge=edge, image=ident, sign_verified=sign_ok, glitch_cells=cells))
    return r.finish()


def glitch_cells(frames, hdr=16, j=32, mod=32):
    """F2-Zh: glitch count by output FIFO cell. frames — frame samples WITHOUT the header (like lane_frame) or (hdr=0) whole frames with
    the header; hdr — offset of the first sample in the frame (frame byte index = hdr + sample index). A glitched sample — |second difference| > j
    (like rxcal_glitches of the firmware). Consecutive glitched samples are one event; it is attributed to the sample with the largest |d2|.
    → dict(frames, exceed (samples above the threshold, = the firmware count), events, by_mod (events by frame byte index mod `mod`),
    by_bit (events by the top bit of the XOR of the sample and the mean of its neighbours — an estimate of the corrupted bit), cells (sample mod: {bit: n}))."""
    by_mod, by_bit, cells = [0] * mod, [0] * 8, {}
    exceed = events = nf = 0
    for fr in frames:
        x = list(fr)
        nf += 1
        i, n = 1, len(x)
        while i < n - 1:
            d = abs(x[i + 1] - 2 * x[i] + x[i - 1])
            if d <= j:
                i += 1
                continue
            best, bi = d, i
            while i < n - 1 and abs(x[i + 1] - 2 * x[i] + x[i - 1]) > j:
                exceed += 1
                dd = abs(x[i + 1] - 2 * x[i] + x[i - 1])
                if dd > best:
                    best, bi = dd, i
                i += 1
            events += 1
            m = (hdr + bi) % mod
            v = x[bi] ^ ((x[bi - 1] + x[bi + 1]) >> 1)
            bit = v.bit_length() - 1 if v else 0
            by_mod[m] += 1
            by_bit[bit] += 1
            cells.setdefault(m, {}).setdefault(bit, 0)
            cells[m][bit] += 1
    return dict(frames=nf, exceed=exceed, events=events, by_mod=by_mod, by_bit=by_bit, cells={str(k): v for k, v in sorted(cells.items())})


def lw_regs(link):
    """F1.4-D: 0x0100, 0x0102, 0x0118…0x011F (lane clocks, if present) and USERCODE (FPGA_STATUS[4:8]) — so that runs can be compared."""
    st = link.request(FPGA_STATUS)
    out = {'0x0100': '0x%02X' % r16(link, 0x0100, 1)[0], '0x0102': '0x%02X' % r16(link, 0x0102, 1)[0]}
    for n, v in enumerate(r16(link, 0x0118, 8)):
        out['0x%04X' % (0x0118 + n)] = '0x%02X' % v
    out['USERCODE'] = '0x%08X' % struct.unpack_from('<I', st, 4)[0]
    return out


def s_lane_window(link, ctx, edge=None, **kw):
    """F1.3-G + F1.4-D: wrapper — `edge` (0x00…0xFF) is written to 0x0100 and the previous value is restored in finally (failure, link loss). Without `edge` 0x0100 is not touched."""
    if edge is not None and not (isinstance(edge, int) and 0 <= edge <= 0xFF):
        r = Result('ADC lane data line window')
        r.step('--lw-edge %r: allowed 0x00…0xFF; 0x0100 not touched' % (edge,), False)
        return r.finish()
    st = {}
    r = None
    try:
        r = _s_lane_window(link, ctx, edge=edge, st=st, **kw)
        return r
    finally:
        if 'old' in st:
            try:
                w16(link, 0x0100, [st['old']])
                now = r16(link, 0x0100, 1)[0]
                ok = now == st['old']
                txt = '0x0100 restored: 0x%02X (read 0x%02X)' % (st['old'], now)
            except Exception as e:                 # link lost: report that it was not restored
                ok, txt = False, '0x0100 NOT restored (%s): previous value 0x%02X' % (e, st['old'])
            if r is not None:
                r.step(txt, ok)
            else:
                import sys
                print(txt, file=sys.stderr)


ALL.update(lane_window=s_lane_window)
F13_STEPS['lane_window'] = ('ident', 'lane_window')
