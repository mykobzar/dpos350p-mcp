import getpass
import hashlib
import os
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.dirname(HERE)]
import service_backup as sb  # noqa: E402
import fake  # noqa: E402
from dposlib.client import Dpos  # noqa: E402

DUMP = os.environ.get('DPOS_NOR_DUMP', '')             # own flash backup; without it the test is skipped
MB = 0x100000


def run(dev, tmp_path):
    return sb.save(Dpos(dev, timeout=0.2), str(tmp_path))


def saved(tmp_path):
    files = sorted(os.listdir(tmp_path))
    assert [f.rsplit('.', 1)[1] for f in files] == ['bin', 'sha256', 'txt']      # and no temporary file is left
    return files[0], (tmp_path / files[0]).read_bytes(), (tmp_path / files[2]).read_text()


def differ(dev, addr):
    return dev.flash[addr] ^ 0x55


@pytest.mark.parametrize('size', [MB, 4 * MB])
def test_good_copy_takes_the_size_from_the_device(tmp_path, size):
    dev = fake.Device(fake.image(size))
    code, path = run(dev, tmp_path)
    name, data, text = saved(tmp_path)
    assert code == 0 and data == dev.flash and 'UNRELIABLE' not in name
    assert (tmp_path / name[:-4]).with_suffix('.sha256').read_text() == '%s  %s\n' % (hashlib.sha256(data).hexdigest(), name)
    assert sum(n for _, n in dev.reads) == 2 * size and dev.results == [0]
    assert 'Winbond W25Q16JV (EF 40 15)' in text and 'SFDP table: %d MB' % (size // MB) in text
    assert ('smaller than 2 MB' in text) == (size < 2 * MB)


def test_differing_reads_give_a_third_read_and_a_list(tmp_path):
    dev = fake.Device()
    a, b = 0x12345, 0x150001
    dev.flips = {a: {2: differ(dev, a)},                                       # reads 1 and 3 agree
                 b: {1: differ(dev, b), 2: dev.flash[b] ^ 1}}                 # read 3 agrees with neither
    dev.flips[b][3] = dev.flash[b] ^ 2
    code, _ = run(dev, tmp_path)
    name, data, text = saved(tmp_path)
    assert code == 1 and 'UNRELIABLE' in name and dev.results == [1]
    assert data[a] == dev.flash[a]
    assert '0x012345-0x012345' in text and '0x150001-0x150001' in text
    assert 'without two equal reads' in text.split('0x012345-0x012345')[1]
    third = dev.reads[64:]
    assert third == [(0x12000, 0x1000), (0x150000, 0x1000)]


def test_value_read_twice_wins(tmp_path):
    dev = fake.Device()
    dev.flips = {7: {1: differ(dev, 7)}}                                       # the first read was the wrong one
    assert run(dev, tmp_path)[0] == 1
    assert saved(tmp_path)[1] == dev.flash


@pytest.mark.parametrize('how', ['break_after', 'mute_after'])
def test_link_lost_in_the_first_read_keeps_what_was_read(tmp_path, monkeypatch, how):
    monkeypatch.setattr(sb, 'CHUNK_TIMEOUT', 0.05)
    monkeypatch.setattr(Dpos, '_big_timeout', lambda self, n: 0.05)
    dev = fake.Device()
    setattr(dev, how, 5)
    assert run(dev, tmp_path)[0] == 1
    name, data, text = saved(tmp_path)
    assert 'UNRELIABLE' in name and data == dev.flash[:5 * 65536]
    assert 'link broke during read 1' in text and 'not verified' in text and '0x050000-0x1FFFFF' in text


def test_link_lost_in_the_second_read_marks_the_full_copy(tmp_path):
    dev = fake.Device()
    dev.break_after = 32 + 3
    assert run(dev, tmp_path)[0] == 1
    name, data, text = saved(tmp_path)
    assert 'UNRELIABLE' in name and data == dev.flash
    assert 'not read twice' in text and '0x030000-0x1FFFFF' in text


def test_link_lost_before_any_data_saves_nothing(tmp_path):
    dev = fake.Device()
    dev.break_after = 0
    with pytest.raises(sb.Stop, match='nothing could be read'):
        run(dev, tmp_path)
    assert os.listdir(tmp_path) == []


def test_one_short_answer_is_read_again(tmp_path):
    dev = fake.Device()
    dev.short = {0x20000: [100]}
    assert run(dev, tmp_path)[0] == 0
    assert saved(tmp_path)[1] == dev.flash


@pytest.mark.parametrize('length', [0, 100])
def test_answers_that_stay_short_are_recorded(tmp_path, length):
    dev = fake.Device()
    dev.short = {0x20000: [length] * 99}
    assert run(dev, tmp_path)[0] == 1
    name, data, text = saved(tmp_path)
    assert 'UNRELIABLE' in name and len(data) == len(dev.flash)
    assert data[0x20000:0x20000 + length] == dev.flash[0x20000:0x20000 + length]
    assert data[0x20000 + length:0x30000] == b'\xff' * (0x10000 - length)
    assert data[0x30000:] == dev.flash[0x30000:]
    assert 'never read' in text and '0x%06X-0x02FFFF' % (0x20000 + length) in text and 'instead of 65536' in text


def test_busy_device_is_asked_again(tmp_path, monkeypatch):
    monkeypatch.setattr(sb, 'BUSY_PAUSE', 0)
    dev = fake.Device()
    dev.busy = 7
    assert run(dev, tmp_path)[0] == 0
    assert dev.reads == [(a, 65536) for a in range(0, 0x200000, 65536)] * 2      # waited for: nothing skipped
    assert saved(tmp_path)[1] == dev.flash


@pytest.mark.parametrize('kw', [dict(silent=True), dict(bytes=0)])
def test_chip_the_device_cannot_use_is_not_read(tmp_path, kw):
    dev = fake.Device(fake.image(MB), **kw)
    with pytest.raises(sb.Stop):
        run(dev, tmp_path)
    assert os.listdir(tmp_path) == [] and dev.reads == [] and dev.results == [1]


@pytest.mark.parametrize('byte', [b'\xff', b'\0'])
def test_blank_answers_give_no_backup(tmp_path, byte):
    dev = fake.Device(byte * MB)
    with pytest.raises(sb.Stop, match='does not answer'):
        run(dev, tmp_path)
    assert os.listdir(tmp_path) == [] and dev.results == [1]


@pytest.mark.parametrize('flag', ['incomplete', 'undetermined'])
def test_doubtful_size_marks_the_copy(tmp_path, flag):
    dev = fake.Device(fake.image(MB), **{flag: True})
    assert run(dev, tmp_path)[0] == 1
    assert 'UNRELIABLE' in saved(tmp_path)[0] and dev.results == [1]


def test_another_app_is_not_read(tmp_path):
    dev = fake.Device(build=b'C1TEST')
    with pytest.raises(sb.Stop, match='not "Service"'):
        run(dev, tmp_path)
    assert dev.reads == [] and dev.results == []


def test_existing_files_are_not_overwritten(tmp_path):
    import datetime
    now = datetime.datetime(2026, 12, 24, 10, 0, 0)
    old = tmp_path / 'dpos-flash-20261224-100000.txt'
    old.write_text('old')
    dev = fake.Device(fake.image(MB))
    _, path = sb.save(Dpos(dev), str(tmp_path), now=now)
    assert os.path.basename(path) == 'dpos-flash-20261224-100000-2.bin' and old.read_text() == 'old'
    with pytest.raises(FileExistsError):
        sb.write_new(str(old), b'new')
    with pytest.raises(sb.Stop, match='already exists'):
        sb.report(Dpos(fake.Device()), str(old))
    assert old.read_text() == 'old' and not list(tmp_path.glob('.*'))


def test_report_has_no_serial_number_user_or_path(tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)
    dev = fake.Device()
    words = fake.SID.split('-')
    forms = [fake.SID, ''.join(words), ' '.join(words), ', '.join('0x' + w for w in words)]
    footer = ' '.join('%08x' % i for i in range(9))
    dev.details = {'FPGA': 'id %s' % forms[0], 'Memory': forms[1], 'Battery': forms[2], 'Calibration': forms[3],
                   'Firmware': footer}
    dev.extra = {'cpu_serial': fake.SID}
    text = open(sb.report(Dpos(dev))).read()
    for bad in [words[0], words[3], getpass.getuser(), str(tmp_path), os.path.expanduser('~')]:
        assert bad not in text
    assert footer in text                               # the firmware checksum is not a serial number
    assert '- FPGA: OK (id [hidden])' in text and '- Wi-Fi module: Not installed' in text
    assert 'Flash chip: Winbond W25Q16JV (EF 40 15)' in text


def test_compare_names_the_areas():
    a = fake.image(2 * MB)
    b = bytearray(a)
    for addr in (0x100, 0x60000, 0x1F0001, 0x1F5000):
        b[addr] ^= 1
    lines, equal = sb.compare(a, bytes(b))
    changed = [line.split('  ')[0] for line in lines[:-1] if not line.endswith(' equal')]
    assert not equal
    assert changed == ['boot code', 'logo', 'calibration: by generator', 'settings (language, presets, factory test flags)']
    lines, equal = sb.compare(a, a[:MB])
    assert not equal and 'only in A' in '\n'.join(lines) and lines[0].startswith('Sizes differ')


def test_area_borders():
    a = bytes(2 * MB)
    for start, end, name in sb.AREAS[:-1]:
        for addr in (start, end - 1):
            b = bytearray(a)
            b[addr] = 1
            hit = [line for line in sb.compare(a, bytes(b))[0][:-1] if not line.endswith(' equal')]
            assert len(hit) == 1 and hit[0].startswith(name), (name, addr)
    assert [s for s, _, _ in sb.AREAS][1:] == [e for _, e, _ in sb.AREAS][:-1]


@pytest.mark.skipif(not os.path.exists(DUMP), reason='own dump not present')
def test_compare_on_the_own_dump():
    a = open(DUMP, 'rb').read()                          # read only; nothing is written from it
    b = bytearray(a)
    b[0x1FB010] ^= 0xFF
    lines = sb.compare(a, bytes(b))[0]
    assert [x for x in lines if 'differ,' in x] == ['%-50s 1 bytes differ, 0x1FB010-0x1FB010' % 'calibration: gain and offset']
