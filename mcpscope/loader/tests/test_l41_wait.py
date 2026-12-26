"""L4.1 (Ch-011): waiting for the ESP module before loading the FPGA design — up to 30 s from device power-on (counter FW_TICK_MS), a line
on screen, "busy, ESP module starting" to PC requests; on expiry — the previous AL_ESP refusal "ESP does not answer".
The real src/ldr_apps.c (al_load_design, apps_wait_gate) on the L0-B disk model (host/l3a); the ESP module is a stub: silent while
the time since power-on is less than the set one (l3a_esp_up_at), then replies as usual.
Run: .venv/bin/python -m pytest mcpscope/loader/tests/test_l41_wait.py --basetemp ~/dpos-data/scratch/mcpscope/L41-pytest
"""
import os
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, '..', 'host', 'l3a'))
import appsmodel as A  # noqa: E402
from test_apps import d, install, whole_inf, OK, E_BUSY, E_STATE  # noqa: E402,F401  (d is a fixture)

C_GET_INFO, C_GET_STATUS, C_BATTERY, C_MEM_READ = 0x0002, 0x0003, 0x0514, 0x0F10
C_FILE_WRITE, C_REBOOT, C_LOADER_UPDATE, C_APP_DELETE, C_ESP_STATE = 0x0502, 0x0512, 0x0520, 0x0522, 0x0530
WAIT_TEXT = 'busy: ESP module is starting'


def start_at(d, t_ms):
    d.set_now(t_ms)
    assert d.now_ms() == t_ms


@pytest.mark.parametrize('menu_at', [4000, 9000, 15000])
def test_module_silent_25s_launch_passes(d, menu_at):
    """The ESP module is silent for 25 s after power-on, the launch comes earlier: the loader waits and launches the app with the FPGA design."""
    install(d, 'MCP', whole_inf())
    d.design(kind=A.AK_STOCK)
    d.esp_up_at(25000)
    start_at(d, menu_at)
    d.launch('MCP')
    assert d.jumped() is not None, d.msg()
    w = d.wait_info()
    assert w['notes'] > 0 and w['first'] == menu_at                  # the "ESP is starting…" line from the very first failure
    assert 25000 <= d.now_ms() < 25000 + 2 * 250                       # the reply is taken at the first step after the ESP module is up
    assert w['starting'] == 0                                        # "busy, ESP module starting" cleared
    lg = d.log()
    assert lg.index('T') < lg.index('D') < lg.index('J')            # then — the normal load


@pytest.mark.parametrize('menu_at', [4000, 15000, 28000])
def test_module_silent_35s_refused_at_30s(d, menu_at):
    """The ESP module is silent for 35 s — AL_ESP refusal "ESP does not answer" after 30 s from power-on (not 3 s from the request)."""
    install(d, 'MCP', whole_inf())
    d.design(kind=A.AK_STOCK)
    d.esp_up_at(35000)
    start_at(d, menu_at)
    r = d.launch('MCP')
    assert r == A.AL_ESP and d.code() == A.AL_ESP and d.jumped() is None
    assert 'ESP does not answer' in d.msg()
    t = d.now_ms()
    assert t >= 30000 and t >= menu_at + 3000 and t < max(30000, menu_at + 3000) + 250
    assert 'T' not in d.log()                                        # no image was sent to the ESP module
    assert d.wait_info()['starting'] == 0


def test_late_launch_keeps_old_3s(d):
    """Later than 30 s from power-on the ESP module is silent — the previous behaviour: refusal 3 s after the request (13 attempts)."""
    install(d, 'MCP', whole_inf())
    d.esp(A.E_SILENT)
    start_at(d, 60000)
    assert d.launch('MCP') == A.AL_ESP
    assert d.now_ms() == 63000
    assert d.wait_info()['status_frames'] == 13


def test_left_seconds_on_screen(d):
    install(d, 'MCP', whole_inf())
    d.esp_up_at(35000)
    start_at(d, 10000)
    d.launch('MCP')
    w = d.wait_info()
    assert w['left_s'] == 1                                         # the last line — "1 s left"
    assert w['first'] == 10000 and 29000 < w['last'] < 30000


def test_pc_requests_during_wait_get_busy(d):
    """During the wait: write, launch, delete, loader update, ESP module, REBOOT — "busy, ESP module starting";
    GET_INFO, GET_STATUS, BATTERY, MEM_READ, APP_LIST — as usual (APP_LIST — without rereading /apps)."""
    install(d, 'MCP', whole_inf())
    d.esp_up_at(20000)
    start_at(d, 8000)
    cmds = [C_FILE_WRITE, A.C_APP_START, C_APP_DELETE, C_LOADER_UPDATE, C_ESP_STATE, C_REBOOT,
            C_GET_INFO, C_GET_STATUS, C_BATTERY, C_MEM_READ, A.C_APP_LIST]
    d.wait_probe(cmds)
    scans = d.L.l3a_scans()
    d.launch('MCP')
    assert d.jumped() is not None, d.msg()
    res = dict(zip(cmds, d.wait_probe_res()))
    for c in cmds[:6]:
        st, det, text = res[c]
        assert st == E_BUSY and det == A.AL_BUSY and WAIT_TEXT in text, (hex(c), res[c])
    for c in cmds[6:]:
        assert WAIT_TEXT not in res[c][2], (hex(c), res[c])
    assert res[A.C_APP_LIST][0] == OK
    assert d.L.l3a_scans() == scans + 1                              # only the launch itself reread (step 1), not APP_LIST


def test_no_wait_state_outside(d):
    """Outside the wait the gate changes nothing: a write with an ESP module that replies at once goes the usual way."""
    install(d, 'MCP', whole_inf())
    start_at(d, 5000)
    st, _, text, _ = d.acmd(C_FILE_WRITE, b'\0\0\0\0\1/apps/P.TXT\0x')
    assert WAIT_TEXT not in text
    d.launch('MCP')
    assert d.jumped() is not None
    assert d.wait_info()['notes'] == 0                               # the ESP module replied the first time — no line


def test_net_set_refused_during_wait_is_wiped(d):
    """3.1.0, return 1 of A5 (C-2): ESP_NET_SET (password of op 1, 2, 4) that gets "busy, ESP module starting" never reaches
    proto_esp_cmd — its copies are wiped all the same: the request buffer and the copies outside ldr_esp.c (in_buf, RX ring)."""
    import ctypes
    import struct
    install(d, 'MCP', whole_inf())
    d.esp_up_at(20000)
    start_at(d, 8000)
    req = struct.pack('<III', 4, 0, 12) + bytes(32) + b'ADMINSECRET9'.ljust(64, b'\0')
    d.L.l3a_wait_secret.argtypes = [ctypes.c_char_p, ctypes.c_uint32]
    d.L.ep_get.restype = ctypes.c_int64
    d.L.l3a_wait_secret(req, len(req))
    w0 = d.L.ep_get(2)                                               # EP_WIPES (host/files.c)
    d.wait_probe([0x0531, C_ESP_STATE])                              # ESP_NET_SET, and a command without a password
    d.launch('MCP')
    (st, det, text), (st2, _, _) = d.wait_probe_res()
    assert st == E_BUSY and det == A.AL_BUSY and WAIT_TEXT in text and st2 == E_BUSY
    assert d.L.l3a_wait_secret_left() == 0, 'the password stayed in the request buffer'
    assert d.L.ep_get(2) == w0 + 1                                   # once: for ESP_NET_SET only
    src = open(os.path.join(A.LM.SRC, 'loader.c'), encoding='utf-8').read()   # loader.c itself is not built for the PC
    i = src.index('if ((st = apps_wait_gate(cmd, r)) != OK) {')
    assert 'ldr_esp_refused_early(cmd, p, n);' in src[i:i + 260] and src.index('return proto_esp_cmd(cmd, p, n, r, now);') > i
    assert src.count('proto_esp_cmd(cmd, p, n, r, now)') == 1        # one way in, one refusal in front of it
