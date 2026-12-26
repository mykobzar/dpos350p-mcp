"""Rehearsal of an ESP module update between two REAL firmware versions: the model module of M0 (`tools/m0/fake_module.py`) whose logic
library is built, for each running version, from the `esp/main` sources of that version (`upd_logic.c`, `cfg_logic.c`, since 0.16.0
`auth_logic.c`), and whose stored settings (NVS) are carried from one start to the next — as on the module, where an update, a
self-rollback or a restart keeps them.

What is written here and is not firmware code (each line names the firmware line it repeats):
  • which firmware starts after a reset while the running one is on trial — the previous one (ESP-IDF app rollback: an image in
    PENDING_VERIFY that was not marked valid is not started again; `main.c` monitor_task does the same after 300 s);
  • the two network facts DSC1 reports from outside the logic, decided at the start as in `main.c wifi_start`:
      0.16.0: NEVER SET UP — the access point DPOS-SETUP-XXXX is up when no home network is stored (`s_ap_on = !s_home_set && s_ap_ok`,
              the published password always gives `s_ap_ok`); SET UP — up when no home network is stored and an access-point password
              or the choice "open" is; LOCKED — never;
      before 0.16.0: up when no home network is stored and an access-point password is (M1-B: no password — no access point);
      on a home network (`sta_up`): a home network is stored, and 0.16.0 is SET UP.
The loader side — `tools/l2/fake_loader.py` (checked against the loader code by `tests/test_t8_vs_real_loader.py`)."""
import ctypes
import os
import subprocess

from mcpscope.tools.l2 import fake_loader as FL
from mcpscope.tools.m0 import fake_module as FM
from mcpscope.tools.m0 import image as IM
from mcpscope.tools.m0 import upd_model as UM

SRC_0150 = 'baa978b'                       # a commit of this repository whose mcpscope/esp/main is the 0.15.0 source
AUTH_LOCKED, AUTH_NEVER, AUTH_SET_UP = 0, 1, 2


def sources_of(commit, dst):
    """`mcpscope/esp/main` of a commit of this repository, unpacked under dst → its path, or None when the commit is not in git."""
    out = os.path.join(dst, commit)
    main = os.path.join(out, 'mcpscope', 'esp', 'main')
    if not os.path.exists(os.path.join(main, 'upd_logic.c')):
        r = subprocess.run(['git', '-C', UM.ROOT, 'archive', commit, 'mcpscope/esp/main'], capture_output=True)
        if r.returncode:
            return None
        os.makedirs(out, exist_ok=True)
        subprocess.run(['tar', '-x', '-C', out], input=r.stdout, check=True)
    return main


class RealModule(FM.FakeModule):
    """sources: {version: folder esp/main of that version}. nv — the stored settings {(namespace, key): value} as of the last look."""

    def __init__(self, version, sources, nv=None, **kw):
        self.sources, self.nv, self.boot_nv, self.starts = dict(sources), dict(nv or {}), {}, []
        super().__init__(version=version, elf='aa' * 32, m0=True, **kw)

    # ---- stored settings
    def _dump(self):
        L, out = self.upd.L, {}
        ns, key, val = (ctypes.create_string_buffer(16), ctypes.create_string_buffer(16), ctypes.create_string_buffer(80))
        for i in range(16):
            if L.t_nv_get(i, ns, key, val):
                out[ns.value.decode(), key.value.decode()] = val.value.decode()
        return out

    def stored(self):
        self.nv = self._dump()
        return dict(self.nv)

    def put(self, ns, key, val):
        self.upd.L.t_nv_put(ns.encode(), key.encode(), val.encode())
        self.nv = self._dump()

    # ---- a start of the firmware that `self.run` names
    def _new_model(self):
        if self.upd is not None:
            self.nv = self._dump()
        src = self.sources[self.run['version']]
        self.has_auth = False                          # until auth_start of this start has run
        self.upd = UM.UpdModel(lambda: self.t, self.boot_t, self.run['len'], self.run['crc'], self.run['version'], wifi_build=self.wifi_build,
                               sync=self._sync, on_apply=lambda img: self._boot_new(IM.Image(img)), src=src)
        L = self.upd.L
        for (ns, key), val in self.nv.items():
            L.t_nv_put(ns.encode(), key.encode(), val.encode())
        self.boot_nv = dict(self.nv)
        if os.path.exists(os.path.join(src, 'auth_logic.c')):
            L.auth_start.argtypes = [ctypes.c_bool]
            L.auth_start(True)                         # main.c app_main → upd_boot_init: the state is decided once, at the start
            L.auth_state_now.restype = ctypes.c_int
            self.has_auth = True
        self.starts.append((self.run['version'], self.state_name()))

    def state_name(self):
        return {AUTH_LOCKED: 'locked', AUTH_NEVER: 'never_set_up', AUTH_SET_UP: 'set_up'}[self.upd.L.auth_state_now()] if self.has_auth else None

    def _sync(self, m):
        super()._sync(m)
        nv = self.boot_nv
        home = bool(nv.get(('wifi', 'ssid')))
        ap = bool(nv.get(('espcfg', 'ap_pass')))
        if getattr(self, 'has_auth', False):
            st = m.L.auth_state_now()
            ap_on = not home and (st == AUTH_NEVER or (st == AUTH_SET_UP and (ap or nv.get(('espcfg', 'ap_none')) == 'yes')))
            sta = home and st == AUTH_SET_UP
        else:
            ap_on, sta = not home and ap, home
        m.set('ap_on', ap_on)
        m.set('sta_up', sta)

    # ---- resets
    def module_reset(self):
        """A reset of the module: its power cut, a wake-up from sleep, a restart. On trial — the previous firmware starts."""
        with self.lock:
            if self.pending:
                self.run, self.prev, self.pending = self.prev, None, False
                for k, v in self.run.pop('saved').items():
                    setattr(self, k, v)
            self.down_until = self.t + self.boot_s
            self.boot_t = self.t
            self._new_model()


def make(version, sources, nv=None, **kw):
    """As fake_loader.make_module: length and CRC-32 of the running firmware from a synthetic image of that version."""
    old = FM.make_image(version, seed=77)
    fm = RealModule(version, sources, nv=nv, **kw)
    fm.run.update(len=len(old), crc=FL.crc32(old))
    fm._new_model()
    fm.starts = fm.starts[-1:]
    fm.old_image = old
    return fm
