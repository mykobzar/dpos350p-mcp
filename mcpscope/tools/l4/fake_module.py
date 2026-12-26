"""L4-V: fake relay ESP module for tests — TCP 5350 "as in the ESP module 0.15.0": the first line `DPOSAUTH password\\n`, then loader
frames (version 1); one client, a new one evicts the previous one. Frames from TCP are parsed and handed to the LINK of the fake loader
(`request(cmd, payload)` of any of `tools/l1|l2|l3/fake_loader.py`), the replies are encoded back.

WHAT DIFFERS FROM THE DEVICE 🟡: the real ESP module does not parse frames, it passes bytes to the processor (`spilink.c:39, 507`); here the frame
is parsed because the fake loaders work at the command level. A version 1 frame is built the same way as by the loader (`patch/plugin/proto.c`):
a request of another version → `E_VERSION` with number 1 in `detail`. What the ESP module does on a wrong password is ❓ not stated in its spec; here the connection
is closed without a reply.

Debug features: `tcp_drops=[(n, 'before'|'after')]` — the n-th request during the ESP module lifetime: the connection is closed before execution
or after it (reply lost); `seen` — all commands that reached the loader; `evictions`, `auth_failures`.
One lock `lock` per fake loader: the clock and state of the fake loader are touched by one thread at a time; the installer sleep — `relay.sleep(dt)`."""
import os
import socket
import sys
import threading

_ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..'))
for _p in (_ROOT, os.path.join(_ROOT, 'host')):
    if _p not in sys.path:
        sys.path.insert(0, _p)

from dposlib import proto as P  # noqa: E402
from mcpscope.tools.l1 import link as L  # noqa: E402

LOADER_PROTO = 1


class WifiRelay:
    def __init__(self, link, password=b'secret-test-pass', sleep=None, tcp_drops=(), host='127.0.0.1', port=0, auth_timeout=2.0, die_on_drop=False):
        self.link, self.password = link, bytes(password)
        self._sleep = sleep or getattr(link, 'advance', None) or (getattr(getattr(link, 'clock', None), 'sleep', None))
        self.tcp_drops = list(tcp_drops)
        self.die_on_drop = die_on_drop     # after a drop the ESP module accepts no more connections (gone from the network)
        self.lock = threading.RLock()
        self.n = 0
        self.seen = []                 # (cmd, connection number)
        self.evictions = 0
        self.auth_failures = 0
        self.open_lines = []           # first lines received while the module has no login (password b'')
        self.connections = 0
        self.auth_timeout = auth_timeout
        self._cur = None
        self._glock = threading.Lock()
        self._stop = False
        self.srv = socket.socket()
        self.srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.srv.bind((host, port))
        self.srv.listen(4)
        self.host, self.port = self.srv.getsockname()
        self._th = threading.Thread(target=self._accept, daemon=True)
        self._threads = []

    # ---- lifetime
    def start(self):
        if not self._th.is_alive() and not self._stop and not self._th._started.is_set():
            self._th.start()
        return self

    def _close_listener(self):
        """No new connection from here on. `shutdown` first: `close` alone does not wake an `accept()` blocked in another thread, and
        the socket keeps listening for as long as that call lasts."""
        self._stop = True
        for f in (lambda: self.srv.shutdown(socket.SHUT_RDWR), self.srv.close):
            try:
                f()
            except OSError:
                pass

    def stop(self):
        self._close_listener()
        with self._glock:
            c, self._cur = self._cur, None
        if c is not None:
            self._kill(c)
        for t in self._threads:
            t.join(2)

    def __enter__(self):
        return self.start()

    def __exit__(self, *a):
        self.stop()

    def sleep(self, dt):
        """Installer sleep: moves the fake loader clock under the lock."""
        with self.lock:
            if self._sleep:
                self._sleep(dt)

    @staticmethod
    def _kill(c):
        for f in (lambda: c.shutdown(socket.SHUT_RDWR), c.close):
            try:
                f()
            except OSError:
                pass

    # ---- reception
    def _accept(self):
        while not self._stop:
            try:
                c, _ = self.srv.accept()
            except OSError:
                return
            if self._stop:                 # accepted while the module was going away: closed, never left open without an answer
                self._kill(c)
                return
            t = threading.Thread(target=self._serve, args=(c,), daemon=True)
            self._threads.append(t)
            t.start()

    def _auth(self, c):
        c.settimeout(self.auth_timeout)
        buf = b''
        try:
            while b'\n' not in buf and len(buf) < 300:
                d = c.recv(300)
                if not d:
                    return None
                buf += d
        except OSError:
            return None
        line, _, rest = buf.partition(b'\n')
        if not self.password:              # a module set up without a login (0.16.0+, esp/main/setup_logic.c setup_open_line_ok): nothing is
            self.open_lines.append(line)   # compared, yet the line must be "DPOSAUTH" or "DPOSAUTH " + up to 63 bytes 0x21…0x7E
            ok = line == b'DPOSAUTH' or (line.startswith(b'DPOSAUTH ') and len(line) <= 9 + 63 and all(0x21 <= c <= 0x7E for c in line[9:]))
            return rest if ok else None
        return rest if line == b'DPOSAUTH ' + self.password else None

    def _serve(self, c):
        rest = self._auth(c)
        if rest is None:
            self.auth_failures += 1
            self._kill(c)
            return
        with self._glock:                  # a new one evicts the previous one
            old, self._cur = self._cur, c
            self.connections += 1
            cid = self.connections
        if old is not None:
            self.evictions += 1
            self._kill(old)
        try:
            with self.lock:
                self.link.reconnect()      # new connection: the fake loader link anew (reconnect_fail etc.)
        except L.LinkLost:
            self._kill(c)
            return
        parser = P.Parser(max_payload=70000)
        c.settimeout(0.2)
        data = rest
        try:
            while not self._stop:
                for f in parser.feed(data):
                    if not self._frame(c, cid, f):
                        return
                data = b''
                if self._cur is not c:
                    return
                try:
                    data = c.recv(1 << 16)
                except socket.timeout:
                    continue
                if not data:
                    return
        except OSError:
            return
        finally:
            # A module that is gone (`_stop`) keeps no connection: one accepted in the moment of the stop would otherwise stay open and
            # silent — the PC side then waits for a reply that never comes (with the virtual clock of the tests: for ever).
            self._kill(c) if self._cur is not c or self._stop else None

    def _dropped(self, c):
        if self.die_on_drop:               # the listener first: the PC reconnects the moment it sees its connection closed
            self._close_listener()
        self._kill(c)

    def _send(self, c, f, status, payload):
        c.sendall(P.encode(f.cmd, f.seq, payload, flags=P.F_RESPONSE, status=status, ver=f.ver))

    def _frame(self, c, cid, f):
        """→ False — connection closed."""
        if not f.crc_ok:
            self._send(c, f, P.E_BAD_CRC if f.payload is not None else P.E_BAD_LEN, b'')
            return True
        if f.ver != LOADER_PROTO:
            self._send(c, f, P.E_VERSION, P.error_payload(LOADER_PROTO, 'protocol major version'))
            return True
        with self.lock:
            self.n += 1
            drop = next((w for k, w in self.tcp_drops if k == self.n), None)
            if drop == 'before':
                self._dropped(c)
                return False
            self.seen.append((f.cmd, cid))
            try:
                out = self.link.request(f.cmd, f.payload or b'')
                status = 0
            except L.DeviceError as e:
                out, status = P.error_payload(e.detail, e.text), e.status
            except L.LinkLost:
                self._kill(c)
                return False
            if drop == 'after':
                self._dropped(c)
                return False
        self._send(c, f, status, out)
        return True

    def cmds(self):
        return [k for k, _ in self.seen]
