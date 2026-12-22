"""Read-only FAT16 parsing over an object with read_at(off, n). The file system is NOT mounted into the PC kernel.

Capabilities: MBR partition table (or a volume without one), long names (LFN), subfolders, hidden/system files,
cluster chains with a check for loops and bad clusters. Anything unexpected — FatError, without "fixes".
"""
import struct


class FatError(Exception):
    pass


class Entry:
    __slots__ = ("path", "size", "attr", "cluster", "short")

    def __init__(self, path, size, attr, cluster, short):
        self.path, self.size, self.attr, self.cluster, self.short = path, size, attr, cluster, short


def _find_volume(rd, size):
    s0 = rd.read_at(0, 512)
    if s0[510:512] != b"\x55\xaa":
        raise FatError("no 55AA signature in sector 0")
    # volume without a partition table: BPB in sector 0 (jmp EB/E9, 512 bytes/sector)
    if s0[0] in (0xEB, 0xE9) and struct.unpack_from("<H", s0, 11)[0] == 512 and s0[54:62].startswith(b"FAT"):
        return 0
    parts = []
    for i in range(4):
        e = s0[446 + 16 * i: 462 + 16 * i]
        ptype, lba, cnt = e[4], struct.unpack_from("<I", e, 8)[0], struct.unpack_from("<I", e, 12)[0]
        if ptype in (0x04, 0x06, 0x0E) and cnt:
            parts.append((lba * 512, cnt * 512))
    if len(parts) != 1:
        raise FatError(f"expected one FAT16 partition (type 04/06/0E), found {len(parts)}")
    off, ln = parts[0]
    if off + ln > size:
        raise FatError("the partition extends beyond the device")
    return off


class Fat16:
    def __init__(self, rd, size):
        self.rd = rd
        self.base = _find_volume(rd, size)
        b = rd.read_at(self.base, 512)
        if b[510:512] != b"\x55\xaa":
            raise FatError("no 55AA signature in the volume boot sector")
        self.bps, self.spc, self.rsvd, self.nfats, self.rootn = struct.unpack_from("<HBHBH", b, 11)
        tot16, = struct.unpack_from("<H", b, 19)
        self.fatsz, = struct.unpack_from("<H", b, 22)
        tot32, = struct.unpack_from("<I", b, 32)
        self.total = tot16 or tot32
        if self.bps != 512 or self.spc == 0 or self.spc & (self.spc - 1) or self.nfats == 0 or self.fatsz == 0:
            raise FatError("unexpected BPB parameters (not FAT with 512 B/sector)")
        if self.rootn == 0:
            raise FatError("zero-size root directory: this is FAT32, not FAT16")
        self.root_sectors = (self.rootn * 32 + 511) // 512
        self.data_start = self.rsvd + self.nfats * self.fatsz + self.root_sectors
        self.nclusters = (self.total - self.data_start) // self.spc
        if not (4085 <= self.nclusters < 65525):
            raise FatError(f"number of clusters {self.nclusters}: this is not FAT16")
        self.csize = self.spc * 512
        raw = rd.read_at(self.base + self.rsvd * 512, self.fatsz * 512)
        self.fat = struct.unpack("<%dH" % (len(raw) // 2), raw)

    def _chain(self, first, what):
        out, seen, c = [], set(), first
        while 2 <= c < 0xFFF7:
            if c in seen or c >= self.nclusters + 2 or len(out) > self.nclusters:
                raise FatError(f"{what}: loop or cluster outside the volume in the chain ({c})")
            seen.add(c)
            out.append(c)
            c = self.fat[c]
        if c < 0xFFF8:
            raise FatError(f"{what}: the chain ends with value {c:#x} (bad/free cluster)")
        return out

    def _cluster_off(self, c):
        return self.base + (self.data_start + (c - 2) * self.spc) * 512

    def read_chain(self, first, size, what):
        if size == 0:
            return b""
        ch = self._chain(first, what)
        if len(ch) * self.csize < size:
            raise FatError(f"{what}: chain of {len(ch)} cl. is shorter than the size {size} B")
        out = bytearray()
        for c in ch:
            out += self.rd.read_at(self._cluster_off(c), self.csize)
            if len(out) >= size:
                break
        return bytes(out[:size])

    def _dir_bytes(self, first, what):
        if first == 0:
            return self.rd.read_at(self.base + (self.rsvd + self.nfats * self.fatsz) * 512, self.root_sectors * 512)
        return b"".join(self.rd.read_at(self._cluster_off(c), self.csize) for c in self._chain(first, what))

    @staticmethod
    def _short(raw):
        if raw[0] == 0x05:  # the first name byte 0xE5 is stored as 0x05
            raw = b"\xe5" + raw[1:]
        n = raw[:8].decode("cp437").rstrip()
        e = raw[8:11].decode("cp437").rstrip()
        if raw[12] & 0x08:   # NT case flags (byte 12): name/extension in lower case
            n = n.lower()
        if raw[12] & 0x10:
            e = e.lower()
        return n + ("." + e if e else "")

    def walk(self):
        """All files of the volume (except deleted ones), in traversal order. List of Entry."""
        out, visited = [], set()

        def rec(first, prefix, depth):
            if depth > 16:
                raise FatError("directory nesting too deep")
            if first:
                if first in visited:
                    raise FatError(f"directory {prefix or '/'} occurs twice (loop)")
                visited.add(first)
            data = self._dir_bytes(first, prefix or "/")
            lfn = {}
            for i in range(0, len(data), 32):
                e = data[i:i + 32]
                if e[0] == 0x00:
                    break
                if e[0] == 0xE5:
                    lfn = {}
                    continue
                attr = e[11]
                if attr == 0x0F:
                    lfn[e[0] & 0x1F] = (e[13], e[1:11] + e[14:26] + e[28:32])
                    continue
                if attr & 0x08:  # volume label
                    lfn = {}
                    continue
                short = self._short(e)
                name = short
                if lfn:
                    ck = 0
                    for ch in e[:11]:
                        ck = (((ck & 1) << 7) | (ck >> 1)) + ch & 0xFF
                    if all(v[0] == ck for v in lfn.values()) and sorted(lfn) == list(range(1, len(lfn) + 1)):
                        u = b"".join(lfn[k][1] for k in sorted(lfn))
                        s = u.decode("utf-16-le", "surrogatepass")
                        name = s.split("\x00")[0].split("￿")[0]
                lfn = {}
                if short in (".", ".."):
                    continue
                cl, = struct.unpack_from("<H", e, 26)
                sz, = struct.unpack_from("<I", e, 28)
                path = prefix + "/" + name
                if attr & 0x10:
                    rec(cl, path, depth + 1)
                else:
                    out.append(Entry(path, sz, attr, cl, short))

        rec(0, "", 0)
        return out
