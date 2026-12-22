#!/usr/bin/env python3
"""L0-V: take from the device disk to the PC a full image and all files, READ-ONLY, with sums.

The device disk appears on the PC when "USB connect" of the stock firmware is enabled on the device (V3S Disk, 0483:5720).
The script does NOT mount the file system into the PC kernel: it reads the whole block device (O_RDONLY) and parses FAT16 itself.
Writing towards the device is impossible in the code: the only opening of the device is l0/readio.open_ro (O_RDONLY).

  l0_backup.py --find                       show matching disks (0483:5720), opening nothing
  l0_backup.py --device /dev/sdX --check-only   safety checks only
  l0_backup.py --device /dev/sdX --battery N --out /ABSOLUTE/PATH    full run (N — percent 0..100 from the device screen, steps of 10 %)
  l0_backup.py --from-image FILE --battery N --out /ABSOLUTE/PATH    rehearsal on an image file (no device needed)

--out is mandatory and absolute only: the result location is given explicitly at launch (by default nothing is written).

Exit codes: 0 everything matched; 1 refusal before reading/launch error; 2 mismatch of two reads or read failure (STOP);
3 everything was read and written, but a file on the disk does not equal the known sum — the person decides what next.
"""
import argparse
import datetime
import hashlib
import json
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

from l0 import fat16, known, readio, safety  # noqa: E402

# Thresholds — only from the safety rules, item 19; none of our own:
BATT_HARD_MIN = 2    # item 19: "≥ 20 % — … enabling USB"; inside — steps 0..10 (of 10 %); below (10 % — stop the run and shut down carefully) — stop
BATT_EVERY_S = 600   # item 19: "check before the start and every 10 min"


def pct_to_steps(pct):
    """Percent from the screen (0..100) -> steps 0..10 of the internal check; out of range — as is (_put will refuse)."""
    return pct // 10 if isinstance(pct, int) and not isinstance(pct, bool) and 0 <= pct <= 100 else pct


class Stop(Exception):
    """Stop on a mismatch/read failure. Nothing is fixed."""


class Battery:
    """The battery cannot be read from the PC in "USB connect" (the device link is off there), so — from the person's words."""

    def __init__(self, first, ask=None, clock=time.monotonic):
        self.log = []
        self.clock, self.ask = clock, ask
        self._put(first, "before start")

    def _put(self, v, why):
        if not isinstance(v, int) or not 0 <= v <= 10:
            raise Stop(f"battery not read or outside 0..100 % ({v!r}) — stop (safety rule 19)")
        if v < BATT_HARD_MIN:
            raise Stop(f"battery {v * 10} % < {BATT_HARD_MIN * 10} % — stop (safety rule 19: 10 % — stop the run and shut down carefully)")
        self.log.append({"t": datetime.datetime.now().isoformat(timespec="seconds"), "level": v, "why": why})
        self.last = self.clock()

    def due(self):
        return self.clock() - self.last >= BATT_EVERY_S

    def tick(self, where):
        if not self.due():
            return
        if self.ask is None:
            raise Stop(f"10 min have passed since the battery check ({where}), nobody to ask — stop (safety rule 19)")
        v = self.ask(f"10 min have passed. Read the battery on the device (in percent, 0..100) [{where}]: ")
        try:
            v = pct_to_steps(int(v))
        except (TypeError, ValueError):
            v = None
        self._put(v, where)


def sha_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def progress(msg):
    print(msg, file=sys.stderr, flush=True)


def probe_source(source, direct, rep, device):
    """Open the source read-only and check by the descriptor: O_DIRECT (if needed), size, BLKROGET.
    Any refusal — safety.Refuse (like the other refusals before reading), the result folder is not created yet."""
    try:
        fd, _ = readio.open_ro(source, direct)
    except OSError as e:
        raise safety.Refuse(f"could not open {source} read-only: {e}") from e
    except readio.ReadError as e:
        raise safety.Refuse(str(e)) from e
    try:
        try:
            readio.assert_read_only_fd(fd)
            size = readio.dev_size(fd)
            ro = readio.blk_readonly_flag(fd) if device else None
        except (readio.ReadError, OSError) as e:
            raise safety.Refuse(str(e)) from e
        if device and rep.get("sysfs_bytes") != size:
            raise safety.Refuse(f"size by sysfs {rep.get('sysfs_bytes')} ≠ by ioctl {size}")
        if device and ro != 1:
            raise safety.Refuse("BLKROGET did not return 1: the \"read-only\" flag is not set on the device")
        rep["block_ro_ioctl"] = ro
    finally:
        os.close(fd)


def read_image(src_path, out_img, batt, rep, direct=True):
    """Two reads of the device. The first is saved to out_img, the second is compared with it byte by byte and by sha256."""
    fd, is_direct = readio.open_ro(src_path, direct)  # direct=True: without O_DIRECT a refusal (ReadError), not a silent fallback
    try:
        readio.assert_read_only_fd(fd)
        size = readio.dev_size(fd)
        rep["image_bytes"], rep["o_direct"] = size, is_direct
        readio.drop_cache(fd)
        t0 = time.monotonic()
        h1 = hashlib.sha256()
        with open(out_img, "xb") as out:
            last = -1
            for off, mv in readio.iter_chunks(fd, size, is_direct):
                h1.update(mv)
                out.write(mv)
                pct = off * 10 // size
                if pct != last:
                    last = pct
                    progress(f"  read 1: {pct * 10}%")
                    batt.tick("image, read 1")
        t1 = time.monotonic()
        readio.drop_cache(fd)
        h2 = hashlib.sha256()
        with open(out_img, "rb") as ref:
            last = -1
            for off, mv in readio.iter_chunks(fd, size, is_direct):
                h2.update(mv)
                want = ref.read(len(mv))
                if want != mv:
                    raise Stop(f"MISMATCH of two image reads near offset {off:#x}. The image of read 1 is left: {out_img}")
                pct = off * 10 // size
                if pct != last:
                    last = pct
                    progress(f"  read 2: {pct * 10}%")
                    batt.tick("image, read 2")
        t2 = time.monotonic()
        rep["image_sha256_read1"], rep["image_sha256_read2"] = h1.hexdigest(), h2.hexdigest()
        if h1.hexdigest() != h2.hexdigest():
            raise Stop("the sums of two image reads differ")
        rep["image_read_seconds"] = [round(t1 - t0, 1), round(t2 - t1, 1)]
        if sha_file(out_img) != h1.hexdigest():
            raise Stop("the sum of the image saved on the PC does not equal the read sum — PC write failure")
    finally:
        os.close(fd)


def walk_and_hash(path, size, batt=None):
    """FAT walk of the device/file and sha256 of each file. Ordinary read, the cache is dropped before the walk."""
    fd, _ = readio.open_ro(path, direct=False)
    try:
        readio.assert_read_only_fd(fd)
        readio.drop_cache(fd)
        fs = fat16.Fat16(readio.PreadReader(fd, size), size)
        res, blobs = {}, {}
        entries = fs.walk()
        if sum(e.size for e in entries) > (256 << 20):
            raise Stop("files on the disk exceed 256 MiB — not expected, stop")
        for e in entries:
            if batt:
                batt.tick("files")
            data = fs.read_chain(e.cluster, e.size, e.path)
            res[e.path] = (e.size, hashlib.sha256(data).hexdigest(), e.attr)
            blobs[e.path] = data
        return res, blobs
    finally:
        os.close(fd)


def safe_rel(path):
    parts = [p for p in path.split("/") if p]
    clean = []
    for p in parts:
        p2 = "".join(c if (c >= " " and c not in '\\:*?"<>|') else "_" for c in p)
        if p2 in ("", ".", ".."):
            raise Stop(f"invalid name in the disk directory: {path!r}")
        clean.append(p2)
    return os.path.join(*clean)


def extract(src_path, size, out_dir, image_path, rep, batt=None):
    """Files are read twice from the device and once from the saved image; all three sets of sums are equal."""
    a, blobs = walk_and_hash(src_path, size, batt)
    b, _ = walk_and_hash(src_path, size, batt)
    c, _ = walk_and_hash(image_path, size)
    if a != b:
        diff = sorted(p for p in set(a) | set(b) if a.get(p) != b.get(p))
        raise Stop(f"MISMATCH of two reads of files from the device: {diff[:5]}")
    if a != c:
        diff = sorted(p for p in set(a) | set(c) if a.get(p) != c.get(p))
        raise Stop(f"files from the device do not equal the files from the saved image: {diff[:5]}")
    root = os.path.join(out_dir, "files")
    seen = {}
    for p, data in blobs.items():
        rel = safe_rel(p)
        if rel.lower() in seen:
            raise Stop(f"two files with the same name ignoring case/after cleaning: {p!r} and {seen[rel.lower()]!r}")
        seen[rel.lower()] = p
        dst = os.path.join(root, rel)
        if os.path.commonpath([root, os.path.abspath(dst)]) != os.path.abspath(root):
            raise Stop(f"the path leaves the destination folder: {p!r}")
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        with open(dst, "xb") as f:
            f.write(data)
        if sha_file(dst) != a[p][1]:
            raise Stop(f"PC write failure: {dst}")
    return a


def write_ledger(out_dir, rep, files, verdicts, batt):
    lines = ["# L0: ledger of the device disk capture (read-only)", "",
             f"- date: {rep['started']}", f"- source: {rep['source']}", f"- image size: {rep.get('image_bytes')} B",
             f"- read mode: O_RDONLY, O_DIRECT={rep.get('o_direct')}", f"- image sha256 (read 1 = read 2): `{rep.get('image_sha256_read1')}`",
             f"- image read time, s (1st, 2nd): {rep.get('image_read_seconds')}",
             f"- script: sha256 `{rep['script_sha256']}`",
             f"- battery (from the person's words): " + "; ".join(f"{b['level'] * 10} % {b['why']} {b['t']}" for b in batt.log), "",
             "## Files (each read twice from the device and once from the saved image; the sums are equal)", "",
             "| path | size | sha256 | check against the known ones |", "|---|---|---|---|"]
    for p in sorted(files):
        sz, sha, _ = files[p]
        v, note = verdicts[p]
        lines.append(f"| {p} | {sz} | `{sha}` | {v}: {note} |")
    if rep["missing"]:
        lines += ["", "## MISSING on the disk (expected from the known list)", ""] + [f"- {m}" for m in rep["missing"]]
    open(os.path.join(out_dir, "L0-LEDGER.md"), "x").write("\n".join(lines) + "\n")
    with open(os.path.join(out_dir, "L0-ledger.json"), "x") as f:
        json.dump({"report": rep, "files": {p: {"size": v[0], "sha256": v[1]} for p, v in files.items()},
                   "verdicts": verdicts, "battery": batt.log}, f, ensure_ascii=False, indent=1, default=str)
    sums = ["%s  %s\n" % (rep["image_sha256_read1"], "disk.img")]
    for p in sorted(files):
        sums.append("%s  %s\n" % (files[p][1], "files/" + safe_rel(p).replace(os.sep, "/")))
    open(os.path.join(out_dir, "SHA256SUMS"), "x").write("".join(sums))


def run(source, out_dir, battery, device=None, ask=None, direct=True, sysfs="/sys", proc="/proc", devdir="/dev",
        stat_fn=os.stat, clock=time.monotonic):
    """Full run. Returns the exit code. device — path of the block device (None: rehearsal on a file)."""
    # Everything that can refuse — BEFORE the first read of the device.
    if not os.path.isabs(out_dir):
        raise safety.Refuse(f"--out must be an absolute path, got {out_dir!r}")
    out_dir = os.path.normpath(out_dir)
    batt = Battery(battery, ask, clock)
    rep = {"started": datetime.datetime.now().isoformat(timespec="seconds"), "source": source,
           "script_sha256": sha_file(os.path.abspath(__file__)), "missing": []}
    if device:
        rep.update(safety.preflight_block(device, sysfs, proc, devdir, stat_fn))
        need = rep["sysfs_bytes"]
    elif not os.path.isfile(source):
        raise safety.Refuse(f"{source}: not a regular file")
    else:
        need = os.path.getsize(source)
    if os.path.exists(out_dir) and os.listdir(out_dir):
        raise safety.Refuse(f"folder {out_dir} is not empty — not overwriting")
    probe = out_dir
    while not os.path.exists(probe):
        probe = os.path.dirname(probe)
    st = os.statvfs(probe)
    free = st.f_bavail * st.f_frsize
    if free < 2 * need + (64 << 20):  # image + files (not larger than the image) + margin
        raise safety.Refuse(f"not enough space on the PC: free {free} B, needed at least {2 * need + (64 << 20)} B")
    probe_source(source, direct, rep, device)  # opening and checks by the descriptor — before creating the result folder
    os.makedirs(out_dir, exist_ok=True)
    img = os.path.join(out_dir, "disk.img")
    try:
        read_image(source, img, batt, rep, direct)
        size = rep["image_bytes"]
        files = extract(source, size, out_dir, img, rep, batt)
        if device:
            safety.recheck_after(device, rep, sysfs, proc)
    except (Stop, readio.ReadError, fat16.FatError, safety.Refuse) as e:
        print(f"STOP: {e}\nNothing was fixed. Folder with what managed to be saved: {out_dir}", file=sys.stderr)
        return 2
    verdicts, bad = {}, False
    for p, (sz, sha, _) in files.items():
        verdicts[p] = known.verdict(p, sha)
        bad |= verdicts[p][0] == "DIFFERS"
    for k in known.KNOWN:
        if not any(p.lower() == k.lower() for p in files):
            rep["missing"].append(k)
            bad = True
    write_ledger(out_dir, rep, files, verdicts, batt)
    print(f"Image {size} B, sha256 {rep['image_sha256_read1']}\nFiles: {len(files)}. Ledger: {out_dir}/L0-LEDGER.md")
    for p in sorted(files):
        if verdicts[p][0] != "UNLISTED":
            print(f"  {verdicts[p][0]:8} {p}")
    for m in rep["missing"]:
        print(f"  MISSING  {m}")
    if bad:
        print("STOP: a file on the disk does not equal the known sum or is missing — do not go on to L1, the person decides.")
        return 3
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--find", action="store_true")
    ap.add_argument("--device")
    ap.add_argument("--from-image")
    ap.add_argument("--check-only", action="store_true")
    ap.add_argument("--battery", type=int, help="level in percent 0..100 read by the person on the device (steps of 10 %%)")
    ap.add_argument("--out", help="result folder: mandatory, absolute path (the location is given explicitly)")
    a = ap.parse_args(argv)
    if a.find:
        c = safety.find_candidates()
        print("\n".join("/dev/" + n for n in c) if c else "no 0483:5720 disks found")
        return 0
    if bool(a.device) == bool(a.from_image):
        ap.error("exactly one of --device / --from-image is needed")
    try:
        if a.check_only:
            if not a.device:
                ap.error("--check-only only with --device")
            rep = safety.preflight_block(a.device)
            print("Checks passed:", json.dumps(rep, ensure_ascii=False))
            return 0
        if a.battery is None:
            ap.error("--battery is mandatory (safety rule 19: not read — stop)")
        if not a.out or not os.path.isabs(a.out):
            ap.error("--out is mandatory and must be an absolute path")
        ask = (lambda q: input(q)) if sys.stdin.isatty() else None
        return run(a.device or a.from_image, a.out, pct_to_steps(a.battery), device=a.device, ask=ask, direct=bool(a.device))
    except (safety.Refuse, Stop) as e:
        print(f"REFUSAL: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
