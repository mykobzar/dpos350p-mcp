"""Device link for MCP v2: one Dpos, the capability description (GET_CAPS or a fallback from GET_INFO), commands per the description."""
import os
import struct
import sys
import threading

from dposlib import proto as P
from dposlib.client import Dpos, DposError

from .. import proto2 as P2
from . import caps as C
from .status import parse_status


def port():
    """DPOS_SCOPE_PORT: usb2 (default; bare app over USB), wifi, wifi:IP, tcp:IP:PORT."""
    return os.environ.get('DPOS_SCOPE_PORT', 'usb2')


class Device:
    def __init__(self, spec=None, timeout=3.0):
        self.spec = spec or port()
        self.timeout = timeout
        self.dev = None
        self.info = None
        self.caps = None
        self.arm = None                                # design admission result (ensure_armed) for this connection
        self.lock = threading.RLock()

    def open(self):
        if self.dev is None:
            d = Dpos(self.spec, timeout=self.timeout)
            try:
                self.info = d.get_info()
            except Exception:
                d.close()
                raise
            self.dev = d
            self.caps = None
            self.arm = None
            if os.environ.get('DPOS_SCOPE_AUTOARM', '1') != '0':
                self.ensure_armed()
        return self.dev

    usercode_source = None                             # override for tests: () → USERCODE; by default JTAG via ESP

    def _usercode(self):
        if self.usercode_source:
            return int(self.usercode_source())
        from .. import calproc
        uc = calproc.core_usercode(self.dev)              # from the core, without the Wi-Fi module (T-060)
        if uc:
            return uc
        sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..', 'tools'))
        import fpga_pins as F                         # JTAG via ESP (DPOS_ESP_HOST), like tools/q1_analog_test.py
        return int.from_bytes(F.jtag(0x13, 32), 'little')

    def ensure_armed(self):
        """FPGA design admission (FPGA_ARM) by USERCODE from JTAG, if the core has not admitted it yet (GET_CAPS fpga.armed): needed
        by FPGA modes (P1–P4, CSI, channels, trigger). Once per connection; failure does not affect the rest —
        the reason is in self.arm (shown by scope_status)."""
        if self.arm is not None:
            return self.arm
        caps = self.get_caps()
        f = caps.get('fpga') or {}
        d = caps.get('design')
        if isinstance(d, dict):                       # C1TEST: design admission lives within the ESP/USB client (fpga_cmds_reset clears it)
            return self._arm_c1(d)
        if caps.get('fallback') or f.get('armed'):
            self.arm = dict(armed=bool(f.get('armed')), how='core' if f.get('armed') else 'no GET_CAPS')
            return self.arm
        try:
            uc = self._usercode()
            r = self.dev.request(0x0F50, struct.pack('<I', uc))          # FPGA_ARM: u32 usercode → u32 armed, …
            ok = len(r) >= 4 and struct.unpack_from('<I', r)[0] != 0
            self.arm = dict(armed=ok, how='FPGA_ARM via JTAG', usercode='0x%08X' % uc)
        except Exception as e:                        # noqa: BLE001 — ESP unavailable, JTAG busy, core refusal
            self.arm = dict(armed=False, how='FPGA_ARM failed', error=str(e)[:200])
        self.caps = None                              # capabilities differ after admission (csi, rice-fpga)
        return self.arm

    def _arm_c1(self, d):
        """C1TEST: the app clears design admission when the client changes or leaves. Not admitted (design.admitted = false) — FPGA_ARM 0x0F50
        (u32 = build from DESIGN_GET) in ITS OWN connection, then GET_CAPS again. The result is in self.arm (shown by scope_status)."""
        if d.get('admitted'):
            self.arm = dict(armed=True, how='app (GET_CAPS design.admitted)', design=d.get('kind_name'), build=d.get('build'))
            return self.arm
        try:
            code = int(C.command(self.get_caps(), 'DESIGN_GET')['cmd'])
            g = self.dev.request(code, b'')
            build = struct.unpack_from('<I', g, 4)[0]
            r = self.dev.request(0x0F50, struct.pack('<I', build))
            self.caps = None
            now = (self.get_caps().get('design') or {})
            self.arm = dict(armed=bool(now.get('admitted')), how='FPGA_ARM (build from DESIGN_GET)', usercode='0x%08X' % build,
                            reply_armed=struct.unpack_from('<I', r)[0] if len(r) >= 4 else None, design=now.get('kind_name'))
        except Exception as e:                        # noqa: BLE001
            self.arm = dict(armed=False, how='FPGA_ARM failed', error=str(e)[:200])
        return self.arm

    def drop(self):
        self.gen = getattr(self, 'gen', 0) + 1               # new connection: event numbering starts over
        if self.dev is not None:
            try:
                self.dev.close()
            except Exception:
                pass
        self.dev, self.caps, self.arm = None, None, None

    def get_caps(self, refresh=False):
        """GET_CAPS → dict; the device does not support it (E_UNKNOWN_CMD/E_UNSUPPORTED) → fallback description from GET_INFO."""
        d = self.open()
        if self.caps is None or refresh:
            try:
                self.caps = C.parse_caps(d.request(P2.GET_CAPS, timeout=2.0))
            except DposError as e:
                if e.status not in (P.E_UNKNOWN_CMD, P.E_UNSUPPORTED):
                    raise
                self.caps = C.fallback_caps(self.info)
        return self.caps

    def status(self):
        return parse_status(self.open().request(P.GET_STATUS))

    def get_cal(self, page=32768):
        """GET_CAL (fw/core/cal.c cal_get): 20 B header (u8 state, u8 version, u16 hdr, u32 crc = id, u32 total,
        u32 offset, u32 n) + n bytes of the file; read in pages. → dict(state, id, data=bytes|None) or {'error': …}."""
        d = self.open()
        data, off, total = b'', 0, None
        while True:
            try:
                r = d.request(P2.GET_CAL, struct.pack('<II', off, page), timeout=3.0)
            except DposError as e:
                return {'error': 'GET_CAL: %s' % e}
            if len(r) < 20:
                return {'error': 'GET_CAL: short reply %d B' % len(r)}
            st, ver, hs, crc, total, o, n = struct.unpack_from('<BBHIIII', r)
            state = {0: 'none', 1: 'ok', 2: 'bad_format', 3: 'bad_crc', 4: 'sid_mismatch',
                     5: 'usercode_mismatch'}.get(st, str(st))
            if st != 1:
                return {'state': state, 'error': 'no calibration or it does not fit: %s' % state}
            data += r[20:20 + n]
            off += n
            if off >= total or not n:
                break
        return {'state': 'ok', 'id': '%08x' % crc, 'version': ver, 'data': data}

    def settings(self):
        """SETTINGS_GET (if present in GET_CAPS) → dict of input and clock settings, otherwise None."""
        caps = self.get_caps()
        if 'SETTINGS_GET' not in (caps.get('commands') or {}):
            return None
        return self.run('SETTINGS_GET').get('_json')

    def run(self, name, params=None, timeout=None):
        """Command per the GET_CAPS description: name → payload by params → reply by reply. CapsError — no command/bad parameters.
        An E_UNSUPPORTED "design X required" refusal (per the protocol spec, Ch-034 §5: detail 0x0200 + kind) — (R-5, 2026-12-19)
        the server sends DESIGN_SWITCH itself and returns the device reply as is (the command is not repeated: the reply on success is not specified); while the device answers "via the loader"
        (0x0100) — the refusal is returned as is, with the design name."""
        try:
            return self._run(name, params, timeout)
        except DposError as e:
            if e.status == P.E_STATE and 'FPGA_ARM' in (e.text or '') and isinstance(self.caps.get('design') if self.caps else None, dict):
                self.arm = None                           # admission cleared (client changed): admit once and retry
                self.caps = None
                if self.ensure_armed().get('armed'):
                    return self._run(name, params, timeout)
                raise
            kind = need_design(e)
            if kind is None or name == 'DESIGN_SWITCH' or os.environ.get('DPOS_SCOPE_AUTOSWITCH', '1') == '0':
                raise
            if kind == 0:                                  # 0x0200 (Ch-034 §5): another design is needed, the app does not know which
                raise NeedDesign(e, 'the kind of the required design is unknown to the app — cannot pick a design for auto-switching (scope_design)')
            return dict(design_switch=self.switch_design(kind, e),
                        note='command %s NOT repeated: the DESIGN_SWITCH reply on success is not specified in the protocol (Ch-034 §8); '
                             'check the design (scope_design) and repeat it yourself' % name)

    def _run(self, name, params, timeout):
        caps = self.get_caps()
        desc = C.command(caps, name)
        payload = C.pack_params(desc, params)
        raw = self.open().request(int(desc['cmd']), payload, timeout=timeout or desc.get('timeout_s'))
        return C.unpack_reply(desc, raw)

    switches = 0                                       # DESIGN_SWITCH sent by this server (the input relays click on each one)
    MAX_SWITCHES = 2

    def switch_design(self, kind, cause):
        """DESIGN_SWITCH(kind, consent 0xA5) → reply as is. A "via the loader" refusal — NeedDesign with
        the original refusal. → info for the reply (from where, to where, how long it waited, what gets reset)."""
        import time
        name = KIND_NAMES.get(kind, str(kind))
        if self.switches >= self.MAX_SWITCHES:
            raise NeedDesign(cause, 'auto-switches this session already %d: further ones — manually (the input relays click on each one)' % self.switches)
        try:
            code = int(C.command(self.get_caps(), 'DESIGN_SWITCH')['cmd'])
        except C.CapsError:
            code = 0x0042
        t0 = time.monotonic()
        try:
            reply = self.open().request(code, struct.pack('<BBHI', kind, 0xA5, 0, 0), timeout=60.0)
        except DposError as e2:
            if e2.status == P.E_UNSUPPORTED:
                raise NeedDesign(cause, 'DESIGN_SWITCH: the device answers "%s" (detail 0x%04X) — switching is not from the app yet'
                                 % (e2.text, e2.detail)) from None
            raise
        self.switches += 1
        return dict(to=name, reply_hex=bytes(reply).hex(), switches_this_session=self.switches,
                    seconds=round(time.monotonic() - t0, 1),
                    note='device reply as is; the design, input relays and generator may have changed — read scope_design')


KIND_NAMES = {1: 'BASE', 2: 'FAST', 3: 'STREAM', 4: 'MID', 5: 'GENERATOR'}


def need_design(e):
    """DposError → the required design kind code (1…5), 0 — "design required, kind unknown to the app" (0x0200), None — not a "design required" refusal."""
    if e.status == P.E_UNSUPPORTED and e.detail >> 8 == 2 and (e.detail & 0xFF) <= 5:
        return e.detail & 0xFF
    return None


need_design_kind = need_design


class NeedDesign(DposError):
    """A "design X required" refusal the server could not resolve itself: the original device refusal + why switching was not done."""

    def __init__(self, cause, why):
        kind = need_design(cause)
        super().__init__(cause.cmd, cause.status, cause.detail,
                         '%s. Design %s required; %s' % (cause.text, KIND_NAMES.get(kind, '(kind unknown)'), why))
