"""L1-V: link to the loader — a common interface for the real device (adapter to host/dposlib), the fake loader and
the r7j disk model. Codes and formats per the loader spec; frames per the frame spec with protocol version 1 (`patch/plugin/proto.h`).

Link: request(cmd, payload) -> reply bytes; device refusal — DeviceError(status, text); lost link — LinkLost.
File helpers on top of the link are also here (reply format — patch/plugin/files.c)."""
import struct
import zlib

GET_INFO, BATTERY = 0x0002, 0x0514
FILE_LIST, FILE_READ, FILE_WRITE, FILE_DELETE, MKDIR, FILE_CRC, FILE_RENAME = range(0x0500, 0x0507)
REBOOT, USB_MODE = 0x0512, 0x0513
LOADER_UPDATE, LOADER_UPDATE_STAT = 0x0520, 0x0521

OK, E_BAD_ARG, E_BUSY, E_STATE, E_RANGE, E_INTERNAL = 0, 4, 7, 8, 13, 255


class DeviceError(Exception):
    def __init__(self, cmd, status, text='', detail=0):
        self.cmd, self.status, self.text, self.detail = cmd, status, text, detail
        super().__init__('command %#06x: status %d %s%s' % (cmd, status, text, ' (reason %d)' % detail if detail else ''))


class LinkLost(Exception):
    """The link dropped (no reply). Whether the command was executed is unknown."""


class Link:
    def request(self, cmd, payload=b'', timeout=None):
        raise NotImplementedError

    def reconnect(self, wait_s=30.0):
        """Re-establish the link (wait up to wait_s). LinkLost if it fails."""
        raise NotImplementedError

    def close(self):
        pass


def crc32(data):
    return zlib.crc32(data) & 0xffffffff


def p_path(p):
    b = p.encode('latin-1')
    if not b.startswith(b'/') or len(b) >= 128:
        raise ValueError('path must be from the disk root and shorter than 128 bytes: %r' % p)
    return b + b'\0'


def retry(link, cmd, payload=b'', tries=3, timeout=None):
    """Repeatable command (read, checksum, list, writing a chunk at the same offset): on a lost link — reconnect and repeat."""
    last = None
    for _ in range(tries):
        try:
            return link.request(cmd, payload, timeout)
        except LinkLost as e:
            last = e
            link.reconnect()
    raise last


class Info:
    def __init__(self, raw):
        if len(raw) < 32:
            raise ValueError('GET_INFO shorter than 32 bytes')
        self.proto = (raw[0], raw[1])
        self.max_req = struct.unpack_from('<H', raw, 2)[0]
        self.max_resp, self.caps, self.version = struct.unpack_from('<III', raw, 4)
        self.build = raw[16:32].rstrip(b'\0').decode('ascii', 'replace')

    def __repr__(self):
        return 'Info(proto=%d.%d, %s, version %d.%d.%d, max_req=%d)' % (
            *self.proto, self.build, self.version >> 24, self.version >> 16 & 255, self.version & 0xffff, self.max_req)


def get_info(link):
    return Info(retry(link, GET_INFO))


def battery(link, wait=None, tries=3):
    """-> level 0..10 or None (not read). Reply: u8 level, u8 "fresh" (measured < 3 s ago), ... (launcher.c:508-514)."""
    for i in range(tries):
        try:
            b = retry(link, BATTERY)
        except DeviceError:
            return None
        except LinkLost:
            return None
        if len(b) >= 2 and b[1] and b[0] <= 10:
            return b[0]
        if wait:
            wait(1.5)
    return None


def file_crc(link, path):
    """-> (length, CRC-32) or None if there is no file (E_STATE)."""
    try:
        d = retry(link, FILE_CRC, p_path(path))
    except DeviceError as e:
        if e.status == E_STATE:
            return None
        raise
    return struct.unpack('<II', d)


def file_read_all(link, path, chunk=None):
    """Whole file (FILE_READ in chunks) checked against the device CRC-32; -> bytes. LinkError analogue: DeviceError/ValueError."""
    c = file_crc(link, path)
    if c is None:
        raise DeviceError(FILE_READ, E_STATE, 'no file ' + path)
    size, crc = c
    out, step = bytearray(), chunk or 32768
    while len(out) < size:
        part = retry(link, FILE_READ, struct.pack('<II', len(out), min(step, size - len(out))) + p_path(path))
        if not part:
            break
        out += part
    out = bytes(out)
    if len(out) != size or crc32(out) != crc:
        raise ValueError('read %s: length %d, CRC %08x do not match %d, %08x' % (path, len(out), crc32(out), size, crc))
    return out


def file_write_all(link, path, data, max_req):
    """Like host/dposlib client.file_write: chunk = max_req - 5 - len(path\\0); the first one creates the file anew; then the CRC is checked."""
    pb = p_path(path)
    step = max_req - 5 - len(pb)
    pos = 0
    first = True
    while first or pos < len(data):
        part = data[pos:pos + step]
        retry(link, FILE_WRITE, struct.pack('<IB', pos, 1 if first else 0) + pb + part)
        pos += len(part)
        first = False
    c = file_crc(link, path)
    if c != (len(data), crc32(data)):
        raise ValueError('write %s: on the device %s, expected %s' % (path, c, (len(data), crc32(data))))
    return len(data)


def file_list(link, path):
    """-> [(name, length, attributes)]; no folder — None."""
    try:
        d = retry(link, FILE_LIST, p_path(path))
    except DeviceError as e:
        if e.status == E_STATE:
            return None
        raise
    n, k, out = struct.unpack_from('<H', d)[0], 2, []
    for _ in range(n):
        size, attr, ln = struct.unpack_from('<IBB', d, k)
        out.append((d[k + 6:k + 6 + ln].decode('latin-1'), size, attr))
        k += 6 + ln
    return out


USB_SPECS = ('usb', 'usb2-pyusb')        # ports that are opened with the Python module `usb` (package pyusb) and nothing else


def usb_library_problem(spec, importer=__import__):
    """The device over USB is opened with pyusb. → None, or what is missing and what to do — said before the device is accessed, in
    place of "link to the device lost", which names a cable."""
    import sys
    if spec not in USB_SPECS:
        return None
    try:
        importer('usb.core')
    except ImportError:
        return ('the Python module `usb` (package pyusb) is not installed for this interpreter (%s): the device cannot be opened over USB. Run the tool '
                "with the interpreter of the project's environment (.venv/bin/python …, see docs/02-install/1-pc-setup.md) or install the package (python3 -m pip install pyusb). "
                'The device was not accessed' % sys.executable)
    return None


class DposLink(Link):
    """Adapter to host/dposlib (the real device). It is not executed here by tests or by the runs of this task."""

    def __init__(self, spec='auto', timeout=4.0, importer=__import__):
        why = usb_library_problem(spec, importer)
        if why:                              # code 4 of the installers: "not started — did not access the device"
            import sys
            print('NOT STARTED: ' + why, file=sys.stderr)
            raise SystemExit(4)
        self.spec, self.timeout, self.d = spec, timeout, None

    @staticmethod
    def _host_path():
        import os
        import sys
        host = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..', 'host'))
        if host not in sys.path:
            sys.path.insert(0, host)

    def _open(self):
        self._host_path()
        from dposlib.client import Dpos
        self.d = Dpos(self.spec, timeout=self.timeout)
        self.d.get_info()       # request/reply length limits come from the device (otherwise the client keeps the fallback 1024)

    def request(self, cmd, payload=b'', timeout=None):
        self._host_path()
        from dposlib.client import DposError, LinkError
        if self.d is None:
            try:
                self._open()
            except Exception as e:      # noqa: BLE001
                raise LinkLost(str(e)) from None
        try:
            return self.d.request(cmd, payload, timeout=timeout)
        except DposError as e:
            raise DeviceError(cmd, e.status, e.text, getattr(e, 'detail', 0)) from None
        except (LinkError, OSError, ConnectionError, TimeoutError) as e:
            raise LinkLost(str(e)) from None

    def reconnect(self, wait_s=30.0):
        import time
        self.close()
        t0, err = time.time(), None
        while time.time() - t0 < wait_s:
            try:
                self._open()
                self.d.get_info()
                return
            except Exception as e:      # noqa: BLE001
                err = e
                self.close()
                time.sleep(1.0)
        raise LinkLost('device did not respond within %.0f s: %s' % (wait_s, err))

    def close(self):
        if self.d is not None:
            try:
                self.d.close()
            except Exception:           # noqa: BLE001
                pass
            self.d = None
