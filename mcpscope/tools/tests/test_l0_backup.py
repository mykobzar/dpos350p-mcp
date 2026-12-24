"""L0-V tests without the device: a synthetic FAT16 image (mtools), fake sysfs/proc. Run:
pytest --basetemp ~/dpos-data/scratch/mcpscope/L0/c-pytest mcpscope/tools/tests
"""
import ast
import hashlib
import os
import shutil
import stat
import struct
import subprocess
import sys
import types

import pytest

TOOLS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
sys.path.insert(0, TOOLS)
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from l0_scan import ALLOWED_IMPORTS, scan_source  # noqa: E402
import l0_backup as lb  # noqa: E402
from l0 import fat16, known, readio, safety  # noqa: E402

pytestmark = pytest.mark.skipif(not shutil.which("mformat"), reason="no mtools")

LAUNCHER = b"L" * 5000
BARE = b"B" * 70000


SOURCES = {}


def register_source(path):
    """The source is a read-only file; we remember sha256, mtime, size: after the test they must match."""
    os.chmod(path, 0o444)
    st = os.stat(path)
    SOURCES[path] = (hashlib.sha256(open(path, "rb").read()).hexdigest(), st.st_mtime_ns, st.st_size)


@pytest.fixture(autouse=True)
def guard_sources():
    """Common fixture: all synthetic images (make_image) — mode 0444; after the test the sum and the time are unchanged."""
    SOURCES.clear()
    yield
    for path, (sha, mt, sz) in SOURCES.items():
        st = os.stat(path)
        assert stat.S_IMODE(st.st_mode) == 0o444, f"{path}: source permissions changed"
        assert (st.st_mtime_ns, st.st_size) == (mt, sz), f"{path}: source changed (time/size)"
        assert hashlib.sha256(open(path, "rb").read()).hexdigest() == sha, f"{path}: source changed (sha256)"


def make_image(path, files, size_mb=33):
    """MBR + FAT16 partition at offset 1 MiB; files: {path: bytes}."""
    with open(path, "wb") as f:
        f.truncate(size_mb << 20)
    img = f"{path}@@1M"
    subprocess.run(["mformat", "-i", img, "-T", str((size_mb - 1) * 2048 - 80), "-c", "4", "-r", "32", "::"], check=True,
                   capture_output=True)
    d = os.path.dirname(path)
    for name, data in files.items():
        parts = name.strip("/").split("/")
        for i in range(1, len(parts)):
            subprocess.run(["mmd", "-i", img, "::/" + "/".join(parts[:i])], capture_output=True)
        tmp = os.path.join(d, "src.tmp")
        open(tmp, "wb").write(data)
        subprocess.run(["mcopy", "-i", img, tmp, "::" + name], check=True, capture_output=True)
    with open(path, "r+b") as f:  # MBR: one partition of type 0x06
        e = bytearray(16)
        e[4] = 0x06
        struct.pack_into("<II", e, 8, 2048, (size_mb - 1) * 2048)
        f.seek(446)
        f.write(e)
        f.seek(510)
        f.write(b"\x55\xaa")
    register_source(path)


def good_files(cal=b"C" * 1524):
    return {"/DPOSMCP.BIN": LAUNCHER, "/apps/BARE.BIN": BARE, "/fpga/0000C2DA.bin": b"F" * 3000,
            "/cal/00112233445566778899AABBCCDDEEFF_0000C2DA.cal": cal, "/Captures/long name file.txt": b"x" * 10}


@pytest.fixture
def known_sums(monkeypatch):
    """Substitute the known sums with the sums of the synthetic files."""
    sha = lambda b: hashlib.sha256(b).hexdigest()  # noqa: E731
    k = {"/DPOSMCP.BIN": ("loader", {sha(LAUNCHER): "x"}), "/apps/BARE.BIN": ("bare", {sha(BARE): "x"}),
         "/fpga/0000C2DA.bin": ("FPGA design", {sha(b"F" * 3000): "x"}),
         "/cal/00112233445566778899AABBCCDDEEFF_0000C2DA.cal": ("cal", {sha(b"C" * 1524): "a", sha(b"D" * 2072): "b"})}
    monkeypatch.setattr(known, "KNOWN", k)


def test_known_data_consistent_with_s6():
    for path, (pre, suf) in known.S6_TRUNCATED.items():
        (sha,) = known.KNOWN[path][1].keys()
        assert sha.startswith(pre) and sha.endswith(suf)


def test_fat16_parse_matches_mtools(tmp_path):
    img = str(tmp_path / "d.img")
    make_image(img, good_files())
    fd = os.open(img, os.O_RDONLY)
    size = os.fstat(fd).st_size
    fs = fat16.Fat16(readio.PreadReader(fd, size), size)
    got = {e.path: fs.read_chain(e.cluster, e.size, e.path) for e in fs.walk()}
    os.close(fd)
    assert got == good_files()


def test_double_read_ok_and_ledger(tmp_path, known_sums):
    img = str(tmp_path / "d.img")
    make_image(img, good_files())
    out = str(tmp_path / "out")
    assert lb.run(img, out, 8, direct=False) == 0
    assert open(f"{out}/files/apps/BARE.BIN", "rb").read() == BARE
    assert hashlib.sha256(open(f"{out}/disk.img", "rb").read()).hexdigest() == hashlib.sha256(open(img, "rb").read()).hexdigest()
    sums = open(f"{out}/SHA256SUMS").read()
    assert subprocess.run(["sha256sum", "-c", "--quiet", "SHA256SUMS"], cwd=out).returncode == 0
    assert "disk.img" in sums and "L0-LEDGER.md" in os.listdir(out)


def test_known_mismatch_reported_not_fixed(tmp_path, known_sums):
    img = str(tmp_path / "d.img")
    make_image(img, good_files(cal=b"Z" * 1600))  # the calibration does not equal any known copy
    out = str(tmp_path / "out")
    assert lb.run(img, out, 8, direct=False) == 3
    assert os.path.exists(f"{out}/files/cal/00112233445566778899AABBCCDDEEFF_0000C2DA.cal")  # copied as is


def test_second_read_differs_stops(tmp_path, known_sums, monkeypatch):
    img = str(tmp_path / "d.img")
    make_image(img, good_files())
    real = readio.iter_chunks
    calls = {"n": 0}

    def flaky(fd, size, direct, chunk=readio.CHUNK):
        calls["n"] += 1
        for off, mv in real(fd, size, direct, chunk):
            if calls["n"] == 2 and off == 0:
                mv = bytearray(mv)
                mv[100] ^= 1  # the second read "returned" a different byte
            yield off, mv
    monkeypatch.setattr(readio, "iter_chunks", flaky)
    out = str(tmp_path / "out")
    assert lb.run(img, out, 8, direct=False) == 2
    assert not os.path.exists(f"{out}/L0-LEDGER.md")  # the success ledger is not written


def test_file_level_read_differs_stops(tmp_path, known_sums, monkeypatch):
    img = str(tmp_path / "d.img")
    make_image(img, good_files())
    real, n = lb.walk_and_hash, {"n": 0}

    def flaky(path, size, *rest):
        a, b = real(path, size, *rest)
        n["n"] += 1
        if n["n"] == 2:
            a = dict(a)
            k = "/DPOSMCP.BIN"
            a[k] = (a[k][0], "0" * 64, a[k][2])
        return a, b
    monkeypatch.setattr(lb, "walk_and_hash", flaky)
    assert lb.run(img, str(tmp_path / "out"), 8, direct=False) == 2


def test_battery_rules(tmp_path):
    with pytest.raises(lb.Stop):
        lb.Battery(None)
    with pytest.raises(lb.Stop):
        lb.Battery(1)
    t = [0.0]
    b = lb.Battery(6, ask=None, clock=lambda: t[0])
    t[0] = 601
    with pytest.raises(lb.Stop):
        b.tick("x")  # 10 min have passed, nobody to ask
    b2 = lb.Battery(6, ask=lambda q: "50", clock=lambda: t[0])
    t[0] = 1300
    b2.tick("x")
    assert [e["level"] for e in b2.log] == [6, 5]


# --- device checks: fake sysfs / proc -----------------------------------------------------------
def fake_sys(tmp, ro="1", part_ro="1", ids=("0483", "5720"), size=262144, mounted=None, writer=None):
    sysfs, proc, dev = tmp / "sys", tmp / "proc", tmp / "dev"
    usb = sysfs / "devices" / "usb1" / "1-1"
    (usb / "host" / "block" / "sdx" / "sdx1").mkdir(parents=True)
    (usb / "idVendor").write_text(ids[0])
    (usb / "idProduct").write_text(ids[1])
    (sysfs / "block").mkdir(parents=True)
    disk = usb / "host" / "block" / "sdx"
    os.symlink(disk, sysfs / "block" / "sdx")
    (disk / "ro").write_text(ro)
    (disk / "size").write_text(str(size))
    (disk / "holders").mkdir()
    (disk / "sdx1" / "ro").write_text(part_ro)
    (disk / "sdx1" / "holders").mkdir()
    (proc / "self").mkdir(parents=True)
    (proc / "self" / "mountinfo").write_text(
        "29 1 259:1 / / rw - ext4 /dev/nvme0n1p1 rw\n" + (f"40 29 8:1 / /mnt rw - vfat /dev/{mounted} rw\n" if mounted else ""))
    dev.mkdir()
    (dev / "sdx").write_text("")
    if writer is not None:
        p = proc / "123"
        (p / "fd").mkdir(parents=True)
        (p / "fdinfo").mkdir()
        os.symlink(dev / "sdx", p / "fd" / "5")
        (p / "fdinfo" / "5").write_text(f"pos:\t0\nflags:\t{writer:o}\n")
    return str(sysfs), str(proc), str(dev), str(dev / "sdx")


def blk(_):
    return types.SimpleNamespace(st_mode=stat.S_IFBLK | 0o640)


def pf(tmp, **kw):
    s, p, d, dev = fake_sys(tmp, **kw)
    return safety.preflight_block(dev, s, p, d, stat_fn=blk)


def test_preflight_ok(tmp_path):
    assert pf(tmp_path)["usb_id"] == ("0483", "5720")


@pytest.mark.parametrize("kw,msg", [
    ({"ro": "0"}, "setro"), ({"part_ro": "0"}, "partition"), ({"ids": ("1234", "5720")}, "Wrong disk"),
    ({"mounted": "sdx1"}, "mounted"), ({"size": 100}, "size"),
    ({"writer": os.O_RDWR}, "not read-only"), ({"writer": os.O_WRONLY}, "not read-only")])
def test_preflight_refuses(tmp_path, kw, msg):
    with pytest.raises(safety.Refuse, match=msg):
        pf(tmp_path, **kw)


def test_preflight_reader_is_not_a_writer(tmp_path):
    pf(tmp_path, writer=os.O_RDONLY)  # opened read-only — allowed


def test_not_a_block_device_refused(tmp_path):
    s, p, d, dev = fake_sys(tmp_path)
    with pytest.raises(safety.Refuse, match="not a block device"):
        safety.preflight_block(dev, s, p, d)  # real stat: a regular file


def test_fd_opened_not_read_only_refused(tmp_path):
    f = tmp_path / "f"
    f.write_bytes(b"0" * 512)
    fd = os.open(f, os.O_RDWR)
    try:
        with pytest.raises(readio.ReadError, match="not read-only"):
            readio.assert_read_only_fd(fd)
    finally:
        os.close(fd)
    fd, _ = readio.open_ro(str(f), direct=False)
    readio.assert_read_only_fd(fd)
    os.close(fd)


def test_recheck_detects_changes(tmp_path):
    s, p, d, dev = fake_sys(tmp_path)
    rep = safety.preflight_block(dev, s, p, d, stat_fn=blk)
    safety.recheck_after(dev, rep, s, p)
    open(f"{s}/block/sdx/ro", "w").write("0")
    with pytest.raises(safety.Refuse):
        safety.recheck_after(dev, rep, s, p)


EXPECTED_CLOSURE = ["l0/__init__.py", "l0/fat16.py", "l0/known.py", "l0/readio.py", "l0/safety.py", "l0_backup.py"]


def l0_modules():
    """Import closure of the backup script: starting from l0_backup.py, by parsing import/from-import, all modules
    from mcpscope/tools/ that it includes directly or indirectly are collected (other modules in l0/ are not part of it)."""
    todo, seen = ["l0_backup.py"], []
    while todo:
        rel = todo.pop()
        if rel in seen:
            continue
        seen.append(rel)
        for n in ast.walk(ast.parse(open(os.path.join(TOOLS, rel)).read())):
            names = []
            if isinstance(n, ast.Import):
                names = [a.name for a in n.names]
            elif isinstance(n, ast.ImportFrom) and n.level == 0 and n.module:
                names = [n.module] + [f"{n.module}.{a.name}" for a in n.names]
            for nm in names:
                path = nm.replace(".", "/")
                for cand in (path + ".py", path + "/__init__.py"):
                    if os.path.isfile(os.path.join(TOOLS, cand)):
                        todo.append(cand)
                        if "/" in cand and not cand.endswith("__init__.py"):  # the package is included together with the module
                            todo.append(cand.split("/")[0] + "/__init__.py")
    return [os.path.join(TOOLS, r) for r in sorted(seen)]


def test_import_closure_is_expected():
    """A new import in the backup script (or another l0/ module in its closure) will not go unnoticed."""
    got = sorted(os.path.relpath(f, TOOLS) for f in l0_modules())
    assert got == EXPECTED_CLOSURE


def test_no_write_path_in_code():
    """Allow-list scanner (tests/l0_scan.py) over the import closure of l0_backup.py."""
    for fn in l0_modules():
        rel = os.path.relpath(fn, TOOLS)
        assert scan_source(open(fn).read(), rel) == [], rel
    # ioctl constants — exactly the reading ones
    assert readio.BLKROGET == 0x125E and readio.BLKGETSIZE64 == 0x80081272


RB = "    fd, is_direct = readio.open_ro(src_path, direct)"
MUTATIONS = [  # (module, where, what to insert) — independent insertions and earlier ones
    ("l0_backup.py", RB, '    open(src_path, "r+b")\n' + RB),
    ("l0_backup.py", RB, '    open(src_path, mode="ab")\n' + RB),
    ("l0_backup.py", RB, '    open(src_path, **{"mode": "r+b"})\n' + RB),
    ("l0_backup.py", RB, '    o = open\n    o(src_path, "r+b")\n' + RB),
    ("l0_backup.py", RB, '    m = "r+b"\n    open(src_path, m)\n' + RB),
    ("l0_backup.py", RB, '    shutil.copyfile(out_img, src_path)\n' + RB),
    ("l0_backup.py", "import os\n", "import os\nimport shutil\n"),
    ("l0_backup.py", RB, '    import io\n    io.FileIO(src_path, "r+")\n' + RB),
    ("l0_backup.py", RB, '    import pathlib\n    pathlib.Path(src_path).open("r+b")\n' + RB),
    ("l0_backup.py", RB, '    import pathlib\n    pathlib.Path(src_path).write_bytes(b"x")\n' + RB),
    ("l0_backup.py", RB, '    import builtins\n    builtins.open(src_path, "wb")\n' + RB),
    ("l0_backup.py", RB, '    os.fdopen(fd, "wb")\n' + RB),
    ("l0_backup.py", RB, '    os.write(fd, b"x")\n' + RB),
    ("l0_backup.py", RB, '    os.writev(fd, [b"x"])\n' + RB),
    ("l0_backup.py", RB, '    os.posix_fallocate(fd, 0, 1)\n' + RB),
    ("l0_backup.py", RB, '    getattr(os, "pwr" + "ite")(fd, b"x", 0)\n' + RB),
    ("l0_backup.py", RB, '    __import__("subprocess")\n' + RB),
    ("l0_backup.py", RB, '    eval("1")\n' + RB),
    ("l0_backup.py", RB, '    exec("1")\n' + RB),
    ("l0_backup.py", RB, '    from fcntl import ioctl\n' + RB),
    ("l0_backup.py", RB, '    import fcntl as F\n    F.ioctl(fd, 0x125D, b"")\n' + RB),
    ("l0_backup.py", RB, '    import mmap\n' + RB),
    ("l0/readio.py", "flags = os.O_RDONLY | os.O_CLOEXEC", "flags = os.O_RDONLY | os.O_CLOEXEC\n    flags |= os.O_RDWR"),
    ("l0/readio.py", "flags = os.O_RDONLY | os.O_CLOEXEC", "flags = os.O_RDONLY | os.O_CLOEXEC | 2"),
    ("l0/readio.py", "return os.open(path, flags), False", "return os.open(path, flags | 2), False"),
    ("l0/readio.py", "return os.open(path, flags), False", "return os.open(path, os.O_RDONLY | 2), False"),
    ("l0/readio.py", "fcntl.ioctl(fd, BLKROGET, buf)", "fcntl.ioctl(fd, BLKROSET, buf)"),
    ("l0/readio.py", "buf = mmap.mmap(-1, chunk)", "buf = mmap.mmap(fd, chunk, prot=mmap.PROT_WRITE)"),
    ("l0/fat16.py", "import struct", "import struct, os\nX = os.O_WRONLY"),
    ("l0/fat16.py", "import struct", "import struct\nimport shutil"),
    ("l0/safety.py", "import os\n", "import os\nimport subprocess\n"),
    ("l0/known.py", "def lookup(path):", "def lookup(path):\n    open(path, 'w')"),
    ("l0/known.py", "def lookup(path):", "def lookup(path):\n    s = getattr(path, '__class__')"),
]


@pytest.mark.parametrize("mod,old,new", MUTATIONS)
def test_scanner_catches_mutations(mod, old, new):
    """Independent insertions and earlier ones: each is caught by the allow-list (on the unchanged text — no violations)."""
    src = open(os.path.join(TOOLS, mod)).read()
    assert scan_source(src, mod) == []
    assert old in src
    assert scan_source(src.replace(old, new, 1), mod) != []


def test_o_direct_path(tmp_path, known_sums):
    img = str(tmp_path / "d.img")
    make_image(img, good_files())
    assert lb.run(img, str(tmp_path / "out"), 8, direct=True) == 0


def test_device_mode_end_to_end(tmp_path, known_sums, monkeypatch):
    """--device mode on a synthetic "device" (file + fake sysfs/proc): checks before, re-check after."""
    monkeypatch.setattr(safety, "MIN_SIZE", 1 << 20)  # the synthetic image is small (33 MiB)
    s, p, d, dev = fake_sys(tmp_path, size=33 * 2048)
    make_image(dev, good_files())
    monkeypatch.setattr(readio, "blk_readonly_flag", lambda fd: 1)
    out = str(tmp_path / "out")
    rc = lb.run(dev, out, 8, device=dev, direct=False, sysfs=s, proc=p, devdir=d, stat_fn=blk)
    assert rc == 0
    # the disk became writable during the read -> the re-check after the read refuses
    monkeypatch.setattr(readio, "blk_readonly_flag", lambda fd: 0)
    out2 = str(tmp_path / "out2")
    with pytest.raises(safety.Refuse, match="BLKROGET"):  # refusal like the other refusals before reading (code 1 in main)
        lb.run(dev, out2, 8, device=dev, direct=False, sysfs=s, proc=p, devdir=d, stat_fn=blk)
    assert not os.path.exists(out2)  # the result folder was not created


def test_nonempty_out_refused(tmp_path, known_sums):
    img = str(tmp_path / "d.img")
    make_image(img, good_files())
    out = tmp_path / "out"
    out.mkdir()
    (out / "x").write_text("1")
    with pytest.raises(safety.Refuse):
        lb.run(img, str(out), 8, direct=False)


def test_relative_out_refused_before_any_read(tmp_path, known_sums, monkeypatch):
    img = str(tmp_path / "d.img")
    make_image(img, good_files())
    monkeypatch.chdir(tmp_path)
    called = []
    monkeypatch.setattr(readio, "iter_chunks", lambda *a, **k: called.append(1))
    with pytest.raises(safety.Refuse, match="absolute"):
        lb.run(img, "rel_out", 8, direct=False)
    assert not called and not os.path.exists(tmp_path / "rel_out")


def test_direct_unavailable_refused_before_read(known_sums, monkeypatch, tmp_path):
    img = str(tmp_path / "d.img")
    make_image(img, good_files())
    real = os.open

    def no_direct(path, flags, *a, **k):
        if flags & os.O_DIRECT:
            raise OSError(22, "Invalid argument")
        return real(path, flags, *a, **k)
    monkeypatch.setattr(os, "open", no_direct)
    with pytest.raises(safety.Refuse, match="O_DIRECT"):
        lb.run(img, str(tmp_path / "out"), 8, direct=True)
    assert not os.path.exists(tmp_path / "out")


def test_no_free_space_refused_before_read(tmp_path, known_sums, monkeypatch):
    img = str(tmp_path / "d.img")
    make_image(img, good_files())
    monkeypatch.setattr(os, "statvfs", lambda p: types.SimpleNamespace(f_bavail=1, f_frsize=1 << 20))
    with pytest.raises(safety.Refuse, match="not enough space"):
        lb.run(img, str(tmp_path / "out"), 8, direct=False)
    assert not os.path.exists(tmp_path / "out")


def test_name_starting_with_0x05(tmp_path):
    img = str(tmp_path / "d.img")
    make_image(img, {"/x.bin": b"1" * 10})
    # rename the short name: first byte of the X.BIN entry -> 0x05 (as a name starting with 0xE5 is stored)
    os.chmod(img, 0o644)
    with open(img, "r+b") as f:  # editing the SYNTHETIC image in the test
        raw = f.read()
        k = raw.find(b"X       BIN")
        assert k > 0
        f.seek(k)
        f.write(b"\x05")
    register_source(img)
    fd = os.open(img, os.O_RDONLY)
    size = os.fstat(fd).st_size
    fs = fat16.Fat16(readio.PreadReader(fd, size), size)
    names = [e.path for e in fs.walk()]
    os.close(fd)
    assert len(names) == 1 and names[0].startswith("/\u00e5") or names[0].startswith("/\u03c3")  # cp437: 0xE5 = σ
    assert "\x05" not in names[0]


def test_battery_asked_during_file_phase(tmp_path, known_sums):
    img = str(tmp_path / "d.img")
    make_image(img, good_files())
    t = [0.0]

    class B(lb.Battery):
        def tick(self, where):
            if where == "files":
                t[0] = 1e6  # "10 min have passed" in the files phase
            super().tick(where)
    asked = []
    orig = lb.Battery
    lb.Battery = lambda *a, **k: B(a[0], lambda q: asked.append(q) or "60", lambda: t[0])
    try:
        assert lb.run(img, str(tmp_path / "out"), 8, direct=False) == 0
    finally:
        lb.Battery = orig
    assert any("files" in q for q in asked)
