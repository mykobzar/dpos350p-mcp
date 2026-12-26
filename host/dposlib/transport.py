"""Transports: libusb to the device bulk endpoints (main), CDC serial port (/dev/ttyACM*) and TCP (simulator).

Since firmware v2 the device interfaces are vendor-specific (0xFF), the kernel driver does not bind to them, `ttyACM` does not appear:
use `UsbTransport` (20_patch_design §4.4). Access to the device node is required — the udev rule is in host/README.md."""
import glob
import os
import re
import socket


class SerialTransport:
    def __init__(self, port, timeout=0.05):
        import serial
        self.s = serial.Serial(port, 115200, timeout=timeout, write_timeout=2)
        self.s.reset_input_buffer()
        self.name = port

    def write(self, b):
        self.s.write(b)

    def read(self, timeout):
        self.s.timeout = timeout
        return self.s.read(max(1, self.s.in_waiting))

    def close(self):
        self.s.close()


class TcpTransport:
    def __init__(self, host, port, timeout=2.0, password=None):
        self.s = socket.create_connection((host, port), timeout=timeout)
        self.s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.name = '%s:%d' % (host, port)
        # ESP module: the DPOSAUTH line first, then the protocol stream. None — a plain TCP peer, no line. '' — a module set up
        # without a password (0.16.0+): the word alone, which such a module asks for (it compares nothing).
        if password is not None:
            self.s.sendall(('DPOSAUTH %s\n' % password if password else 'DPOSAUTH\n').encode())

    def write(self, b):
        self.s.sendall(b)

    def read(self, timeout):
        self.s.settimeout(timeout)
        try:
            d = self.s.recv(1 << 17)
        except (socket.timeout, TimeoutError):
            return b''
        if not d:
            raise ConnectionError('connection closed')
        return d

    def close(self):
        self.s.close()


VID, PID = 0x8888, 0x2222
EP_OUT, EP_IN, DATA_IF = 0x01, 0x81, 1
USB_READ_SIZE = 16384               # a multiple of 512: with a smaller buffer libusb returns Overflow if the packet is full


class UsbTransport:
    """Bulk EP 0x01 OUT / 0x81 IN of interface 1. An empty read (ZLP) and a timeout return b''."""

    def __init__(self, dev=None, iface=DATA_IF, ep_out=EP_OUT, ep_in=EP_IN):
        import usb.core
        import usb.util
        self._core, self._util = usb.core, usb.util
        self.dev = dev or usb.core.find(idVendor=VID, idProduct=PID)
        if self.dev is None:
            raise ConnectionError('device 8888:2222 not found (plugin loaded? device not in USB disk mode?)')
        self.iface, self.ep_out, self.ep_in = iface, ep_out, ep_in
        for i in sorted({0, iface}):
            try:
                if self.dev.is_kernel_driver_active(i):
                    self.dev.detach_kernel_driver(i)
            except (NotImplementedError, usb.core.USBError):
                pass
        try:
            usb.util.claim_interface(self.dev, iface)
        except usb.core.USBError as e:
            raise ConnectionError('no access to the device (%s): the udev rule from host/README.md is required' % e) from None
        self.name = 'usb:%03d:%03d' % (getattr(self.dev, 'bus', 0) or 0, getattr(self.dev, 'address', 0) or 0)

    def write(self, b):
        n = self.dev.write(self.ep_out, b, timeout=2000)
        if n != len(b):
            raise ConnectionError('USB: wrote %d of %d bytes' % (n, len(b)))

    def read(self, timeout):
        try:
            return bytes(self.dev.read(self.ep_in, USB_READ_SIZE, timeout=max(1, int(timeout * 1000))))
        except self._core.USBTimeoutError:
            return b''
        except self._core.USBError as e:
            raise ConnectionError('USB: %s' % e) from None

    def close(self):
        try:
            self._util.release_interface(self.dev, self.iface)
        finally:
            self._util.dispose_resources(self.dev)


def usb_present():
    try:
        import usb.core
        return usb.core.find(idVendor=VID, idProduct=PID) is not None
    except Exception:
        return False


def find_ports():
    """Candidate CDC ports of the device: VID:PID 8888:2222 (21_protocol §1); without pyserial.tools — all ttyACM."""
    try:
        from serial.tools import list_ports
        return [p.device for p in list_ports.comports() if (p.vid, p.pid) == (0x8888, 0x2222)]
    except ImportError:
        return sorted(glob.glob('/dev/ttyACM*'))


def wifi_password():
    """ESP module password: only from DPOS_WIFI_PASS. DPOS_WIFI_PASS set and empty — the module is set up without a password
    (0.16.0+): '' is returned."""
    if os.environ.get('DPOS_WIFI_PASS') is not None:
        return os.environ['DPOS_WIFI_PASS']
    raise RuntimeError('DPOS_WIFI_PASS is not set (the module password chosen at the first setup; empty for a module without one)')


def open_transport(spec):
    """'usb', 'usb2' (bare app: control over EP2), 'wifi[:HOST]' (ESP module), 'tcp:HOST:PORT', '/dev/ttyACM0' or 'auto' (USB, ttyACM, then Wi-Fi)."""
    if spec == 'wifi' or spec.startswith('wifi:'):
        host = spec[5:] or os.environ.get('DPOS_ESP_HOST')
        if not host:
            raise RuntimeError('DPOS_ESP_HOST is not set (address of the ESP module in your network)')
        return TcpTransport(host, 5350, timeout=5.0, password=wifi_password())
    if spec.startswith('tcp:'):
        _, host, port = spec.split(':')
        return TcpTransport(host, int(port))
    if spec == 'usb2':                                  # bare app fw/: control on EP2 of interface 0 (docs/50)
        try:                                            # native receive in C (dpos2/usbnative.py): EP1 data bypasses Python
            import sys as _sys
            _sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
            from dpos2.usbnative import NativeUsb
            return NativeUsb()
        except OSError:
            return UsbTransport(iface=0, ep_out=0x02, ep_in=0x82)
    if spec == 'usb2-pyusb':
        return UsbTransport(iface=0, ep_out=0x02, ep_in=0x82)
    if spec == 'usb' or (spec == 'auto' and usb_present()):
        return UsbTransport()
    if spec == 'auto':
        ports = find_ports()
        if not ports:
            try:
                return open_transport('wifi')
            except (OSError, TypeError):
                pass                                    # no ESP module or no password for it
            raise ConnectionError('device port 8888:2222 not found (plugin loaded? device not in USB disk mode?)')
        spec = ports[0]
    return SerialTransport(spec)
