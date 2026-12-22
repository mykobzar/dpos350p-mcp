"""L0-B: loader replacement scenarios and power-cut snapshots (per the loader and disk specs).

The "one copy" variant is a SIMULATION OF THE REAL CODE: the commands of loader launcher8 r7j (patch/plugin/files.c, commit 6270317) in the
order in which the installer sends them (tools/install_q1.py install_launcher + host/dposlib/client.py file_write, place), over
FatFs R0.13c and a RAM disk. This is also the procedure of the first transition to the new loader ("first transition" in the loader spec).

The "two copies" variant is a MODEL FROM THE TEXT OF THE LOADER SPEC: there is no code of the small stage and of the new loader (stage L1). Writing the temporary
file — as FILE_WRITE (the same FatFs calls, without path check), the copy into the non-running copy — copy_checked from files.c, the choice
of the copy — the spec rule (choose_copy), nothing beyond the text.

Power-cut snapshot k = the image after the first k sector writes (k = 0 … all writes). A link cut without power loss =
a command boundary (a command received in full is executed by the loader from memory to the end — per the spec, the "link cut" column).
"""
import os
import random
import struct
import zlib
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import fsmodel as F  # noqa: E402
import stage0 as S0  # noqa: E402
from stage0 import mkplugin  # noqa: E402

ROOT = F.ROOT
OLD_FILE = os.path.join(ROOT, 'patch', 'build', 'DPOSMCP-launcher8-r7j.BIN')
OLD_SHA256 = '7445f753e7764d0f8f8e44312f9a53d8836e438b56df489ddf3c3ec99f709037'
DST, TMP = '/DPOSMCP.BIN', '/DPOSMCP.BIN.new'
MAX_REQ_R7J = 4096                       # patch/plugin/launcher.c:14
DEFAULT_SECTORS = 245760                 # 120 MiB: "FAT16, 120 MB" (dpos350p/docs/26_hardware.md:25); the exact number — from the image (L0-V)
LOADER_DIR = '/LOADER'
A, B, NEW2 = '/LOADER/A.BIN', '/LOADER/B.BIN', '/LOADER/NEW.BIN'
CLEAN = 'clean'                          # name of the "clean" layout
DESC = b'L0D1'                           # MODEL of the descriptor (layout not approved by the spec)


def old_loader():
    return open(OLD_FILE, 'rb').read()


def rnd(n, seed):
    return random.Random(seed).randbytes(n)


def synth_loader(size, seed, install_no=None):
    """An image valid by the v1 header (mkplugin.pack, entry 0), ~size bytes. install_no — installation number in the descriptor MODEL."""
    head = DESC + struct.pack('<II', install_no, seed) if install_no is not None else b''
    return mkplugin.pack(head + rnd(max(size - 32 - len(head), 4) & ~3, seed), entry=0)


# ------------------------------------------------------------------ disk layouts
OTHER_FILES = [                          # what lies on the device disk (26_hardware.md §6; 57_loader_c4.md; 54_cal_format.md); sizes — 🟡
    ('/apps/MCP10.BIN', 180000), ('/apps/DRAW.BIN', 30000), ('/apps/DOOM.BIN', 420000), ('/apps/BARE.BIN', 60000),
    ('/fpga/0000C2DA.bin', 444426), ('/cal/112233445566778899AABBCCDDEEFF00_0000C2DA.cal', 20000),
    ('/doom/doom1.wad', 4196020), ('/doom/.savegame', 90000), ('/Screenshots/number_table.sys', 1000),
    ('/Waveform/number_table.sys', 1000)]
FILLER = [('/Captures/c%02d.bmp' % i, 300000 + 777 * i) for i in range(6)]


def make_disk(disk, layout, sectors=DEFAULT_SECTORS, image=None, extra=()):
    """Build the disk. layout: CLEAN — /DPOSMCP.BIN first, then the rest; 'with holes' — screenshots first, then
    the rest, /DPOSMCP.BIN after a 4 MB file (a different FAT sector), then the screenshots are deleted (free space at the start);
    'image' — a real image from the file image (into memory; the file is not changed). extra — [(path, data)] to add.
    -> {path: data} of all files after the build."""
    if layout == 'image':
        disk.load_image(image)
        assert disk.mount() == 0, 'the image is not mounted by FatFs'
    else:
        disk.new(sectors)
        disk.mkfs()
        assert disk.mount() == 0
        dirs = sorted({p.rsplit('/', 1)[0] for p, _ in OTHER_FILES + FILLER})
        for d in dirs:
            disk.mkdir(d)
        files = [(p, rnd(n, zlib.crc32(p.encode()) & 0xffff)) for p, n in OTHER_FILES]
        if layout == CLEAN:
            disk.put(DST, old_loader())
            for p, data in files:
                disk.put(p, data)
        elif layout == 'with holes':
            for p, n in FILLER:
                disk.put(p, rnd(n, n))
            for p, data in files[:7]:
                disk.put(p, data)
            disk.put(DST, old_loader())
            for p, data in files[7:]:
                disk.put(p, data)
            for p, _ in FILLER:
                assert disk.unlink(p) == 0
        else:
            raise ValueError(layout)
    for p, data in extra:
        if '/' in p[1:]:
            disk.mkdir(p.rsplit('/', 1)[0])
        disk.put(p, data)
    disk.mount()
    return disk.walk('/')


# ------------------------------------------------------------------ file and snapshot state
def file_state(disk, path, known):
    r, data, size = disk.get(path)
    if r == F.FR_NO_FILE:
        return 'none'
    if r:
        return 'error FR%d' % r
    if size == 0:
        return 'empty'
    for name, f in known.items():
        if data == f:
            return name
    for name, f in known.items():
        if len(data) < len(f) and f.startswith(data):
            return 'truncated %s %d/%d' % (name, len(data), len(f))
    return 'other %d B' % len(data)


def copy_state(disk, path):
    """State of a loader copy ("two copies") by the check_copy check."""
    r, data, size = disk.get(path)
    if r == F.FR_NO_FILE:
        return 'none'
    if r:
        return 'error FR%d' % r
    if size == 0:
        return 'empty'
    no = check_copy(r, data, size)
    return 'valid #%d' % no if no is not None else 'invalid %d B' % size


def others_intact(disk, others):
    """All other files are readable and match. -> list of damaged ones."""
    bad = []
    for p, data in others.items():
        r, got, size = disk.get(p)
        if r or got != data:
            bad.append(p)
    return bad


# ------------------------------------------------------------------ "one copy" variant: installer commands
def one_copy_commands(new, max_req=MAX_REQ_R7J):
    """(spec step, label, code, data) — as install_q1.install_launcher + client.file_write + place."""
    c = [('1-2', 'FILE_CRC ' + DST, F.C_FILE_CRC, F.p_path(DST)),
         ('1-2', 'FILE_READ ' + DST, F.C_FILE_READ, struct.pack('<II', 0, 65536) + F.p_path(DST))]
    for i, pl in enumerate(F.file_write_payloads(TMP, new, max_req)):
        c.append(('3', 'FILE_WRITE .new #%d' % i, F.C_FILE_WRITE, pl))
    c += [('3', 'FILE_CRC .new', F.C_FILE_CRC, F.p_path(TMP)),
          ('6-7', 'FILE_RENAME .new → ' + DST, F.C_FILE_RENAME, F.p_path(TMP) + F.p_path(DST)),
          ('8', 'FILE_CRC ' + DST, F.C_FILE_CRC, F.p_path(DST)),
          ('8', 'FILE_CRC .new (absent)', F.C_FILE_CRC, F.p_path(TMP))]
    return c


EXPECT_ST = {'FILE_CRC .new (absent)': 8}   # E_STATE "no such file" — .new deleted


def run_installer(disk, new, max_req=MAX_REQ_R7J):
    """Full installer pass from scratch (like a repeat after a cut). -> None or error text."""
    disk.mount()
    st, out, _ = disk.cmd(F.C_FILE_CRC, F.p_path(DST))
    if st == 0 and out == struct.pack('<II', len(new), F.crc(new)):
        return None                                           # "already installed"
    for step, label, code, pl in one_copy_commands(new, max_req)[2:]:
        st, out, text = disk.cmd(code, pl)
        if st != EXPECT_ST.get(label, 0):
            return '%s: status %d %s' % (label, st, text)
    return None


def run_one_copy(disk, new):
    """Run the procedure with the journal. -> (writes: [(step, command label, phase)], command boundaries [(k, label)])."""
    disk.mount()
    disk.journal_start()
    marks, labels = [(0, 'before start')], []
    for step, label, code, pl in one_copy_commands(new):
        k0 = disk.journal_len()
        if code == F.C_FILE_RENAME:
            # length of the "copy" phase (step 6): a run of copy_checked + valid_program on a scratch layer of the same state
            disk.journal_stop()
            disk.scratch_begin()
            assert disk.valid_program(TMP, 0) and disk.copy_checked(TMP, DST) and disk.valid_program(DST, 0)
            copy_secs = disk.scratch_secs()
            disk.scratch_rollback()
            disk.mount()
            _resume_journal(disk, k0)
        st, out, text = disk.cmd(code, pl)
        assert st == EXPECT_ST.get(label, 0), (label, st, text)
        k1 = disk.journal_len()
        for k in range(k0, k1):
            phase = ''
            if code == F.C_FILE_RENAME:
                assert [disk.journal_sec(j) for j in range(k0, k0 + len(copy_secs))] == copy_secs
                phase = 'copy' if k - k0 < len(copy_secs) else 'delete .new'
                step = '6' if phase == 'copy' else '7'
            labels.append((step, label, phase))
        marks.append((k1, label))
    disk.journal_stop()
    return labels, marks


def _resume_journal(disk, k0):
    """After the scratch run the journal writes again, continuing from k0 records (the image is already in this state)."""
    disk.L.l0_journal_resume.argtypes = []
    disk.L.l0_journal_resume()
    assert disk.journal_len() == k0


# ------------------------------------------------------------------ "two copies" variant: model from the text of the loader spec
def check_copy(r, data, size):
    """Check of a copy by the small stage — per the text of the spec: "header, length, sum". Installation number — from the descriptor model.
    NOT checked (not in the text): header version, load address (an open spec question), entry point beyond "< length"."""
    if r or len(data) != size or size < 32 + 12:
        return None
    magic, ver, load, n, entry, s = struct.unpack_from('<6I', data)
    if magic != mkplugin.MAGIC or n != size - 32 or n == 0 or n & 3 or entry >= n:
        return None
    if mkplugin.word_sum(data[32:]) != s or data[32:36] != DESC:
        return None
    return struct.unpack_from('<I', data, 36)[0]


def choose_copy(disk, finger):
    """Per the spec: the valid one with the larger number; a finger on the screen — the valid one with the smaller. None at all — None (stock firmware per the spec).
    Equal numbers are not covered by the text -> 'AMBIGUOUS'."""
    c = []
    for name, path in (('A', A), ('B', B)):
        no = check_copy(*disk.get(path))
        if no is not None:
            c.append((no, name))
    if not c:
        return None
    v = (min if finger else max)(c)[0]
    names = [n for no, n in c if no == v]
    return names[0] if len(names) == 1 else 'AMBIGUOUS'


def two_copy_steps(disk, new, target, max_req=MAX_REQ_R7J):
    """Model of the spec procedure for "two copies": step 3 — writing NEW.BIN in chunks as FILE_WRITE; step 4 — check (without writing);
    step 6 — copy_checked(NEW.BIN -> non-running copy) and re-check; step 7 — deletion of NEW.BIN. Generator of (step, label)."""
    for i, pl in enumerate(F.file_write_payloads(NEW2, new, max_req)):
        off, fresh = struct.unpack_from('<IB', pl)
        assert disk.model_write_chunk(NEW2, off, fresh, pl[5 + len(F.p_path(NEW2)):]) == 0
        yield '3', 'write NEW.BIN #%d' % i
    assert check_copy(*disk.get(NEW2)) is not None
    yield '4', 'check NEW.BIN'
    assert disk.copy_checked(NEW2, target) and check_copy(*disk.get(target)) is not None
    yield '6', 'copy NEW.BIN -> ' + target
    assert disk.unlink(NEW2) == 0
    yield '7', 'delete NEW.BIN'


def run_two_copy(disk, new, target):
    """Run the model with the journal. -> (writes, boundaries)."""
    disk.mount()
    disk.journal_start()
    marks, labels = [(0, 'before start')], []
    for step, label in two_copy_steps(disk, new, target):
        labels += [(step, label, '')] * (disk.journal_len() - len(labels))
        marks.append((disk.journal_len(), label))
    disk.journal_stop()
    return labels, marks


# ------------------------------------------------------------------ snapshot enumeration
def eval_snapshot(disk, k, known, others, recover, torn=None, touch=True):
    """Snapshot k (or a "torn" write k): power-on without and with a touch, file state, FS, recovery."""
    if torn is None:
        disk.goto(k)
    else:
        disk.torn(k, torn)
    disk.mount()
    out, log = S0.boot(disk, known)
    touch, _ = S0.boot(disk, known, touch=True) if touch else ('—', None)   # a touch does not open the file: the outcome does not depend on the disk
    row = dict(k=k, boot=out, touch=touch, dst=file_state(disk, DST, known), tmp=file_state(disk, TMP, known),
               others=others_intact(disk, others), fsck=F.fsck(disk))
    if recover:
        row['recover'] = recover(disk, out)
    return row


def recover_one_copy(old, new):
    """Recovery per the loader spec, "one copy" variant: the stage stayed in the stock firmware -> "USB connect" -> the old file from the PC
    (MODEL: a FatFs write, not by the PC driver); the loader started -> repeat of the installation with its commands. -> outcome after recovery."""
    def rec(disk, out):
        disk.scratch_begin()
        try:
            disk.mount()
            if out == S0.STOCK:
                disk.put(DST, old)
                how = 'USB connect → old'
            else:
                err = run_installer(disk, new)
                if err:
                    return 'repeat: ' + err
                how = 'installation repeat'
            disk.mount()
            res, _ = S0.boot(disk, {'old': old, 'new': new})
            return '%s → %s' % (how, res)
        finally:
            disk.scratch_rollback()
    return rec


def recover_link(new):
    """Link cut without power loss: the loader in memory keeps running; the installer repeats the installation from the start."""
    def rec(disk, out):
        disk.scratch_begin()
        try:
            err = run_installer(disk, new)
            if err:
                return 'repeat: ' + err
            disk.mount()
            return 'repeat → ' + file_state(disk, DST, {'new': new})
        finally:
            disk.scratch_rollback()
    return rec


TORN = {'0xFF': b'\xff' * 512, '0x00': b'\0' * 512}
