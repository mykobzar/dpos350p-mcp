"""Reading of a device/file, read-only. The only place where the device is opened.

Access mode: os.open(..., O_RDONLY); ioctl only BLKGETSIZE64 and BLKROGET (both reading).
There is no writing towards the device here and there must not be (checked by tests/test_l0_backup.py by code analysis).
"""
import fcntl
import mmap
import os
import struct

CHUNK = 1 << 20
BLKROGET = 0x125E      # _IO(0x12, 94): reads the "read-only" flag
BLKGETSIZE64 = 0x80081272  # _IOR(0x12, 114, size_t): reads the size in bytes (8 bytes)


class ReadError(Exception):
    pass


def open_ro(path, direct=True):
    """Open read-only. direct=True: O_DIRECT is mandatory (bypassing the page cache, so that the second read is real); if not available — ReadError."""
    flags = os.O_RDONLY | os.O_CLOEXEC
    if direct and hasattr(os, "O_DIRECT"):
        try:
            fd = os.open(path, flags | os.O_DIRECT)
            return fd, True
        except OSError as e:
            raise ReadError(f"{path}: O_DIRECT not available ({e}). Without it the second read could come from the PC cache — not reading") from e
    return os.open(path, flags), False


def assert_read_only_fd(fd):
    """Refuse if the descriptor is open not read-only."""
    acc = fcntl.fcntl(fd, fcntl.F_GETFL) & os.O_ACCMODE
    if acc != os.O_RDONLY:
        raise ReadError("the device is open not read-only (mode %o)" % acc)


def dev_size(fd):
    """Device size: BLKGETSIZE64 for a block device, st_size for a regular file."""
    import stat
    st = os.fstat(fd)
    if stat.S_ISBLK(st.st_mode):
        buf = bytearray(8)
        fcntl.ioctl(fd, BLKGETSIZE64, buf)
        return struct.unpack("=Q", buf)[0]
    return st.st_size


def blk_readonly_flag(fd):
    """BLKROGET: 1 if the device has the "read-only" flag (this is a kernel flag, not protection against SG_IO)."""
    buf = bytearray(4)
    fcntl.ioctl(fd, BLKROGET, buf)
    return struct.unpack("=i", buf)[0]


def drop_cache(fd):
    try:
        os.posix_fadvise(fd, 0, 0, os.POSIX_FADV_DONTNEED)
    except (OSError, AttributeError):
        pass


def iter_chunks(fd, size, direct, chunk=CHUNK):
    """Reads [0, size) in chunks; yields (offset, memoryview). A short read is an error, not "guessing"."""
    buf = mmap.mmap(-1, chunk)  # page-aligned: needed for O_DIRECT
    mv = memoryview(buf)
    off = 0
    while off < size:  # the buffer is freed by the garbage collector: the consumer may still hold a slice
        want = min(chunk, size - off)
        got = 0
        while got < want:
            try:
                n = os.preadv(fd, [mv[got:want]], off + got)
            except OSError as e:
                raise ReadError(f"read error at offset {off + got}: {e}") from e
            if n <= 0:
                raise ReadError(f"short read: offset {off + got}, expected {want - got} more B")
            got += n
        yield off, mv[:want]
        off += want


class PreadReader:
    """Reading at arbitrary offsets (for FAT parsing). Only pread."""

    def __init__(self, fd, size):
        self.fd, self.size = fd, size

    def read_at(self, off, n):
        if off < 0 or n < 0 or off + n > self.size:
            raise ReadError(f"read outside the device: {off}+{n} > {self.size}")
        out = b""
        while len(out) < n:
            try:
                part = os.pread(self.fd, n - len(out), off + len(out))
            except OSError as e:
                raise ReadError(f"read error at offset {off + len(out)}: {e}") from e
            if not part:
                raise ReadError(f"short read: offset {off + len(out)}")
            out += part
        return out
