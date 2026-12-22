"""T-021b / SEC-T-029b no. 2: the "stream closed by core" flag in the usbrec record summary — from the increase of STREAM_STAT [30] over the record
(counted since boot), no end block (after rx_stop), state 3. Without the device: transport and device stubs."""
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..'))
from dpos2 import usbrec, usbnative, proto2 as P2  # noqa: E402


class Tr(usbnative.NativeUsb):
    def __init__(self, end_seen):
        self.name, self.end_seen = 'stub', end_seen

    def set_crc_hdr_only(self, on):
        pass

    def rx_start(self, path):
        open(path, 'wb').close()

    def rx_stop(self):
        pass

    def stats(self):
        return dict(payload=0, blocks=0, bad_crc=0, kind=[0, 0, 0, 0], end_seen=self.end_seen, running=False, bytes_in=0,
                    t_first=0.0, t_last=1.0, seq_gaps=0)

    def to_npy(self, d, n, codec, bits, mid=128):
        return 0, '{}'


class Dev:
    """STREAM_STAT 156 B: before the open [30] = before, then state and [30] = after."""
    def __init__(self, tr, before, after, state=3):
        self.tr, self.before, self.after, self.state, self.opened = tr, before, after, state, False

    def request(self, cmd, payload=b'', timeout=None, check=True):
        if cmd == P2.STREAM_OPEN:
            self.opened = True
            return struct.pack('<BBBBIIII', 7, 0, 8, 0, 4096, 0, 0, 0)
        if cmd == P2.STREAM_STAT:
            v = [0] * 39
            v[0] = self.state if self.opened else 0
            v[30] = self.after if self.opened else self.before
            return struct.pack('<39I', *v)
        return b''


def rec(tmp_path, tr, dev):
    return usbrec.record(dev, usbrec.open_payload(1, 0, 0), 0, str(tmp_path / 'r'), idle_end=0.1, quiet=True, convert_budget=0)


def test_closed_by_core_flag_in_summary(tmp_path):
    tr = Tr(False)
    assert rec(tmp_path, tr, Dev(tr, 2, 3))['closed_by_core'] is True


def test_old_drops_do_not_count(tmp_path):
    """[30] = 2 from earlier records, did not grow during this one: not "closed by core", although there is no end block."""
    tr = Tr(False)
    assert rec(tmp_path, tr, Dev(tr, 2, 2))['closed_by_core'] is False


def test_end_block_seen_is_not_closed_by_core(tmp_path):
    tr = Tr(True)
    assert rec(tmp_path, tr, Dev(tr, 2, 3))['closed_by_core'] is False


def test_unknown_drops_before_open(tmp_path):
    """Old core: STREAM_STAT shorter than 124 B — the increase is unknown, the flag is not set."""
    tr = Tr(False)

    class Old(Dev):
        def request(self, cmd, payload=b'', timeout=None, check=True):
            r = super().request(cmd, payload, timeout, check)
            return r[:76] if cmd == P2.STREAM_STAT else r
    assert rec(tmp_path, tr, Old(tr, 2, 3))['closed_by_core'] is False
