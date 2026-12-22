"""Stock-patch variants "factory + MCP10" and "factory + LCR meter": folders
built by mcpscope/tools/stockpatch/mkfolders.sh, stage 0 patch/loader/loader_pre.c, app blocks built with
-DSIGS_SP2 -DFILES_READONLY. Loader 2.5.0 is unchanged; these tests run its real code (l3a model, built routine of
mcpscope/ref/l60) on the new folders.

  F1  both folders whole; base + rows = mkpatch(factory, loader_pre.bin) EXE byte for byte; block = the app file at 0x43100000
  F2  loader 2.5.0 C code: start without an ESP module stages that EXE and the block, move list EXE + block
  E2b the built restart routine moves the EXE and the block (unicorn)
  E7  factory main loop with the variant EXE (callees stubbed): the app init is entered once, at pass 60, with the payload copied
      to 0x43800000; poll every later pass; touch / damaged block / wrong header / init returning 0 -> no app
  E8  the real app init (MCP10 and LCR) after the copy, stock calls stubbed: the signature check passes (init returns poll), no
      PIO, CCU or SPI0 register written, no call to f_write / f_unlink / f_mkdir / NOR routines
  W   disk writes unreachable: in the preprocessed sources every f_open is read-only and f_write / f_unlink / f_mkdir are never
      called; FILE_WRITE / RENAME / DELETE / MKDIR answer "read-only" (E9, the app's own protocol dispatcher on unicorn)
"""
import os
import struct
import subprocess
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(ROOT, 'mcpscope', 'tools', 'stockpatch'))
import apply as P  # noqa: E402

BASE_ISO = os.path.join(ROOT, 'patch', 'build', 'DPOS350P-MCP-loader-v2-UNTESTED.iso')
STOCK_ISO = os.path.join(ROOT, 'dpos350p', 'fw', 'DPOS350P-FNIRSI-2025619.iso')
OUT = {}                                                        # filled by the fixture below
NAMES = ('MCP10', 'LCR')
APP_FILE, APP_LOAD = 0x43100000, 0x43800000
TC = os.path.expanduser('~/opt/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-')
F_WRITE, F_UNLINK, F_MKDIR, SPI_FLASH_READ = 0x4005A1D4, 0x4005AD8C, 0x4005AED4, 0x40043620
NOR_LO, NOR_HI = 0x400434F4, 0x40044810
STOCK_HI = 0x40095800


def need(p):
    if not os.path.exists(p):
        pytest.skip('missing ' + p)
    return open(p, 'rb').read()


@pytest.fixture(scope='session', autouse=True)
def built(tmp_path_factory):
    """Both folders, built here by mkfolders.sh from your own .iso files; skipped without them or the toolchain."""
    need(STOCK_ISO)
    need(BASE_ISO)
    if not os.path.exists(TC + 'gcc'):
        pytest.skip('no toolchain')
    out = str(tmp_path_factory.mktemp('sp2out'))
    r = subprocess.run(['sh', os.path.join(ROOT, 'mcpscope', 'tools', 'stockpatch', 'mkfolders.sh'), out],
                       env=dict(os.environ, PY=sys.executable), capture_output=True, text=True)
    assert r.returncode == 0, r.stdout + r.stderr
    OUT['dir'] = out


def folder(nm):
    d = os.path.join(OUT['dir'], nm)
    return {f: open(os.path.join(d, f), 'rb').read() for f in os.listdir(d)}


@pytest.fixture(scope='module')
def target_exe(built):
    """EXE of mkpatch(factory .iso, loader_pre.bin): the variant image mkfolders.sh built the folders against."""
    return P.iso_exe(open(os.path.join(OUT['dir'], 'work', 'target_sp2.iso'), 'rb').read())


@pytest.fixture(scope='module')
def base_exe():
    return P.iso_exe(need(BASE_ISO))


# ---------------------------------------------------------------- F1
@pytest.mark.parametrize('nm', NAMES)
def test_f1_folder_round_trip(nm, base_exe, target_exe):
    f = folder(nm)
    sc = P.scan(f)
    exe, blk = P.apply_rows(sc, base_exe)
    assert exe == target_exe
    assert [d for d, _ in sc['blobs']] == [APP_FILE]
    app = sc['blobs'][0][1]
    h = struct.unpack_from('<8I', app)
    assert h[0] == 0x50434D44 and h[1] == 2 and h[2] == APP_LOAD and h[3] == len(app) - 64 and h[4] == 0
    assert sum(struct.unpack('<%dI' % (h[3] // 4), app[64:])) & 0xFFFFFFFF == h[5]
    rows = sc['patch']['rows']                                          # only the cave changes: the base already has the hook
    assert all(0x40093F00 <= a and a + len(o) <= 0x40094E00 and not ib for a, o, n, ib in rows)
    inf = sc['inf']['kv']
    assert inf['name'] in ('Factory + MCP10', 'Factory + LCR meter') and inf['version'] not in inf['name']


def test_f1_both_variants_share_stage0(base_exe):
    assert folder('MCP10')['PATCH.DAT'] == folder('LCR')['PATCH.DAT']


# ---------------------------------------------------------------- F2 (loader 2.5.0 C code, l3a model, no ESP module)
@pytest.mark.parametrize('nm', NAMES)
def test_f2_loader_start_stages_exe_and_block(nm, target_exe):
    import test_stockpatch as T
    import appsmodel as A
    disk = A.AppsDisk()
    disk.new(65536)
    disk.mkfs()
    assert disk.mount() == 0
    disk.mkdir('/apps')
    disk.reset()
    disk.set_batt(7)
    disk.set_now(1000)
    disk.esp(A.E_SILENT)
    T.load_nor(disk, need(BASE_ISO))
    f = folder(nm)
    T.install(disk, f, nm)
    g = disk.get(nm)
    assert g['state'] == A.AS_OK and g['flags'] & T.AF_STOCK_PATCH, g
    disk.launch(nm)
    assert T.restarted(disk)[0] == 1, disk.msg()
    assert disk.ram(P.STAGE_BASE, P.EXE_LEN) == target_exe
    app = P.scan(f)['blobs'][0][1]
    assert struct.unpack('<7I', disk.ram(P.RR_MOVES, 28)) == (2, P.STAGE_BASE, P.EXE_LOAD, P.EXE_LEN, P.STAGE_BLOBS,
                                                              APP_FILE, len(app))
    assert disk.ram(P.STAGE_BLOBS, len(app)) == app
    assert T.esp_frames(disk) == []


# ---------------------------------------------------------------- E2b (built restart routine)
def test_e2b_routine_moves_exe_and_block(base_exe, target_exe, tmp_path):
    E = pytest.importorskip('test_stockpatch_emu')
    from unicorn.arm_const import UC_ARM_REG_PC
    app = P.scan(folder('MCP10'))['blobs'][0][1]
    u = E.machine(base_exe, target_exe, str(tmp_path))
    u.mem_write(P.STAGE_BLOBS, app)
    u.mem_write(P.RR_MOVES, struct.pack('<7I', 2, P.STAGE_BASE, P.EXE_LOAD, len(target_exe), P.STAGE_BLOBS, APP_FILE, len(app)))
    u.emu_start(E.PRE_AT, P.EXE_LOAD, count=60_000_000)
    assert u.reg_read(UC_ARM_REG_PC) == P.EXE_LOAD
    assert bytes(u.mem_read(P.EXE_LOAD, len(target_exe))) == target_exe
    assert bytes(u.mem_read(APP_FILE, len(app))) == app


# ---------------------------------------------------------------- E7 (stage 0 loader_pre in the factory main loop)
POLL_STUB = 0x43FE0000


def main_loop(exe, app, passes=200, touch_at=None, init_ret=POLL_STUB):
    from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_CODE
    from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_LR, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_SP, UC_CPU_ARM_CORTEX_A7
    E = pytest.importorskip('test_stockpatch_emu')
    u = Uc(UC_ARCH_ARM, UC_MODE_ARM, UC_CPU_ARM_CORTEX_A7)
    u.mem_map(0x40000000, 0x04000000)
    u.mem_write(0x40000000, exe)
    u.mem_write(APP_FILE, app)
    u.mem_write(POLL_STUB, struct.pack('<I', 0xE12FFF1E))              # bx lr
    stubs = (E._callees() | {E.F_OPEN, E.F_READ, E.F_CLOSE, E.DCACHE, 0x40052098}) - {0x40093F00}
    log = {'pass': 0, 'init': [], 'poll': 0, 'opens': 0, 'dst': None}

    def code(uc, addr, size, _):
        if addr == E.HOOK:
            log['pass'] += 1
            if touch_at is not None:
                uc.mem_write(0x42E68BBC, b'\x01' if log['pass'] == touch_at else b'\x00')
            if log['pass'] > passes:
                uc.emu_stop()
        if addr in stubs:
            if addr == E.F_OPEN:
                log['opens'] += 1
            uc.reg_write(UC_ARM_REG_R0, 0)
            uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))
        if addr == APP_LOAD:                                               # the app's init: record, take the payload, return
            log['init'].append(log['pass'])
            log['dst'] = bytes(uc.mem_read(APP_LOAD, len(app) - 64))
            uc.reg_write(UC_ARM_REG_R0, init_ret)
            uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))
        if addr == POLL_STUB:
            log['poll'] += 1
    u.hook_add(UC_HOOK_CODE, code)
    u.reg_write(UC_ARM_REG_SP, 0x42FE8D28)
    u.reg_write(UC_ARM_REG_LR, 0x40000000)
    u.reg_write(UC_ARM_REG_R1, 0)
    u.emu_start(E.MAIN, 0x40000000, count=20_000_000)
    return log


@pytest.mark.parametrize('nm', NAMES)
def test_e7_app_started_once_at_pass_60(nm, target_exe):
    app = P.scan(folder(nm))['blobs'][0][1]
    log = main_loop(target_exe, app)
    assert log['pass'] == 201 and log['init'] == [60] and log['opens'] == 0
    assert log['dst'] == app[64:]                                          # copied whole to the load address
    assert log['poll'] == 140                                              # passes 61..200


def test_e7_no_app_on_touch_damage_or_wrong_header(target_exe):
    app = P.scan(folder('MCP10'))['blobs'][0][1]
    assert main_loop(target_exe, app, touch_at=10)['init'] == []           # finger on the screen while starting: factory only
    bad = bytearray(app)
    bad[64 + 1000] ^= 1                                                    # one payload bit: word sum differs
    assert main_loop(target_exe, bytes(bad))['init'] == []
    for off, val in ((0, 0), (4, 1), (8, 0x43100000), (12, 0), (12, 0x100000), (16, len(app))):   # magic, version, load, size, entry
        h = bytearray(app)
        struct.pack_into('<I', h, off, val)
        assert main_loop(target_exe, bytes(h), passes=70)['init'] == [], off
    log = main_loop(target_exe, app, init_ret=0)                           # init refuses (e.g. signatures): no poll calls
    assert log['init'] == [60] and log['poll'] == 0


# ---------------------------------------------------------------- E8 (real app init after the copy)
@pytest.mark.parametrize('nm', NAMES)
def test_e8_real_init_accepts_variant_image(nm, target_exe):
    from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_CODE, UC_HOOK_MEM_WRITE
    from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_LR, UC_ARM_REG_R0, UC_ARM_REG_SP, UC_CPU_ARM_CORTEX_A7
    app = P.scan(folder(nm))['blobs'][0][1]
    u = Uc(UC_ARCH_ARM, UC_MODE_ARM, UC_CPU_ARM_CORTEX_A7)
    u.mem_map(0x40000000, 0x04000000)
    u.mem_map(0x01C00000, 0x00100000)                                      # peripherals as plain memory, writes logged
    u.mem_write(0x40000000, target_exe)
    u.mem_write(APP_LOAD, app[64:])
    calls, regw, dirs = [], [], []

    def code(uc, addr, size, _):
        if 0x40000000 <= addr < STOCK_HI:                                  # every stock call: return 0
            calls.append(addr)
            if addr == 0x4005AA2C:                                         # f_opendir(dir, path)
                from unicorn.arm_const import UC_ARM_REG_R1
                dirs.append(bytes(uc.mem_read(uc.reg_read(UC_ARM_REG_R1), 32)).split(b'\0')[0])
            uc.reg_write(UC_ARM_REG_R0, 0)
            uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))

    def w(uc, access, addr, size, value, _):
        regw.append(addr)
    u.hook_add(UC_HOOK_CODE, code, begin=0x40000000, end=STOCK_HI)
    u.hook_add(UC_HOOK_MEM_WRITE, w, begin=0x01C00000, end=0x01CFFFFF)
    u.reg_write(UC_ARM_REG_SP, 0x42FE8000)
    u.reg_write(UC_ARM_REG_LR, 0x43FE0000)
    u.emu_start(APP_LOAD, 0x43FE0000, count=50_000_000)
    assert u.reg_read(UC_ARM_REG_PC) == 0x43FE0000
    assert APP_LOAD < u.reg_read(UC_ARM_REG_R0) < APP_LOAD + len(app)      # init returned its poll: signatures matched
    assert not [a for a in calls if a in (F_WRITE, F_UNLINK, F_MKDIR) or (NOR_LO <= a < NOR_HI and a != SPI_FLASH_READ)]
    assert not [a for a in regw if 0x01C20000 <= a < 0x01C20C00 or 0x01C68000 <= a < 0x01C69000], [hex(a) for a in regw]
    assert dirs == ([b'/apps/MCP10'] if nm == 'MCP10' else [])           # chip descriptions: from the variant's own folder


def _init_ret(exe, app):
    from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_CODE
    from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_LR, UC_ARM_REG_R0, UC_ARM_REG_SP, UC_CPU_ARM_CORTEX_A7
    u = Uc(UC_ARCH_ARM, UC_MODE_ARM, UC_CPU_ARM_CORTEX_A7)
    u.mem_map(0x40000000, 0x04000000)
    u.mem_map(0x01C00000, 0x00100000)
    u.mem_write(0x40000000, exe)
    u.mem_write(APP_LOAD, app[64:])

    def code(uc, addr, size, _):
        uc.reg_write(UC_ARM_REG_R0, 0)
        uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))
    u.hook_add(UC_HOOK_CODE, code, begin=0x40000000, end=STOCK_HI)
    u.reg_write(UC_ARM_REG_SP, 0x42FE8000)
    u.reg_write(UC_ARM_REG_LR, 0x43FE0000)
    u.emu_start(APP_LOAD, 0x43FE0000, count=50_000_000)
    return u.reg_read(UC_ARM_REG_R0)


@pytest.mark.parametrize('nm', NAMES)
def test_e8_signature_check_can_refuse(nm, base_exe, target_exe):
    """Control for E8: in the installed base (loader.c in the cave) and with one changed word of loader_pre the init refuses."""
    app = P.scan(folder(nm))['blobs'][0][1]
    assert _init_ret(base_exe, app) == 0
    exe = bytearray(target_exe)
    exe[0x93F04] ^= 1
    assert _init_ret(bytes(exe), app) == 0


# ---------------------------------------------------------------- W (disk writes unreachable)
@pytest.mark.parametrize('flags', ['-DTX_DPB -DCHIPS_DIR="/apps/MCP10"', '-DTX_DPB -DAPP_LCR'])
def test_w_sources_have_no_write_path(flags):
    """Preprocessed sources of the variant builds: f_write, f_unlink, f_mkdir never called; every f_open has mode 0x01 (read)."""
    if not os.path.exists(TC + 'gcc'):
        pytest.skip('no toolchain')
    import re
    src = subprocess.run([TC + 'gcc', '-E', '-P'] + flags.split() + ['-DSIGS_SP2', '-DFILES_READONLY', 'mcp10.c'],
                         cwd=os.path.join(OUT['dir'], 'work', 'src', 'patch', 'plugin'), capture_output=True, text=True, check=True).stdout
    def args(i):                                                       # text of the argument list starting at src[i] == '('
        depth = 0
        for j in range(i, len(src)):
            depth += {'(': 1, ')': -1}.get(src[j], 0)
            if depth == 0:
                return src[i + 1:j]
        raise AssertionError
    for a in (F_WRITE, F_UNLINK, F_MKDIR):
        assert '0x%xu' % a in src                                          # the sigs table still names it (read only) ...
        assert not re.search(r'0x%xu\)\(' % a, src), hex(a)                # ... but nothing calls through the address
    opens = [args(m.end() - 1) for m in re.finditer(r'0x40059b8cu\)\(', src)]
    assert len(opens) >= 2 and all(o.rsplit(',', 1)[1].strip() == '0x01' for o in opens), opens
    assert '"the disk is read-only in this variant' in src


@pytest.mark.parametrize('nm', NAMES)
def test_w_file_write_commands_refused(nm, target_exe):
    """E9: the app's own dispatcher proto_cmd (symbol from work/NAME.syms of mkfolders.sh) answers FILE_WRITE 0x0502,
    FILE_DELETE 0x0503, MKDIR 0x0504, FILE_RENAME 0x0506 with E_STATE "read-only" and makes no stock call."""
    from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_CODE
    from unicorn.arm_const import (UC_ARM_REG_PC, UC_ARM_REG_LR, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3,
                                   UC_ARM_REG_SP, UC_CPU_ARM_CORTEX_A7)
    syms = {}
    for ln in need(os.path.join(OUT['dir'], 'work', nm + '.syms')).decode().splitlines():
        p = ln.split()
        if len(p) == 3:
            syms[p[2]] = int(p[0], 16)
    app = P.scan(folder(nm))['blobs'][0][1]
    req, res, out = 0x43F00000, 0x43F10000, 0x43F20000
    for cmd in (0x0502, 0x0503, 0x0504, 0x0506):
        u = Uc(UC_ARCH_ARM, UC_MODE_ARM, UC_CPU_ARM_CORTEX_A7)
        u.mem_map(0x40000000, 0x04000000)
        u.mem_write(0x40000000, target_exe)
        u.mem_write(APP_LOAD, app[64:])
        calls = []

        def code(uc, addr, size, _):
            calls.append(addr)
            uc.reg_write(UC_ARM_REG_R0, 0)
            uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))
        u.hook_add(UC_HOOK_CODE, code, begin=0x40000000, end=STOCK_HI)
        body = b'/apps/X/APP.INF\0/apps/X/Y\0' if cmd in (0x0503, 0x0504, 0x0506) else b'\0\0\0\0\x01/apps/X/APP.INF\0data'
        u.mem_write(req, body)
        u.mem_write(res, struct.pack('<IIHHI', out, 0, 0, 0, 0))
        u.reg_write(UC_ARM_REG_R0, cmd)
        u.reg_write(UC_ARM_REG_R1, req)
        u.reg_write(UC_ARM_REG_R2, len(body))
        u.reg_write(UC_ARM_REG_R3, res)
        u.reg_write(UC_ARM_REG_SP, 0x42FE8000)
        u.reg_write(UC_ARM_REG_LR, 0x43FE0000)
        u.emu_start(syms['proto_cmd'], 0x43FE0000, count=1_000_000)
        assert u.reg_read(UC_ARM_REG_R0) == 8, hex(cmd)                    # E_STATE
        text = struct.unpack('<I', bytes(u.mem_read(res + 12, 4)))[0]
        assert bytes(u.mem_read(text, 21)) == b'the disk is read-only', hex(cmd)
        assert not [a for a in calls if a != 0x40000000 and a < STOCK_HI and a not in (0,)], [hex(a) for a in calls]


# ---------------------------------------------------------------- generator
def test_chip_descriptions_in_the_mcp10_folder():
    """The MCP10 folder carries every patch/chips/*.chip flat (the loader admits no CHIPS/ subfolder in /apps/<NAME>/: only FPGA/,
    CAL/, TMP/, ldr_files.c path_ok), each with a sum. line, so installing the folder installs them; LCR has none."""
    f = folder('MCP10')
    inf = P.scan(f)['inf']
    d = os.path.join(ROOT, 'patch', 'chips')
    src = {x: open(os.path.join(d, x), 'rb').read() for x in os.listdir(d) if x.endswith('.chip')}
    assert {k: v for k, v in f.items() if k.endswith('.chip')} == src and len(src) == 27
    for k, v in src.items():
        assert inf['sums'][k] == (len(v), P.crc32(v)), k
    assert set(f) - set(src) == {'APP.INF', 'PATCH.DAT', 'BLOB0.DAT', 'ICON.565'}
    assert len(f['APP.INF']) <= 2048                                       # APP_INF_MAX of the loader
    assert not [k for k in folder('LCR') if k.endswith('.chip')]
