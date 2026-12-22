"""C1-V: HTTP of the ESP module 0.15.0 for the first FPGA design load — only the needed calls, from the source `mcpscope/esp/main/` (0.15.0, CMakeLists:2).

  GET  /api/status                         version, pins.reset (1 — device on), button_ms_left, key.hold             main.c:1413-1483
  POST /api/jtag/read?op=…&bits=…&fill=0   only IDCODE 0x11, USERCODE 0x13, STATUS 0x41, SAMPLE 0x01 (jtag_op_ok)    main.c:862-865, 2028-2072
  POST /api/fpga/upload (body — the file)  only into module memory; CRC and chip ID check                             fpgaload.c:303-324
  POST /api/fpga/arm                       5-minute window                                                            fpgaload.c:326-333
  POST /api/button?hold=1                  key held: only with RESET = 1 and IDCODE (direct path)                     main.c:309-356
  POST /api/fpga/load?crc=N&user=U         load into SRAM; at the end — rule 5.3 (pin 6 = 1 → key released)           fpgaload.c:335-365
  POST /api/button/release                 "release the key" — unconditionally                                        main.c:357-367
  POST /api/fpga/reload                    stock FPGA design from the FPGA flash (0x3C), flash unchanged              fpgaload.c:367-384
  POST /api/button?ms=400                  400 ms press: on a powered device with the stock design — power off (✅;
                                           safety rule: "/api/button on a powered device — only to power it off")
Password — only from the environment `DPOS_WIFI_PASS` (the same password for the module HTTP and DPOSAUTH: `SECRET_ADMIN_PASS`, main.c:2167, spilink.c:524);
it never appears in error texts, repr or the log. Requests go through the client `mcpscope/tools/m0/modhttp.py` (M0-V), unmodified."""
import json

from mcpscope.tools.m0 import modhttp as H

IDCODE_OP, USERCODE_OP, STATUS_OP, SAMPLE_OP = 0x11, 0x13, 0x41, 0x01
ModuleLost, ModuleRefused = H.ModuleLost, H.ModuleRefused


class Module:
    def __init__(self, host, password, port=80, timeout=10.0):
        self.c = H.Client(host, password, port, timeout)
        self.calls = []                                  # (method, path) — for the log and tests

    def __repr__(self):
        return 'Module(%s)' % self.c.host

    def _req(self, method, path, body=None, timeout=None):
        self.calls.append((method, path.split('?')[0] if path.startswith('/api/fpga/upload') else path))
        return self.c.request(method, path, body=body, timeout=timeout)

    def _json(self, method, path, body=None, timeout=None, ok=(200,)):
        st, b = self._req(method, path, body, timeout)
        if st not in ok:
            raise ModuleRefused(st, b.decode('utf-8', 'replace'))
        try:
            d = json.loads(b)
        except ValueError:
            raise ModuleLost('%s %s: reply is not JSON' % (method, path.split('?')[0])) from None
        if not isinstance(d, dict):
            raise ModuleLost('%s %s: reply is not an object' % (method, path.split('?')[0]))
        return d

    # ---- reading
    def status(self):
        return self._json('GET', '/api/status')

    def jtag(self, op, bits):
        d = self._json('POST', '/api/jtag/read?op=%#x&bits=%d&fill=0' % (op, bits), b'')
        h = d.get('hex')
        if not isinstance(h, str):
            raise ModuleLost('JTAG: no hex in the reply')
        return h

    def jtag32(self, op):
        """32 register bits: bytes low first → number (like fl_read32, fpgaload.c:151-158)."""
        return int.from_bytes(bytes.fromhex(self.jtag(op, 32)), 'little')

    # ---- loading
    def upload(self, data):
        return self._json('POST', '/api/fpga/upload', data, timeout=120)

    def arm(self):
        return self._json('POST', '/api/fpga/arm', b'')

    def key_hold(self):
        return self._json('POST', '/api/button?hold=1', b'')

    def load(self, crc, user):
        return self._json('POST', '/api/fpga/load?crc=%d&user=%d' % (crc, user), b'', timeout=120)

    # ---- power off
    def key_release(self):
        return self._json('POST', '/api/button/release', b'')

    def reload(self):
        return self._json('POST', '/api/fpga/reload', b'', timeout=30)

    def key_press(self, ms):
        return self._json('POST', '/api/button?ms=%d' % ms, b'')


def instrument_on(st):
    p = st.get('pins')
    return isinstance(p, dict) and p.get('reset') == 1


def version_tuple(s):
    try:
        return tuple(int(x) for x in str(s).split('.')[:3])
    except ValueError:
        return (0, 0, 0)
