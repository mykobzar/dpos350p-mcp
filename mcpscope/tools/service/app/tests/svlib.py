"""Builds src/ of the app "Service" (hardware modules) with the core files of the pinned commit against the PC models host/emu.c."""
import ctypes as C
import fcntl
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(os.path.dirname(HERE), 'src')
ROOT = os.path.abspath(os.path.join(HERE, *['..'] * 5))
sys.path[:0] = [HERE, ROOT]
import layout  # noqa: E402
C1 = 'mcpscope/tools/c1/app/'
DUMP = os.environ.get('DPOS_NOR_DUMP', '')             # own flash backup of 2 MB; without it these tests are skipped
DISK = os.environ.get('DPOS_DISK_IMAGE', '')           # own image of the internal disk (l0_backup.py)

CK = dict(FIRMWARE=0, CAL=1, DISK=2, MEMORY=3, FPGA=4, WIFI=5)
OK, FAIL, ABSENT = 2, 3, 4


class NorInfo(C.Structure):
    _fields_ = [('jedec', C.c_uint8 * 3), ('sfdp', C.c_uint32), ('jbytes', C.c_uint32), ('wrap', C.c_uint32),
                ('bytes', C.c_uint32), ('undetermined', C.c_uint8), ('incomplete', C.c_uint8), ('silent', C.c_uint8)]


class Part(C.Structure):
    _fields_ = [('p', C.c_char_p), ('n', C.c_uint32)]


class CkResult(C.Structure):
    _fields_ = [('res', C.c_uint8), ('why', C.c_char * 80)]


class CkFw(C.Structure):
    _fields_ = [('found', C.c_uint32), ('start', C.c_uint32), ('end', C.c_uint32), ('sum', C.c_uint32 * 9)]


class CalMeta(C.Structure):
    _fields_ = [('sid', C.c_uint32 * 4), ('jedec', C.c_uint8 * 3), ('fw', C.c_uint32 * 9)]


def build(d, src=SRC):
    """-> path of the library"""
    d = str(d)
    b = os.path.join(d, 'b')
    os.makedirs(b)
    for sub in ('core', 'ff', 'tests/caldisk'):
        shutil.copytree(os.path.join(ROOT, C1, sub), os.path.join(d, sub))
    for sub, names in (('core', 'sdmmc.c sdmmc.h memmap.c memmap.h mem.c ffconf.h spi_esp.h bootinfo.h bootinfo_abi.h fpga_bus.h '
                                'rxcal.h fpga_cmds.h proto.h'), ('ff', 'ff.c ff.h diskio.h ffunicode.c'), ('tests/caldisk', 'sdemu.c')):
        for f in names.split():
            shutil.copy(os.path.join(d, sub, f), b)
    # spi_esp.c: only the register accesses are redirected to the model
    t = open(os.path.join(d, 'core', 'spi_esp.c')).read()
    t, n = re.subn(r'REG32\((SPI_\w+|CCU_\w+|PIO_\w+)\) (\||&)= ([^;]+);', r'EW(\1, ER(\1) \2 (\3));', t)
    t, m = re.subn(r'REG32\((SPI_\w+|CCU_\w+|PIO_\w+)\) = ([^;]+);', r'EW(\1, (\2));', t)
    t = t.replace('REG32(', 'ER(')
    assert n >= 4 and m >= 20
    with open(os.path.join(b, 'spi_esp.c'), 'w') as o:
        o.write('#include "hw.h"\nu32 spiemu_rd(u32, u32, u32); void spiemu_wr(u32, u32, u32, u32);\n'
                '#define ER(a) spiemu_rd((a), 4, 2)\n#define EW(a, v) spiemu_wr((a), (v), 4, 2)\n' + t)
    so = os.path.join(d, 'sv.so')
    own = [os.path.join(src, f) for f in ('nor.c', 'calfile.c', 'sv_sd.c', 'bkdisk.c', 'checks.c')]
    # the symbols of app.ld at fixed addresses (absolute linker symbols do not survive in a shared library)
    syms = {'__load_start': 0x43800000, '__bss_end': 0x43840000, '__heap_start': 0x43840000, '__heap_end': 0x43FF0000}
    for f in ('mem.c', 'memmap.c'):
        t, n = re.subn(r'^extern char __.*$', '\n'.join('#define %s ((char *)%#xul)' % kv for kv in syms.items()),
                       open(os.path.join(b, f)).read(), flags=re.M)
        assert n == 1
        with open(os.path.join(b, f), 'w') as o:
            o.write(t)
    subprocess.run(['gcc', '-std=gnu11', '-O1', '-g', '-fPIC', '-shared', '-DSDMMC_HOST', '-DNOR_HOST', '-Wall', '-Wextra',
                    '-Werror', '-Wno-pointer-to-int-cast', '-Wno-int-to-pointer-cast', '-Wno-format-truncation',
                    '-I' + os.path.join(HERE, 'host'), '-I' + b, '-I' + src] + own +
                   [os.path.join(b, f) for f in ('spi_esp.c', 'memmap.c', 'mem.c', 'ff.c', 'ffunicode.c')] +
                   [os.path.join(HERE, 'host', 'emu.c')] +
                   ['-Wl,-Bsymbolic', '-o', so], check=True)
    return so


def once(tmp_path_factory, name, make):
    """make(empty folder), run by the first test process that needs it; the others wait and take its result (a path)."""
    base = tmp_path_factory.getbasetemp()
    if os.environ.get('PYTEST_XDIST_WORKER'):
        base = base.parent
    d = base / ('once_' + name)
    with open(base / ('once_%s.lock' % name), 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        done = base / ('once_%s.done' % name)
        if not done.exists():
            shutil.rmtree(d, ignore_errors=True)     # an attempt that failed in another process
            d.mkdir()
            done.write_text(str(make(d)))
        return done.read_text()


_mapped = False


def start(so, copy):
    """A fresh start of the app: a copy of the library has its own static data."""
    shutil.copy(so, copy)
    L = C.CDLL(str(copy))
    os.unlink(copy)
    for f in ('bk_why', 'bk_name', 'ck_wifi_version'):
        getattr(L, f).restype = C.c_char_p
    L.ck_result.restype = C.POINTER(CkResult)
    L.ck_firmware.restype = C.POINTER(CkFw)
    for f in ('t_img', 't_jdat', 'mem_alloc', 'ck_image'):
        getattr(L, f).restype = C.c_void_p
    for f in ('t_jlen', 't_jsec', 't_op', 't_sd_hz', 'sv_sd_hz', 'time_us', 'emu_cmd_log', 'sdmmc_sectors'):
        getattr(L, f).restype = C.c_uint32
    L.emu_fail_write.argtypes = [C.c_long]
    L.ck_init.argtypes = [C.c_void_p, C.c_uint32]
    global _mapped
    assert L.t_dram(0 if _mapped else 1, 0, 0) == 0, 'the address range of the device memory is taken, see layout.py: %s' % layout.taken()
    _mapped = True
    L.emu_reset(0, 1)
    img = L.mem_alloc(0x200000, 4096)
    assert 0x43840000 <= img < 0x43FF0000
    assert L.ck_init(img, 0x200000) == 0
    return L


IDLE_TCR = 0xC4                                 # stock firmware: mode 0, chip select by software, high


def spi(L, tcr=IDLE_TCR):
    L.t_spi(tcr)
    L.t_stuck(0)
    L.t_esp(0, 1)
    L.nor_bus_hold(0)


def flash(L, data, wrap=1, blank=0xFF, jedec=b'\xef\x40\x15', sfdp=b'', silent=0, busy=0):
    L._keep = data
    L.t_flash(data, len(data), wrap, blank, jedec, sfdp, len(sfdp), silent, busy)


def spi_stats(L):
    o = (C.c_uint32 * 11)()
    L.t_spi_stats(o)
    return dict(zip(('viol', 'contention', 'too_fast', 'low_nor', 'low_esp', 'high_nor', 'high_esp', 'selects', 'f10', 'f5', 'f11'), o))


def spi_regs(L):
    o = (C.c_uint32 * 6)()
    L.t_spi_regs(o)
    return list(o)


def opcodes(L):
    return {i for i in range(256) if L.t_op(i)}


def run_check(L, name, during=None):
    """-> (result, text, steps, longest step in model time, us)"""
    d, t = C.c_uint32(), C.c_uint32()
    i = CK[name]
    assert L.ck_start(i) == 0
    n = longest = 0
    more = 1
    while more:
        t0 = L.time_us()
        more = L.ck_step(C.byref(d), C.byref(t))
        longest = max(longest, (L.time_us() - t0) & 0xffffffff)
        n += 1
        assert n < 2000000 and d.value <= t.value
        if during:
            during(n)
        L.t_time(1000)
    r = L.ck_result(i).contents
    return r.res, r.why.decode(), n, longest
