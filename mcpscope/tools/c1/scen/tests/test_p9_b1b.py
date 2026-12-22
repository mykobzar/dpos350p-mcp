"""P-9 B1b: SERIES_TABLE 0x0244, SERIES_READ 0x0242 and the series stream (Ch-036), the second memory chunk, reception on the PC — on the bus
model with the real series.c, series_acct.c, series_stream.c, c1_cmds.c, proto.c; the model USB EP1 is a job queue, bytes are taken from
memory when "the PC reads" (control 85), like DMA. Parsing — host/dpos2/series_rx.py (the same file format that dps2usb.c writes)."""
import ctypes as C
import json
import os
import struct
import subprocess

import pytest

from host.dpos2 import series_rx as R
from mcpscope.tools.c1.scen import f2frame as F, model as M, scenarios as S
from mcpscope.tools.l1 import link as L

ARM, STAT, READ, STOP, TABLE = 0x0240, 0x0241, 0x0242, 0x0243, 0x0244
CLOSE, RESEND = 0x0021, 0x0022
E_BAD_LEN, E_BAD_ARG, E_UNSUPPORTED, E_BUSY, E_STATE = 2, 4, 5, 7, 8


def arm_req(n, pre, post, mode=1, flags=0, lim=0):
    return struct.pack('<IIIBBBBIIII', n, pre, post, mode, flags, 0, 0, 0, lim, 0, 0)


def code(fn):
    try:
        fn()
    except L.DeviceError as e:
        return e.status
    return 0


def run(m, steps=4000, us=200):
    return m.ctl(80, *struct.pack('<II', steps, us))[0]


def ep1(m, mx=64 << 20):
    return m.ctl(85, *struct.pack('<I', mx))


def stat(m):
    b = m.request(STAT)
    return dict(state=b[4], ready=struct.unpack_from('<I', b, 8)[0], gaps=struct.unpack_from('<I', b, 40)[0])


def read_all(m, tmp, sid=3, first=0, count=0, name='s.dps2'):
    o = m.request(READ, R.read_request(sid, first, count))
    blocks, bad = R.ep1_to_blocks(ep1(m))
    path = str(tmp / name)
    R.write_blocks(path, blocks)
    return o, blocks, bad, path


@pytest.fixture
def fast():
    m = M.ModelLink()
    m.set_design(M.D_FAMILY, caps=M.CAPS_FAST)
    ok, _ = S.arm(m, S.Ctx(writes=True, build=M.MODEL_BUILD, log=lambda s: None))
    assert ok
    S.tb_set(m, 950000)
    m.set_fast_signal()
    F.setup(m, 64, 100, lvl=129, hyst=2)
    yield m
    m.close()


def test_read_600_frames_blocks_and_table_bytes(fast, tmp_path):
    """Criterion 1: a series of 600 frames → SERIES_READ: description, 600 blocks of kind 5 (the FPGA design header as is + samples), end; the CRC
    of each block is correct; the first sample number = mark × 16; SERIES_TABLE — the same headers byte for byte (Ch-036)."""
    fast.request(ARM, arm_req(600, 64, 100))
    assert run(fast) == 0 and stat(fast)['ready'] == 600
    o, blocks, bad, path = read_all(fast, tmp_path)
    assert bad == 0 and o[:4] == bytes([3, 0, 8, 0]) and struct.unpack_from('<I', o, 4)[0] == 16 + 12 * 16
    kinds = [b[5] for b in blocks]
    assert kinds == [1] + [5] * 600 + [2] and [struct.unpack_from('<I', b, 8)[0] for b in blocks] == list(range(602))
    s = R.read_series(path)
    assert s['problems'] == [] and len(s['frames']) == 600 and s['end']['series']['frames_sent'] == 600
    assert s['desc']['series']['count'] == 600 and s['desc']['series']['frame_samples'] == 192
    assert all(f['first'] == f['ts40'] * 16 and len(f['data']) == 192 for f in s['frames'])
    assert [f['no'] for f in s['frames']] == [(s['frames'][0]['no'] + i) & 0xFFFF for i in range(600)]
    # SERIES_TABLE: 16 + 16 bytes per record; the answer header; records = stream frame headers
    t = fast.request(TABLE, struct.pack('<II', 0, 0))
    sid, first, cnt, ready, E, z = struct.unpack_from('<IIIHBB', t)
    assert (first, cnt, ready, E, z) == (0, 600, 600, 16, 0) and len(t) == 16 + 600 * 16
    assert [t[16 + 16 * i:32 + 16 * i] for i in range(600)] == [f['header'] for f in s['frames']]
    t = fast.request(TABLE, struct.pack('<IIB', 590, 50, 3))   # marks + measurements, the count is limited by the ready ones
    assert struct.unpack_from('<IIB', t, 4)[:2] == (590, 10) and t[14] == 36 and len(t) == 16 + 10 * 36
    for i in range(10):
        q = t[16 + 36 * i:52 + 36 * i]
        assert q[:16] == s['frames'][590 + i]['header'] and q[16] == 32 and q[17] == 0 and q[20:] == bytes(16)
    summ = R.summary(path)
    assert summ['ok'] and summ['frames'] == 600 and json.load(open(path + '.json'))['frames'] == 600


def test_gap_and_marks_in_stream(fast, tmp_path):
    """A number gap → a kind-3 block (reason 6, 3 lost, numbers before and after) before the frame; a corrupted header → mark 0x104
    before the frame, the frame in the stream as is; the file parser sees the same (app protocol spec, Ch-036)."""
    fast.request(ARM, arm_req(40, 64, 100))
    run(fast, steps=1)
    for kind, arg in ((1, 3), (2, 0)):
        fast.ctl(81, kind, *struct.pack('<I', arg))
        run(fast, steps=1)
    run(fast)
    o, blocks, bad, path = read_all(fast, tmp_path)
    kinds = [b[5] for b in blocks]
    i3 = kinds.index(3)
    w = struct.unpack_from('<4I', blocks[i3], 32)
    assert w[0] == 6 and w[1] == 3 and w[3] == (w[2] + 4) & 0xFFFF and kinds[i3 + 1] == 5
    i4 = kinds.index(4)
    assert struct.unpack_from('<I', blocks[i4], 32)[0] == 0x104 and kinds[i4 + 1] == 5
    s = R.read_series(path)
    assert s['problems'] == [] and len(s['frames']) == 37 and s['gaps'][0]['lost'] == 3   # 40 by the FPGA design numbers, 3 lost
    bad_f = [f for f in s['frames'] if not f['ok']]
    assert len(bad_f) == 1 and bad_f[0]['marks'] == ['bad_header']
    assert s['end']['series']['gaps'] == 3 and s['end']['series']['bad_header'] == 1


def test_resend_gives_same_block_and_corrupt_block_detected(fast, tmp_path):
    """Resending (STREAM_RESEND) a series frame — the same block byte for byte from the series memory; the PC drops a block with a corrupted byte by CRC
    and finds its number as missing."""
    fast.request(ARM, arm_req(20, 64, 100))
    run(fast)
    o, blocks, bad, path = read_all(fast, tmp_path)
    raw = bytearray(b''.join(b + bytes((-len(b)) % 512) for b in blocks))
    k = sum(len(b) + (-len(b)) % 512 for b in blocks[:7])
    raw[k + 100] ^= 1                                    # block 7 corrupted in transit
    got, nbad = R.ep1_to_blocks(bytes(raw))
    assert nbad == 1 and 7 not in [struct.unpack_from('<I', b, 8)[0] for b in got]
    assert fast.request(RESEND, struct.pack('<BBHII', 3, 1, 0, 7, 1))[:4] == struct.pack('<I', 1)
    again, _ = R.ep1_to_blocks(ep1(fast))
    assert again == [blocks[7]]
    R.write_blocks(path, got + again)
    assert R.read_series(path)['problems'] == []


def test_second_chunk_938_frames(fast, tmp_path):
    """Criterion 2: full frames (8 lines) — "will fit" 938 = 640 + 298 (the second chunk 0x42100000…0x42F00000, P-9-Z1); a series of 938
    frames goes through both chunks, the stream gives all 938 in a row; without the second chunk — 640."""
    o = fast.request(ARM, arm_req(938, 24320, 24304))
    assert struct.unpack_from('<I', o, 16)[0] == 938
    assert run(fast, steps=20000) == 0 and stat(fast)['ready'] == 938
    o, blocks, bad, path = read_all(fast, tmp_path)
    s = R.read_series(path)
    assert bad == 0 and s['problems'] == [] and len(s['frames']) == 938 and s['desc']['series']['slots'] == [640, 298]
    assert all(len(f['data']) == 3040 * 16 for f in s['frames'])
    fast.request(STOP, b'\x01')
    fast.ctl(86, 0)
    assert struct.unpack_from('<I', fast.request(ARM, arm_req(10, 24320, 24304)), 16)[0] == 640


def test_series_goes_on_without_pc_and_read_after(fast, tmp_path):
    """Criterion 3: the USB cable is pulled during the series (and during the upload) — the series goes on; after reconnecting SERIES_READ gives
    all frames."""
    fast.request(ARM, arm_req(600, 64, 100))
    run(fast, steps=100)
    fast.ctl(87, 0)                                      # PC disconnected
    assert stat(fast)['state'] in (1, 2)
    run(fast)
    fast.ctl(87, 1)
    assert stat(fast)['ready'] == 600
    fast.request(READ, R.read_request(3))
    ep1(fast, 100_000)                                   # part of the stream
    fast.ctl(87, 0)                                      # the cable pulled in the middle of the upload: the stream ended, the series is intact
    fast.ctl(87, 1)
    o, blocks, bad, path = read_all(fast, tmp_path, sid=4)
    s = R.read_series(path)
    assert s['problems'] == [] and len(s['frames']) == 600


def test_read_table_refusals(fast):
    """Ch-036 (Wi-Fi — since P-10 Z1, test_p10_z1.py): no such frames — E_BAD_ARG; a ring is running — E_BUSY; length — E_BAD_LEN;
    no USB — E_STATE; freeing memory and a new ARM while the stream runs — E_BUSY, nothing done."""
    assert code(lambda: fast.request(READ, R.read_request(1))) == E_BAD_ARG          # there were no series
    fast.request(ARM, arm_req(4, 64, 100, flags=1))
    run(fast, steps=50)
    assert code(lambda: fast.request(READ, R.read_request(1))) == E_BUSY
    assert code(lambda: fast.request(TABLE, struct.pack('<II', 0, 0))) == E_BUSY
    fast.request(STOP)
    assert code(lambda: fast.request(READ, R.read_request(1, 2, 3))) == E_BAD_ARG
    assert code(lambda: fast.request(READ, R.read_request(1)[:8])) == E_BAD_LEN
    assert code(lambda: fast.request(TABLE, struct.pack('<IIB', 0, 0, 4))) == E_BAD_ARG
    fast.ctl(87, 0)
    assert code(lambda: fast.request(READ, R.read_request(1))) == E_STATE
    fast.ctl(87, 1)
    fast.request(READ, R.read_request(1))                # the stream is open, the PC has not read yet
    assert code(lambda: fast.request(STOP, b'\x01')) == E_BUSY
    assert code(lambda: fast.request(ARM, arm_req(4, 64, 100))) == E_BUSY
    fast.request(CLOSE)
    ep1(fast)
    assert stat(fast)['ready'] == 4                      # memory intact
    fast.request(STOP, b'\x01')
    assert code(lambda: fast.request(TABLE, struct.pack('<II', 0, 0))) == E_BAD_ARG


# ---- P-9 M: per-frame measurements in a series (flag bit 1 of SERIES_ARM; Ch-036) ----
CORE = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))), 'app', 'core')


class _Res(C.Structure):
    _fields_ = [('vmin', C.c_uint8), ('vmax', C.c_uint8), ('edges', C.c_uint16), ('mean_q8', C.c_int32),
                ('rms_q8', C.c_uint32), ('period_q8', C.c_uint32)]


@pytest.fixture(scope='module')
def fm(tmp_path_factory):
    """The real core/fmeas.c on the PC: the reference "fm_measure over the same frames"."""
    so = str(tmp_path_factory.mktemp('fm') / 'fmeas.so')
    subprocess.run(['gcc', '-std=gnu11', '-O2', '-fPIC', '-shared', '-DFMEAS_HOST', '-Wno-builtin-declaration-mismatch',
                    '-I' + CORE, os.path.join(CORE, 'fmeas.c'), '-o', so], check=True)
    lib = C.CDLL(so)
    lib.fm_measure.argtypes = [C.c_void_p, C.c_uint32, C.POINTER(_Res)]
    lib.fm_pack.argtypes = [C.POINTER(_Res), C.c_void_p]

    def one(data):
        raw = C.create_string_buffer(len(data) + 32)
        b = C.addressof(raw) + (-C.addressof(raw)) % 16
        C.memmove(b, data, len(data))
        r, out = _Res(), C.create_string_buffer(16)
        assert lib.fm_measure(b, len(data), C.byref(r)) == 0
        lib.fm_pack(C.byref(r), out)
        return out.raw
    return one


def stat_tail(m):
    return struct.unpack_from('<II', m.request(STAT), 140)       # frames without measurement, measured


def test_series_measurements_equal_fm_measure(fast, fm, tmp_path):
    """A series of 600 frames with bit 1: SERIES_TABLE (bit 1 and bits 0+1) gives the measurements bit for bit with fm_measure over the same frames,
    the "no measurements" mark is cleared, SERIES_STAT counters; the stream describes measure=true. Without bit 1 — zeros, mark 5, counters 0."""
    fast.request(ARM, arm_req(600, 64, 100, flags=2))
    assert run(fast) == 0 and stat(fast)['ready'] == 600
    assert struct.unpack_from('<H', fast.request(STAT), 6)[0] & 2 and stat_tail(fast) == (0, 600)
    o, blocks, bad, path = read_all(fast, tmp_path, sid=3)
    s = R.read_series(path)
    assert bad == 0 and s['problems'] == [] and s['desc']['series']['measure'] is True and len(s['frames']) == 600
    want = [fm(f['data']) for f in s['frames']]
    assert len({w for w in want}) > 1                              # the frames differ: the check is not degenerate
    t = fast.request(TABLE, struct.pack('<IIB', 0, 0, 2))
    assert t[14] == 32 and [t[32 + 32 * i:48 + 32 * i] for i in range(600)] == want
    assert [t[16 + 32 * i:32 + 32 * i] for i in range(600)] == [f['header'] for f in s['frames']]
    t = fast.request(TABLE, struct.pack('<IIB', 0, 0, 3))
    assert t[14] == 36 and all(t[16 + 36 * i + 16] & 32 == 0 for i in range(600))
    assert [t[36 + 36 * i:52 + 36 * i] for i in range(600)] == want


def test_series_without_measurements_unchanged(fast):
    """Without bit 1: measurements — zeros, the "no measurements" mark, counters 0 (as before P-9 M)."""
    fast.request(ARM, arm_req(60, 64, 100))
    assert run(fast) == 0 and stat(fast)['ready'] == 60
    assert not struct.unpack_from('<H', fast.request(STAT), 6)[0] & 2 and stat_tail(fast) == (0, 0)
    t = fast.request(TABLE, struct.pack('<IIB', 0, 0, 3))
    assert all(t[16 + 36 * i + 16] & 32 and t[16 + 36 * i + 20:52 + 36 * i] == bytes(16) for i in range(60))


def test_ring_measurements_never_wrong(fast, fm, tmp_path):
    """A ring with measurements: a frame is either measured correctly (bit for bit) or marked "no measurements" with zeros — no wrong ones."""
    fast.request(ARM, arm_req(50, 64, 100, flags=3))
    run(fast, steps=400)
    fast.request(STOP)
    st = fast.request(STAT)
    assert st[4] == 5 and struct.unpack_from('<I', st, 8)[0] == 50
    o, blocks, bad, path = read_all(fast, tmp_path, sid=3)
    s = R.read_series(path)
    t = fast.request(TABLE, struct.pack('<IIB', 0, 0, 3))
    assert bad == 0 and len(s['frames']) == 50
    for i, f in enumerate(s['frames']):
        marks, m = t[16 + 36 * i + 16], t[16 + 36 * i + 20:52 + 36 * i]
        assert (m == fm(f['data']) and not marks & 32) or (m == bytes(16) and marks & 32)
    assert sum(1 for i in range(50) if not t[16 + 36 * i + 16] & 32) > 0
