"""DPOS_WIFI_PASS set and empty = the ESP module is set up without a password (module 0.16.0+): the port 5350 line is the word
DPOSAUTH alone, no HTTP login header, and the file with the passwords of the firmware build is not read."""
import builtins
import socket
import threading

import pytest

from dposlib import transport as T
from dpos2 import stream_cli as S


def first_bytes(password):
    srv = socket.socket()
    srv.bind(('127.0.0.1', 0))
    srv.listen(1)
    got = []

    def serve():
        c, _ = srv.accept()
        c.settimeout(0.5)
        try:
            got.append(c.recv(200))
        except socket.timeout:
            got.append(b'')
        c.close()
    th = threading.Thread(target=serve, daemon=True)
    th.start()
    tr = T.TcpTransport('127.0.0.1', srv.getsockname()[1], password=password)
    th.join(3)
    tr.close()
    srv.close()
    return got[0]


@pytest.mark.parametrize('password,line', [('', b'DPOSAUTH\n'), ('pw-of-the-test', b'DPOSAUTH pw-of-the-test\n'), (None, b'')])
def test_first_line_on_port_5350(password, line):
    assert first_bytes(password) == line


@pytest.fixture
def no_file(monkeypatch):
    def refuse(*a, **k):
        raise AssertionError('a file was opened')
    monkeypatch.setattr(builtins, 'open', refuse)


def test_empty_env_password_is_no_password_and_reads_no_file(monkeypatch, no_file):
    monkeypatch.setenv('DPOS_WIFI_PASS', '')
    assert T.wifi_password() == ''
    assert S.esp_auth() is None


def test_env_password_is_used(monkeypatch, no_file):
    monkeypatch.setenv('DPOS_WIFI_PASS', 'pw-of-the-test')
    monkeypatch.setenv('DPOS_WIFI_USER', 'admin')
    assert T.wifi_password() == 'pw-of-the-test'
    assert S.esp_auth() == 'Basic YWRtaW46cHctb2YtdGhlLXRlc3Q='


def test_env_password_without_a_user_name_is_in_force(monkeypatch, no_file):
    """The password alone is enough: the name is "admin", the build's passwords file is not read in its place."""
    monkeypatch.setenv('DPOS_WIFI_PASS', 'pw-of-the-test')
    monkeypatch.delenv('DPOS_WIFI_USER', raising=False)
    assert S.esp_auth() == 'Basic YWRtaW46cHctb2YtdGhlLXRlc3Q='
