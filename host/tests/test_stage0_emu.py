"""Stage 0 (the loader in the patched .iso) in the Unicorn emulator + checks of the .iso the way the updater and BT0 do them.

Mandatory test before flashing. tools/make_stage0_iso.py runs it on the file it has just made. Run by hand, it checks
patch/build/DPOS350P-MCP-loader-v2.iso against dpos350p/fw/DPOS350P-FNIRSI-2025619.iso, patch/build/loader.bin and
patch/build/DPOSMCP-dummy-UNTESTED.BIN. Other files are named by the environment variables DPOS_STAGE0_ISO (read by
tools/plugin_emu.py), DPOS_STAGE0_STOCK, DPOS_STAGE0_LOADER and DPOS_STAGE0_DUMMY.

A Python without the `unicorn` package makes this file fail at import. It must never be skipped: a skipped run looks
like a passed one."""
import os
import struct
import sys

import pytest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import unicorn  # noqa: E402,F401  (a plain import on purpose: no unicorn is an error, not a skip)
import mkplugin  # noqa: E402
from plugin_emu import FIL_BUF, LOADER, PATCHED_ISO, Stage0Emu  # noqa: E402

STOCK_ISO = os.environ.get('DPOS_STAGE0_STOCK') or os.path.join(ROOT, 'dpos350p', 'fw', 'DPOS350P-FNIRSI-2025619.iso')
DUMMY = os.environ.get('DPOS_STAGE0_DUMMY') or os.path.join(ROOT, 'patch', 'build', 'DPOSMCP-dummy-UNTESTED.BIN')
LOADER_BIN = os.environ.get('DPOS_STAGE0_LOADER') or os.path.join(ROOT, 'patch', 'build', 'loader.bin')
PATH = '/DPOSMCP.BIN'
BACK, STRIDE = 0x41bfbf68, 0x7fc
CAVE = (0x40093f00, 0x40094ee0)
PLUGIN = (0x43100000, 0x43200000)


def strip_px(e):
    return struct.unpack('<H', e.read(BACK + 45 * STRIDE + 16, 2))[0]


def run(e, n, touch_at=()):
    for i in range(1, n + 1):
        e.frame(touch_event=1 if i in touch_at else 0)


@pytest.fixture(scope='module')
def dummy():
    return open(DUMMY, 'rb').read()


# ---------------- the .iso itself: what the updater and BT0 check (boot chain) ----------------
def updater_accepts(iso):
    """The updater's FUN_4001c54c, rewritten from the decompilation: size ≥ 1000, "DPOS350P" at the start,
    9 sums (bytes + indexes by bits 7..0) over iso[0x1000:size-0x24] against 9 × u32 BE in the tail."""
    if len(iso) < 1000 or not iso.startswith(b'DPOS350P'):
        return False
    body = iso[0x1000:len(iso) - 0x24]
    sums = [sum(body) & 0xffffffff]
    for bit in range(7, -1, -1):
        sums.append(sum(i for i, b in enumerate(body) if b >> bit & 1) & 0xffffffff)
    return sums == list(struct.unpack('>9I', iso[-0x24:]))


def bt0_accepts(iso):
    """BT0 (~0x6190): at NOR 0xA8000 (= ISO 0x51000) magic eGON.EXE; length from +0x10."""
    h = iso[0x51000:0x51020]
    return h[4:12] == b'eGON.EXE' and struct.unpack_from('<I', h, 0x10)[0] == 0x95800


def test_iso_passes_updater_and_bt0():
    stock, patched = open(STOCK_ISO, 'rb').read(), open(PATCHED_ISO, 'rb').read()
    assert updater_accepts(stock) and bt0_accepts(stock)          # the model holds on stock
    assert updater_accepts(patched) and bt0_accepts(patched)
    bad = bytearray(patched)
    bad[0x60000] ^= 1
    assert not updater_accepts(bytes(bad))


def test_iso_differs_from_stock_only_in_cave_hook_footer():
    stock, patched = open(STOCK_ISO, 'rb').read(), open(PATCHED_ISO, 'rb').read()
    assert len(stock) == len(patched)
    exe = lambda va: va - 0x40000000 + 0x51020
    descr = {exe(0x4008c79c + 13), exe(0x4008c79c + 22), exe(0x4008c79c + 57), exe(0x40095414 + 4)}
    allowed = set(range(exe(CAVE[0]), exe(CAVE[1]))) | set(range(exe(0x4003477c), exe(0x4003477c) + 4)) | \
        set(range(len(stock) - 0x24, len(stock))) | descr
    diff = [i for i in range(len(stock)) if stock[i] != patched[i]]
    assert diff and set(diff) <= allowed
    loader = open(LOADER_BIN, 'rb').read()
    assert patched[exe(CAVE[0]):exe(CAVE[0]) + len(loader)] == loader
    assert struct.unpack_from('<I', patched, exe(0x4003477c))[0] == 0xeb017ddf


# ---------------- stage 0 behaviour ----------------
def test_no_plugin_is_stock():
    e = Stage0Emu()
    run(e, 200)
    assert [x[1] for x in e.calls('ui_dispatch')] == list(range(1, 201))   # every frame, exactly once
    assert e.calls('f_open') == [('f_open', PATH, 1, 4)]                    # one attempt, at frame 60
    assert not e.calls('f_read') and not e.calls('dcache_clean_all')
    assert all(CAVE[0] <= a < CAVE[1] for a, _ in e.writes)                 # writes only its own variables


def test_open_happens_on_frame_60():
    e = Stage0Emu()
    run(e, 59)
    assert not e.calls('f_open')
    run(e, 1)
    assert e.calls('f_open')


@pytest.mark.parametrize('frame', [1, 30, 59])
def test_touch_during_boot_skips_plugin(dummy, frame):
    e = Stage0Emu({PATH: dummy})
    run(e, 120, touch_at={frame})
    assert not e.calls('f_open') and len(e.calls('ui_dispatch')) == 120
    assert strip_px(e) != 0xffff


def test_release_event_does_not_skip(dummy):
    e = Stage0Emu({PATH: dummy})
    for i in range(1, 70):
        e.frame(touch_event=2 if i == 10 else 0)                           # 2 = release — not counted
    assert e.calls('f_open') and strip_px(e) == 0xffff


def test_valid_plugin_loads_and_polls(dummy):
    e = Stage0Emu({PATH: dummy})
    run(e, 60)
    seq = [x[0] for x in e.log if x[0] != 'ui_dispatch']
    assert seq == ['f_open', 'f_read', 'f_read', 'f_close', 'dcache_clean_all']
    assert e.read(0x43100000, len(dummy) - 32) == dummy[32:]
    run(e, 10)                                                              # poll every frame → counter 10
    bits = [struct.unpack('<H', e.read(BACK + 45 * STRIDE + 2 * (8 + (b + 1) * 12), 2))[0] for b in range(16)]
    assert int(''.join('1' if c == 0x07e0 else '0' for c in bits), 2) == 10
    assert len(e.calls('ui_dispatch')) == 70
    for a, _ in e.writes:                                                   # only the cave, the plugin, the strip
        assert CAVE[0] <= a < CAVE[1] or PLUGIN[0] <= a < PLUGIN[1] or \
            BACK + 45 * STRIDE <= a < BACK + 48 * STRIDE, hex(a)


def corrupt(data, field=None, value=None, flip=None, cut=None):
    d = bytearray(data)
    if field is not None:
        struct.pack_into('<I', d, 4 * field, value)
    if flip is not None:
        d[flip] ^= 0x80
    return bytes(d[:cut] if cut else d)


@pytest.mark.parametrize('kind', ['magic', 'load', 'size0', 'size_big', 'size_odd', 'entry', 'sum', 'payload',
                                  'truncated', 'header_only', 'empty'])
def test_bad_plugin_never_runs(dummy, kind):
    n = len(dummy) - 32
    bad = {'magic': corrupt(dummy, 0, 0x50434d45), 'load': corrupt(dummy, 2, 0x43200000),
           'size0': corrupt(dummy, 3, 0), 'size_big': corrupt(dummy, 3, 0x00800004),
           'size_odd': corrupt(dummy, 3, n - 2), 'entry': corrupt(dummy, 4, n), 'sum': corrupt(dummy, 5, 0),
           'payload': corrupt(dummy, flip=40), 'truncated': dummy[:-8], 'header_only': dummy[:32], 'empty': b''}[kind]
    assert mkplugin.check(bad)                                              # the packer would reject it too
    e = Stage0Emu({PATH: bad})
    run(e, 100)
    assert e.calls('f_open') and e.calls('f_close')                         # file closed
    assert not e.calls('dcache_clean_all')                                  # did not get as far as starting it
    assert len(e.calls('ui_dispatch')) == 100 and strip_px(e) != 0xffff


def test_read_error_and_short_read(dummy):
    for kw in ({'read_error': True}, {'short_read': True}):
        e = Stage0Emu({PATH: dummy}, **kw)
        run(e, 80)
        assert e.calls('f_close') and not e.calls('dcache_clean_all') and len(e.calls('ui_dispatch')) == 80


def test_init_returning_null_keeps_stock(dummy):
    """The plugin declined (init → NULL, e.g. a foreign image): from then on only ui_dispatch."""
    stub = mkplugin.pack(struct.pack('<2I', 0xe3a00000, 0xe12fff1e), entry=0)   # mov r0,#0; bx lr
    e = Stage0Emu({PATH: stub})
    run(e, 100)
    assert e.calls('dcache_clean_all') and len(e.calls('ui_dispatch')) == 100


def test_fil_object_outside_plugin_and_stack():
    assert FIL_BUF + 0x1000 <= PLUGIN[0] and LOADER == CAVE[0]


# ---------------- v2: USB descriptors of the CDC mode (step 6a.4, done by patching the image) ----------------
V1_ISO = os.path.join(ROOT, 'patch', 'build', 'old', 'DPOS350P-MCP-loader-UNTESTED.iso')
CFG, DEV = 0x4008c79c, 0x40095414


def exe_off(va):
    return va - 0x40000000 + 0x51020


def walk_config(iso):
    """Parse the configuration descriptor → list of (type, bytes)."""
    o = exe_off(CFG)
    total = struct.unpack_from('<H', iso, o + 2)[0]
    out, i = [], 0
    while i < total:
        ln, typ = iso[o + i], iso[o + i + 1]
        assert ln >= 2
        out.append((typ, iso[o + i:o + i + ln]))
        i += ln
    assert i == total == 75
    return out


def test_v2_differs_from_flashed_v1_only_in_descriptors():
    v1, v2 = open(V1_ISO, 'rb').read(), open(PATCHED_ISO, 'rb').read()
    diff = {i for i in range(len(v1)) if v1[i] != v2[i]}
    body = {i for i in diff if i < len(v1) - 0x24}
    assert body == {exe_off(CFG + 13), exe_off(CFG + 22), exe_off(CFG + 57), exe_off(DEV + 4)}


def test_v2_descriptors_vendor_class_endpoints_unchanged():
    v1, v2 = open(V1_ISO, 'rb').read(), open(PATCHED_ISO, 'rb').read()
    d1, d2 = walk_config(v1), walk_config(v2)
    assert [t for t, _ in d1] == [t for t, _ in d2]
    iad = [b for t, b in d2 if t == 0x0b]
    ifs = [b for t, b in d2 if t == 0x04]
    eps1, eps2 = [b for t, b in d1 if t == 0x05], [b for t, b in d2 if t == 0x05]
    assert iad[0][4] == 0xff and [b[5] for b in ifs] == [0xff, 0xff]
    assert eps1 == eps2 and [(b[2], b[3]) for b in eps2] == [(0x82, 3), (0x81, 2), (0x01, 2)]
    dev = v2[exe_off(DEV):exe_off(DEV) + 18]
    assert dev[4] == 0 and struct.unpack_from('<HH', dev, 8) == (0x8888, 0x2222)


def test_v2_msc_and_hid_descriptors_untouched():
    """The USB disk and HID descriptors (stock modes) do not change."""
    stock, v2 = open(STOCK_ISO, 'rb').read(), open(PATCHED_ISO, 'rb').read()
    for va, n in ((0x40095450, 18), (0x40095428, 18), (0x4008d48c, 41)):
        assert stock[exe_off(va):exe_off(va) + n] == v2[exe_off(va):exe_off(va) + n]
