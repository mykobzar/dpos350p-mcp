"""L1-V: layout of LOADER_UPDATE (0x0520) and LOADER_UPDATE_STAT (0x0521).

The loader spec does not define the layout (it is written during cycles L1–L3 and approved by an addendum; the spec gives only the codes and the states).
Part 2 of task L1-V: the layout is **checked against the L1-A code** (`mcpscope/loader/src/ldr_upd.c`, branch `mcpscope/L1-a`,
commits 8fc5d29, 448ec25) and adopted from it: the L1-A code does not contradict the loader spec.
The earlier L1-V layout (part one) is replaced.

LOADER_UPDATE: request with no data; OK reply — 72 bytes of state (like STAT); refusal — protocol status, text and detail (reason):
1 not in the menu (E_STATE), 2 busy (E_BUSY), 3 refusal/silence < 60 s ago (E_STATE), 4 battery < 40 %, 5 battery not measured,
6 no `/DPOSMCP.BIN.new`, 7 file invalid (E_BAD_ARG), 8 read error.
STAT: 72 bytes, numbers little-endian: [0] state; [1] seconds left; [2] channel (0 USB, 1 Wi-Fi); [3] outcome flags;
[4] reason for state 7; [5] 0 — waiting for a free screen, 1 — question on the screen; [6] battery at request; +8 length, +12 CRC-32,
+16 descriptor present, +20 version, +24 string[16] of the new one; +40 old one read, +44 length, +48 CRC-32 of the old one; +52 version, +56 string[16]
of the running loader.
"""
import struct

# states per the loader spec (+7 — introduced by L1-A, D-4: condition not met after confirmation)
NONE, WAITING, DECLINED, TIMEOUT, REPLACING, DONE, FAILED_COPY, FAILED_COND = range(8)
NAMES = {NONE: 'no request', WAITING: 'waiting for operator', DECLINED: 'declined by operator', TIMEOUT: 'no answer',
         REPLACING: 'replacing', DONE: 'replaced and verified', FAILED_COPY: 'failed: copy mismatch',
         FAILED_COND: 'failed: condition after confirmation'}
TERMINAL = {DECLINED, TIMEOUT, DONE, FAILED_COPY, FAILED_COND}

# outcome flags, byte [3]
F_DST_OLD, F_DST_NEW, F_TMP_OK, F_TMP_LEFT, F_OLD_KNOWN = 1, 2, 4, 8, 16
SIZE = 72
REFUSE = {1: 'not in the menu', 2: 'busy', 3: 'refusal or silence less than 60 s ago', 4: 'battery below 40 %',
          5: 'battery not measured', 6: 'no temporary file', 7: 'file invalid', 8: 'read error'}


def parse_stat(b):
    if len(b) < SIZE:
        raise ValueError('LOADER_UPDATE[_STAT]: reply %d bytes, need %d' % (len(b), SIZE))
    st = b[0]
    if st not in NAMES:
        raise ValueError('LOADER_UPDATE_STAT: unknown state %d' % st)
    u = lambda o: struct.unpack_from('<I', b, o)[0]    # noqa: E731
    return dict(state=st, secs=b[1], channel=b[2], flags=b[3], cond=b[4], phase=b[5], batt=b[6], length=u(8), crc=u(12),
                has_desc=u(16), version=u(20), build=b[24:40].rstrip(b'\0').decode('latin-1'), old_known=u(40), old_len=u(44),
                old_crc=u(48), self_version=u(52), self_build=b[56:72].rstrip(b'\0').decode('latin-1'))


def pack_stat(state, secs=0, flags=0, length=0, crc=0, version=0, build='', old_known=0, old_len=0, old_crc=0, phase=0,
              batt=8, cond=0, self_version=0, self_build=''):
    """For the fake loader: the same 72 bytes."""
    o = bytearray(SIZE)
    o[0], o[1], o[3], o[4], o[5], o[6] = state, secs, flags, cond, phase, batt
    struct.pack_into('<IIII', o, 8, length, crc, 1 if version else 0, version)
    o[24:40] = build.encode('latin-1')[:16].ljust(16, b'\0')
    struct.pack_into('<III', o, 40, old_known, old_len, old_crc)
    struct.pack_into('<I', o, 52, self_version)
    o[56:72] = self_build.encode('latin-1')[:16].ljust(16, b'\0')
    return bytes(o)
