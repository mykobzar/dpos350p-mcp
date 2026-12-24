#!/usr/bin/env python3
"""PC side of the recovery mode of the DPOS350P (the CPU's own USB mode, "FEL").

    service_recovery.py info               is the device there, which flash chip
    service_recovery.py save [--out DIR]   save the whole flash (read twice and compared)
    service_recovery.py leave              wake the flash and start the device normally

The flash of the device is only read: neither this program nor the one it loads into the CPU's RAM
(../app/fel/felwake.c) knows a command that writes or erases.  Existing files are never overwritten.
Exit code: 0 good, 1 copy saved but unreliable, 2 failed.

FEL protocol: read from the open sources of sunxi-tools (fel_lib.c, commit 2549daa1, GPL-2.0-or-later) and xfel 1.4.0
(fel.c, chips/v3s_s3.c, MIT).  No code was taken from them.
"""
import argparse
import datetime
import hashlib
import os
import struct
import sys
import time

VERSION = '1.0'
VID, PID = 0x1F3A, 0xEFE8
SOC_V3S = 0x1681                    # V3s and R11
HERE = os.path.dirname(os.path.abspath(__file__))
PROGRAM = os.path.join(HERE, '..', 'app', 'fel', 'felwake.bin')
CODE, REQ, BUF, BUF_LEN = 0x8000, 0x9000, 0xA000, 0x4000        # felwake.c, felwake.ld
MAGIC = 0x57414B45
FW_ID, FW_READ, FW_LEAVE = 1, 2, 3
FS_OK, FS_REQUEST, FS_BUS, FS_SILENT = 0, 1, 2, 3
MAX_SIZE = 0x1000000                # reach of a 3-byte address
STOCK_SIZE = 0x200000
USB_TIMEOUT_MS = 5000
NAMES = {0xEF4015: 'Winbond W25Q16JV'}      # the only chip we have met; others are shown by their code


class Stop(Exception):
    """The text is the message for the user."""


class UsbError(Exception):
    pass


# ---- USB ----
class PyUsb:
    """Bulk pipes of the FEL device; pyusb is needed only here."""

    def __init__(self, dev):
        import usb.core
        import usb.util
        self.err, self.util, self.dev = usb.core.USBError, usb.util, dev
        try:
            try:
                if dev.is_kernel_driver_active(0):
                    dev.detach_kernel_driver(0)
            except NotImplementedError:
                pass
            usb.util.claim_interface(dev, 0)
            eps = [e for e in dev.get_active_configuration()[(0, 0)]
                   if usb.util.endpoint_type(e.bmAttributes) == usb.util.ENDPOINT_TYPE_BULK]
            self.ep_in = next(e.bEndpointAddress for e in eps if e.bEndpointAddress & 0x80)
            self.ep_out = next(e.bEndpointAddress for e in eps if not e.bEndpointAddress & 0x80)
        except StopIteration:
            raise UsbError('no bulk endpoints')
        except self.err as e:
            raise UsbError(str(e))

    def send(self, data):
        try:
            if self.dev.write(self.ep_out, data, USB_TIMEOUT_MS) != len(data):
                raise UsbError('short write')
        except self.err as e:
            raise UsbError(str(e))

    def recv(self, n):
        out = b''
        try:
            while len(out) < n:
                part = bytes(self.dev.read(self.ep_in, n - len(out), USB_TIMEOUT_MS))
                if not part:
                    raise UsbError('empty answer')
                out += part
        except self.err as e:
            raise UsbError(str(e))
        return out

    def close(self):
        self.util.dispose_resources(self.dev)


def usb_devices():
    """→ openers of the FEL devices that are connected"""
    try:
        import usb.core
        found = list(usb.core.find(find_all=True, idVendor=VID, idProduct=PID))
    except ImportError:
        raise Stop('The Python package pyusb is not installed.')
    except usb.core.NoBackendError:
        raise Stop('The library libusb is not installed.')
    return [lambda d=d: PyUsb(d) for d in found]


# ---- FEL protocol ----
class Fel:
    def __init__(self, pipe):
        self.pipe = pipe

    def _request(self, kind, n):
        self.pipe.send(struct.pack('<8sIIHI10x', b'AWUC', n, 0x0C000000, kind, n))

    def _status(self):
        if self.pipe.recv(13)[:4] != b'AWUS':
            raise UsbError('unexpected answer')

    def _write(self, data):
        self._request(0x12, len(data))
        self.pipe.send(data)
        self._status()

    def _read(self, n):
        self._request(0x11, n)
        data = self.pipe.recv(n)
        self._status()
        return data

    def _command(self, code, addr=0, n=0):
        self._write(struct.pack('<IIII', code, addr, n, 0))

    def version(self):
        self._command(0x001)
        v = self._read(32)
        self._read(8)
        if v[:8] != b'AWUSBFEX':
            raise UsbError('unexpected answer')
        return struct.unpack_from('<I', v, 8)[0] >> 8 & 0xFFFF

    def write(self, addr, data):
        self._command(0x101, addr, len(data))
        self._write(data)
        self._read(8)

    def read(self, addr, n):
        self._command(0x103, addr, n)
        data = self._read(n)
        self._read(8)
        return data

    def execute(self, addr):
        self._command(0x102, addr)
        self._read(8)


# ---- device ----
class Device:
    """The device in recovery mode with the wake program loaded."""

    def __init__(self, pipe):
        self.fel = Fel(pipe)
        if self.fel.version() != SOC_V3S:
            raise Stop('Another device is connected, not a DPOS350P.')
        try:
            prog = open(PROGRAM, 'rb').read()
        except OSError:
            raise Stop('The file felwake.bin is missing. Get the complete folder again.')
        if prog[0x20:0x24] != b'SFEL' or len(prog) > REQ - CODE:
            raise Stop('The file felwake.bin is damaged. Get the complete folder again.')
        self.fel.write(CODE, prog)
        if self.fel.read(CODE, len(prog)) != prog:
            raise Stop('The transfer to the device failed. Check the USB cable and try again.')
        self.jedec = None

    def run(self, action, addr=0, n=0):
        """→ (status, flash code)"""
        self.fel.write(REQ, struct.pack('<8I', MAGIC, action, addr, n, 0xFFFFFFFF, 0, 0, 0))
        self.fel.execute(CODE)
        magic, _a, _b, _c, status, jedec, _w, tcr = struct.unpack('<8I', self.fel.read(REQ, 32))
        if magic != ~MAGIC & 0xFFFFFFFF or status not in (FS_OK, FS_REQUEST, FS_BUS, FS_SILENT):
            raise UsbError('the program in the device did not finish')
        if status == FS_OK and tcr & 1 << 13:
            raise UsbError('wrong state of the flash bus')
        return status, jedec

    def wake(self):
        """→ flash code"""
        status, jedec = self.run(FW_ID)
        if status != FS_OK:
            raise Stop('The flash chip does not answer. Unplug USB, switch the device off, wait 10 seconds, switch it on.')
        self.jedec = jedec
        return jedec

    def read(self, addr, n):
        for _ in range(3):
            status, jedec = self.run(FW_READ, addr, n)
            if status == FS_OK and jedec == self.jedec:
                return self.fel.read(BUF, n)
        raise Stop('Reading stopped at %d KB. Nothing was saved. Try again.' % (addr // 1024))


def chip_text(jedec):
    code = ' '.join('%02X' % x for x in struct.pack('>I', jedec)[1:])
    return '%s (%s)' % (NAMES[jedec], code) if jedec in NAMES else 'code ' + code


def chip_size(dev):
    """→ (bytes to read, None or a warning).  The code of the chip gives the size; the data must repeat behind its end."""
    code = dev.jedec & 0xFF
    if not 0x10 <= code <= 0x18:
        return MAX_SIZE, 'The chip gives no size: 16 MB were read.'
    size = 1 << code
    if size == MAX_SIZE:
        return size, None
    if any(dev.read(a, 256) != dev.read(size + a, 256) for a in (0, size // 2, size - 256)):
        return MAX_SIZE, 'The size of the chip is not certain: 16 MB were read.'
    return size, None if size >= STOCK_SIZE else 'The chip is smaller than usual.'


def read_all(dev, size, label, progress):
    out = bytearray()
    while len(out) < size:
        out += dev.read(len(out), min(BUF_LEN, size - len(out)))
        progress(label, len(out), size)
    return bytes(out)


def save(dev, folder, progress=lambda *a: None, now=None):
    """→ (exit code, path of the image, lines for the user)"""
    dev.wake()
    size, warning = chip_size(dev)
    a = read_all(dev, size, 'read 1 of 2', progress)
    b = read_all(dev, size, 'read 2 of 2', progress)
    lines = ['Chip: ' + chip_text(dev.jedec), 'Size: %d KB' % (size // 1024)]
    if warning:
        lines.append(warning)
    bad = sum(a[i:i + 4096] != b[i:i + 4096] for i in range(0, size, 4096))
    if not a.strip(b'\xff') or not a.strip(b'\0'):
        raise Stop('The flash chip reads as empty. Nothing was saved. Try again.')
    if bad:
        lines.append('The two reads differ in %d places. Do not rely on this copy; save again.' % bad)
    stamp = (now or datetime.datetime.now()).strftime('%Y%m%d-%H%M%S')
    name = 'dpos-flash-%s-recovery%s' % (stamp, '-UNRELIABLE' if bad else '')
    digest = hashlib.sha256(a).hexdigest()
    path = os.path.join(folder, name)
    try:
        os.makedirs(folder, exist_ok=True)
        for ext, data in (('.bin', a), ('.sha256', ('%s  %s.bin\n' % (digest, name)).encode()),
                          ('.txt', ('\n'.join(lines + ['SHA-256: ' + digest]) + '\n').encode())):
            with open(path + ext, 'xb') as f:
                f.write(data)
        if open(path + '.bin', 'rb').read() != a:
            raise OSError('the file differs after writing')
    except OSError as e:
        raise Stop('Cannot save the file: %s' % (e.strerror or e))
    return (1 if bad else 0), path + '.bin', lines


def leave(dev, devices, sleep=time.sleep):
    status, _ = dev.run(FW_LEAVE)
    if status != FS_OK:
        raise Stop('The flash chip does not answer, so the device was not restarted.\n'
                   'Unplug USB, switch the device off, wait 10 seconds, switch it on.')
    sleep(4)                                # reset after 0.5 s; if the flash were not found, the device would be back by now
    if devices():
        raise Stop('The device is still in recovery mode. Unplug USB, switch the device off, wait 10 seconds, switch it on.')


# ---- command line ----
def show_progress(label, done, total):
    if sys.stderr.isatty():
        sys.stderr.write('\r%s: %d of %d KB%s' % (label, done // 1024, total // 1024, '\n' if done == total else ''))


def main(argv=None, devices=usb_devices, sleep=time.sleep, out=print):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--version', action='version', version=VERSION)
    sub = ap.add_subparsers(dest='cmd', required=True)
    sub.add_parser('info')
    sub.add_parser('save').add_argument('--out', default='dpos-backups')
    sub.add_parser('leave')
    a = ap.parse_args(argv)
    pipe = None
    try:
        found = devices()
        if not found:
            raise Stop('No device in recovery mode. On the device open Recovery, hold the button, then connect USB.')
        if len(found) > 1:
            raise Stop('More than one device is in recovery mode. Connect only the DPOS350P.')
        pipe = found[0]()
        dev = Device(pipe)
        if a.cmd == 'info':
            jedec = dev.wake()
            out('Device in recovery mode: yes')
            out('Flash chip: ' + chip_text(jedec))
            return 0
        if a.cmd == 'save':
            code, path, lines = save(dev, a.out, show_progress)
            out('\n'.join(lines))
            out('Saved: ' + path)
            return code
        leave(dev, devices, sleep)
        out('The device is starting.')
        return 0
    except Stop as e:
        out(str(e))
    except UsbError as e:
        out('The USB connection failed (%s). Reconnect the cable and try again.' % e)
    finally:
        if pipe is not None and hasattr(pipe, 'close'):
            pipe.close()
    return 2


if __name__ == '__main__':
    sys.exit(main())
