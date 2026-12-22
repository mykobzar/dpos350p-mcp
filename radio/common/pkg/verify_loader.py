#!/usr/bin/env python3
"""RADIO: check of the folder common/pkg/RADIO on the base loader model (PC only, the base is only read):
  - the real src/ldr_apps.c and ldr_files.c on a disk model (mcpscope/loader/host/l3a/appsmodel.py, as tests/test_apps.py);
  - installation with loader commands per the loader spec (host/appmodel.install), next to it — the C1TEST folder (its files are compared before/after);
  - state "intact", APP.INF parsing by the loader code, launch: FPGA design — design_default RADIO, file
    FPGA/0000F603.FPG, build number 0xF603 in the info block (0000F602.FPG, 0000F601.FPG — kinds RADIO_F602, RADIO_F601, not the default), FPGA design bytes in memory = s.bin, jump to the APP.BIN entry point;
  - launch does not write to the disk; deletion of RADIO with an on-screen question (APP_DELETE, "confirm") — C1TEST untouched.
The model is built in ~/dpos-data/scratch (LDR_BUILD), no bytecode is written (-B).
    PYTHONDONTWRITEBYTECODE=1 .venv/bin/python -B verify_loader.py"""
import os, struct, sys, zlib

os.environ.setdefault('LDR_BUILD', os.path.join(os.path.expanduser(os.environ.get('DPOS_DATA', '~/dpos-data')), 'scratch/fnirsi-fm/ldr-build-radio'))
LDR = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../../mcpscope/loader'))
sys.path.insert(0, os.path.join(LDR, 'host', 'l3a'))
sys.path.insert(0, os.path.join(LDR, 'host'))
import appsmodel as A  # noqa: E402
import appmodel as AM  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
PKG = os.path.join(HERE, 'RADIO')
fails = []


def check(c, t):
    print(('ok    ' if c else 'FAIL  ') + t)
    if not c:
        fails.append(t)


def files_of(root):
    out = {}
    for dp, _, fn in os.walk(root):
        for f in fn:
            out[os.path.relpath(os.path.join(dp, f), root).replace(os.sep, '/')] = open(os.path.join(dp, f), 'rb').read()
    return out


radio = files_of(PKG)
# C1TEST — a folder of the same kind (own firmware, BASE-like FPGA design, icon) — check that RADIO does not touch it
c1fw = A.make_fw(8192, load=0x43800000, entry=0x40, name='C1TEST')
c1d = A.make_design(0x0000F104, 4096)
c1 = {'APP.BIN': c1fw, 'FPGA/0000F104.FPG': c1d,
      'APP.INF': ('format=1\nname=mcpscope C1 test app\ntext=C1 test\nversion=0.2.0\nfirmware=APP.BIN\ndesign.BASE=FPGA/0000F104.FPG\n'
                  'design_default=BASE\ncal=optional\ntmp=0\n' + A.sumline('APP.BIN', c1fw) + A.sumline('FPGA/0000F104.FPG', c1d)).encode()}

d = A.AppsDisk()
d.new(65536)
d.mkfs()
assert d.mount() == 0
d.mkdir('/apps')
d.reset()
d.set_batt(7)
d.set_now(1000)
check(AM.install(d, 'C1TEST', c1) is None, 'install C1TEST with loader commands')
check(AM.install(d, 'RADIO', radio) is None, 'install RADIO with loader commands: %d files' % len(radio))
r, why, nd = d.parse(radio['APP.INF'])
check(r == 0 and nd == 3, 'APP.INF is parsed by the loader code (ldr_apps.c): designs %d %s' % (nd, why))
g = d.get('RADIO')
check(g is not None and g['state'] == A.AS_OK and g['flags'] & A.AF_ICON and g['n_designs'] == 3 and g['ds'] == [A.DS_OK, A.DS_OK, A.DS_OK],
      'APP_LIST: RADIO "intact", icon present, FPGA design in place: %r' % g)
d.design(kind=A.AK_STOCK)                                  # the stock FPGA design is in the chip (after power-on)
log0 = None
d.launch('RADIO')
fw = radio['APP.BIN']
entry = struct.unpack_from('<I', fw, 16)[0]
check(d.jumped() == 0x43800000 + entry, 'launch: jump to the entry point 0x%08X (%s)' % (0x43800000 + entry, d.msg()))
bi = d.ram(A.LBI_ADDR, 512)
kind = bi[288:304].rstrip(b'\0').decode()
build = struct.unpack_from('<I', bi, 116)[0]
check(kind == 'RADIO' and build == 0xF603, 'info block: FPGA design "%s", build number 0x%04X (design_default → FPGA/0000F603.FPG)' % (kind, build))
des = radio['FPGA/0000F603.FPG']
check(struct.unpack_from('<2I', bi, 128) == (len(des), zlib.crc32(des) & 0xffffffff), 'info block: FPGA design length and CRC = s.bin')
check(d.ram(0x43200000, len(des)) == des, 'FPGA design bytes handed to the ESP module (memory 0x43200000) = s.bin F603 (sha edd6b91d…)')
check(d.ram(0x43800000, len(fw) - 64) == fw[64:], 'firmware in memory at 0x43800000 = APP.BIN without header')
check(struct.unpack_from('<I', bi, 316)[0] in (4,), 'no calibration — launch "without calibration" (cal=optional, launch step 5): %u'
      % struct.unpack_from('<I', bi, 316)[0])
lg = d.log()
check('L+' not in lg, 'for the stock FPGA design the power-off lock is not written: log %s' % ' '.join(lg))
g2 = d.get('C1TEST')
check(g2 is not None and g2['state'] == A.AS_OK, 'C1TEST after installing and launching RADIO — intact')
for p, data in c1.items():
    rr, got, size = AM.M.LdrDisk.get(d, '/apps/C1TEST/' + p)
    check(rr == 0 and got[:size] == data, 'C1TEST/%s — byte-identical to before' % p)
# rollback: deletion of RADIO via the loader on-screen question (APP_DELETE, hold DELETE 2 s)
d.reset()
st, text = AM.app_delete(d, '/apps/RADIO', answer='confirm')
check(st == 0, 'rollback: APP_DELETE /apps/RADIO with on-screen confirmation — %d %s' % (st, text))
g3 = d.get('C1TEST')
check(d.get('RADIO') is None and g3 is not None and g3['state'] == A.AS_OK, 'after deletion: RADIO absent, C1TEST intact')
# update over the previous installation (folder R4-l: APP.INF with one FPGA design F601) — via the same loader path; launch takes 0xF603
d2 = A.AppsDisk()
d2.new(65536)
d2.mkfs()
assert d2.mount() == 0
d2.mkdir('/apps')
d2.reset()
d2.set_batt(7)
d2.set_now(1000)
f601 = radio['FPGA/0000F601.FPG']
old = {'APP.BIN': radio['APP.BIN'], 'ICON.565': radio['ICON.565'], 'FPGA/0000F601.FPG': f601,
       'APP.INF': ('format=1\nname=RADIO\ntext=FM receiver (RADIO FPGA design F601)\nversion=0.1.0\nfirmware=APP.BIN\nicon=ICON.565\n'
                   'design.RADIO=FPGA/0000F601.FPG\ndesign_default=RADIO\ncal=optional\ntmp=0\n' + A.sumline('APP.BIN', radio['APP.BIN']) +
                   A.sumline('ICON.565', radio['ICON.565']) + A.sumline('FPGA/0000F601.FPG', f601)).encode()}
check(AM.install(d2, 'RADIO', old) is None, 'update: previous folder (one FPGA design F601) installed')
check(AM.install(d2, 'RADIO', radio) is None, 'update: new folder over the previous one')
g4 = d2.get('RADIO')
check(g4 is not None and g4['state'] == A.AS_OK and g4['n_designs'] == 3, 'update: RADIO "intact", designs 3: %r' % g4)
d2.design(kind=A.AK_STOCK)
d2.launch('RADIO')
bi2 = d2.ram(A.LBI_ADDR, 512)
check(struct.unpack_from('<I', bi2, 116)[0] == 0xF603, 'update: launch takes 0xF603 (build number 0x%04X)' % struct.unpack_from('<I', bi2, 116)[0])
print('TOTAL: %s' % ('OK' if not fails else 'ERRORS: %d' % len(fails)))
sys.exit(1 if fails else 0)
