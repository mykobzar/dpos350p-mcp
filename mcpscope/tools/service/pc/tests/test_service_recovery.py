"""service_recovery.py against a device in recovery mode that runs the real wake program (app/tests/felemu.py).  No USB."""
import hashlib
import os
import struct
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.dirname(HERE), os.path.join(HERE, '..', '..', 'app', 'tests')]
import service_recovery as sr  # noqa: E402
from felemu import Cpu, FelPipe, Flash  # noqa: E402

DATA = bytes((i * 7 + (i >> 8) * 13 + (i >> 16) + 1) & 0xFF for i in range(1 << 21))


def fast_read(cpu):
    """FW_READ without the emulator (its own test is test_felwake.py): 2 MB twice would take half a minute."""
    magic, action, addr, n = struct.unpack('<4I', cpu.read(0x9000, 16))
    f = cpu.flash
    if action != sr.FW_READ or f.asleep:
        return False
    cpu.write(0xA000, bytes(f.data[a % len(f.data)] ^ (f.flip(a % len(f.data)) if f.flip else 0) for a in range(addr, addr + n)))
    cpu.write(0x9000, struct.pack('<8I', ~magic & 0xFFFFFFFF, action, addr, n, 0, int.from_bytes(f.jedec, 'big'), 1, 0xC4))
    return True


class Bench:
    def __init__(self, tmp_path, flash=None, soc=0x00168100, fast=fast_read, after_leave=()):
        self.cpu, self.dir, self.text = Cpu(flash or Flash(DATA)), tmp_path / 'out', []
        self.pipe = FelPipe(self.cpu, soc, fast)
        self.lists, self.slept = [[lambda: self.pipe], list(after_leave)], []

    def devices(self):
        return self.lists.pop(0) if len(self.lists) > 1 else self.lists[0]

    def run(self, *argv):
        code = sr.main(list(argv) + (['--out', str(self.dir)] if argv[0] == 'save' else []), self.devices, self.slept.append, self.text.append)
        assert self.cpu.errors == [] and set(self.cpu.flash.ops) <= {0xAB, 0x9F, 0x03}
        return code, '\n'.join(self.text)

    def files(self):
        return sorted(os.listdir(self.dir)) if self.dir.exists() else []


def test_info(tmp_path):
    b = Bench(tmp_path)
    code, text = b.run('info')
    assert code == 0 and 'recovery mode: yes' in text and 'Winbond W25Q16JV (EF 40 15)' in text
    assert b.pipe.closed and not b.cpu.wdog


def test_save(tmp_path):
    b = Bench(tmp_path)
    code, text = b.run('save')
    assert code == 0 and 'UNRELIABLE' not in text
    img, sha, _txt = b.files()
    assert (b.dir / img).read_bytes() == DATA
    assert (b.dir / sha).read_text() == '%s  %s\n' % (hashlib.sha256(DATA).hexdigest(), img)
    assert not b.cpu.wdog and not b.cpu.flash.asleep


def test_save_through_the_real_program(tmp_path):
    b = Bench(tmp_path, Flash(DATA[:0x20000], jedec=b'\x5e\x40\x11'), fast=None)
    code, text = b.run('save')
    assert code == 0 and 'smaller than usual' in text and 'code 5E 40 11' in text
    assert (b.dir / b.files()[0]).read_bytes() == DATA[:0x20000]


def test_reads_differ(tmp_path):
    f, seen = Flash(DATA), {}

    def flip(a):
        if a == 0x123456:
            seen[a] = seen.get(a, 0) + 1
            return seen[a] & 1
        return 0
    f.flip = flip
    code, text = Bench(tmp_path, f).run('save')
    assert code == 1 and 'differ in 1 places' in text and 'UNRELIABLE' in text


def test_size_not_confirmed(tmp_path):
    f = Flash(DATA, jedec=b'\xef\x40\x14')                    # the code says 1 MB, the chip has 2
    b = Bench(tmp_path, f)
    dev = sr.Device(b.pipe)
    dev.wake()
    assert sr.chip_size(dev)[0] == 1 << 24 and 'not certain' in sr.chip_size(dev)[1]


def test_empty_flash_is_not_saved(tmp_path):
    b = Bench(tmp_path, Flash(b'\xff' * (1 << 21)))
    code, text = b.run('save')
    assert code == 2 and 'empty' in text and not b.files()


def test_nothing_is_overwritten(tmp_path):
    import datetime
    now = datetime.datetime(2026, 1, 2, 3, 4, 5)
    for good in (True, False):
        b = Bench(tmp_path, Flash(DATA[:0x20000], jedec=b'\xef\x40\x11'))
        dev = sr.Device(b.pipe)
        if good:
            path = sr.save(dev, str(b.dir), now=now)[1]
        else:
            with pytest.raises(sr.Stop, match='Cannot save'):
                sr.save(dev, str(b.dir), now=now)
    assert open(path, 'rb').read() == DATA[:0x20000]


def test_leave(tmp_path):
    b = Bench(tmp_path)
    code, text = b.run('leave')
    assert code == 0 and b.cpu.reset_armed() and not b.cpu.flash.asleep and b.slept == [4]


def test_leave_comes_back(tmp_path):
    b = Bench(tmp_path, after_leave=[object()])
    code, text = b.run('leave')
    assert code == 2 and 'still in recovery mode' in text


@pytest.mark.parametrize('cmd', ['info', 'save', 'leave'])
def test_silent_chip(tmp_path, cmd):
    b = Bench(tmp_path, Flash(DATA, silent=True))
    code, text = b.run(cmd)
    assert code == 2 and 'does not answer' in text and not b.cpu.wdog and not b.files()


def test_other_device(tmp_path):
    b = Bench(tmp_path, soc=0x00162300)
    code, text = b.run('info')
    assert code == 2 and 'not a DPOS350P' in text and 0x101 not in b.pipe.log and 0x102 not in b.pipe.log


def test_none_and_two(tmp_path):
    for n, word in ((0, 'No device'), (2, 'More than one')):
        text = []
        assert sr.main(['leave'], lambda: [None] * n, None, text.append) == 2 and word in text[0]


@pytest.mark.parametrize('after', [0, 7, 40, 400])
def test_cable(tmp_path, after):
    b = Bench(tmp_path)
    b.pipe.fail_after = after
    code, text = b.run('save')
    assert code == 2 and 'USB connection failed' in text and not b.files() and b.pipe.closed


def test_damaged_program(tmp_path, monkeypatch):
    (tmp_path / 'x.bin').write_bytes(bytes(100))
    monkeypatch.setattr(sr, 'PROGRAM', str(tmp_path / 'x.bin'))
    b = Bench(tmp_path)
    code, text = b.run('info')
    assert code == 2 and 'damaged' in text and 0x102 not in b.pipe.log
