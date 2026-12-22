"""PC bus model for the C1 scenarios (S1 D2): build of `model/c1model.c` with the real app files and the link to it.

`ModelLink` — the same kind of link as `mcpscope/tools/l1/link.py` (`request(cmd, payload) → bytes`, refusal — `DeviceError`),
so the scenarios (`scenarios.py`) are the same for the model, USB and Wi-Fi. Frame — per the protocol spec (16-byte header, CRC-16/CCITT-FALSE,
CRC-32 of the data), built here anew, and parsed by the real `proto.c` of the app.
"""
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..'))
APP = os.path.join(ROOT, 'mcpscope', 'tools', 'c1', 'app', 'core')
if ROOT not in sys.path:
    sys.path.insert(0, ROOT)
from mcpscope.tools.l1 import link as L  # noqa: E402

MODEL_BUILD = 0xC401                     # build number of the family model (model only; c1_family.h C1_FAMILY_MODEL)
APP_FILES = ('fpga_bus.c', 'fpga_bus.h', 'fpga_cmds.c', 'fpga_cmds.h', 'c1_cmds.c', 'c1_cmds.h', 'c1_family.h', 'proto.c',
             'proto.h', 'fpga_csi.h', 'spi_esp.h', 'p2rec.h', 'owner.h', 'stream.h', 'usb_musb.h', 'ms5351.h', 'analog_rate.h', 'c1_sine.h',
             'rxcal.h', 'rxcal.c', 'rxcal_calc.c', 'lanecal.h', 'lanecal.c', 'lanecal_calc.c', 'chan.c', 'chan.h', 'design.h', 'design.c', 'cal.h', 'cal.c', 'design_env.c', 'bootinfo.h', 'bootinfo_abi.h',
             'series.c', 'series.h', 'series_acct.c', 'series_acct.h', 'events.h',   # P-9 B1a
             'series_stream.c', 'series_mem.h', 'fmeas.c', 'fmeas.h',                                      # P-9 B1b
             'trig_fast.c', 'trig_fast.h', 'cmd_desc.c', 'cmd_desc.h')                                                                  # P-10 Z1
D_NONE, D_STOCK, D_FAMILY = 0, 1, 2
CTL_DESIGN, CTL_CHARGE, CTL_WINDOW, CTL_START, CTL_COUNTERS, CTL_WLOG, CTL_HANG, CTL_POWER_OFF, CTL_SWAP = range(1, 10)
CTL_PROBE01, CTL_CLK_NEVER, CTL_RELOAD, CTL_STOCK_NOW = 11, 12, 13, 14
CTL_JITTER, CTL_CUT, CTL_BOOTINFO = 18, 19, 25
CTL_DESIGN_ENV, CTL_CAL_BOOT, CTL_GET_CAL = 70, 74, 75                                          # P-8 B3: calibration info for DESIGN_GET/LIST               # F1.1-B: capture bounce after a clock change; interrupted identifications (c1model.c)
COUNTERS = ('stock_writes', 'family_bad_writes', 'power_off', 'lock', 'strobes', 'writes', 'reboot', 'usb_mode', 'pclk',
            'frames_emitted', 'bus_refusals', 'admitted', 'w0003_01', 'gen_writes', 'gen_on', 'clk_sets', 'clk_bad',
            'fast_strobes', 'fast_bad', 'clk_hz', 'launches')
# kind 1 "BASE" (F1: "with the generator"), blocks: generator, header, counter; shape 2^11
CAPS_BASE = bytes([1, 1, 1, 100, 0x19, 0, 0, 0, 0, 0, 11, 1, 0, 0, 0])   # shape 2^11 — as BASE (F1-S return 1)
# F2: kind 2 "FAST" — the table as in the mcpscope/fpga/fast/fast.v build (mcb_base CAPT: C34 = 0x1D (F2-T: no lane correction in the FPGA design; place thresholds — 0x0450 bit 2), C35 = 1, C36 = 3 072, C38 = 1,
# C39 = 1, C3A = 11, C3B = 1, C3C = 1)
CAPS_FAST = bytes([1, 2, 1, 100, 0x1D, 0x01, 0x00, 0x0C, 1, 0x01, 11, 1, 1, 0, 0])
CTL_FAST_SIG, CTL_FAST_FAULT = 38, 39
CTL_FAST_LOFF = 60                                           # F2-R4: lane offsets of the FAST signal (44…48 — F2-O)
CTL_ADVANCE = 61                                             # F2-R: advance model time (µs)
CTL_LANE_ERR = 62                                            # F2-T: ADC lane offsets and gains by lane number (stream and FAST)
CTL_LANECAL_POLL, CTL_LANE_DRIFT = 63, 64
CTL_WIFI_READ = 90                                           # P-10 Z1: series stream over Wi-Fi (ESP module frames of kind 6)                    # F2-T: lanecal_poll in the main loop; lane offset drift


def crc16(b):
    c = 0xFFFF
    for x in b:
        c ^= x << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) & 0xFFFF if c & 0x8000 else (c << 1) & 0xFFFF
    return c


def frame(cmd, seq, payload=b'', ver=2, flags=0, status=0):
    h = struct.pack('<2sBBHHHI', b'\xa5\x35', ver, flags, cmd, seq, status, len(payload))
    h += struct.pack('<H', crc16(h))
    return h + (payload + struct.pack('<I', zlib.crc32(payload) & 0xFFFFFFFF) if payload else b'')


def parse_frames(b):
    out, k = [], 0
    while k + 16 <= len(b):
        if b[k:k + 2] != b'\xa5\x35':
            raise ValueError('no frame marker at %d' % k)
        ver, flags, cmd, seq, status, n = struct.unpack_from('<BBHHHI', b, k + 2)
        if struct.unpack_from('<H', b, k + 14)[0] != crc16(b[k:k + 14]):
            raise ValueError('header CRC-16')
        p = b[k + 16:k + 16 + n]
        if n:
            if struct.unpack_from('<I', b, k + 16 + n)[0] != zlib.crc32(p) & 0xFFFFFFFF:
                raise ValueError('data CRC-32')
            k += 16 + n + 4
        else:
            k += 16
        out.append(dict(ver=ver, flags=flags, cmd=cmd, seq=seq, status=status, payload=p))
    return out


def build(cache=None, family_build=MODEL_BUILD):
    """Build the model (gcc, x86-64) from the current app files → path to the executable (cached by source checksums)."""
    srcs = [os.path.join(APP, f) for f in APP_FILES] + [os.path.join(HERE, 'model', f) for f in ('c1model.c', 'hw.h')]
    h = hashlib.sha256(str(family_build).encode())
    for p in srcs:
        h.update(open(p, 'rb').read())
    cache = cache or os.path.join(tempfile.gettempdir(), 'c1model-%d' % os.getuid())
    os.makedirs(cache, exist_ok=True)
    exe = os.path.join(cache, 'c1model-' + h.hexdigest()[:16])
    if os.path.exists(exe):
        return exe
    tmp = tempfile.mkdtemp(prefix='c1model_')
    out = '%s.%d.tmp' % (exe, os.getpid())
    try:
        for p in srcs:
            shutil.copy(p, tmp)
        de = open(os.path.join(tmp, 'design_env.c'), encoding='utf-8').read()          # the real design_env.c under another name: the model calls it from its own c1_design_env
        os.remove(os.path.join(tmp, 'design_env.c'))
        open(os.path.join(tmp, 'design_env_dev.c'), 'w', encoding='utf-8').write('#define c1_design_env c1_design_env_dev\n' + de)
        cmd = ['gcc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Wno-unused-parameter', '-Wno-unused-function',
               '-DC1_FAMILY_MODEL=0x%X' % family_build, '-DFMEAS_HOST', '-DFB_DELAY_NS(ns)=model_delay_ns(ns)', '-I' + tmp] + \
              [os.path.join(tmp, f) for f in ('c1model.c', 'fpga_bus.c', 'fpga_cmds.c', 'c1_cmds.c', 'proto.c', 'rxcal.c',
                                                'rxcal_calc.c', 'lanecal.c', 'lanecal_calc.c', 'chan.c', 'design.c', 'cal.c', 'design_env_dev.c',
                                                'series.c', 'series_acct.c', 'series_stream.c', 'fmeas.c', 'trig_fast.c', 'cmd_desc.c')] + ['-o', out, '-lm']
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode:
            raise RuntimeError('model build failed:\n' + r.stderr[-4000:])
        os.replace(out, exe)                    # atomic; each process has its own .tmp name (parallel test builds)
        return exe
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


class ModelLink(L.Link):
    """Link to the model: the C1 app (its bus and command files) + the FPGA design model. One model — one process."""

    def __init__(self, design=D_FAMILY, build_no=MODEL_BUILD, mapv=0x10, caps=CAPS_BASE, exe=None):
        self.exe = exe or build()
        self.p = subprocess.Popen([self.exe], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.seq = 0
        self.kind = 'model'
        self.set_design(design, build_no, mapv, caps)

    # ---- model control
    def _x(self, op, payload):
        self.p.stdin.write(struct.pack('<BI', op, len(payload)) + payload)
        self.p.stdin.flush()
        n = struct.unpack('<I', self._read(4))[0]
        return self._read(n)

    def _read(self, n):
        b = b''
        while len(b) < n:
            k = self.p.stdout.read(n - len(b))
            if not k:
                raise L.LinkLost('the model exited')
            b += k
        return b

    def ctl(self, *args):
        return self._x(2, bytes(args))

    def set_design(self, design, build_no=MODEL_BUILD, mapv=0x10, caps=CAPS_BASE, bad_caps_sum=False):
        self._x(2, bytes([CTL_DESIGN, design]) + struct.pack('<HB', build_no, mapv) + bytes(caps[:15]) + b'\0' +
                bytes([1 if bad_caps_sum else 0]))
        self._x(2, bytes([CTL_START]))                # the app is "started anew": P-E5, admission cleared

    def set_charge(self, v):
        self.ctl(CTL_CHARGE, v)

    def set_window(self, lo, hi, pos=0):
        self.ctl(CTL_WINDOW, lo, hi, pos)

    def set_fast_signal(self, kind=0, amp=100, noise=2, period_milli=1000370):
        """F2: signal at the FAST model input — 0 sine (span amp, period in 1/1000 sample), 1 constant 120; noise ±noise."""
        self._x(2, bytes([CTL_FAST_SIG, kind, amp, noise]) + struct.pack('<I', period_milli))

    def set_fast_lane_offsets(self, offs):
        """F2-R4: offset of each of the 8 ADC lanes in the FAST signal (sample n — lane n mod 8), codes, −128…127."""
        self._x(2, bytes([CTL_FAST_LOFF]) + struct.pack('<8b', *offs))

    def set_lane_errors(self, offs, gains_ppm):
        """F2-T: offset (codes, fractional) and gain (ppm) of each of the 8 ADC lanes BY LANE NUMBER — in the 0x0A01 lane stream and in the FAST frame
        (place → lane by the order 0x0108); y = 128 + (x − 128)·(1 + ppm/10⁶) + offset. The FPGA design does not correct the frame (Ch-019)."""
        self._x(2, bytes([CTL_LANE_ERR]) + struct.pack('<8h', *[int(round(16 * o)) for o in offs]) +
                struct.pack('<8h', *[int(round(g / 10)) for g in gains_ppm]))

    def advance_us(self, us):
        """F2-R: advance model time by us µs (on the device this corresponds to the PC waiting between requests)."""
        self._x(2, bytes([CTL_ADVANCE]) + struct.pack('<I', us))

    def wifi_read(self, drop=()):
        """P-10 Z1: the ESP module takes kind-6 frames of the series stream over Wi-Fi (stream_step steps, like esp_poll) → bytes of DPS2 blocks in a row
        (each block — a 32-byte header + data padded to 4). drop — numbers of module frames (from 0 in this call) "lost over the air"."""
        d = b''.join(struct.pack('<I', k) for k in drop)
        return self._x(2, bytes([CTL_WIFI_READ]) + struct.pack('<I', len(drop)) + d)

    def fast_fault(self, v):
        """F2: 1 — corrupt byte 12 of the output header (line 0x0640 intact); 0 — no fault."""
        self.ctl(CTL_FAST_FAULT, v)

    def power_off(self):
        self.ctl(CTL_POWER_OFF)

    def swap_design(self, design, build_no=MODEL_BUILD, mapv=0x10):
        self._x(2, bytes([CTL_SWAP, design]) + struct.pack('<HB', build_no, mapv))

    def hang_address_byte(self, b):
        self.ctl(CTL_HANG, b)

    def counters(self):
        b = self.ctl(CTL_COUNTERS)
        return dict(zip(COUNTERS, struct.unpack('<%dI' % (len(b) // 4), b)))

    # ---- F1
    def tap_probe01(self):
        """Touch "0x01 test" (main.c → c1_power_probe01). → (result, refusal text)."""
        b = self.ctl(CTL_PROBE01)
        return struct.unpack_from('<i', b)[0], b[4:].decode('latin-1')

    def set_clk_never(self, v):
        self.ctl(CTL_CLK_NEVER, 1 if v else 0)

    def set_jitter(self, drops, us, garble=True):
        """F1.1-B: after the first start the capture drops `drops` more times for `us` µs and comes back after `us` µs (a new
        start each time); `garble` — while there are no clocks, the 0x0001/0x006C exchange is interrupted (A2.3)."""
        self.ctl(CTL_JITTER, drops, *struct.pack('<I', us), 1 if garble else 0)

    def cut_ids_after_clock(self, n):
        """F1.1-B: `n` identifications after the next clock change are interrupted (0x0001 starts with 0x07, 0x006C — zeros; A2.3)."""
        self.ctl(CTL_CUT, n)

    def set_image(self, loaded_now, length, crc32, valid=True, usercode=0):
        """F1.4-D: the loader block (bootinfo_abi.h) as on the device: contract 1, size 512, CRC-32 of bytes 16…511 (+12), flags +44 bit 0,
        length +128, image CRC-32 +132; magic cleared (the app uses the block once). valid=False — the block CRC is wrong."""
        b = bytearray(512)
        struct.pack_into('<III', b, 4, 1, 512, 0)
        struct.pack_into('<I', b, 44, 1 if loaded_now else 0)
        struct.pack_into('<I', b, 120, usercode)
        struct.pack_into('<II', b, 128, length, crc32)
        struct.pack_into('<I', b, 12, (zlib.crc32(bytes(b[16:])) & 0xFFFFFFFF) ^ (0 if valid else 1))
        self.ctl(CTL_BOOTINFO, *b)

    def set_design_env(self, cal=((0, 0, 0, 0, 0), (0, 0, 0, 0, 0)), rx_any=False, rx_ksps=()):
        """P-8 B3: substitute the calibration info (on the device design_env.c provides it): per FPGA design file and device file — (state, application,
        number, sections in the file, sections applied); rx_any, rx_ksps — sections 8 of the FPGA design file."""
        b = b''.join(struct.pack('<BBIII', *c) for c in cal) + bytes([1 if rx_any else 0, len(rx_ksps)]) + \
            b''.join(struct.pack('<I', k) for k in rx_ksps)
        self.ctl(CTL_DESIGN_ENV, *b)

    def cal_boot_load(self):
        """P-8-fix item 2: app start — c1_cal_boot_load (file and SID from the loader are set by ctl 29, 28) → cal_state() (byte 56 of GET_STATUS)."""
        return self.ctl(CTL_CAL_BOOT)[0]

    def get_cal(self, off=0, mx=0xFFFFFFFF):
        """GET_CAL as in esp_link.c (cal_get on the request body): state, version, header size, CRC, file length, bytes."""
        return self.ctl(CTL_GET_CAL, *struct.pack('<II', off, mx))

    def reload_design(self):
        """The same build loaded again (ESP module/loader): FPGA design state — S1 A11; the app keeps running."""
        self.ctl(CTL_RELOAD)

    def stock_now(self):
        return struct.unpack('<I', self.ctl(CTL_STOCK_NOW))[0]

    def writes(self):
        b = self.ctl(CTL_WLOG)
        return [(b[i] | b[i + 1] << 8, b[i + 2]) for i in range(0, len(b), 3)]

    # ---- link (like tools/l1/link.py)
    def raw(self, data):
        return parse_frames(self._x(1, data))

    def request(self, cmd, payload=b'', timeout=None):
        self.seq = (self.seq + 1) & 0xFFFF or 1
        fr = self.raw(frame(cmd, self.seq, bytes(payload)))
        fr = [f for f in fr if not f['flags'] & 2]
        if len(fr) != 1:
            raise L.LinkLost('the model gave %d answer frames' % len(fr))
        f = fr[0]
        if f['status']:
            p = f['payload']
            detail = struct.unpack_from('<H', p)[0] if len(p) >= 2 else 0
            raise L.DeviceError(cmd, f['status'], p[2:].decode('latin-1'), detail)
        return f['payload']

    def reconnect(self, wait_s=30.0):
        pass

    def close(self):
        if self.p:
            self.p.stdin.close()
            self.p.wait(timeout=10)
            self.p = None
