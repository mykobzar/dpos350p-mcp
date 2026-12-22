"""Checks "the PC will not write a single byte to the device disk" before the first read. Only reads sysfs and /proc.

The sysfs/proc roots are substituted in tests. Mounts nothing, changes no flags, starts no programs.
"""
import os
import stat

USB_ID = ("0483", "5720")   # V3S Disk: ✅ lsusb 2026-11-15
MIN_SIZE = 64 << 20
MAX_SIZE = 1 << 30           # disk 128 MB (per the disk spec); the exact size is not named in the sources ❓ — taken from the device


class Refuse(Exception):
    """Refusal: the reason and what the person should do. The script "fixes" nothing."""


def _rd(path):
    try:
        with open(path) as f:
            return f.read().strip()
    except OSError:
        return None


def block_name(dev):
    return os.path.basename(os.path.realpath(dev))


def usb_ids(name, sysfs="/sys"):
    """idVendor/idProduct of the nearest USB ancestor of the block disk (or None)."""
    p = os.path.realpath(f"{sysfs}/block/{name}")
    while p and p != "/" and p != os.path.dirname(p):
        v, pr = _rd(p + "/idVendor"), _rd(p + "/idProduct")
        if v and pr:
            return v.lower(), pr.lower()
        p = os.path.dirname(p)
    return None


def find_candidates(sysfs="/sys"):
    """Disks with USB ID 0483:5720 (enumeration only, nothing is opened)."""
    out = []
    try:
        names = sorted(os.listdir(f"{sysfs}/block"))
    except OSError:
        return out
    for n in names:
        if usb_ids(n, sysfs) == USB_ID:
            out.append(n)
    return out


def partitions(name, sysfs="/sys"):
    base = f"{sysfs}/block/{name}"
    try:
        return sorted(d for d in os.listdir(base) if d.startswith(name) and os.path.isdir(f"{base}/{d}"))
    except OSError:
        return []


def mounted_sources(proc="/proc"):
    """Set of (device name, major:minor) from mountinfo."""
    names, majmin = set(), set()
    txt = _rd(f"{proc}/self/mountinfo") or ""
    for line in txt.splitlines():
        f = line.split()
        if len(f) < 10:
            continue
        majmin.add(f[2])
        if "-" in f:
            src = f[f.index("-") + 2] if len(f) > f.index("-") + 2 else ""
            names.add(os.path.basename(src))
    return names, majmin


def writers(name, proc="/proc", devdir="/dev"):
    """Processes holding the disk/partition open NOT read-only. Only own processes are visible (unless root).

    Returns (list of 'pid:fd', number of processes not available for inspection)."""
    targets = {name}
    bad, hidden = [], 0
    try:
        pids = [p for p in os.listdir(proc) if p.isdigit()]
    except OSError:
        return bad, hidden
    for pid in pids:
        fddir = f"{proc}/{pid}/fd"
        try:
            fds = os.listdir(fddir)
        except OSError:
            hidden += 1
            continue
        for fd in fds:
            try:
                tgt = os.readlink(f"{fddir}/{fd}")
            except OSError:
                continue
            b = os.path.basename(tgt)
            if os.path.dirname(tgt) in (devdir, "/dev") and any(b.startswith(t) for t in targets):
                info = _rd(f"{proc}/{pid}/fdinfo/{fd}") or ""
                for ln in info.splitlines():
                    if ln.startswith("flags:") and int(ln.split()[1], 8) & os.O_ACCMODE != os.O_RDONLY:
                        bad.append(f"{pid}:{fd}")
    return bad, hidden


def preflight_block(dev, sysfs="/sys", proc="/proc", devdir="/dev", stat_fn=os.stat):
    """All checks for a block device. Returns a dictionary for the ledger; on any doubt — Refuse."""
    name = block_name(dev)
    rep = {"device": dev, "name": name}
    st = stat_fn(dev)
    if not stat.S_ISBLK(st.st_mode):
        raise Refuse(f"{dev}: not a block device")
    if not os.path.isdir(f"{sysfs}/block/{name}"):
        raise Refuse(f"{dev}: the whole disk is needed (for example /dev/sda), not a partition")
    ids = usb_ids(name, sysfs)
    rep["usb_id"] = ids
    if ids != USB_ID:
        raise Refuse(f"{dev}: USB ID {ids}, expected {USB_ID[0]}:{USB_ID[1]} (V3S Disk). Wrong disk — not reading")
    ro = _rd(f"{sysfs}/block/{name}/ro")
    parts = partitions(name, sysfs)
    rep["partitions"] = parts
    if ro != "1":
        raise Refuse(f"{dev}: the kernel \"read-only\" flag is not set (sysfs ro={ro}). Do before reading: "
                     f"`sudo blockdev --setro {dev}` (the flag is cleared when the disk is disconnected)")
    for p in parts:
        if _rd(f"{sysfs}/block/{name}/{p}/ro") != "1":
            raise Refuse(f"partition {p}: sysfs ro != 1. Do: `sudo blockdev --setro /dev/{p}` (and for the whole disk; in one command: `sudo blockdev --setro {dev} /dev/{p}`)")
    names, majmin = mounted_sources(proc)
    all_names = {name, *parts}
    for n in all_names:
        if n in names:
            raise Refuse(f"{n} is mounted on a PC file system (mountinfo). Not reading. "
                         "A volume mounted for writing may already have received marks; unmount it (umount) and report")
        mm = _rd(f"{sysfs}/class/block/{n}/dev") or _rd(f"{sysfs}/block/{name}/{n}/dev") or _rd(f"{sysfs}/block/{n}/dev")
        if mm and mm in majmin:
            raise Refuse(f"{n} ({mm}) is listed in mountinfo")
    for n in all_names:
        h = f"{sysfs}/block/{name}/holders" if n == name else f"{sysfs}/block/{name}/{n}/holders"
        if os.path.isdir(h) and os.listdir(h):
            raise Refuse(f"{n}: the device has holders {os.listdir(h)} (device-mapper/md)")
    bad, hidden = writers(name, proc, devdir)
    rep["procs_not_visible"] = hidden
    if bad:
        raise Refuse(f"the device is open by another process not read-only: {bad}")
    sz = _rd(f"{sysfs}/block/{name}/size")
    if not sz or not (MIN_SIZE <= int(sz) * 512 <= MAX_SIZE):
        raise Refuse(f"{dev}: size {sz} sectors outside the expected 64 MiB…1 GiB")
    rep["sysfs_bytes"] = int(sz) * 512
    return rep


def recheck_after(dev, rep, sysfs="/sys", proc="/proc"):
    """Re-check after reading: the ro flag is in place, not mounted, the same size. Refuse on any change."""
    name = block_name(dev)
    if _rd(f"{sysfs}/block/{name}/ro") != "1":
        raise Refuse("after reading the ro flag is cleared")
    names, _ = mounted_sources(proc)
    if {name, *partitions(name, sysfs)} & names:
        raise Refuse("after reading the disk turned out to be mounted on a PC file system")
    sz = _rd(f"{sysfs}/block/{name}/size")
    if not sz or int(sz) * 512 != rep["sysfs_bytes"]:
        raise Refuse("after reading the disk size changed")
