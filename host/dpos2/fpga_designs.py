"""Known FPGA designs — the same table as in the core (`fw/core/fpga_designs.h`, one line per design; the test
`host/tests/test_t064_designs.py` compares them), plus the design file on the PC and its checksum. A new design = one line here and one in the core.

  family   8 — scope8, 9 — scope9;
  sig_ver  version of the 0x6C signature (byte 2) that the core requires at FPGA_ARM; 0 — not checked (earlier designs);
  sig      the design always answers with a signature (the core does not admit it without one);
  phase57  reg. 0x57: bit 7 — the common lane clock start has happened, bits 3:0 — number of starts since load (T-061);
  file     file in the repository (patch/build/fpga/), on the device — /fpga/<USERCODE %08X>.bin;
  sha256, crc32, size — file check before installation and before loading by the ESP key (the ESP checks only CRC32);
  app      core app with the descriptor of this design (/apps/NAME; the launcher loads the design by the descriptor), None — none.

Paths on the device: design `/fpga/0000XXXX.bin`, calibration `/cal/<SID>_0000XXXX.cal` — by design number; calibration of one design
is not applied to another (the core checks the USERCODE in the file header).
"""
import hashlib
import os
import zlib

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
FPGA_DIR = os.path.join(ROOT, 'patch', 'build', 'fpga')

_S8 = dict(family=8, sig_ver=0, sig=False, phase57=False)
_S9 = dict(family=9, sig_ver=0, sig=False, phase57=False)

DESIGNS = {
    0xC2D6: dict(_S8, file='scope8_gowin.bin', app=None),
    0xC2D7: dict(_S8, file='scope8_c2d7.bin', app=None),
    0xC2D8: dict(_S8, file='scope8_c2d8.bin', app=None),
    0xC2D9: dict(_S8, file='scope8_c2d9.bin', app=None),
    0xC2DA: dict(_S8, file='scope8_c2da.bin', app='BARE.BIN', size=444426, crc32=2132780540,
                 sha256='591f9bca774153ba6535e2a99d5395be4178686a9c6c06e5e67d13d045996774'),
    0xC2DB: dict(family=8, sig_ver=4, sig=True, phase57=True, file='scope8_c2db.bin', app='BAREDB.BIN', size=444426,
                 crc32=129490819, sha256='160edd6e697a58b819cbad584c96ef7f52397b276fca39ffcb36beab766f21ae'),
    0xC300: dict(_S9, file=None, app=None),
    0xC310: dict(_S9, file=None, app=None),
    0xC320: dict(_S9, file=None, app=None),
}


class DesignError(Exception):
    pass


def norm(uc):
    """'C2DB', '0xC2DB', 0xC2DB, 0x0000C2DB, 0xdbc20000 (JTAG bytes) → 0xC2DB. Other 32-bit values — DesignError."""
    if isinstance(uc, str):
        s = uc.strip()
        uc = int(s, 16) if not s.lower().startswith('0x') else int(s, 0)
    uc = int(uc)
    if uc & 0xFFFF0000 and not uc & 0xFFFF:
        uc = (uc >> 24) | ((uc >> 8) & 0xFF00)
    if not 0 < uc <= 0xFFFF:
        raise DesignError('USERCODE %#x: neither a 16-bit design number nor a JTAG byte record' % uc)
    return uc


def find(uc):
    """→ table record (with key 'usercode') or DesignError: unknown design."""
    u = norm(uc)
    if u not in DESIGNS:
        raise DesignError('design %04X is not in the table of known designs (fw/core/fpga_designs.h, host/dpos2/fpga_designs.py)' % u)
    return dict(DESIGNS[u], usercode=u)


def device_path(uc):
    return '/fpga/%08X.bin' % norm(uc)


def cal_name(sid, uc):
    return '%s_%08X.cal' % (sid.upper(), norm(uc))


def file_path(uc):
    d = find(uc)
    if not d.get('file'):
        raise DesignError('design %04X has no file in patch/build/fpga' % d['usercode'])
    return os.path.join(FPGA_DIR, d['file'])


def check_file(data, uc):
    """Design file contents against the table → list of mismatches (empty — the right file). A design without a checksum
    in the table is not verified at all, and the result says so."""
    d = find(uc)
    out = []
    if d.get('sha256') is None:
        return ['design %04X has no sha256 in the table: file not verified' % d['usercode']]
    if hashlib.sha256(data).hexdigest() != d['sha256']:
        out.append('file sha256 does not match the table for %04X' % d['usercode'])
    if d.get('crc32') is not None and zlib.crc32(data) != d['crc32']:
        out.append('crc32 %d ≠ %d' % (zlib.crc32(data), d['crc32']))
    if d.get('size') is not None and len(data) != d['size']:
        out.append('size %d ≠ %d' % (len(data), d['size']))
    return out


def by_file(data):
    """Which known design is in these bytes (by sha256) → number or None."""
    h = hashlib.sha256(data).hexdigest()
    for u, d in DESIGNS.items():
        if d.get('sha256') == h:
            return u
    return None


def running(caps):
    """The core's design per GET_CAPS (T-064: fpga.running — signature read now; 0x57 — phase) → dict or None.
    dict: usercode, state ('known' …), signature (hex), phase (None or dict reg57/started/starts)."""
    f = (caps or {}).get('fpga') or {}
    r = f.get('running')
    if not isinstance(r, dict):
        return None
    out = dict(state=r.get('state'), signature=r.get('signature'), phase=r.get('phase'), sig_ver=r.get('sig_ver'))
    try:
        out['usercode'] = int(str(r.get('usercode')), 16) if r.get('usercode') else None
    except ValueError:
        out['usercode'] = None
    return out


def phase_started(phase):
    """Reg. 0x57: bit 7 = 1 (common lane clock start has happened) — True; otherwise False; None — no register (wrong design, bus busy).
    Right after load we expect 0x81 (one start); every frequency change that restarted the synthesizer adds +1."""
    if not phase:
        return None
    return bool(int(str(phase.get('reg57')), 16) & 0x80)
