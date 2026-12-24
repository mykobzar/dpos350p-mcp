"""nor_wr.c and calrestore.c on a model of the flash (host/emu_wr.c) and of the disk (host/emu.c).
Whatever happens, no byte outside the 13 calibration sectors may change: every test ends in outside_same()."""
import ctypes as C
import os
import random

import pytest

import svlib as S
import wrlib as W
from mcpscope.tools.l0 import fsmodel as FS

NSEC = 139776
R = random.Random(11)
FLASH = R.randbytes(2 * W.MB)
AREA = R.randbytes(0x2000) + b'\xff' * 0x300 + R.randbytes(W.CAL_N - 0x2300)     # with three pages that need no writing
GOOD = W.cal_file(AREA)
WANT = W.merged(FLASH, AREA)
CUR = FLASH[W.CAL:]
PARTS = 5


def outside_same(now, before=FLASH):
    keep = [(0, 0x1EB000), (0x1F3000, 0x1FB000)]
    assert len(now) == len(before) and all(now[a:b] == before[a:b] for a, b in keep)


@pytest.fixture(scope='session')
def wr_so(tmp_path_factory):
    return S.once(tmp_path_factory, 'wr', W.build)


@pytest.fixture(scope='session')
def fsm(tmp_path_factory):
    d = FS.Disk(os.path.dirname(S.once(tmp_path_factory, 'l0', lambda d: FS.build(str(d)))))
    d.new(NSEC)
    d.mkfs()
    assert d.mount() == 0
    d.empty = d.raw(0, NSEC)
    return d


def make_card(fsm, path, files):
    fsm.new(NSEC)                                # the disk model is one for the process; another test file sizes it differently
    C.memmove(fsm.L.l0_img_ptr(), fsm.empty, len(fsm.empty))
    assert fsm.mount() == 0
    fsm.mkdir('/BACKUP')
    for n, b in files.items():
        fsm.put('/BACKUP/' + n, b)
    raw = fsm.raw(0, NSEC)
    with open(path, 'wb') as f:
        for i in range(0, len(raw), 65536):      # sparse: 71 MB of mostly zeros are not worth writing
            if raw[i:i + 65536].count(0) != 65536:
                f.seek(i)
                f.write(raw[i:i + 65536])
        f.truncate(len(raw))
    return path


@pytest.fixture(scope='session')
def card(fsm, tmp_path_factory):
    p = make_card(fsm, tmp_path_factory.mktemp('card') / 'card.img', {'CAL001.BIN': GOOD, 'FLASH001.BIN': b'x' * 5000})
    yield p
    os.unlink(p)


@pytest.fixture()
def rig(wr_so, card, tmp_path):
    made = []

    def make(flash=FLASH, card=card, **k):
        if made:
            made.pop().close()
        made.append(W.Rig(wr_so, tmp_path, card, flash, **k))
        return made[-1]
    yield make
    for r in made:
        r.close()


def disk_files(fsm, r):
    fsm.new(NSEC)
    C.memmove(fsm.L.l0_img_ptr(), C.string_at(C.c_void_p(r.L.t_img()), NSEC * 512), NSEC * 512)
    assert fsm.mount() == 0
    f = FS.fsck(fsm)
    assert not (f['fat_mismatch'] or f['crosslinked'] or f['bad_chain']), f
    return {k.split('/')[-1]: v for k, v in fsm.walk('/').items()}


# ------------------------------------------------------------------ nor_wr.c: what can be reached
def test_only_the_13_sectors(rig):
    r = rig(card=None)
    L = r.L
    assert [L.nor_wr_addr(i) for i in range(13)] == W.SECTORS
    for i in (13, 14, 255, 0x1EB000, 0x7FFFFFFF, 0xFFFFFFFF):
        assert L.nor_wr_addr(C.c_uint32(i)) == 0
        assert L.nor_wr_erase(C.c_uint32(i)) == -2 and L.nor_wr_page(C.c_uint32(i), 0, b'\0' * 256) == -2
    for p in (16, 17, 0xFFFFFFFF):
        assert L.nor_wr_page(0, C.c_uint32(p), b'\0' * 256) == -2
    assert S.spi_stats(L)['selects'] == 0 and S.spi_stats(L)['low_nor'] == 0       # refused before the first exchange
    ok = set(W.SECTORS)
    for a in range(0, 4 * W.MB, 256):
        assert L.nor_wr_permit(a, 256) == ((a & ~4095) in ok), hex(a)
    for a, n in ((0x1EAFFF, 2), (0x1F2FFF, 2), (0x1FAFFF, 2), (0x1FFFFF, 2), (0x1EB000, 0), (0x1EB000, 4097), (0xFFFFFFFF, 2)):
        assert not L.nor_wr_permit(C.c_uint32(a), C.c_uint32(n))


def test_erase_and_page(rig):
    r = rig(card=None)
    L, want = r.L, bytearray(FLASH)
    page = R.randbytes(256)
    before = S.spi_regs(L)
    for i, a in enumerate(W.SECTORS):
        assert L.nor_wr_erase(i) == 0 and L.nor_wr_busy() == 1
        assert L.nor_wr_page(i, 3, page) == -4                                      # not while the chip works
        L.t_time(50000)
        assert L.nor_wr_busy() == 0 and L.nor_wr_page(i, 15, page) == 0
        want[a:a + 4096] = b'\xff' * 3840 + page
    assert r.flash() == bytes(want)
    assert S.spi_regs(L)[:5] == before[:5]
    r.bus_ok()


@pytest.mark.parametrize('jedec', [b'\x5e\x40\x15', b'\xef\x40\x16', b'\xef\x70\x15', b'\xff\xff\xff', b'\0\0\0'])
def test_other_chip_is_not_written(rig, jedec):
    r = rig(jedec=jedec)
    assert r.init == W.CRE['CHIP'] and r.restore('CAL001.BIN') == W.CRE['BUSY']
    assert r.L.nor_wr_erase(0) == -3 and r.L.nor_wr_page(0, 0, b'\0' * 256) == -3    # also without calrestore.c
    assert not S.opcodes(r.L) & {0x06, 0x20, 0x02} and r.flash() == FLASH


def test_doubtful_size_or_number(rig):
    """A 1 MB chip that claims 2 MB would wrap the calibration round to the firmware."""
    for nor in (dict(wrap=W.MB), dict(jbytes=W.MB), dict(sfdp=4 * W.MB, bytes=4 * W.MB), dict(undetermined=1), dict(silent=1)):
        assert rig(nor=nor).init == W.CRE['CHIP'], nor
    assert rig(sid=(0, 0, 0, 0)).init == W.CRE['CHIP']


def test_dead_controller_ends(rig):
    r = rig(card=None)
    r.L.t_stuck(1)
    assert r.L.nor_wr_busy() == -6 and r.L.nor_wr_erase(0) == -6
    assert S.spi_regs(r.L)[1] == S.IDLE_TCR and S.spi_stats(r.L)['viol'] == 0 and r.flash() == FLASH


# ------------------------------------------------------------------ the list
def test_list(rig, fsm, tmp_path):
    area = bytearray(AREA)
    area[0x7000:0x8000] = b'\xff' * 0x1000                                          # the factory test block
    flip = bytearray(GOOD)
    flip[70000] ^= 1
    head = bytearray(GOOD)
    head[20] ^= 1                                                                    # the serial number, without its checksum
    p = make_card(fsm, tmp_path / 'c.img', {
        'CAL010.BIN': GOOD, 'CAL011.BIN': W.cal_file(CUR, fw=range(9)), 'CAL012.BIN': W.cal_file(AREA, sid=(1, 2, 3, 4)),
        'CAL013.BIN': bytes(flip), 'CAL014.BIN': W.cal_file(bytes(area)), 'CAL015.BIN': W.cal_file(AREA, jedec=b'\x5e\x40\x15')})
    r = rig(card=p)
    F = W.CRF
    got = r.files()
    assert list(got.items()) == [('CAL015.BIN', (F['OTHER_CHIP'], 0, 0, 0)), ('CAL014.BIN', (F['EMPTY'], 0, 0, 0)),
                                 ('CAL013.BIN', (F['DAMAGED'], 0, 0, 0)), ('CAL012.BIN', (F['OTHER_DEVICE'], 0, 0, 0)),
                                 ('CAL011.BIN', (0, 1, 1, 0)), ('CAL010.BIN', (0, 0, 0, 0))]
    for n, (state, *_x) in got.items():                                             # the restore checks again by itself
        if state:
            assert r.restore(n) == W.CRE['FILE'] and r.L.cr_file_state() == state, n
    p2 = make_card(fsm, tmp_path / 'd.img', {'CAL001.BIN': bytes(head), 'CAL002.BIN': GOOD[:-1], 'CAL003.BIN': GOOD + b'\0'})
    r = rig(card=p2)
    for n in ('CAL001.BIN', 'CAL002.BIN', 'CAL003.BIN', 'CAL004.BIN', 'FLASH001.BIN', 'CAL001.TMP', '../CAL1.BIN', 'CAL', ''):
        assert r.restore(n) == W.CRE['FILE'], n
    assert r.flash() == FLASH and not S.opcodes(r.L) & {0x06, 0x20, 0x02} and r.L.t_jlen() == 0
    os.unlink(p), os.unlink(p2)


def test_automatic_copies_do_not_push_out_own_files(rig, fsm, tmp_path):
    files = {'CAL%03d.BIN' % i: W.cal_file(R.randbytes(W.CAL_N), auto=1) for i in range(2, 10)}
    p = make_card(fsm, tmp_path / 'c.img', {'CAL001.BIN': GOOD, **files})
    got = rig(card=p).files()
    assert list(got) == ['CAL009.BIN', 'CAL008.BIN', 'CAL007.BIN', 'CAL006.BIN', 'CAL005.BIN', 'CAL001.BIN']
    assert got['CAL001.BIN'] == (0, 0, 0, 0) and got['CAL009.BIN'] == (0, 0, 0, 1)
    os.unlink(p)


def test_names_in_small_letters(rig, fsm, tmp_path):
    """Written by a PC: they are in the list, can be restored, and the new copy does not take their numbers."""
    own = {'cal004.bin': GOOD, 'Cal006.Bin': W.cal_file(CUR, sid=(1, 2, 3, 4))}
    p = make_card(fsm, tmp_path / 'c.img', own)
    r = rig(card=p)
    assert r.files() == {'CAL006.BIN': (W.CRF['OTHER_DEVICE'], 0, 0, 0), 'CAL004.BIN': (0, 0, 0, 0)}
    assert r.restore('CAL004.BIN') == 0 and r.flash() == WANT and r.L.cr_copy_name() == b'CAL007.BIN'
    got = disk_files(fsm, r)
    assert got.pop('CAL007.BIN')[512:] == CUR and got == own
    os.unlink(p)


def test_damaged_disk_stops_a_restore(rig, fsm, tmp_path):
    """The copy before the first erase cannot be saved, because a left-over shares clusters with another file: nothing is written anywhere."""
    p = make_card(fsm, tmp_path / 'c.img', {'CAL001.BIN': GOOD, 'CAL002.TMP': b't' * 40000, 'OTHER.BIN': b'L' * 60000})
    raw = bytearray(p.read_bytes())
    entry = [raw.index(n) for n in (b'OTHER   BIN', b'CAL002  TMP')]
    raw[entry[1] + 26:entry[1] + 28] = raw[entry[0] + 26:entry[0] + 28]
    p.write_bytes(raw)
    r = rig(card=p)
    assert r.restore('CAL001.BIN') == W.CRE['SAVE'] and r.L.cr_save_error() == -2
    assert r.flash() == FLASH and not S.opcodes(r.L) & {0x06, 0x20, 0x02} and r.L.t_jlen() == 0
    os.unlink(p)


# ------------------------------------------------------------------ the restore
def test_restore(rig, fsm):
    r = rig()
    assert r.files() == {'CAL001.BIN': (0, 0, 0, 0)}
    assert r.restore('CAL001.BIN') == 0, r.L.cr_why()
    assert r.flash() == WANT and r.kb == (52, 52) and r.L.cr_changed() == 13
    assert r.longest <= 50000, r.longest
    r.bus_ok()
    assert [a for k, a in r.events() if k == 1] == W.SECTORS and len(r.events()) == 13 * 17 - 3
    f = disk_files(fsm, r)
    assert f == {'CAL001.BIN': GOOD, 'FLASH001.BIN': b'x' * 5000, 'CAL002.BIN': W.cal_file(CUR, auto=1)}
    assert r.L.cr_copy_name() == b'CAL002.BIN'
    # again: nothing to write; and back: the copy just made is found, no third file
    assert r.restore('CAL001.BIN') == 0 and r.L.cr_changed() == 0 and r.L.cr_copy_name() == b''
    assert r.files() == {'CAL002.BIN': (0, 0, 0, 1), 'CAL001.BIN': (0, 1, 0, 0)}
    assert r.restore('CAL002.BIN') == 0 and r.L.cr_copy_name() == b'CAL003.BIN'
    assert r.flash() == FLASH


def test_only_different_sectors(rig):
    flash = bytearray(WANT)
    for a in (0x1EE123, 0x1FF800):
        flash[a] ^= 0x81
    r = rig(bytes(flash))
    assert r.restore('CAL001.BIN') == 0 and r.flash() == WANT and r.kb == (8, 8)
    assert [a for k, a in r.events() if k == 1] == [0x1EE000, 0x1FF000]


def test_existing_copy_is_used(rig, fsm, tmp_path):
    """An older file with the current data, not the newest one: no new file."""
    p = make_card(fsm, tmp_path / 'c.img', {'CAL001.BIN': W.cal_file(CUR, fw=range(9)), 'CAL002.BIN': GOOD, 'CAL003.BIN': b'junk'})
    r = rig(card=p)
    assert r.restore('CAL002.BIN') == 0 and r.L.cr_copy_name() == b'CAL001.BIN' and r.L.t_jlen() == 0
    assert r.flash() == WANT
    os.unlink(p)


# ------------------------------------------------------------------ power cuts
def finish(rig, flash, disk):
    r = rig(flash, disk=disk)
    assert r.files()['CAL001.BIN'][0] == 0
    assert r.restore('CAL001.BIN') == 0, r.L.cr_why()
    assert r.flash() == WANT
    outside_same(r.flash())


def cuts_of(part, n):
    return range(part + 1, n + 1, PARTS)


@pytest.mark.parametrize('part', range(PARTS))
def test_power_cut_at_every_erase_and_page(rig, part):
    for k in cuts_of(part, 13 * 17 - 3):
        r = rig()
        r.L.fw_cut(k, (k // PARTS) % 3)
        assert r.restore('CAL001.BIN') is None and len(r.events()) == k
        left, disk = r.flash(), r.journal()
        outside_same(left)
        finish(rig, left, disk)


def test_power_cut_in_every_way(rig):
    """The first erase, the first and the last page of a sector: nothing, half, or single cells changed."""
    for k in (1, 2, 17, 18):
        for how in range(3):
            r = rig()
            r.L.fw_cut(k, how)
            assert r.restore('CAL001.BIN') is None
            finish(rig, r.flash(), r.journal())


@pytest.mark.parametrize('part', range(PARTS))
def test_power_cut_at_every_disk_write_and_step(rig, part):
    r = rig()
    assert r.restore('CAL001.BIN') == 0
    log, steps = r.journal(), r.steps
    assert 170 < len(log) < 220 and steps > 30
    for k in cuts_of(part, len(log)):                                               # the flash is still untouched then
        finish(rig, FLASH, log[:k])
    for k in cuts_of(part, steps - 1):
        r = rig()
        assert r.restore('CAL001.BIN', stop=k) is None
        outside_same(r.flash())
        finish(rig, r.flash(), r.journal())


def test_power_cut_twice(rig):
    """The second restore is cut too."""
    r = rig()
    r.L.fw_cut(60, 2)
    assert r.restore('CAL001.BIN') is None
    flash, disk = r.flash(), r.journal()
    r = rig(flash, disk=disk)
    r.L.fw_cut(25, 1)
    assert r.restore('CAL001.BIN') is None
    finish(rig, r.flash(), disk + r.journal())


# ------------------------------------------------------------------ errors
@pytest.mark.parametrize('kind, at', [('ERASE_IGNORED', 1), ('PAGE_BIT', 2), ('PAGE_BIT', 100), ('ERASE_IGNORED', 18)])
def test_one_failure_is_repeated(rig, kind, at):
    r = rig()
    r.L.fw_fault(W.FAULT[kind], at, 1)
    assert r.restore('CAL001.BIN') == 0 and r.flash() == WANT and r.L.cr_changed() == 13


@pytest.mark.parametrize('kind, at', [('ERASE_IGNORED', 1), ('PAGE_BIT', 40)])
def test_lasting_failure_stops(rig, kind, at):
    r = rig()
    r.L.fw_fault(W.FAULT[kind], at, 9999)
    assert r.restore('CAL001.BIN') == W.CRE['WRITE'] and r.L.cr_why() and r.L.cr_changed() >= 1
    outside_same(r.flash())
    erased = [a for k, a in r.events() if k == 1]
    assert erased.count(erased[-1]) == 2                                            # one more try, not more
    r.L.fw_fault(0, 0, 0)
    assert r.restore('CAL001.BIN') == 0 and r.flash() == WANT                       # "Try again"


def test_write_enable_refused(rig):
    r = rig()
    r.L.fw_fault(W.FAULT['NO_ENABLE'], 0, 0)
    assert r.restore('CAL001.BIN') == W.CRE['WRITE'] and r.L.cr_changed() == 0
    assert r.flash() == FLASH and not S.opcodes(r.L) & {0x20, 0x02}


@pytest.mark.parametrize('at', [1, 2, 30])
def test_hanging_chip_ends(rig, at):
    r = rig()
    r.L.fw_fault(W.FAULT['HANG'], at, 1)
    t0 = r.L.time_ms()
    assert r.restore('CAL001.BIN') == W.CRE['WRITE']
    assert r.L.time_ms() - t0 < 10000 and r.longest <= 50000 and len(r.events()) == at
    outside_same(r.flash())


def test_bus_taken(rig):
    """The Wi-Fi module's reply window: wait; if it never ends, stop after 10 s."""
    r = rig()
    assert r.restore('CAL001.BIN', each=lambda n: r.L.nor_bus_hold(20) if n % 40 == 5 else None) == 0
    assert r.flash() == WANT and S.spi_stats(r.L)['contention'] == 0
    r = rig()
    assert r.restore('CAL001.BIN', each=lambda n: r.L.nor_bus_hold(3025)) == W.CRE['READ'] and r.flash() == FLASH


def test_nothing_is_written_without_a_copy(rig, fsm, tmp_path):
    r = rig()
    r.L.t_sd(0, 40, 0x90041810)                                                     # a sector of the copy is spoiled
    assert r.restore('CAL001.BIN') == W.CRE['SAVE'] and r.L.cr_save_error() == -5 and r.L.cr_changed() == 0
    assert r.flash() == FLASH and not S.opcodes(r.L) & {0x06, 0x20, 0x02}
    p = make_card(fsm, tmp_path / 'c.img', {'CAL001.BIN': GOOD, 'CAL999.TXT': b'x'})
    r = rig(card=p)
    assert r.restore('CAL001.BIN') == W.CRE['SAVE'] and r.L.cr_save_error() == -6 and r.flash() == FLASH
    os.unlink(p)


def test_battery_and_unstable_reads(rig):
    for b in (39, 0, 255):
        r = rig()
        assert r.restore('CAL001.BIN', batt=b) == W.CRE['BATT']
    assert r.restore('CAL001.BIN', batt=40) == 0
    r = rig()
    r.L.t_flip(0x1F0010, 2)
    assert r.restore('CAL001.BIN') == W.CRE['READ'] and r.flash() == FLASH


def test_abort_and_work_memory(rig):
    r = rig()
    res = []
    assert r.restore('CAL001.BIN', stop=12) is None and r.L.cr_abort() == 0 and not r.L.cr_busy() and r.flash() == FLASH

    def each(_n):
        if r.L.cr_phase() == 3 and r.L.fw_events():
            res.append(r.L.cr_abort())
    assert r.restore('CAL001.BIN', each=each) == 0 and set(res) == {W.CRE['BUSY']} and r.flash() == WANT
    r = rig()

    def spoil(_n):
        if r.L.cr_phase() == 2:
            r.work[300] = 0                                                         # somebody else uses the memory
    assert r.restore('CAL001.BIN', each=spoil) == W.CRE['READ'] and r.flash() == FLASH


def test_work_memory_changed_after_the_first_erase(rig):
    r = rig()
    done = []

    def spoil(_n):
        if r.L.cr_phase() == 3 and r.L.fw_events() and not done:
            done.append(1)
            r.work[(W.HDR + W.SECTORS[-1] - W.CAL) // 4] ^= 1                       # the last sector, not written yet
    assert r.restore('CAL001.BIN', each=spoil) == W.CRE['WRITE'] and done and b'memory' in r.L.cr_why() and r.flash() != WANT
    assert r.restore('CAL001.BIN') == 0 and r.flash() == WANT                       # "Try again" reads the file again
