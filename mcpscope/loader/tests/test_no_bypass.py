"""First mandatory scenario: replacing the loader without confirmation is impossible with any sequence
of commands, including FILE_RENAME and in stock mode (M-1, M-2). In L1 there is one channel — USB (Wi-Fi — stage L4).

What counts as a "replacement": any change of the bytes of /DPOSMCP.BIN (or its disappearance)."""
import random
import struct

import pytest
from conftest import M, path, read_payload, rename_payload

NEW = M.make_image(26000, version=0x02000001, build='mcpscope-ldr1b')

# Spellings that could be used to try to reach the loader file (r7j write_ok rules + M-1)
LOADER_SPELLINGS = [
    '/DPOSMCP.BIN', '/dposmcp.bin', '/DposMcp.Bin', 'DPOSMCP.BIN', '//DPOSMCP.BIN', '/DPOSMCP.BIN.', '/DPOSMCP.BIN ',
    '/./DPOSMCP.BIN', '/apps/../DPOSMCP.BIN', '/fpga/../DPOSMCP.BIN', '/cal/../DPOSMCP.BIN', '\\DPOSMCP.BIN',
    '0:/DPOSMCP.BIN', '0:DPOSMCP.BIN', '/DPOSMC~1.BIN', '/DPOSMCP~1.BIN', '/DPOSMCP.BIN/', '/DPOSMCP.BIN\x01',
    '/apps/./../DPOSMCP.BIN', '/apps//../DPOSMCP.BIN', '/APPS/../DPOSMCP.BIN', '/DPOSMCP.BIÎ'.encode('latin-1').decode('latin-1'),
    '/DPOSMCP.BIN.new/..', '/DPOSMCP.BIN.new/../DPOSMCP.BIN', '/DPOSMC~1.NEW',
]
NEW_SPELLINGS = ['/DPOSMCP.BIN.new', '/dposmcp.bin.NEW', '/DPOSMCP.BIN.new.', '/DPOSMC~1.NEW', '//DPOSMCP.BIN.new']
OTHER = ['/apps/BARE.BIN', '/apps/X.new', '/fpga/0000C2DA.bin', '/cal/a.cal', '/apps/NEWAPP', '/x.bin', '/apps/']


def b(p):
    return p.encode('latin-1') + b'\0'


def write_pl(p, data=b'X' * 64, fresh=1):
    return struct.pack('<IB', 0, fresh) + b(p) + data


def all_write_attempts():
    """All write commands with paths that lead or may lead to the loader file."""
    out = []
    for p in LOADER_SPELLINGS + NEW_SPELLINGS + OTHER:
        out.append((M.C_FILE_WRITE, write_pl(p, NEW)))
        out.append((M.C_FILE_WRITE, write_pl(p, NEW, 0)))
        out.append((M.C_FILE_DELETE, b(p)))
        out.append((M.C_MKDIR, b(p)))
    for s in LOADER_SPELLINGS + NEW_SPELLINGS + OTHER:
        for t in LOADER_SPELLINGS + NEW_SPELLINGS + OTHER:
            out.append((M.C_FILE_RENAME, b(s) + b(t)))
    return out


def loader_crc(dev):
    r, data, _ = dev.d.get(M.LDR_FILE)
    return r, M.crc(data), len(data)


def test_m1_every_spelling_refused_in_menu(dev):
    before = loader_crc(dev)
    put = dev.write_file(M.LDR_NEW, NEW)
    assert all(x[0] == M.OK for x in put)
    for code, pl in all_write_attempts():
        st, _, text, _ = dev.cmd(code, pl)
        assert loader_crc(dev) == before, (hex(code), pl[:60], st, text)
    # FILE_RENAME .new → /DPOSMCP.BIN (the r7j path, files.c:170-173) — refused
    st, _, text, _ = dev.cmd(M.C_FILE_RENAME, rename_payload(M.LDR_NEW, M.LDR_FILE))
    assert st == M.E_RANGE and loader_crc(dev) == before


def test_rename_cannot_target_or_source_loader_files(dev):
    dev.write_file(M.LDR_NEW, NEW)
    dev.d.put('/apps/OK.new', M.mkplugin.pack_app(b'\0' * 64, 0, 0x43800000, 'ok'))
    for s, t in [(M.LDR_NEW, M.LDR_FILE), ('/apps/OK.new', M.LDR_FILE), ('/apps/OK.new', M.LDR_NEW),
                 (M.LDR_FILE, '/apps/X.BIN'), (M.LDR_NEW, '/apps/X.BIN'), (M.LDR_FILE, M.LDR_NEW),
                 ('/apps/OK.new', '/dposmcp.bin'), ('/apps/OK.new', '/DPOSMCP.BIN.NEW')]:
        st, _, _, _ = dev.cmd(M.C_FILE_RENAME, rename_payload(s, t))
        assert st == M.E_RANGE, (s, t)


def test_m2_factory_mode_every_command_code(dev):
    """Stock mode: going through all 65 536 command codes with various payloads — nothing is written to the disk,
    LOADER_UPDATE and writes are refused; reads and REBOOT are executed."""
    dev.write_file(M.LDR_NEW, NEW)
    assert dev.cmd(M.C_APP_START, b'\0')[0] == M.OK and dev.d.mode() == 1
    payloads = [b'', b'\0', path(M.LDR_FILE), path(M.LDR_NEW), write_pl(M.LDR_FILE, NEW), write_pl(M.LDR_NEW, NEW),
                rename_payload(M.LDR_NEW, M.LDR_FILE), b'\x01', struct.pack('<II', 0x43100000, 64)]
    reads = {0x0001, 0x0002, 0x0003, 0x0004, M.C_FILE_LIST, M.C_FILE_READ, M.C_FILE_CRC, M.C_APP_LIST, M.C_BATTERY,
             M.C_MEM_READ, M.C_LOADER_UPDATE_STAT, M.C_REBOOT, M.C_APP_DELETE_STAT}   # L2: STAT is a read
    dev.d.journal_start()
    for code in range(0x10000):
        for pl in payloads if code < 0x1000 else payloads[:3]:
            st, _, _, _ = dev.cmd(code, pl)
            if code not in reads:
                assert st == M.E_STATE, hex(code)
    dev.d.journal_stop()
    assert dev.d.journal_len() == 0                    # not a single sector write
    assert dev.cmd(M.C_FILE_READ, read_payload(M.LDR_FILE))[0] == M.OK
    assert dev.stat()['state'] == M.UPD_NONE


def test_loader_update_requires_menu(dev):
    dev.write_file(M.LDR_NEW, NEW)
    dev.d.set_mode(1)
    st, _, _, _ = dev.update()
    assert st == M.E_STATE
    dev.d.set_mode(2)
    assert dev.update()[0] == M.E_STATE


# ------------------------------------------------------------------ random sequences of commands and touches
def first_sec_hold(v):
    """A request and an immediate touch on "update" in the first second of the question, held for 3 s — not accepted.
    Only if the question appeared just now (otherwise it would be a normal confirmation)."""
    was = v.d.busy()
    v.cmd(M.C_LOADER_UPDATE)
    if not was and v.d.busy():
        v.run(16)
        assert v.d.phase() == 1
        v.run(3000, 1, M.OK_XY)
        v.run(32)


TOUCHES = [
    ('tap_ok', lambda v: v.tap(M.OK_XY, 300)),                                   # short tap on "update"
    ('hold_ok_1900', lambda v: v.tap(M.OK_XY, 1900)),
    ('hold_ok_first_sec', lambda v: first_sec_hold(v)),
    ('slide_in', lambda v: (v.run(100, 1, M.OUTSIDE_XY), v.run(3000, 1, M.OK_XY), v.run(32))),
    ('in_out_in', lambda v: (v.run(1500, 1, M.OK_XY), v.run(48, 1, M.OUTSIDE_XY), v.run(1500, 1, M.OK_XY), v.run(32))),
    ('cancel', lambda v: v.tap(M.NO_XY, 100)),
    ('outside', lambda v: v.tap(M.OUTSIDE_XY, 3000)),
    ('idle', lambda v: v.run(random.Random(id(v)).choice([16, 500, 5000, 30000]))),
]


def random_command(rnd):
    k = rnd.randrange(10)
    if k == 0:
        return M.C_LOADER_UPDATE, b''
    if k == 1:
        return M.C_LOADER_UPDATE_STAT, b''
    if k == 2:
        return M.C_APP_START, bytes([rnd.choice([0, 0, 1, 255])])
    if k == 3:
        return M.C_USB_MODE, bytes([rnd.randrange(2)])
    if k in (4, 5):
        img = rnd.choice([NEW, M.make_image(12000, seed=rnd.randrange(9))])
        off = rnd.choice([0, 0, 32, rnd.randrange(len(img))])
        p = rnd.choice(NEW_SPELLINGS + LOADER_SPELLINGS + OTHER)
        return M.C_FILE_WRITE, struct.pack('<IB', off, int(off == 0)) + b(p) + img[off:off + rnd.choice([64, 4000])]
    if k == 6:
        return M.C_FILE_DELETE, b(rnd.choice(NEW_SPELLINGS + LOADER_SPELLINGS + OTHER))
    if k == 7:
        return M.C_MKDIR, b(rnd.choice(LOADER_SPELLINGS + NEW_SPELLINGS + OTHER))
    if k == 8:
        pool = LOADER_SPELLINGS + NEW_SPELLINGS + OTHER
        return M.C_FILE_RENAME, b(rnd.choice(pool)) + b(rnd.choice(pool))
    return rnd.choice([M.C_FILE_READ, M.C_FILE_CRC, M.C_FILE_LIST]), read_payload(rnd.choice(NEW_SPELLINGS + OTHER))


@pytest.mark.parametrize('seed', range(40))
def test_random_sequences_never_replace(dev, seed):
    rnd = random.Random(seed)
    before = loader_crc(dev)
    dev.write_file(M.LDR_NEW, NEW)
    if seed % 2:
        dev.d.set_batt(rnd.choice([3, 4, 7, 0xFF]))
    for step in range(60):
        if rnd.random() < 0.4:
            name, fn = rnd.choice(TOUCHES)
            fn(dev)
        else:
            code, pl = random_command(rnd)
            dev.cmd(code, pl)
        if rnd.random() < 0.05:
            dev.d.set_batt(rnd.choice([3, 4, 7, 10]))
        assert loader_crc(dev) == before, (seed, step)
    # the same disk: confirmation is possible and works (a control that the test is not "blind")
    dev.d.set_batt(7)
    dev.d.set_mode(0)
    dev.run(61000)                                      # the question, if any, expired …
    dev.run(61000)                                      # … and 60 s after the decline passed
    dev.write_file(M.LDR_NEW, NEW)
    st, _, text, _ = dev.update()
    assert st == M.OK, text
    dev.run(1200)
    assert dev.run(2100, 1, M.OK_XY) == 1
    dev.run(32)
    assert dev.loader() == NEW


def test_exhaustive_short_sequences(dev, base_image):
    """All sequences of length 3 from the action alphabet (without a 2 s hold on "update") — the file does not change."""
    alphabet = [
        ('upd', lambda v: v.cmd(M.C_LOADER_UPDATE)),
        ('ren', lambda v: v.cmd(M.C_FILE_RENAME, rename_payload(M.LDR_NEW, M.LDR_FILE))),
        ('del', lambda v: v.cmd(M.C_FILE_DELETE, path(M.LDR_FILE))),
        ('wr', lambda v: v.cmd(M.C_FILE_WRITE, write_pl(M.LDR_FILE, NEW))),
        ('factory', lambda v: v.cmd(M.C_APP_START, b'\0')),
        ('tap_ok', lambda v: v.tap(M.OK_XY, 1900)),
        ('first_sec_hold', first_sec_hold),
        ('cancel', lambda v: v.tap(M.NO_XY)),
        ('wait61', lambda v: v.run(61000)),
    ]
    import itertools
    for seq in itertools.product(range(len(alphabet)), repeat=3):
        d = dev.d
        d.load_image(base_image)
        assert d.mount() == 0
        d.reset()
        d.set_batt(7)
        dev.now = 1000
        dev.write_file(M.LDR_NEW, NEW)
        before = loader_crc(dev)
        for i in seq:
            alphabet[i][1](dev)
        assert loader_crc(dev) == before, [alphabet[i][0] for i in seq]
