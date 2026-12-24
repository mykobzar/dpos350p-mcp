"""bkdisk.c and sv_sd.c: FatFs R0.16 on the card model, results judged by another FatFs and another file system check
(mcpscope/tools/l0/fsmodel.py, FatFs R0.13c)."""
import ctypes as C
import os
import random
import struct

import pytest

import svlib as S
from mcpscope.tools.l0 import fsmodel as FS

NSEC = 139264                                   # 136 * 1024 (a card gives its size in 512 KB); enough for FAT16 with the 16 KB clusters of the device
PLL = 0x90041810                                # 600 MHz, on, locked
E = dict(OK=0, DISK=-1, FS=-2, SPACE=-3, IO=-4, VERIFY=-5, FULL=-6)
ALLOWED = {0, 8, 55, 0x100 | 41, 2, 3, 9, 7, 16, 13, 17, 24}
R = random.Random(7)
OLD = {'/DPOSMCP.BIN': R.randbytes(60000), '/apps/X/APP.BIN': R.randbytes(40000), '/apps/X/APP.INF': b'name=x\n',
       '/BACKUP/FLASH001.BIN': R.randbytes(33000), '/BACKUP/FLASH001.TXT': b'old note', '/BACKUP/CAL002.BIN': R.randbytes(700),
       '/BACKUP/readme.txt': b'user file'}
BIG = [R.randbytes(512), R.randbytes(39999)]
NOTE = b'chip ef4015\nsize 2097152\n'


@pytest.fixture(scope='module')
def fsm(tmp_path_factory):
    d = FS.Disk(os.path.dirname(S.once(tmp_path_factory, 'l0', lambda d: FS.build(str(d)))))
    d.new(NSEC)
    d.mkfs()
    return d


@pytest.fixture(scope='module')
def images(fsm):
    """The empty volume, the one with OLD, and that one with an unfinished file of an earlier power loss."""
    empty = fsm.raw(0, NSEC)
    assert fsm.mount() == 0
    for p in ('/apps', '/apps/X', '/BACKUP'):
        fsm.mkdir(p)
    for p, b in OLD.items():
        fsm.put(p, b)
    assert fsm.info()['fs_type'] == 2 and fsm.info()['csize'] == 32
    old = fsm.raw(0, NSEC)
    fsm.put('/BACKUP/FLASH002.TMP', R.randbytes(40000))
    return empty, old, fsm.raw(0, NSEC)


def put_image(fsm, data):
    C.memmove(fsm.L.l0_img_ptr(), bytes(data), len(data))
    assert fsm.mount() == 0


def card(L, tmp, data, typ=0, max_hz=0, spoil=0, pll=PLL):
    p = str(tmp / 'card.img')
    with open(p, 'wb') as f:
        f.write(data)
    L.emu_reset(typ, 1)
    assert L.emu_load(p.encode()) == 0
    os.unlink(p)
    L.emu_fail_write(-1)
    L.t_sd(max_hz, spoil, pll)


def card_image(L):
    return C.string_at(L.t_img(), NSEC * 512)


def stats(L):
    o = (C.c_uint32 * 16)()
    L.emu_stats(o)
    return dict(zip(('wr', 'rd', 'cmd', 'viol', 'bad_cmd', 'pio_other', 'pf_cfg', 'pf_pull', 'gate', 'rst', 'clk', 'state', 'nlog',
                     'nwlog', 'bus_width', 'ckcr'), o))


def bus_ok(L):
    s = stats(L)
    assert s['viol'] == s['bad_cmd'] == s['pio_other'] == 0
    assert s['pf_cfg'] & 0xFFFFFF == 0x222222 and s['pf_pull'] & 0xFFF == 0x555 and s['bus_width'] == 0
    assert {L.emu_cmd_log(i) for i in range(s['nlog'])} <= ALLOWED


def parts(*b):
    return (S.Part * len(b))(*[S.Part(x, len(x)) for x in b]), len(b)


def save(L, kind, blobs, note=None):
    p, n = parts(*blobs)
    r = L.bk_save_begin(kind, p, n, note)
    if r:
        return r
    d, t, v = C.c_uint32(), C.c_uint32(), C.c_int()
    longest, seen, r = 0, set(), 1
    while r == 1:
        t0 = L.time_us()
        r = L.bk_save_step(C.byref(d), C.byref(t), C.byref(v))
        longest = max(longest, L.time_us() - t0)
        seen.add(v.value)
    if r == 0:
        # 50 ms at the raised clock; at 400 kHz one sector takes 10 ms and the closing step has about ten of them
        limit = 50000 if L.t_sd_hz() > 400000 else 120000
        assert seen == {0, 1} and longest <= limit and d.value == t.value, (seen, longest)
    return r


def scan(L):
    a, b, kb = C.create_string_buffer(13), C.create_string_buffer(13), C.c_uint32()
    r = L.bk_scan(a, b, C.byref(kb))
    return r, a.value.decode(), b.value.decode(), kb.value


def files(fsm, data):
    """-> all files, fsck result; the file system must be whole. Lost clusters are only reported, they are harmless."""
    put_image(fsm, data)
    f = FS.fsck(fsm)
    assert f['supported'] and not (f['fat_mismatch'] or f['crosslinked'] or f['bad_chain']), f
    assert all(x[0].endswith('TMP') for x in f['size_mismatch']), f
    return fsm.walk('/'), f


def free_kb(fsm, data):
    put_image(fsm, data)
    i = fsm.info()
    fat = fsm.raw(i['fatbase'], i['fsize'])
    return sum(fat[2 * c:2 * c + 2] == b'\0\0' for c in range(2, i['n_fatent'])) * i['csize'] // 2


# ------------------------------------------------------------------ guard
def test_guard(lib):
    LIST, MKDIR, READ, CREATE, DELETE, FINAL = range(6)

    def ok(op, a, b=None):
        return lib.bkg_permit(op, a.encode(), b.encode() if b else None) == 1
    assert ok(LIST, '/BACKUP') and ok(MKDIR, '/BACKUP') and ok(READ, '/BACKUP/FLASH001.BIN') and ok(READ, '/BACKUP/CAL999.TXT')
    assert ok(CREATE, '/BACKUP/FLASH001.TMP') and ok(DELETE, '/BACKUP/CAL010.TMP')
    assert ok(FINAL, '/BACKUP/CAL010.TMP', '/BACKUP/CAL010.BIN') and ok(FINAL, '/BACKUP/FLASH010.TMP', '/BACKUP/FLASH010.TXT')
    for p in ('/BACKUP/FLASH001.BIN', '/BACKUP/FLASH001.TXT', '/BACKUP/flash001.bin'):
        assert not ok(CREATE, p) and not ok(DELETE, p) and not ok(FINAL, p, '/BACKUP/FLASH001.BIN')
    for p in ('', '/', '/BACKUP/', '/BACKUP', '/BACKUP/x.TMP', '/BACKUP/FLASH000.TMP', '/BACKUP/FLASH01.TMP', '/BACKUP/FLASH0001.TMP',
              '/BACKUP/FLASH001.TMP ', '/BACKUP/FLASH001.TMPX', '/BACKUP/../FLASH001.TMP', '/BACKUP/A/FLASH001.TMP', '/apps/CAL001.TMP',
              'BACKUP/CAL001.TMP', '/BACKUP//CAL001.TMP', '/DPOSMCP.BIN', '/BACKUP/CAL001.iso', '0:/BACKUP/CAL001.TMP'):
        assert not any(ok(o, p, '/BACKUP/CAL001.BIN') for o in (READ, CREATE, DELETE, FINAL)), p
    assert not ok(LIST, '/') and not ok(MKDIR, '/BACKUP2') and not ok(MKDIR, '/apps')
    for b in ('/BACKUP/CAL002.BIN', '/BACKUP/FLASH001.BIN', '/BACKUP/CAL001.TMP', '/CAL001.BIN', None):
        assert not ok(FINAL, '/BACKUP/CAL001.TMP', b)


# ------------------------------------------------------------------ saving
@pytest.mark.parametrize('typ, hz', [(0, 25000000), (1, 25000000)], ids=['SDSC', 'SDHC'])
def test_save_and_read_back(lib, fsm, images, tmp_path, typ, hz):
    card(lib, tmp_path, images[1], typ)
    assert scan(lib)[:3] == (0, 'FLASH001.BIN', 'CAL002.BIN')
    assert save(lib, 0, BIG, NOTE) == 0 and lib.bk_name() == b'FLASH002.BIN' and lib.t_sd_hz() == hz
    assert save(lib, 1, [b'c' * 512, b'd' * 1000]) == 0 and lib.bk_name() == b'CAL003.BIN'
    bus_ok(lib)
    got, f = files(fsm, card_image(lib))
    assert got == {**OLD, '/BACKUP/FLASH002.BIN': b''.join(BIG), '/BACKUP/FLASH002.TXT': NOTE, '/BACKUP/CAL003.BIN': b'c' * 512 + b'd' * 1000}
    assert f['lost'] == 0 and not f['size_mismatch']
    assert scan(lib)[:3] == (0, 'FLASH002.BIN', 'CAL003.BIN')
    # an equal copy is recognised, a different one is not; neither writes
    n = stats(lib)['wr']
    changed = [BIG[0], BIG[1][:-1] + bytes([BIG[1][-1] ^ 1])]
    assert lib.bk_same(0, *parts(*BIG)) == 1
    assert lib.bk_same(0, *parts(*changed)) == 0 and lib.bk_same(0, *parts(BIG[0])) == 0 and lib.bk_same(1, *parts(*BIG)) == 0
    assert stats(lib)['wr'] == n


def test_first_save_makes_the_folder(lib, fsm, images, tmp_path):
    card(lib, tmp_path, images[0])
    assert scan(lib) == (0, '', '', free_kb(fsm, images[0])) and stats(lib)['wr'] == 0
    assert lib.bk_same(0, *parts(*BIG)) == 0
    assert save(lib, 0, BIG) == 0
    assert files(fsm, card_image(lib))[0] == {'/BACKUP/FLASH001.BIN': b''.join(BIG)}


@pytest.mark.parametrize('which', [0, 1, 2], ids=['empty', 'old-files', 'left-over'])
def test_power_cut_after_every_write(lib, fsm, images, tmp_path, which):
    """After each sector written the power is gone: old files whole, FAT readable, a final name only on a whole file; the next save
    works and removes the left-over."""
    start, old = images[which], OLD if which else {}
    card(lib, tmp_path, start)
    assert save(lib, 0, BIG, NOTE) == 0
    full = b''.join(BIG)
    log = [(lib.t_jsec(i), C.string_at(lib.t_jdat(i), 512)) for i in range(lib.t_jlen())]
    assert 81 < len(log) <= 160                 # 81 data sectors, the rest: folder and FAT
    name = '/BACKUP/FLASH%03d.' % (2 if which else 1)
    img = bytearray(start)
    states = set()
    for k in range(len(log) + 1):
        if k:
            img[log[k - 1][0] * 512:log[k - 1][0] * 512 + 512] = log[k - 1][1]
        got, f = files(fsm, img)
        for p, b in old.items():
            assert got.pop(p) == b, (k, p)
        assert set(got) <= {name + 'TMP', name + 'BIN', name + 'TXT'}, (k, set(got))
        assert got.get(name + 'BIN', full) == full and got.get(name + 'TXT', NOTE) == NOTE, k
        assert f['lost'] <= (3 if which == 2 else 1), (k, f)    # entry not written yet; the left-over while it is being deleted
        state = tuple(sorted(p[-3:] for p in got))
        if state in states and k % 8:           # the next save: at every state seen first, and at every eighth cut
            continue
        states.add(state)
        card(lib, tmp_path, img)
        assert save(lib, 0, BIG, NOTE) == 0, (k, lib.bk_why())
        again, _ = files(fsm, card_image(lib))
        assert not [p for p in again if p.endswith('TMP')], k
        for p, b in {**old, **{q: b for q, b in got.items() if not q.endswith('TMP')}}.items():
            assert again[p] == b, (k, p)
        assert again['/BACKUP/' + lib.bk_name().decode()] == full
    assert states == {(), ('TMP',), ('BIN',), ('BIN', 'TMP'), ('BIN', 'TXT')}


def test_final_name_is_one_write(lib, fsm, images, tmp_path):
    """Also when the folder's next free entry lies in another sector: only three letters of one sector change."""
    put_image(fsm, images[0])
    fsm.mkdir('/BACKUP')
    for i in range(13):                          # with "." and "..": the new file gets the last entry of the sector
        fsm.put('/BACKUP/CAL%03d.BIN' % (i + 1), b'x')
    card(lib, tmp_path, fsm.raw(0, NSEC))
    assert save(lib, 0, [b'q' * 600]) == 0
    log = [(lib.t_jsec(i), C.string_at(lib.t_jdat(i), 512)) for i in range(lib.t_jlen())]
    sec, new = log[-1]
    prev = [b for s, b in log[:-1] if s == sec][-1]
    assert prev[480:491] == b'FLASH001TMP' and new == prev[:488] + b'BIN' + prev[491:]
    assert files(fsm, card_image(lib))[0]['/BACKUP/FLASH001.BIN'] == b'q' * 600


def test_write_error_leaves_no_file(lib, fsm, images, tmp_path):
    card(lib, tmp_path, images[1], pll=0)        # 400 kHz only: no second attempt at a lower clock
    assert save(lib, 1, [b'z' * 3000]) == 0
    for k in range(stats(lib)['wr']):
        card(lib, tmp_path, images[1], pll=0)
        lib.emu_fail_write(k)
        r = save(lib, 1, [b'z' * 3000])
        assert r < 0 and lib.bk_why() and not lib.bk_busy(), (k, r)
        assert files(fsm, card_image(lib))[0] == OLD, k


def test_spoiled_data_do_not_get_a_name(lib, fsm, images, tmp_path):
    card(lib, tmp_path, images[1])
    assert save(lib, 0, BIG) == 0
    data = [i + 1 for i in range(lib.t_jlen()) if C.string_at(lib.t_jdat(i), 512) in b''.join(BIG)]
    assert len(data) == 79
    for at in (data[0], data[40], data[-1]):     # the card says "written", but the data differ
        card(lib, tmp_path, images[1], spoil=at)
        assert save(lib, 0, BIG) == E['VERIFY'], at
        assert files(fsm, card_image(lib))[0] == OLD, at


def test_no_space_and_no_numbers(lib, fsm, images, tmp_path):
    fill = free_kb(fsm, images[1]) * 1024 - 3 * 16384      # three clusters stay free; the file needs three and one is kept for the folder
    while fill > 0:
        n = min(fill, 16 << 20)
        fsm.put('/fill%d' % fill, b'\0' * n)
        fill -= n
    card(lib, tmp_path, fsm.raw(0, NSEC))
    assert scan(lib)[3] == 48
    assert save(lib, 0, BIG) == E['SPACE'] and stats(lib)['wr'] == 0
    assert save(lib, 0, [b'1' * 20000]) == 0
    put_image(fsm, images[1])
    fsm.put('/BACKUP/FLASH999.TXT', b'')
    card(lib, tmp_path, fsm.raw(0, NSEC))
    assert save(lib, 0, BIG) == E['FULL'] and stats(lib)['wr'] == 0
    assert save(lib, 1, [b'1']) == 0 and lib.bk_name() == b'CAL003.BIN'


def test_abort_leaves_no_file(lib, fsm, images, tmp_path):
    card(lib, tmp_path, images[1])
    d, t, v = C.c_uint32(), C.c_uint32(), C.c_int()
    p, n = parts(R.randbytes(300000))
    assert lib.bk_save_begin(0, p, n, None) == 0
    assert lib.bk_save_step(C.byref(d), C.byref(t), C.byref(v)) == 1 and lib.bk_busy()
    assert scan(lib)[0] < 0                       # one job at a time
    lib.bk_abort()
    got, f = files(fsm, card_image(lib))
    assert got == OLD and f['lost'] == 0 and not lib.bk_busy()


def test_disk_without_volume(lib, tmp_path):
    card(lib, tmp_path, bytes(NSEC * 512))
    assert scan(lib)[0] == E['FS'] and save(lib, 0, BIG) == E['FS'] and stats(lib)['wr'] == 0


def test_full_size_backup(lib, fsm, images, tmp_path):
    """2 MB as the device will write it; few writes beside the data."""
    data = R.randbytes(2 << 20)
    card(lib, tmp_path, images[1])
    assert save(lib, 0, [data], NOTE) == 0
    assert stats(lib)['wr'] - 4096 <= 16
    bus_ok(lib)
    got, f = files(fsm, card_image(lib))
    assert got == {**OLD, '/BACKUP/FLASH002.BIN': data, '/BACKUP/FLASH002.TXT': NOTE} and f['lost'] == 0


def test_numbers_in_small_letters_count(lib, fsm, images, tmp_path):
    """A PC may write the names in any case: they are the same names, so their numbers are taken and the files stay."""
    put_image(fsm, images[1])
    more = {'/BACKUP/flash004.bin': b'a' * 700, '/BACKUP/Cal007.Bin': b'b' * 20000}
    for p, b in more.items():
        fsm.put(p, b)
    card(lib, tmp_path, fsm.raw(0, NSEC))
    assert scan(lib)[:3] == (0, 'FLASH004.BIN', 'CAL007.BIN')
    assert lib.bk_same(0, *parts(b'a' * 700)) == 1
    assert save(lib, 0, BIG) == 0 and lib.bk_name() == b'FLASH005.BIN'
    assert save(lib, 1, [b'k' * 600]) == 0 and lib.bk_name() == b'CAL008.BIN'
    assert files(fsm, card_image(lib))[0] == {**OLD, **more, '/BACKUP/FLASH005.BIN': b''.join(BIG), '/BACKUP/CAL008.BIN': b'k' * 600}


# ------------------------------------------------------------------ a damaged file system: nothing is written
class Vol:
    """An image and its FAT16, read without FatFs and without the code under test."""

    def __init__(self, img, i):
        self.img, self.i = img, i
        self.fat, self.root, self.data = i['fatbase'] * 512, i['dirbase'] * 512, i['database'] * 512
        self.csz, self.n = i['csize'] * 512, i['n_fatent']

    def next(self, c):
        return struct.unpack_from('<H', self.img, self.fat + 2 * c)[0]

    def set(self, c, v):
        """-> the change that gives cluster c the entry v, in all copies"""
        return [(self.fat + k * self.i['fsize'] * 512 + 2 * c, struct.pack('<H', v)) for k in range(self.i['n_fats'])]

    def chain(self, c):
        out = []
        while 2 <= c < self.n and c not in out:
            out.append(c)
            c = self.next(c)
        return out

    def entry(self, name, where=None):
        a = self.img.index(name, self.root if where is None else where)
        return a, struct.unpack_from('<H', self.img, a + 26)[0]


@pytest.fixture(scope='module')
def vol(fsm, images):
    put_image(fsm, images[2])
    return Vol(images[2], fsm.info())


def try_damaged(L, vol, change):
    """The volume with the changed bytes: a save.  Whatever was in use and is not our left-over must stay, and after a refusal
    everything.  -> result, number of sectors read before the end"""
    img = L.t_img()
    old = [(a, vol.img[a:a + len(b)]) for a, b in change]
    for a, b in change:
        C.memmove(img + a, b, len(b))
    L.t_sd(0, 0, PLL)
    now = bytearray(vol.img[:vol.data])
    for a, b in change:
        if a < vol.data:
            now[a:a + len(b)] = b
    v = Vol(now, vol.i)
    rd = stats(L)['rd']
    r = save(L, 0, BIG, NOTE)
    rd = stats(L)['rd'] - rd
    sectors = [L.t_jsec(i) for i in range(L.t_jlen())]
    try:
        if r == E['FS']:
            assert not sectors and L.bk_why()
            return r, rd
        assert r == 0, (r, L.bk_why())
        tmp = set(v.chain(vol.tmp))
        for s in set(sectors):
            assert s * 512 >= vol.fat, s
            if s * 512 >= vol.data:
                c = (s * 512 - vol.data) // vol.csz + 2
                assert v.next(c) == 0 or c in tmp or c == vol.folder, (s, c)
        after = C.string_at(img + vol.fat, 2 * vol.n)
        for c in range(2, vol.n):
            x = v.next(c)
            assert not x or c in tmp or struct.unpack_from('<H', after, 2 * c)[0] == x, c
        assert C.string_at(img, vol.fat) == bytes(now[:vol.fat])
        return r, rd
    finally:
        for s in set(sectors):
            C.memmove(img + s * 512, vol.img[s * 512:s * 512 + 512], 512)
        for a, b in old:
            C.memmove(img + a, b, len(b))


@pytest.fixture()
def damaged(lib, vol, tmp_path):
    a, vol.folder = vol.entry(b'BACKUP     ')
    vol.at_tmp, vol.tmp = vol.entry(b'FLASH002TMP')
    vol.at_file, vol.file = vol.entry(b'DPOSMCP BIN')
    card(lib, tmp_path, vol.img)
    return lambda change: try_damaged(lib, vol, change)


def test_left_over_shares_clusters_with_a_file(lib, fsm, vol, damaged, tmp_path):
    """Deleting the left-over would free clusters of /DPOSMCP.BIN, and the new file would land in them."""
    x = bytearray(vol.img)
    struct.pack_into('<H', x, vol.at_tmp + 26, vol.file)
    card(lib, tmp_path, x)
    assert save(lib, 0, BIG, NOTE) == E['FS'] and lib.bk_why() == b'a file or folder is damaged'
    assert stats(lib)['wr'] == 0 and card_image(lib) == bytes(x)
    put_image(fsm, card_image(lib))
    assert fsm.get('/DPOSMCP.BIN')[1] == OLD['/DPOSMCP.BIN']
    assert check(lib)[:2] == (S.FAIL, 'a file or folder is damaged')
    # the chain of the left-over runs into the file
    card(lib, tmp_path, vol.img)
    assert damaged(vol.set(vol.tmp, vol.chain(vol.file)[1]))[0] == E['FS']


def test_each_kind_of_damage_is_refused(vol, damaged):
    u16 = struct.Struct('<H').pack
    f, t = vol.chain(vol.file), vol.chain(vol.tmp)
    assert len(f) == 4 and len(t) == 3
    free = next(c for c in range(2, vol.n) if vol.next(c) == 0)
    sub, _c = vol.entry(b'APPS       ')
    for change in (
            vol.set(f[1], 0), vol.set(f[1], 1), vol.set(f[1], 0xFFFF), vol.set(f[1], 0xFFF7), vol.set(f[3], f[0]),      # chain of a file
            vol.set(f[3], vol.n), vol.set(f[3], free),
            vol.set(f[3], free) + vol.set(free, 0xFFFF),                                # one cluster too many
            [(vol.at_file + 26, u16(0))], [(vol.at_file + 26, u16(vol.n))], [(vol.at_file + 28, b'\0\0\0\x01')],
            [(vol.at_file + 11, b'\x08')], [(vol.at_file + 11, b'\x0f')], [(vol.at_file + 11, b'\x18')], [(vol.at_file, b'.')],
            [(vol.at_tmp + 11, b'\x09')], [(vol.at_tmp + 28, b'\0\0\x10\0')],
            [(sub + 26, u16(vol.folder))], [(sub + 26, u16(0))], vol.set(vol.folder, vol.folder), vol.set(vol.folder, 0),
            [(vol.fat, b'\xf0')]):
        assert damaged(change)[0] == E['FS'], change
    for change in ([], vol.set(free, 0xFFFF), vol.set(t[2], free) + vol.set(free, 0xFFFF),       # as a power loss leaves it
                   [(vol.at_tmp + 28, b'\0\x02\0\0')]):
        assert damaged(change)[0] == 0, change


@pytest.mark.parametrize('seed', range(8))
def test_random_damage_never_reaches_another_file(vol, damaged, seed):
    r = random.Random(seed)
    used = [c for c in range(2, vol.n) if vol.next(c)]
    dirs = [vol.root + 32 * i for i in range(8)] + [vol.data + (c - 2) * vol.csz + 32 * i for c in (vol.folder, *vol.chain(vol.entry(b'APPS       ')[1]))
                                                    for i in range(10)]
    seen = set()
    for _n in range(60):
        change = []
        for _k in range(r.choice((1, 1, 1, 2, 3, 6))):
            what = r.randrange(5)
            if what < 3:
                v = r.choice((0, 0xFFFF, r.choice(used), r.choice(used), r.randrange(65536), r.randrange(2, vol.n)))
                change += vol.set(r.choice(used + [r.randrange(2, vol.n)]), v)
            elif what == 3:
                change.append((r.choice(dirs) + r.randrange(32), r.randbytes(1)))
            else:
                change.append((r.choice(dirs) + 26, struct.pack('<H', r.choice(used))))
        if len({a for a, _b in change}) == len(change):
            seen.add(damaged(change)[0])
    assert seen == {0, E['FS']}


def test_garbage_ends_soon(lib, vol, damaged):
    """Random bytes in the FAT, in the folders, everywhere: no endless loop, nothing written."""
    r = random.Random(5)
    n = vol.i['fsize'] * 512
    fat = b'\xf8\xff\xff\xff' + r.randbytes(n - 4)
    into = b'\xf8\xff\xff\xff' + b''.join(struct.pack('<H', r.randrange(2, vol.n)) for _ in range(n // 2 - 2))
    folders = [(vol.root, r.randbytes(512 * 32)), (vol.data + (vol.folder - 2) * vol.csz, r.randbytes(vol.csz))]
    for change in ([(vol.fat, fat)], [(vol.fat, into)], folders[:1], folders[1:], folders + [(vol.fat, into)]):
        res, rd = damaged(change)
        assert res == E['FS'] and rd < 200


def test_folders_have_a_limit(lib, fsm, images, tmp_path):
    for depth, want in ((40, 0), (70, E['FS'])):
        put_image(fsm, images[0])
        for i in range(depth):
            fsm.mkdir('/D' * (i + 1))
        card(lib, tmp_path, fsm.raw(0, NSEC))
        assert save(lib, 0, BIG) == want and (not want or stats(lib)['wr'] == 0)
    assert lib.bk_why() == b'too many folders'


def fat16(csize, nclst, nfat, fsize, tables=None):
    """An empty FAT16 volume without a partition table, made by hand: boot sector, FATs, 32 sectors root."""
    nsec = 1 + nfat * fsize + 32 + nclst * csize
    boot = bytearray(512)
    struct.pack_into('<3s8sHBHBHHBHHHII', boot, 0, b'\xeb\x3c\x90', b'TEST    ', 512, csize, 1, nfat, 512, nsec if nsec < 65536 else 0, 0xF8,
                     fsize, 63, 255, 0, 0 if nsec < 65536 else nsec)
    boot[38], boot[54:62], boot[510:] = 0x29, b'FAT16   ', b'\x55\xaa'
    out = bytes(boot)
    for k in range(nfat):
        t = bytearray(fsize * 512)
        t[:4] = b'\xf8\xff\xff\xff'
        for c, v in (tables or {}).get(k, {}).items():
            struct.pack_into('<H', t, 2 * c, v)
        out += t
    return out + bytes((-(-nsec // 1024) * 1024 - 1 - nfat * fsize) * 512)       # the card is a little larger than the volume


def test_other_sizes(lib, fsm, tmp_path):
    """The most clusters FAT16 can have, two copies, a FAT longer than needed; the fewest."""
    try:
        for csize, n, fsize in ((1, 65524, 256), (1, 65524, 300), (2, 65523, 257), (8, 4086, 16), (8, 4086, 20)):
            lost = {0: {n: 0xFFFF, n + 1: 0xFFFF}, 1: {n: 0xFFFF, n + 1: 0xFFFF}}
            img = fat16(csize, n, 2, fsize, lost)
            card(lib, tmp_path, img)
            assert save(lib, 0, BIG, NOTE) == 0, (csize, n, lib.bk_why())
            fsm.new(len(img) // 512)
            C.memmove(fsm.L.l0_img_ptr(), C.c_void_p(lib.t_img()), len(img))
            assert fsm.mount() == 0 and fsm.walk('/') == {'/BACKUP/FLASH001.BIN': b''.join(BIG), '/BACKUP/FLASH001.TXT': NOTE}
            f = FS.fsck(fsm)
            assert f['lost'] == 2 and not (f['fat_mismatch'] or f['crosslinked'] or f['bad_chain'] or f['size_mismatch']), f
            del lost[1][n + 1]                                       # the copies differ in the last cluster only
            card(lib, tmp_path, fat16(csize, n, 2, fsize, lost))
            assert save(lib, 0, BIG) == E['FS'] and lib.bk_why() == b'the two copies of the FAT differ' and stats(lib)['wr'] == 0
        for n in (4084, 4085):                                       # FAT12 for FatFs, which would take it; the check does not know it
            card(lib, tmp_path, fat16(8, n, 2, 16))
            assert save(lib, 0, BIG) == E['FS'] and stats(lib)['wr'] == 0
    finally:
        fsm.new(NSEC)


# ------------------------------------------------------------------ card clock
@pytest.mark.parametrize('max_hz, pll, hz', [
    (0, PLL, 25000000), (1000000, PLL, 400000), (0, 0x10041810, 400000), (0, 0x90041010, 400000)])
def test_clock_steps_down(lib, images, tmp_path, max_hz, pll, hz):
    card(lib, tmp_path, images[1], max_hz=max_hz, pll=pll)
    assert lib.sv_sd_up() == 0 and lib.sv_sd_hz() == hz
    assert stats(lib)['clk'] == {25000000: 0x8151000B, 400000: 0x8002000E}[hz]
    b = (C.c_uint32 * 128)()
    assert lib.sv_sd_read(0, b, 1) == 0 and bytes(b) == images[1][:512]
    lib.sv_sd_down()
    bus_ok(lib)


# ------------------------------------------------------------------ disk check
def check(L):
    r = S.run_check(L, 'DISK')
    assert stats(L)['wr'] == 0
    return r


def test_check_good_disk_reads_everything(lib, images, tmp_path):
    card(lib, tmp_path, images[1])
    r = check(lib)
    assert r[:2] == (S.OK, '%d sectors read' % NSEC) and stats(lib)['rd'] >= NSEC
    assert r[3] <= 50000, r


def test_check_finds_damage(lib, fsm, images, tmp_path):
    put_image(fsm, images[1])
    i, base = fsm.info(), images[1]
    fat, root, boot = i['fatbase'] * 512, i['dirbase'] * 512, i['volbase'] * 512

    def with_(at, b):
        x = bytearray(base)
        x[at:at + len(b)] = b
        card(lib, tmp_path, x)
        return check(lib)[:2]

    def u16(a):
        return int.from_bytes(base[a:a + 2], 'little')
    c0 = u16(base.index(b'DPOSMCP BIN', root) + 26)
    assert u16(fat + 2 * c0) == c0 + 1            # 60000 bytes: a chain of four
    bad = (S.FAIL, 'a file or folder is damaged')
    for v in (0xFFFF, 0, c0, 0xFFF0):             # too short, into a free cluster, a loop, outside the volume
        assert with_(fat + 2 * c0, v.to_bytes(2, 'little')) == bad, hex(v)
    sub = base.index(b'APPS       ', root)
    assert with_(sub + 26, c0.to_bytes(2, 'little')) == bad      # one cluster with two owners
    assert with_(boot + 11, b'\0\0') == (S.FAIL, 'the FAT16 boot sector is damaged')
    assert with_(510, b'\0\0')[0] == S.FAIL
    free = next(c for c in range(3, 4000) if u16(fat + 2 * c) == 0)
    assert with_(fat + 2 * free, b'\xff\xff')[0] == S.OK         # without an owner, as after a power loss: harmless


def test_check_bad_sectors(lib, fsm, images, tmp_path):
    put_image(fsm, images[1])
    fatbase = fsm.info()['fatbase']
    card(lib, tmp_path, images[1])
    for s in (90000, 90001, 139000):
        lib.t_bad(s)
    assert check(lib)[:2] == (S.FAIL, '3 sectors cannot be read')
    assert lib.t_sd_hz() == 25000000              # one bad place does not slow the rest down
    card(lib, tmp_path, images[1])
    lib.t_bad(fatbase + 1)
    assert check(lib)[:2] == (S.FAIL, 'a sector of the FAT cannot be read')


@pytest.mark.skipif(not os.path.exists(S.DISK), reason='own disk image is not on this PC')
def test_own_disk_image(lib):
    """The image of the real disk, read into memory: the check passes, a save works, the check passes again."""
    lib.emu_reset(0, 1)
    assert lib.emu_load(S.DISK.encode()) == 0
    lib.emu_fail_write(-1)
    lib.t_sd(0, 0, PLL)
    assert check(lib)[0] == S.OK
    assert save(lib, 1, [b'k' * 86528]) == 0 and lib.bk_name() == b'CAL001.BIN'
    assert S.run_check(lib, 'DISK')[0] == S.OK
