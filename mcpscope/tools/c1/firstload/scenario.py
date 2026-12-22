"""C1-V: first-load scenario for a new FPGA design build — the order "first load of each new FPGA design build", steps 1–4;
checksum check; the path from the PC directly through the ESP module.

Steps (each one is logged; any refusal — stop):
  0. design file: sha256 and CRC-32; the "pins" gate record — the checksum must be there (gate.py). If not — REFUSAL BEFORE CONTACTING THE MODULE
     (no connection at all: neither the module HTTP nor TCP 5350 — the loader port also goes through the module). No password in the environment — also before.
  1. (step 1) the CPU is in the loader menu, the app is not running (F1-B: the design file in APP.INF is named by the USERCODE from
     the gate record, `<USERCODE 8 digits>.FPG`; otherwise the app was built for another build — refusal): GET_INFO — the build string of the subproject loader
     ("mcpscope-ldr…"), APP_LIST — "menu" state (byte 1 = 0, `tools/l4/keyrel.py:app_list_status`); the app folder exists,
     is intact, contains the design kind, and `APP.INF` names for this kind a file with the same length and CRC-32, and on disk it is the same
     (FILE_CRC) — otherwise the loader would load another file at step 4; battery ≥ 50 % (safety rule; on the direct path
     this check is done by the PC tool). Module: 0.15.0 or newer, device on (pins.reset = 1), key not
     pressed; over JTAG IDCODE 0x1100481B and the stock design USERCODE 0x000084D0 — the chip holds the stock design. Locking
     power off by the button is not needed: the chip holds the stock design.
  2. (step 2) load from the PC through the module: upload (CRC checked) → arm → key held (hold=1) → load (USERCODE
     from the gate record). At the end of the load the module releases the key only if pin 6 = 1 (rule 5.3). Result not "ok" or the key
     remained pressed — power off (step V).
  3. (step 3) immediately — SAMPLE snapshot (544 bits) and comparison by the tool `pins/snapshot.py` with the list of our design (port E lines —
     conditioned on the snapshot levels); before the snapshot, USERCODE over JTAG = build USERCODE. Until the result nothing is written into the design
     (the scenario never writes to the design). Mismatch or failed read — power off (step V).
  4. (step 4) only on a match — APP_START (folder, design kind): the loader sees the right design on the bus and skips the load,
     identifies it and continues.
  V. power off ("on a mismatch the device is powered off (the chip holds the stock design again)"): "release the key"; restore
     the stock design (/api/fpga/reload) — the outputs of the design under test are removed first; wait up to 2 s whether the device went off by itself
     (the power hold is gone; a press on a switched-off device would switch it on); if still on — key press for
     400 ms (with the stock design — power off ✅; safety rule); wait for pins.reset = 0 up to 10 s. The app is not started.
     The specs do not name the action by which the PC powers the device off; here it is done as above.

Exit codes: 0 — loaded, snapshot matched, app started; 2 — input files; 3 — refusal before contacting the module (gate,
password); 4 — step 1 conditions refused (device untouched); 5 — refusal after the load started, device powered off; 6 — the same, but
power off not confirmed (the device answers) — a person is needed."""
import hashlib
import time
import zlib

from mcpscope.tools.c1.pins import snapshot as S
from mcpscope.tools.c1.pins import pinlist as PL
from mcpscope.tools.l1 import link as L
from mcpscope.tools.l3 import appinf as AI
from mcpscope.tools.l3 import applist as AL
from mcpscope.tools.l4 import keyrel as K

from . import gate as G
from . import module as M

IDCODE = 0x1100481B                 # fpgaload.c:170
STOCK_USERCODE = 0x000084D0         # USERCODE of the stock FPGA design
ESP_MIN = (0, 15, 0)                # "release the key" and hold=1 — since 0.15.0
BATT_MIN = 5                        # 10 % steps: ≥ 50 % for an FPGA design load (safety rule)
LOADER_BUILD = 'mcpscope-ldr'       # build string of the subproject loader (on the device — mcpscope-ldr4)
OFF_PRESS_MS = 400                  # "400 ms on a powered device … after release the device switched off"
OFF_WAIT_S = 10.0
OFF_SETTLE_S = 2.0                 # after "release" and restoring the stock design — wait whether it went off by itself (hold 100–150 ms)

OK, E_INPUT, E_GATE, E_PRE, E_OFF, E_OFF_UNSURE = 0, 2, 3, 4, 5, 6


class Refuse(Exception):
    def __init__(self, code, text):
        self.code, self.text = code, text
        super().__init__(text)


class FirstLoad:
    """module_factory() → Module; loader_factory() → loader channel (WifiPolicy or any L.Link). The factories are called only
    after the gate record check — so "refusal before contacting the module" holds by construction."""

    def __init__(self, design_bytes, design_name, gate_doc, app, kind, module_factory, loader_factory,
                 sleep=time.sleep, now=time.monotonic, log=print):
        self.data, self.name, self.gate_doc, self.app, self.kind = design_bytes, design_name, gate_doc, app, kind
        self.module_factory, self.loader_factory = module_factory, loader_factory
        self.sleep, self.now, self.log = sleep, now, log
        self.mod = self.ldr = None
        self.touched = False                 # key pressed / load started: from here a refusal goes through power off
        self.result = dict(steps=[])

    def step(self, name, text):
        self.result['steps'].append((name, text))
        self.log('[%s] %s' % (name, text))

    # ---- 0
    def check_gate(self):
        self.sha256 = hashlib.sha256(self.data).hexdigest()
        self.crc = zlib.crc32(self.data) & 0xffffffff
        self.step('file', '%s: %d bytes, sha256 %s, CRC-32 %08x' % (self.name, len(self.data), self.sha256, self.crc))
        try:
            e = G.check(self.gate_doc, self.sha256)
        except G.GateError as x:
            raise Refuse(E_GATE, str(x)) from None
        self.usercode = int(e['usercode'], 16)
        self.step('gate', '"pins" record found: pass, 0 discrepancies (author and review), USERCODE 0x%08X; %s' % (
            self.usercode, e.get('report', '')))

    # ---- 1
    def check_loader(self):
        self.ldr = self.loader_factory()
        try:
            info = L.get_info(self.ldr)
            if not info.build.startswith(LOADER_BUILD):
                raise Refuse(E_PRE, 'the answer is not from the subproject loader (build string %r): the CPU is not in the loader menu' % info.build)
            raw = self.ldr.request(AL.APP_LIST)
            st, items = AL.parse(raw)
            if st != 0:
                raise Refuse(E_PRE, 'the loader is not in the menu (APP_LIST status %d)' % st)
            it = next((i for i in items if i.folder == self.app), None)
            if it is None or it.state != 0:
                raise Refuse(E_PRE, 'app folder %s is missing or not intact (%r)' % (self.app, it))
            if self.kind not in it.designs:
                raise Refuse(E_PRE, 'app %s has no design kind %s (present: %s)' % (self.app, self.kind, ', '.join(it.designs)))
            inf = AI.parse(L.file_read_all(self.ldr, '/apps/%s/APP.INF' % self.app))
            rel = inf.designs[self.kind]
            if rel.rsplit('/', 1)[-1].upper() != '%08X.FPG' % self.usercode:
                raise Refuse(E_PRE, 'APP.INF: for kind %s the file is %s, but per the gate record USERCODE 0x%08X the name is %08X.FPG; '
                             'the app was not built for this design build (F1-B: build.py --design takes the number from the same '
                             'record)' % (self.kind, rel, self.usercode, self.usercode))
            want = (len(self.data), self.crc)
            if inf.sums.get(rel) != want:
                raise Refuse(E_PRE, 'APP.INF: for kind %s the file %s has length and CRC %r, but the file under check is %r — the loader would load '
                             'another file' % (self.kind, rel, inf.sums.get(rel), want))
            disk = L.file_crc(self.ldr, '/apps/%s/%s' % (self.app, rel))
            if disk != want:
                raise Refuse(E_PRE, 'on disk /apps/%s/%s: %r, required %r' % (self.app, rel, disk, want))
            b = L.battery(self.ldr, wait=self.sleep)
            if b is None or b < BATT_MIN:
                raise Refuse(E_PRE, 'battery %s: an FPGA design load requires ≥ 50 %%' % ('not read' if b is None else '%d %%' % (b * 10)))
        except (L.LinkLost, L.DeviceError, ValueError, AI.InfError) as e:
            raise Refuse(E_PRE, 'loader: %s' % e) from None
        finally:
            self._close_loader()
        self.step('loader', '%s, menu; %s/%s → %s (length and CRC match, on disk too); battery %d %%' % (
            info.build, self.app, self.kind, rel, b * 10))

    def _close_loader(self):
        if self.ldr is not None:
            try:
                self.ldr.close()
            except Exception:                    # noqa: BLE001
                pass
            self.ldr = None

    def check_module(self):
        self.mod = self.module_factory()
        try:
            st = self.mod.status()
            if M.version_tuple(st.get('version')) < ESP_MIN:
                raise Refuse(E_PRE, 'module %s: 0.15.0 or newer is required (hold=1, "release the key")' % st.get('version'))
            if not M.instrument_on(st):
                raise Refuse(E_PRE, 'module: the device is off (pins.reset ≠ 1)')
            if st.get('button_ms_left') or (st.get('key') or {}).get('hold'):
                raise Refuse(E_PRE, 'module: the key is already pressed — not the initial state')
            idc = self.mod.jtag32(M.IDCODE_OP)
            if idc != IDCODE:
                raise Refuse(E_PRE, 'IDCODE 0x%08X ≠ 0x%08X' % (idc, IDCODE))
            uc = self.mod.jtag32(M.USERCODE_OP)
            if uc != STOCK_USERCODE:
                raise Refuse(E_PRE, 'USERCODE 0x%08X: the chip does not hold the stock FPGA design (0x%08X) — step 1 of the first-load order is not '
                             'met' % (uc, STOCK_USERCODE))
        except (M.ModuleLost, M.ModuleRefused) as e:
            raise Refuse(E_PRE, 'module: %s' % e) from None
        self.step('module', 'version %s, device on, key not pressed; IDCODE 0x%08X, USERCODE 0x%08X (stock design)' % (
            st.get('version'), idc, uc))

    # ---- 2
    def load(self):
        m = self.mod
        r = m.upload(self.data)
        if r.get('result') != 'ok' or r.get('crc') != self.crc or r.get('size') != len(self.data):
            raise Refuse(E_PRE, 'the module did not accept the file: %r' % {k: r.get(k) for k in ('result', 'crc', 'size')})
        r = m.arm()
        if r.get('result') != 'ok':
            raise Refuse(E_PRE, 'module: arm %r' % r.get('result'))
        self.touched = True                      # from here any failure goes through power off
        r = m.key_hold()
        if r.get('hold') != 1:
            raise Refuse(E_OFF, 'key not held: %r' % r)
        self.step('key', 'held (released by rule 5.3 at the end of the load)')
        r = m.load(self.crc, self.usercode)
        uc = r.get('usercode')
        self.step('load', 'result %s, %s ms, USERCODE %s, key pressed: %s, stock restored: %s' % (
            r.get('result'), r.get('load_ms'), '0x%08X' % uc if isinstance(uc, int) else uc, r.get('key_held'), r.get('restored')))
        if r.get('result') != 'ok':
            raise Refuse(E_OFF, 'load failed: %s' % r.get('result'))
        if r.get('key_held'):
            raise Refuse(E_OFF, 'after the load the key remained pressed: the design does not hold power (pin 6 ≠ 1 per rule 5.3)')

    # ---- 3
    def snapshot(self):
        m = self.mod
        uc = m.jtag32(M.USERCODE_OP)
        if uc != self.usercode:
            raise Refuse(E_OFF, 'USERCODE after the load 0x%08X ≠ 0x%08X from the gate record' % (uc, self.usercode))
        bits = S.from_hex(m.jtag(M.SAMPLE_OP, PL.BSR_LEN))
        bad = S.compare(bits, 'new')
        P = PL.PINS
        lv = 'PE1=%d PE2=%d PE3=%d' % (bits[P[PL.PE1].dat], bits[P[PL.PE2].dat], bits[P[PL.PE3].dat])
        self.result['snapshot'] = dict(bits=''.join(map(str, bits)), discrepancies=bad, levels=lv)
        for b in bad:
            self.step('snapshot', 'MISMATCH: pin %s: %s, expected %s (%s)' % (b.get('pin'), b.get('got'), b.get('want'), b['why']))
        self.step('snapshot', 'SAMPLE 544 bits, %s; pins compared 144; discrepancies: %d' % (lv, len(bad)))
        if bad:
            raise Refuse(E_OFF, 'the direction snapshot does not match the list: %d discrepancies' % len(bad))

    # ---- 4
    def start_app(self):
        self.ldr = self.loader_factory()
        try:
            K.app_start(self.ldr, self.app, self.kind)
        except (L.LinkLost, L.DeviceError) as e:
            raise Refuse(E_OFF, 'APP_START not accepted: %s' % e) from None
        finally:
            self._close_loader()
        self.step('start', 'APP_START %s %s accepted (the loader identifies the design on the bus and skips the load)' % (self.app, self.kind))

    # ---- V
    def power_off(self, why):
        m = self.mod
        self.step('power off', 'reason: %s' % why)
        acts = []
        for name, fn in (('release the key', m.key_release), ('stock design (reload)', m.reload)):
            try:
                r = fn()
                acts.append('%s: %s' % (name, r.get('result', r.get('released'))))
            except (M.ModuleLost, M.ModuleRefused) as e:
                acts.append('%s: %s' % (name, e))
        # F1-S return 1: restoring the stock design releases the pins — the power hold is gone, the device may switch off
        # by itself within 100–150 ms; a key press on a switched-off device SWITCHES IT ON. So first
        # wait up to OFF_SETTLE_S whether it went off by itself, and press only if it is still on.
        on = self._on()
        t0 = self.now()
        while on and self.now() - t0 < OFF_SETTLE_S:
            self.sleep(0.5)
            on = self._on()
        if on is False:
            acts.append('the device went off by itself after the stock design was restored — no press')
        if on:
            try:
                m.key_press(OFF_PRESS_MS)
                acts.append('press %d ms' % OFF_PRESS_MS)
            except (M.ModuleLost, M.ModuleRefused) as e:
                acts.append('press: %s' % e)
            t0 = self.now()
            while on and self.now() - t0 < OFF_WAIT_S:
                self.sleep(0.5)
                on = self._on()
        self.step('power off', '; '.join(acts) + ('; the device is off (pins.reset = 0)' if on is False else
                                                 '; POWER-OFF NOT CONFIRMED — the device answers or the module is unreachable'))
        return on is False

    def _on(self):
        try:
            return M.instrument_on(self.mod.status())
        except (M.ModuleLost, M.ModuleRefused):
            return None

    def run(self):
        try:
            self.check_gate()                    # before any connection
            self.check_loader()
            self.check_module()
            self.load()
            self.snapshot()
            self.start_app()
        except Refuse as r:
            self.step('refused', r.text)
            if not self.touched or r.code in (E_GATE, E_INPUT):
                self.result['code'] = r.code
                return r.code
            off = self.power_off(r.text)
            self.result['code'] = E_OFF if off else E_OFF_UNSURE
            return self.result['code']
        except (M.ModuleLost, M.ModuleRefused) as e:     # the link to the module broke in the middle
            self.step('refused', 'module: %s' % e)
            if not self.touched:
                self.result['code'] = E_PRE
                return E_PRE
            off = self.power_off('module: %s' % e)
            self.result['code'] = E_OFF if off else E_OFF_UNSURE
            return self.result['code']
        self.result['code'] = OK
        self.step('done', 'design %s… loaded, snapshot matched, app %s started' % (self.sha256[:12], self.app))
        return OK
