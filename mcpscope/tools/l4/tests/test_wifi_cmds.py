"""Every command over Wi-Fi gives the same as directly (the same as over USB): two identical fake loaders, one sequence."""
import struct

import pytest

from mcpscope.tools.l1 import link as L
from mcpscope.tools.l3 import fake_loader as F3
from mcpscope.tools.l4 import wifi_link as W

from .l4common import PW, relay3, wifi


def pb(p):
    return L.p_path(p)


def seq():
    """(name, code, payload) — all commands that are allowed over Wi-Fi and exist in the fake L3 loader."""
    w = struct.pack('<IB', 0, 1) + pb('/apps/MCP/A.TXT') + b'hello'
    return [
        ('GET_INFO', L.GET_INFO, b''), ('BATTERY', L.BATTERY, b''),
        ('MKDIR', L.MKDIR, pb('/apps/MCP')), ('FILE_WRITE', L.FILE_WRITE, w),
        ('FILE_CRC', L.FILE_CRC, pb('/apps/MCP/A.TXT')),
        ('FILE_READ', L.FILE_READ, struct.pack('<II', 1, 3) + pb('/apps/MCP/A.TXT')),
        ('FILE_LIST', L.FILE_LIST, pb('/apps/MCP')),
        ('FILE_RENAME', L.FILE_RENAME, pb('/apps/MCP/A.TXT') + pb('/apps/MCP/B.TXT')),
        ('APP_LIST', 0x0510, b''), ('APP_START', 0x0511, b'\0'),
        ('FILE_DELETE', L.FILE_DELETE, pb('/apps/MCP/B.TXT')),
        ('FILE_READ no file', L.FILE_READ, struct.pack('<II', 0, 3) + pb('/apps/MCP/NO.TXT')),
        ('FILE_WRITE outside admission', L.FILE_WRITE, struct.pack('<IB', 0, 1) + pb('/DPOSMCP.BIN') + b'x'),
    ]


def run(link, items):
    out = []
    for name, cmd, p in items:
        try:
            out.append((name, 'ok', link.request(cmd, p)))
        except L.DeviceError as e:
            out.append((name, 'err', (e.status, e.detail)))     # text — ASCII in the real loader; the models may use other text
    return out


def test_every_command_same_as_direct():
    direct = F3.FakeLoader(F3.Disk())
    ref = run(direct, seq())
    fake = F3.FakeLoader(F3.Disk())
    with relay3(fake) as r:
        link = wifi(r)
        got = run(link, seq())
        link.close()
    assert [g[:2] for g in got] == [x[:2] for x in ref]
    for g, x in zip(got, ref):
        if g[0] != 'BATTERY':                  # the measurement counter in the reply is the request number; Wi-Fi has a probe GET_INFO
            assert g == x, g[0]
    assert any(k == 'err' for _, k, _ in got) and any(k == 'ok' for _, k, _ in got)
    assert direct.disk.tree() == fake.disk.tree()
    assert r.auth_failures == 0 and r.connections == 1


def test_loader_proto_version_1_only():
    """Version 1 frames: the PC learns the loader protocol number from GET_INFO, E_VERSION is handled by the same code as for USB."""
    fake = F3.FakeLoader(F3.Disk())
    with relay3(fake) as r:
        link = wifi(r)
        info = L.get_info(link)
        assert info.proto == (1, 0) and info.max_req == 4096 and info.build == 'mcpscope-ldr1'
        assert link.link.d.ver == 1
        link.close()


def test_big_file_roundtrip_over_wifi():
    import random
    data = random.Random(5).randbytes(70000)
    fake = F3.FakeLoader(F3.Disk())
    with relay3(fake) as r:
        link = wifi(r)
        link.request(L.MKDIR, pb('/apps/MCP'))
        L.file_write_all(link, '/apps/MCP/BIG.BIN', data, 4096)
        assert L.file_read_all(link, '/apps/MCP/BIG.BIN', 8192) == data
        link.close()
    assert fake.disk.data('/apps/MCP/BIG.BIN') == data


def test_error_texts_have_no_password():
    fake = F3.FakeLoader(F3.Disk())
    with relay3(fake) as r:
        link = wifi(r)
        try:
            link.request(L.FILE_READ, struct.pack('<II', 0, 3) + pb('/apps/NO.TXT'))
        except L.DeviceError as e:
            assert PW.decode() not in str(e)
        assert PW.decode() not in repr(link) and PW.decode() not in repr(link.link)
        link.close()
