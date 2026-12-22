"""L2-C rework 3 (review R-1, D-5): the model adapter passes the loader ITS OWN copy of the request. The loader erases the
ESP_NET_SET request in place (on the device — the parse buffer `lin`); previously the buffer of the Python bytes object itself was erased, and the one-byte
b'\\x01' — a process-wide shared CPython object — became b'\\x00': all following APP_DELETE / FILE_DELETE lost the "whole folder"
flag (failures of test_rev3_ask[del], test_rev_upd R4, R6, R7 in runs where the test module was compiled from source rather than
loaded from __pycache__ — then the constant b'\\x01' coincides with the CPython singleton)."""
import struct

from conftest import M

PW = b'Pw-Secret-9876543'


def test_one_byte_request_does_not_change_python_singleton(dev):
    one = bytes([1])                                       # the CPython singleton for b'\x01'
    assert one is bytes([1])
    dev.d.set_mode(1)                                      # like test_no_bypass::test_m2 — stock mode, all codes
    st, _, _, det, after = dev.d.ucmd_buf(0x0531, one)     # ESP_NET_SET: admission refused, the request is erased on any exit
    assert (st, det) == (M.E_STATE, 1)
    assert after == b'\x00'                                # the loader erased its own copy
    assert one == b'\x01' and bytes([1])[0] == 1 and (b'x' + bytes([1]))[1] == 1   # the Python object is intact


def test_net_set_request_copy_wiped_original_kept(dev):
    req = struct.pack('<III', 1, 7, len(PW)) + b'HomeNet'.ljust(32, b'\0') + PW.ljust(64, b'\0')
    keep = bytes(req)
    st, _, _, det, after = dev.d.ucmd_buf(0x0531, req)
    assert PW not in after and after == bytes(len(req))    # the loader copy is fully erased
    assert req == keep and PW in req                       # the PC object is untouched


def test_app_delete_tree_flag_after_one_byte_net_set(dev):
    """The whole failure scenario: after ESP_NET_SET with request b'\\x01', deleting an app folder with the flag stays protected (22)."""
    from appmodel import install, make_app
    assert install(dev.d, 'MCP', make_app('MCP', '1.2', seed=1)) is None
    dev.d.set_mode(1)
    dev.d.ucmd(0x0531, bytes([1]))
    dev.d.set_mode(0)
    st, _, _, det = dev.cmd(M.C_FILE_DELETE, b'/apps/MCP\0' + bytes([1]))
    assert (st, det) == (M.E_STATE, 22)
